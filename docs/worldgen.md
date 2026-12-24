# Worldgen — modular redesign plan

Scope: `src/world/worldgen/` plus its callers
(`world_generator.hpp`, `chunk_jobs.cpp`, `column_build.cpp`,
`connection_chunks.cpp`). The parity target is the world generation
behaviour and data of vanilla Minecraft 26.4.

This document is a design, not a diff. It inventories what exists, maps it
onto vanilla's architecture, lists the parity and performance gaps, and
proposes a modular target with migration phases.

---

## 1. Current architecture inventory

### 1.1 Module map

| Module | File(s) | Role |
|---|---|---|
| Orchestrator | `generator.hpp` (2098 ln) | Single `generate(cx,cz)` pass: grid → fill → carve → structures → ores → trees → plants → heightmaps → sections → light. Owns all thread-local caches. |
| Data loading | `settings.hpp` | Reads `input/worldgen/*.json` + registry dumps; builds `DensityGraph`, `BiomeParameters` (climate), `MaterialRule` JSON, `Carvers`, aquifer fields, noise router. |
| Density | `density/density.hpp` (972), `density/noise.hpp` (659) | `DfNode` tree compiled from `density_functions.json`; `EvalContext` with per-node cache slots, y_scale=0 column slots, interpolation lattices. `DfKind` already covers ~30 vanilla node kinds incl. `Beardifier`, `BlendDensity/Alpha/Offset`, `FindTopSurface`. |
| Climate/biome | `density/climate.hpp` (392) | Multi-noise parameter list → `Climate.Sampler` equivalent; `nearest()` picks biome per 4×4 column. |
| Aquifer | `aquifer.hpp` (420) | Fluid picker per cell from barrier/floodedness/spread/lava/exclusion/surface density fields; 8-cell neighbourhood search. |
| Carver | `carver.hpp` (725) | Cave/canyon carvers from `carver.json`; produces a `CarvingMask` over a 17×17 chunk ring, applied into the block array. |
| Surface rules | `surface/material.hpp` (504) | Material rule chain (`material_rule.json`/`material_condition.json`) evaluated per solid cell with depth-above/below + fluid height context. |
| Ores | `surface/ores.hpp` (361), `feature/ore_decoration.hpp` (1410) | Ore veins + some decoration; biome-gated at quart resolution with a cell cache. |
| Vegetation | `surface/vegetation.hpp` (282), `feature/vegetation.hpp` (618), `feature/state_provider.hpp` (444) | Trees/cacti/ground cover from placed features; trunk/canopy placement. |
| Structures | `structures/` (catalog 328, jigsaw 982, template 266, site 154, placement 109, writer 140, types/*) | Spread-grid structure sets; template-pool jigsaw + ruined portal + shipwreck; per-thread plan cache (256 slots). |
| Chunk write-out | `chunk_sections.hpp` (141) | Packs the flat `blocks[]` array into paletted sections + block-resolution biome container. |
| GPU density | `gpu/density.hpp` (315), `density_device.{hpp,cpp}` (913/458) | Optional device evaluation of the same `DfNode` tree; auto-benchmark picks faster backend once. |
| Dimension | `dimension.hpp` (172) | Per-dimension noise preset/biome preset/min_y/height; overworld/nether/end stubs. |

### 1.2 Data flow today

```
input/worldgen/*.json + registries/dump/**   (filesystem, embed fallback)
        │
        ▼
Settings::load ──► DensityGraph ──► gpu::DensityPlan (optional device)
                ──► BiomeParameters (climate)
                ──► MaterialRule JSON ──► surface::Material
                ──► Carvers, AquiferFunctions
        │
        ▼  per chunk, on a worker thread (chunk_jobs / connection_chunks)
Generator::generate(cx, cz)
  1. thread_context().begin_chunk + chunk_field → DensityGrid (4×8×4 cells)
  2. per column (256): Column (height/biome/climate) + aquifer substance[]
  3. top-down fill: painted_at() material rules → blocks[] flat array
  4. carve_into(): 17×17 carver ring → CarvingMask → rewrite cells
  5. structures_.apply(): spread-grid sites → plans → write blocks
  6. ores_.decorate(): veins with quart-biome gating
  7. trees/cacti over 20×20 margin; ground cover inside chunk
  8. heightmaps (SIMD row scan) → write_sections() → LightEngine::compute
```

### 1.3 Threading model

- `generate()` is `const`, called from chunk worker threads
  (`chunk_jobs.cpp:96`, `column_build.cpp:65`, `connection_chunks.cpp`).
- All mutable state is `thread_local`: `EvalContext`, `ColumnCache`,
  `GridCache`, `MaskSlots`, `BiomeCellCache`, `PlanCache`, block-sample cache.
- Caches are keyed by `world_id_` (per-Generator instance) — a second
  dimension on the same thread cannot read the first's columns.
- `GenerationScope` marks the 3×3 chunk ring "in flight" so margin reads
  (structures, trees, light halo) pay a full grid only when needed.

---

## 2. Vanilla 26.4 reference architecture

### 2.1 Pipeline (ChunkStatus chain)

```
EMPTY → STRUCTURE_STARTS → STRUCTURE_REFERENCES → NOISE_BIOMES → BIOMES
      → TERRAIN → FEATURES → INITIALIZE_LIGHT → LIGHT → SPAWN → FULL
```

26.4 folded carvers and surface rules **into TERRAIN** (no separate
SURFACE/CARVERS statuses any more). Each status is an async stage with its
own `CompletableFuture`; terila collapses this into one synchronous pass —
a valid simplification for a single-threaded-per-chunk worker model, but
the *ordering guarantees* must be preserved.

### 2.2 Key classes and what they own

| Vanilla class | Responsibility | Terila counterpart |
|---|---|---|
| `NoiseBasedChunkGenerator` | Owns `Holder<NoiseGeneratorSettings>`; `buildTerrain()` = carving mask → `ChunkTerrainBuilder.fillChunk`; `createStructures` at STRUCTURE_STARTS; `applyBiomeDecoration` at FEATURES | `Generator::generate` (all stages inline) |
| `RandomState` | All samplers compiled once per world: `DensitySamplerSet`, `MaterialSystem`, `Climate.Sampler` source, aquifer config, carvers, `verticalAnchors` | `Settings` + `DensityGraph` + `surface::Material` |
| `NoiseChunk` | Per-chunk wrapper: `DensityVolume` + aquifer + `prepareColumn()` (interpolates density → per-y block kind: air/solid/fluid + ceiling distances + fluid update flags) | `DensityGrid` + `Column` + fill loop in `generate()` |
| `DensityVolume`/`DensityBuffer` | 3-D lattice of density cells; block→cell interpolation inside `NoiseChunk` | `DensityGrid` (same 4×8×4 idea) |
| `DensityFunction` tree | `densityfunction/` package: compiled node types, `CacheId` memoization, `CachingDensitySampler`, `DensityBufferPool` arenas | `DfNode`/`DfKind`/`EvalContext` (already covers most kinds) |
| `ChunkTerrainBuilder` | Per-column top-down walk; `MaterialRuleContext` (depth above/below solid, fluid height, surface gradient); `RuleEvaluator.tryApply` per block; carved cells re-asked to `aquifer.computeSubstance`; `SurfaceExtensions` (eroded badlands, frozen ocean) | fill loop + `painted_at` + `aquifer.substance` (no surface extensions, no gradient context) |
| `WorldCarver` | `carver/`: `CaveWorldCarver`, `CanyonWorldCarver`; `CarvingMask` over 17×17 ring, `isStartChunk` seeded per chunk | `carver.hpp` (same ring approach) |
| `Aquifer` | `Aquifer.FluidPicker` (lava below min(-54,sea), sea fluid, air) + `Aquifer.Config` noise fields; grid-cell nearest-search | `aquifer.hpp` (equivalent) |
| `BiomeSource`/`Climate.Sampler` | `biomeSource.createResolver(climateSampler)` → `NoiseBiomeResolver`; quart-resolution biome for features | `climate.hpp` + `biome_at`/`biome_name_at` |
| `MaterialRule` | `material/` compiled rule tree (vanilla JSON → `BlockRule`/`ConditionRule` graph) | `surface/material.hpp` interprets the same JSON |
| `GenerationStep.Decoration` | Ordered feature steps: `RAW_GENERATION? → underground_ores → underground_decoration → fluid_springs → vegetal_decoration → top_layer_modification` (see `GenerationStep.java`) | hardcoded order: ores → trees → plants |
| `StructureManager`/`StructureStart` | Starts computed at STRUCTURE_STARTS (positions only); `placeInChunk` writes pieces later; `Beardifier` feeds structure influence into density **before** terrain | `structures/` writes directly into `blocks[]` after fill — no starts/pieces split, no beardifier |
| `Heightmap` | `WORLD_SURFACE_WG`, `OCEAN_FLOOR_WG`, `MOTION_BLOCKING*` | 3 heightmap types written, same bit-packing |
| `Blender`/`RetroGen` | Old-chunk-border blending + regeneration of pre-1.18 chunks | absent (fine — new world only) |
| `NoiseSpawnFinder` | Spawn position search over `spawnTarget` list | spawn search exists elsewhere (`surface_height` users) |

### 2.3 What vanilla does that terila does not (or approximates)

1. **Beardifier** — structures modify the density field *before* terrain
   fills, so terrain conforms to structure bounds instead of structures
   being stamped on top. Terila documents this as a deliberate
   simplification; it is the single biggest visual-parity gap (structure
   floors float/sink relative to vanilla).
2. **Structure starts vs pieces** — vanilla computes start positions early
   (needed by beardifier + structure references for features like
   mineshafts' supports), then places pieces after terrain. Terila fuses
   both into one post-fill pass — simpler, but means (a) no beardifier
   input, (b) feature ordering can't see "inside structure X" cheaply.
3. **GenerationStep ordering** — vanilla runs features in a fixed
   registry-driven order per biome (`BiomeGenerationSettings`), not a
   hardcoded ores→trees→plants sequence. Terila's order is a subset but
   the *framework* for arbitrary placed features doesn't exist.
4. **SurfaceExtensions** — eroded badlands columns and frozen-ocean ice
   shelves are post-fill column rewrites driven by biome. Absent.
5. **MaterialRuleContext.surfaceGradient** — rules can read the terrain
   gradient (used by some vanilla rules). Terila's context has depth +
   fluid height only.
6. **Carver biome region** — vanilla computes carver sets from the biome
   resolver over the 17×17 ring with proper quart resolution; terila
   approximates (verify `carver.hpp` biome lookup resolution).
7. **`possibleBiomes` pruning** — vanilla passes the chunk's biome set into
   material rules so rules can early-out; terila evaluates every rule.
8. **Fluid post-processing flags** — `markPosForPostProcessing` for water/
   lava updates; terila writes fluids directly (check whether neighbors
   get scheduled — likely a gap for waterfalls/lavafalls at chunk edges).
9. **Spawn finder** — `spawnTarget` list drives world spawn; terila uses
   its own spawn logic (verify parity for "world spawn must be on land").
10. **RetroGen/blending** — irrelevant for fresh worlds; keep documented.

---

## 3. Gap analysis → issue mapping

| # | Gap | Vanilla source | Terila location |
|---|---|---|---|
| G1 | 26.4 worldgen data mismatch (17 failing tests: "block 89", "no land") | `noise_settings.json`/`density_functions.json` 26.4 schema | `settings.hpp`, `density/` |
| G2 | No beardifier → structures don't shape terrain | `Beardifier.java`, `DensityFunction` `Beardifier` node | `structures/`, `density/` |
| G3 | Structure start/piece split missing | `StructureManager`, `StructureStart.placeInChunk` | `structures/structures.hpp` |
| G4 | Feature framework = hardcoded passes | `GenerationStep`, `BiomeGenerationSettings` | `feature/`, `surface/ores.hpp` |
| G5 | Surface extensions absent | `SurfaceExtensions.java` | `surface/` |
| G6 | Material context lacks gradient + possibleBiomes | `MaterialRuleContext` | `surface/material.hpp` |
| G7 | Carver biome resolution | `getBiomeGenerationSettingsForCarver` | `carver.hpp` |
| G8 | Fluid neighbor updates at carve/feature boundaries | `markPosForPostProcessing` | `generator.hpp` fill/carve |
| G9 | Nether/End are stubs (noise preset loads but features/carvers/structures overworld-only) | per-dimension `NoiseGeneratorSettings` | `dimension.hpp`, `generator.hpp:181` |
| G10 | `blocks[]` flat array = 384×256×4 B ≈ 393 KB transient per chunk + double writes | vanilla writes sections directly | `generator.hpp:345` |

---

## 4. Target modular architecture

Design constraint: **keep the single-pass synchronous `generate()`** —
terila's worker model doesn't need vanilla's 12-status async pipeline, and
collapsing it would be a regression. What we modularize is *inside* the
pass: each stage becomes a named module with a narrow interface, owned
state, and a testable contract.

### 4.1 Module layout (target)

```
src/world/worldgen/
  core/
    types.hpp          BlockPos-equivalent, Substance, DimensionKind (move from misc)
    worldgen_id.hpp    world_id_/cache_salt helpers (today scattered)
  data/
    settings.hpp       (existing) JSON → typed config, NO evaluation logic
    registry_bridge.hpp block/biome/state resolvers, tags
  density/
    graph.hpp          DfNode/DfKind/DensityGraph (existing density.hpp split)
    compiler.hpp       JSON → DfNode (today inside DensityGraph::load)
    eval.hpp           EvalContext, sample_density, caches
    interpolate.hpp    DensityGrid + column prep (extract from generator)
    gpu/               (existing) plan + device
  climate/
    sampler.hpp        Climate.Sampler equivalent (from density/climate.hpp)
    biome_source.hpp   parameter list → biome resolver, quart resolution
  aquifer/
    aquifer.hpp        (existing, keep)
  carver/
    carver.hpp         (existing) + mask type
  terrain/
    material.hpp       surface rules → move surface/material.hpp
    column_fill.hpp    NEW: the top-down fill walk (today inline in generate)
    surface_ext.hpp    NEW: eroded badlands / frozen ocean extensions
  features/
    step.hpp           GenerationStep ordering + per-biome feature lists
    ore_decoration.hpp (existing)
    vegetation_*.hpp   (existing)
    feature_base.hpp   NEW: common Feature interface (place(ctx, rng, pos))
  structures/
    (existing subtree) + starts.hpp (start/piece split if beardifier lands)
  pipeline/
    chunk_pass.hpp     NEW: orchestrates stages over a ChunkBuilder buffer
    chunk_builder.hpp  NEW: owns blocks[]/sections, put/put_if_air, masks
    heightmap.hpp      extract heightmap packer
    light.hpp          adapter to LightEngine
```

### 4.2 Stage contract (the pipeline)

```
Chunk generate(cx, cz):
  1. DATA      settings/density/climate/material/carvers already loaded at init
  2. GRID      density field for chunk (+margin policy via GenerationScope)
  3. COLUMN    per-column prep: height, biome, climate, aquifer substance[]
  4. FILL      material rules top-down → ChunkBuilder (replaces blocks[])
  5. CARVE     carver ring mask → re-ask aquifer for carved cells
  6. STRUCT    structure starts→pieces (or fused apply, see G3 decision)
  7. FEATURES  GenerationStep-ordered decoration (ores→vegetation→…)
  8. HEIGHTMAP pack heightmaps
  9. SECTIONS  paletted section write-out
 10. LIGHT     halo sample + LightEngine::compute
```

Each stage: `void run(PassContext&)` where `PassContext` carries
`{cx, cz, builder, caches, rng}` — no stage reaches into another's
internals. `ChunkBuilder` replaces the raw `blocks[]` + `put`/`put_if_air`
lambdas and becomes the single write surface (also usable by structures
and features without lambda plumbing).

### 4.3 Key interface decisions

- **`ChunkBuilder`** (new): owns the flat block array *or* writes sections
  directly (see P4). Exposes `set(x,y,z,state)`, `set_if_air`, `get`,
  `mark_fluid_update(x,y,z)` (G8). Sections/heightmaps read from it.
- **`BiomeResolver`** (new, thin): unified `biome_at_block(x,y,z)` /
  `biome_at_column(x,z)` / `biome_at_quart(...)` so features, carvers,
  ores and structures stop each re-implementing climate lookups (today:
  `biome_at`, `biome_name_at`, `biome_cell_name_at`, ores' own cell cache,
  structures' `biome_of` callback — five variants).
- **`Feature` interface** (new): `virtual void place(PassContext&, BlockPos, WorldgenRandom&)`.
  Existing ore/vegetation passes adapt; new vanilla feature types
  (lakes, disks, geodes, monsters rooms…) become drop-in files under
  `features/types/` — this is what "modular" means concretely.
- **`StructureStage`** split (only if G2/G3 scheduled): `starts` pass
  computes `StructureStart`s into a per-world map *before* FILL (feeds
  beardifier); `pieces` pass writes after CARVE. If beardifier is deferred,
  keep fused apply but move it behind the same `StructureStage` interface
  so the split is a local change later.
- **Caches stay thread-local but get namespaced**: today they're ad-hoc
  members of `Generator`; move to `PassContext::caches` with explicit
  `begin_chunk()`/`end_chunk()` so stages can't accidentally share stale
  state (the `world_id_` salt pattern already exists — formalize it).

---

## 5. Performance plan

Budgets measured via existing `TERILA_WORLDGEN_TIME` marks
(grid/fill/carve/structures/ores/trees/plants/heightmaps/sections/light).
Baseline first: run the bench on a fixed seed set, record per-stage ms.

### 5.1 Algorithmic wins (ordered by expected impact)

1. **Density evaluation is the dominant cost.** Already mitigated by:
   `EvalContext` column slots (y_scale=0), cache slots, interpolation
   lattices, `DensityGrid` per chunk, GPU device path. Remaining:
   - **P1 — node-level compile to a flat instruction list.** The `DfNode`
     tree is pointer-chased per sample; a linearized `vector<Op>` with
     indices (like vanilla's `DensityFunctionCompiler` output) improves
     I-cache and enables SIMD/batching. Do after correctness is stable.
   - **P2 — GPU path coverage.** `gpu::DensityPlan` already mirrors the
     tree; extend device coverage to interpolated nodes if benchmarks
     justify (currently CPU fallback per-node?). Verify which `DfKind`s
     the device supports vs rejects (`plan->unsupported`).
   - **P3 — column-top memoization across stages.** `surface_height()`
     already caches `Column`; structures call it per piece column —
     ensure the cache key covers the margin ring (it does via
     `cached_column`), and audit that trees/plants/light reuse the same
     `Column` rather than recomputing (they do — verify no stray
     `climate_sample` calls outside `column()`).
2. **Fill loop (256 columns × ~384 y).** Currently per-y: aquifer
   `substance()` + `painted_at()` rule eval + ceiling tracking.
   - **P4 — write sections directly, skip `blocks[]`.** 393 KB alloc +
     two full passes (fill writes array, `write_sections` re-reads it).
     Writing into `LevelChunkSection` paletted containers directly saves
     ~30–50% of fill+section time and one full memory sweep. Requires
     `ChunkBuilder` abstraction first (4.3). Risk: biome container needs
     quart-biome per column — already have `climate_columns[16]`.
   - **P5 — SIMD the substance/solid classification.** The per-column
     `matter[]`/`solid[]` byte arrays are built then re-scanned top-down;
     fuse classification into the fill walk or vectorize the scan
     (pattern already used in heightmap stage via `simd::`).
   - **P6 — material rule early-out.** Vanilla's `possibleBiomes` lets
     rules skip whole branches; port `BiomeResolver::possible_set` and
     short-circuit rule chains whose biome condition can't match (G6).
3. **Carver ring.** 17×17 = 289 chunk positions evaluated per chunk, each
   `isStartChunk` + possible carve. Already mask-slot recycled.
   - **P7 — carver result cache.** Cave noise is chunk-position-seeded;
     neighbouring chunks recompute overlapping carver cells. A small
     per-thread ring of carved masks (like `MaskSlots`, bigger) or
     spatial hash of "carver active in this cell" avoids recomputation.
     Measure first — carver may already be cheap vs density.
4. **Structures.** `scan_sites` walks 5×5 spread cells × N structure
   types; each candidate calls `surface()` + `biome_of` (column lookups).
   - **P8 — site-level spatial prune.** Already does `reach_chunks()`
     check *after* computing ground/biome — reorder: check reach before
     `SiteQuery` construction (the code comment says reach is checked
     first via `in_reach` — verify `query.ground` isn't computed for
     out-of-reach sites; if it is, that's a free win).
   - **P9 — plan cache is per-thread 256 slots** — fine; if jigsaw count
     grows, key by (set,chunk) not type pointer (pointer is stable per
     init, OK).
5. **Ores.** `ore_decoration.hpp` is 1410 lines — the biggest feature
   file. Biome gating already cell-cached.
   - **P10 — vein attempt batching.** If it iterates per-feature per-chunk
     with RNG, batch attempts per chunk region (vanilla `FeatureCountTracker`
     equivalent) to avoid re-seeding per feature.
6. **Trees/plants.** 20×20 margin column loop for canopies.
   - **P11 — vegetation plan precompute.** `VegetationPlan` already reads
     placed features; ensure species/trunk RNG is `WorldgenRandom`
     positional (per-column seed) not sequential — sequential RNG makes
     chunk borders inconsistent (a tree decided by neighbour order).
     **Verify this — it's a correctness issue if wrong.**
7. **Heightmaps + light.** Heightmap SIMD done. Light halo = 2116 column
   tops + `LightEngine::compute` — the biggest single-chunk tail cost
   after density.
   - **P12 — light engine incremental updates.** Currently full recompute
     per chunk; neighbour chunks' edits force relight anyway. Consider
     section-level dirty tracking (probably out of scope — measure first).
8. **Allocation hygiene.** `blocks[]` (P4), `solid/matter` arrays,
   `climate_columns`, per-call `std::string` biome names in ore gating
   (`biome_cell_name_at` returns `const std::string*` — already avoids
   alloc), `variant_key`-style string keys in structures' `by_shape`-like
   tables. Sweep for per-chunk heap churn with a quick profiler pass.

### 5.2 Memory

- `ColumnCache`, `GridCache`, `MaskSlots`, `BiomeCellCache`, `PlanCache`,
  `block_cache_` are all fixed-size thread_local — good. Audit slot
  counts vs working set (PlanCache 256, BiomeCellCache ?, MaskSlots ?).
- `DensityGraph` node tree shared via `shared_ptr` — fine.
- If `blocks[]` stays (P4 deferred): reuse a thread_local buffer instead
  of per-chunk `std::vector` alloc (393 KB × chunks-in-flight).

### 5.3 Measurement

- `tools/worldgen_dump.cpp` exists — extend or add `tools/worldgen_bench.cpp`
  generating N chunks per stage-timed run on fixed seeds; store baseline
  JSON like `bench_hot_loops` does.
- Add `TERILA_WORLDGEN_PROFILE=stage` env already half-exists
  (`TERILA_WORLDGEN_TIME`) — keep, maybe add per-stage cumulative counters.

### 5.4 First baseline

`tools/worldgen_bench.cpp` (target `worldgen_bench`) generates a fixed chunk set and
reports the median, mean and minimum of the rounds plus the cost of one chunk:

```
worldgen_bench [--input DIR] [--chunks N] [--rounds N] [--seed N] [--dimension NAME]
               [--square N]
```

By default the chunks are far apart, so each one computes its own margins. `--square N`
generates an N by N block of neighbouring chunks in scan order, the order the game streams
them in, and reports `N*N` chunks.

Recorded on 2026-12-11, x64-debug, `--chunks 4 --rounds 3 --seed 1337` (overworld):

| case | work | median | mean | min | per chunk |
| --- | --- | --- | --- | --- | --- |
| chunk generation | 4 chunks | 2315.705 ms | 2366.270 ms | 2184.088 ms | 578.9262 ms |

A debug build is the only configuration measured so far; the release build and the
per-stage split (`TERILA_WORLDGEN_TIME`) still need numbers.

That first table was taken while the density field was broken (G1), so the chunks were
wrong, not just slow. After the `upscale` fix, with `--chunks 8 --rounds 3 --seed 1337`:

| case | work | median | mean | min | per chunk |
| --- | --- | --- | --- | --- | --- |
| chunk generation | 8 chunks | 4543.858 ms | 4611.810 ms | 4531.109 ms | 567.9822 ms |

Three things the plan lists were checked against this checkout on 2026-12-11 and need no
work: G6's `surface_gradient` appears in no shipped `material_rule` or `material_condition`
entry; G7's carver biome is read at the chunk's corner block at y=0, which is the game's
quart corner; and P8's reach test already runs before a site's ground and biome are asked
for, so the free win it describes is in place.

---

## 6. Correctness/parity checklist (points to pay attention to)

Ordered roughly by risk-of-silent-divergence:

1. **G1 first** — the 17 failing tests mean current output is *wrong*, not
   just different. Fix data/schema mismatches before any refactor:
   diff 26.3 vs 26.4 `noise_settings.json`/`density_functions.json`
   schemas; check `material_rule`/`carver`/`biome_parameters` for renamed
   fields; verify block-state ids in `block_state_provider`/features map
   to the 26.4 registry order (the "block 89" symptom smells like a
   state-id off-by-N, not a noise bug).
2. **Determinism** — every stage must be a pure function of
   (seed, chunk pos, data). Any `unordered_map` iteration feeding output
   (structure plan pieces order, feature order) is a portability bug.
   Audit `structures/jigsaw.hpp` pool selection order.
3. **Border consistency** — chunk (x,z) generated alone vs as neighbour
   must produce identical blocks in the overlap. Carver ring, tree
   margin, structure reach, light halo all exist for this; any new
   feature must declare its margin requirement explicitly
   (`Feature::margin_chunks()`).
4. **Quart vs block biome resolution** — vanilla features test biome at
   quart (4-block) resolution; terila mixes column-biome (surface) and
   cell-biome (ores). Pick one rule per feature type and document it.
5. **RNG streams** — vanilla uses `PositionalRandomFactory` per
   feature/structure; terila `java_random`/`WorldgenRandom` — verify each
   pass seeds independently of iteration order (see P11).
6. **Y-bounds** — `min_y`/`world_top` clamps differ per dimension; the
   Nether is 256 tall around a 128 field. Any refactor must keep
   `NoiseSettings.clampToHeightAccessor` semantics (vanilla clamps
   settings to the accessor, terila hardcodes per-dimension).
7. **Fluid updates** — carved/floating water must schedule neighbour
   updates or clients see stale flow (G8). Decide: `ChunkBuilder::
   mark_fluid_update` → connection-level fluid `block_changed`.
8. **Structure/feature ordering vs vanilla** — ores before vegetation
   before top-layer; if we adopt `GenerationStep` order, lock it to the
   biome's `BiomeGenerationSettings` order from data, not a constant.
9. **Embed path** — `input/` reads fall back to embedded table; any new
   JSON file must be added to the embed manifest or embed builds break
   silently (check `tools/embed_input.cpp` glob covers new paths).
10. **Version gating** — 26.3 vs 26.4 worldgen data differs; keep
    `TERILA_MC_TARGET` selection working (`input/${target}`) and don't
    hardcode 26.4 schema assumptions in the loader (G1 may be exactly
    this).

---

## 7. Migration phases

**Phase 0 — Stabilize (do first)**
- Diagnose + fix G1 (26.4 data mismatch) — unblocks everything.
- Add `worldgen_bench` baseline.

**Phase 1 — Modularize without behaviour change**
- Extract `ChunkBuilder` (4.3), `BiomeResolver`, `PassContext`.
- Move fill walk → `terrain/column_fill.hpp`; heightmap packer →
  `pipeline/heightmap.hpp`; light adapter → `pipeline/light.hpp`.
- Split `density.hpp` → `graph/compiler/eval`. Pure code motion; all
  existing tests must pass unchanged.

**Phase 2 — Vanilla parity features**
- G6 material context (gradient, possibleBiomes), G7 carver biome
  resolution, G8 fluid updates.
- G4 `GenerationStep` framework + migrate ores/vegetation onto `Feature`.
- Surface extensions (G5) if badlands/frozen-ocean visible issues.

**Phase 3 — Structures depth**
- Decide G2/G3: implement start/piece split + beardifier (big win for
  structure-terrain blending) OR keep fused apply documented.
- Expand structure type coverage via `features/`+`structures/types/`
  pattern (mineshaft, stronghold, ocean monuments are the high-value
  missing ones).

**Phase 4 — Performance**
- P4 direct section writes, P5 SIMD substance scan, P1 density
  linearization (only if bench shows >20% in density), P7 carver cache,
  P10/P11 RNG audit fixes.
- Re-bench; keep per-stage regression <10%.

**Phase 5 — Dimensions**
- G9: Nether/End feature+structure+carver parity (they share the
  pipeline once modular; mostly data + gating work).

---

## 8. What NOT to do

- Don't adopt vanilla's 12-status async pipeline — worker-per-chunk is
  fine and simpler; keep stages synchronous inside `generate()`.
- Don't rewrite the density evaluator before G1 is fixed — the bug may
  be data, and a refactor would obscure it.
- Don't add structure blending/beardifier until start/piece split exists
  (beardifier needs starts before terrain — ordering matters).
- Don't gold-plate feature coverage: implement `Feature` interface +
  the 3–4 highest-value types, not all ~60 vanilla features.
- Don't break `TERILA_WORLDGEN_TIME` instrumentation — it's the only
  per-stage visibility we have.

---

## 9. Lush cave patches and border features

- `vegetation_patch` and `waterlogged_vegetation_patch` are parsed from `features.json`
  and run in the ore decoration pass. Moss and clay ground replacement, the
  `environment_scan` change, and enclosed-cell flooding match the game on the chunk
  interior.
- Moss patches grow the vegetation of their `vegetation_feature` too. The weighted
  `moss_vegetation` list is read for short grass, tall grass, ferns, moss carpet and
  azaleas, each plant is tested against its support tag, and tall plants write both
  halves. The patch surface is walked in the game's `HashSet` iteration order so the
  chance rolls land on the same ground columns.
- Ceiling patches hang `cave_vine_in_moss` block columns: layer heights come from the
  weighted distribution, states from the weighted body provider and the randomized head
  provider with its age property, the air allowed-placement predicate cuts the column,
  and the state is drawn for every cell so the stream stays in step. Pale moss patches
  grow `pale_moss_vegetation`; pale moss carpet takes the `bottom=true` state with the
  wall side of every solid horizontal neighbour.
- `worldgen_tests` decorates synthetic chunks with the real feature data: a moss floor,
  a moss ceiling, a pale garden floor and a clay pool. The cases check plant support,
  paired tall halves, carpet wall masks, cave vine age and body states, flooding, the
  Java `HashSet` bucket order, and pinned per-seed counts. Ore cases check the overworld
  and nether vein counts, deepslate-only deep ore variants, the extra badlands gold and
  that nether ores stay out of the overworld. Water cases check cold ocean kelp, seagrass
  mixes per biome and that dry biomes grow no underwater plants. Further cases check that
  moss patches stay in lush caves and that the end biomes leave the terrain untouched.
  Later cases pin the template state resolver (default state, property order, unknown
  block, fallback), the `HashSet` order boundary sizes, ore target tags, stone blob ores,
  the lush cave clay ore, seed sensitivity, dry ocean floors, the disk sandstone rule,
  short-only seagrass in shallow water, kelp roots, bedrock floors, cave vine counts and
  the clay pool water enclosure. The latest batch adds the template path helper, empty
  and partial property lists, unknown biomes, unloaded and null decorations, chunk-offset
  replay, template rotator turns for stairs, signs and jigsaw orientations, meadow emerald veins on stone and deepslate, soul sand valley veins, the ice
  spikes packed ice disk, the mangrove grass disk on dry and flooded mud, mud outside the
  mangrove, warm and frozen ocean plant gating, deep ocean kelp, shallow-water kelp
  rejection, lush floor and ceiling separation, pale garden plants and clay depth.
- The feature pass walks the 3x3 chunk origins around the chunk being generated and
  writes only into the current chunk, the same reach the game's feature write radius
  gives. Terrain outside the chunk is read from a 16-slot per-thread cache built after
  the carvers.
- The feature biome test uses the block-resolution zoomed biome (the 26.4 chunk biome
  container) instead of the raw quart-cell biome.
- The `environment_scan` solid predicate in the lush cave patch and cave-vine features
  now sees blocks without collision as air: it reads the motion-blocking tag, so plants
  and glow lichen are not solid. The pinned moss floor and cave vine counts follow the
  vanilla scan.

## 10. Underwater vegetation

- Kelp (`kelp_cold`, `kelp_warm`) and seagrass features are parsed from the 26.4
  features/placed_features data and run in step 9 of the decoration order.
- Kelp uses the noise count with the legacy biome-info noise, samples a layer height,
  checks the water and floor predicate chain, and grows body blocks with one randomized
  age at the tip. Seagrass uses in-square, count, trapezoid offset, ocean-floor heightmap,
  the water filter and the weighted selector for short and tall plants.
- Both write through the same pass as ores, disks and patches, so neighbor origins reach
  across the chunk border and later block reads see the placed states.
- The pass keeps the writes of all origins in the 3x3 ring, including cells outside the
  target chunk, and only accepts a write within one chunk of its origin chunk, matching the
  game's feature write zone. Later origins can read those cells back instead of raw terrain.

## 11. Multiface growth

- Glow lichen (`minecraft:glow_lichen`, a `minecraft:multiface_growth` feature) is read
  from the 26.4 features and placed features data and runs in step 9 of the decoration
  order. The new `surface_relative_threshold_filter` modifier compares the candidate
  height against the heightmap top plus one (the game's `getHeight` answer) plus the
  configured bounds.
- All 64 face masks of the block state are resolved at load for both waterlogged states,
  following the direction order down, up, north, south, west, east. Placement rolls the
  valid directions (ceiling, floor, wall from the data) with the game's shuffle, picks
  the first direction whose neighbour is in the host list, and writes the face mask.
- Spreading follows the default spreader: after the spread chance roll, it shuffles the
  six directions and tries the same block, same plane and wrap-around steps from the
  placed face, adding a face to an air, water source or existing growth cell whose host
  face is full. Writes outside the origin's write zone do not stop the spread search.
- Sculk vein keeps its feature order slot so later seeds do not move, but its feature is
  not placed: it uses its own spreader with sculk replacement rules.

## 12. Springs, blobs, scattered ore and glowstone

- `minecraft:spring_feature` replaces an air or valid-block pocket with a water or lava
  source when the cell above and, when required, the cell below are valid blocks and the
  rock and hole counts of the five tested neighbours match the data.
- `minecraft:netherrack_replace_blobs` walks down from the anchor to the first target
  block, samples the three radii, and replaces target cells in the game's
  Manhattan-depth iteration order, stopping at the first cell beyond the largest radius.
- `minecraft:scattered_ore` draws a try count up to the feature size, offsets each try by
  rounded float differences with a distance cap of seven, matches the ore target and
  checks air exposure with the discard chance before writing.
- `minecraft:random_neighbor_spread` stamps its block at the origin and samples its
  attempts and offsets, counting the six neighbours of each replaceable cell and writing
  only when exactly one accepted neighbor is present. Glowstone uses 1,500 attempts.
- The placement chain reads the `biased_to_bottom` integer count and the
  `very_biased_to_bottom` height provider in addition to the earlier providers.
- Features of the other dimensions now keep every slot in the decoration order, parsed
  or not, so adding a feature body never moves the seed position of an older feature.

## 13. Monster rooms, underwater magma and vines

- `minecraft:monster_room` keeps the data's count, in-square, height range and biome
  placement. The room box needs a solid floor and ceiling everywhere and one to five wall
  openings of two air cells on the boundary; the interior is cleared to cave air, the
  boundary becomes cobblestone with mossy cobblestone on the floor (three of four rolls),
  and the blocks in the `minecraft:features_cannot_replace` tag stay. Two chest attempts
  per chest slot pick a cell with exactly one solid horizontal neighbour, orient the chest
  toward that wall, and the spawner at the anchor is followed by the four-entry mob roll.
- `minecraft:underwater_magma` requires the anchor to be water, walks down the water
  column up to `floor_search_range` cells, and tests every cell of the box around the
  found floor in x fastest, then y, then z order. The probability roll runs before the
  validity test; a cell must be solid rock whose face below and four horizontal faces are
  all full blocks, and is then replaced with magma.
- `minecraft:vines` needs an air anchor and looks at the neighbours in the game's
  direction order, skipping down. The first neighbour with a full face toward the anchor
  gets a vine state with only that face property set.

## 14. Lava lakes, forest rocks and blue ice

- `minecraft:lake` accepts the lava and water fluid configs. The anchor must sit four blocks
  above the bottom; the grid origin shifts by (-8, -4, -8) and four to eight ellipsoid
  spots are rolled into a 16 x 16 x 8 grid. The boundary ring is checked cell by cell:
  liquid above the fourth layer or non-solid rock below it rejects the whole lake, the
  same as a failed `can_place_feature` predicate. The spots then become lava or cave air
  where `can_replace_with_air_or_fluid` holds, and the solid edge ring becomes the barrier
  block where `can_replace_with_barrier` holds and either it lies below the fourth layer
  or the coin roll succeeds. A water lake also runs the game's ice pass: each column at
  the fourth layer takes ice when the biome is cold enough, the cell holds water and
  `can_replace_with_air_or_fluid` holds.
- `minecraft:block_blob` walks down from the anchor while the cell below is not accepted
  by `can_place_on`. Three clumps follow, each sized by three rolls of 0 or 1 and written
  inside its box where the distance to the centre fits the clump radius. The centre then
  drifts by one block in x and z and down by zero or one, and the three drift rolls run in
  that order.
- `minecraft:blue_ice` rejects anchors above sea level minus one, requires water at the
  anchor or below it and packed ice in one of the five faces other than down. It places
  blue ice at the anchor, then runs 200 tries: a vertical offset from two draws and a
  horizontal range shrinking with it, then x and z offsets from two draws each. A cell of
  air, water, packed ice or ice that touches a blue ice face becomes blue ice.

## 15. Speleothems

- `minecraft:speleothem` checks the base block above and below the anchor. With both it
  rolls the tip direction, with one it grows toward that side, and with none it returns.
  The base patch starts at the cell behind the tip direction and tries the four horizontal
  directions in the order north, east, south, west. Each direction rolls the directional
  chance; a hit places a base block there and rolls the radius two chance, and a hit on
  that places another base block one random face away and rolls radius three for a third
  base block. Only cells whose state is in the replaceable set are replaced.
- The pointed column height is two when the taller chance passes and the cell in front of
  the tip is air or water, otherwise one. The column writes the base, middle, frustum and
  tip thickness states from the base outward, with `tip_merge` for a merged tip, and sets
  the waterlogged property when the cell it writes is water. The tip direction and
  thickness both live in the `vertical_direction` and `thickness` properties.
- `minecraft:simple_random_selector` rolls one of its inline placed branches with a single
  bounded draw and runs the branch placement chain from the current origin, so the
  `environment_scan` and `offset` modifiers of `pointed_dripstone` and `sulfur_spike`
  shift the anchor before the speleothem grows.
- `minecraft:speleothem_cluster` samples height, wetness, density, x radius and z radius in
  that order. Every cell of the radius ellipse scans up and down from the origin through
  air (or air and water when water placement is allowed) until the first non-empty,
  non-water edge. The placement mode then drops the floor, the ceiling or neither. A
  floor pool is tried before the columns: the chance roll runs always, and when the pool
  is possible the floor cell becomes water and the floor edge moves down one block. The
  ceiling and floor layer thickness samples replace replaceable blocks with the base
  block, the stalactite and stalagmite sizes come from the density chance and the clamped
  normal height draw, and a floor with a ceiling borrows the stalactite height plus a
  bounded difference roll. When the two tips would meet, a single inclusive draw splits
  the remaining height and a coin roll marks the tips as merged. Available air cells clamp
  both builds before the columns are written with the base block transformer, which marks
  the first icicle block as attached.
- `minecraft:large_speleothem` scans the column through air or water for a floor and
  ceiling of base, replaceable or lava blocks and needs a cave height of at least four.
  The radius is a draw between the provider minimum and the clamped cave height ratio; the
  stalactite and stalagmite each sample bluntness and height scale. Both draw the wind
  speed and direction when their radius and bluntness pass the wind thresholds. Each cone
  walks its root into stone while a circle of its radius stays embedded, halving the
  radius when ten tries fail, then writes the base block into air, water or lava cells
  within its height curve and stops once it re-enters ordinary stone. Rising stalagmites
  also stop at the world surface heightmap.
- The provider readers add the `clamped` integer type, the `clamped_normal` integer and
  float types and the `uniform` float type. The legacy random stream carries the game's
  Marsaglia polar Gaussian so normal draws keep the same pair caching as the game.

## 16. Icebergs and ice spikes

- `minecraft:iceberg` moves its origin to sea level and rolls the snow cap flag, the
  shape angle, the ellipse radii, the ellipse flag, the heights above and below water
  and the width in the game's order. The above-water pass walks a square box and fills
  cells inside the round or elliptical distance, taking corner cells on the edge only
  when the float roll passes and rejecting cells whose strike roll fails. The round
  distance uses a jittered offset. A cell of air, snow block, ice or water becomes snow
  block under the snow cap when its depth fits the random cap draw, otherwise the
  configured state. The smooth pass removes iceberg cells that hang over air together
  with the cell above them and shaves cells that have three or more exposed sides. The
  below-water pass mirrors the cap with the steep radius curve, then the cutout pass
  picks a corner, carves a rounded opening above water with air and a steep opening
  below water with water, and removes a snow layer left floating above the carved cells.
- `minecraft:spike` walks down from the anchor while the cell is air and the height is
  above the world floor plus two, rejects the anchor when the base predicate fails and
  rolls a small upward shift, the height, the width and the rare tall spike shift. The
  spire fills square layers with the corner test and the edge coin roll, writes in air
  or replaceable cells and repeats the profile below the base. The base then grows a
  narrow pillar toward y 50, with extra corner length rolls, a run length that breaks
  into gaps and stops at the first cell that is neither air, the spike state nor
  replaceable.
- `minecraft:crevasse` samples the carve depth and fill depth, picks a yaw and walks two
  branches half the maximum length apart by half a turn. Each step moves the cursor by
  the cosine and sine of the yaw, turns the yaw with a Gaussian draw, a float draw and
  the accumulated acceleration, and searches down from the last surface height for a
  carvable block with air above it. Columns inside the tapered circle are searched the
  same way and get a depth from the consecutive carvable blocks below, capped by the
  tapered carve depth. When the origin column has no steep neighbour, the pass keeps
  only the connected columns that share that property and drops the rest. A footprint
  smaller than the minimum stops the feature. Each column then carves from the surface
  down, stops before a cell that would open a side liquid unless it is filling, seals
  open sides with the original surface block, seals the filled bottom the same way and
  finally writes the surface block on top.

## 17. Freeze top layer

- `minecraft:freeze_top_layer` has no configuration. It walks the 16 by 16 chunk columns
  and reads the motion blocking height of each column from the current chunk blocks, so
  a tree canopy or a placed block raises the top cell. In the game it is the last feature
  of the decoration steps, so the generator leaves its slot in the decoration order, runs
  the rest of the pass first, and calls the freeze layer again after the trees and plants.
- The column temperature is the biome base temperature, the `frozen` modifier patch noise
  when the data names it, and the height falloff above sea level plus 17 with the
  temperature noise. The frozen modifier combines the three layer frozen temperature noise
  stack with the biome info noise; the height term uses the simplex noise seeded with
  1234 and the float coordinates the game passes.
- For each column the cell below the top is checked first: when it is exposed water and
  the temperature of that cell is under 0.15, it becomes ice. The top cell then becomes a
  one layer snow block when the biome has precipitation, the temperature there is under
  0.15, the cell is air or snow, and the block below accepts snow. Ice rejects snow
  through the cannot support tag, the override tag accepts snow, and the motion blocking
  tag stands in for a full top face with a full snow layer as the other support. When the
  block below accepts snow and carries the snowy property, it takes its `snowy=true` state.

## 18. Deltas and every-layer counts

- `minecraft:count_on_every_layer` draws a start column from the chunk square, reads the
  motion blocking height of that column and walks down to the selected ground layer: an
  empty cell directly above a non-empty cell that is not bedrock, where air, water and
  lava count as empty. It repeats down the column while any layer yields a position. The
  count is sampled on every loop test, the way the game writes the loop.
- `minecraft:delta_feature` rolls the rim flag with one double draw, then the two rim
  offsets and the two radii. It walks the radius box in Manhattan depth order and in
  ascending x, visiting the positive z side and its mirror. A cell passes when it is not
  the contents block or one of the never-replaced blocks, the cell above is air and the
  other five neighbours are not air. A passing cell takes the rim block, and the cell
  shifted by the rim offsets takes the contents block when it passes the same test.

## 19. Huge fungi

- `minecraft:huge_fungus` tests the block below the anchor against its valid base block,
  rolls a stem height of four to thirteen that doubles on one roll in twelve, returns when
  the non planted height reaches the world height, and rolls the thick stem flag with a
  six percent chance. The origin becomes air, then the stem loop walks the square around
  the origin and writes the stem state into every cell that is replaceable, either through
  the replaceable block property or through the feature's own replaceable predicate. The
  corner cells of a thick stem take their state on a ten percent roll. The planted variant
  writes every accepted cell and skips the height limit.
- The hat loop starts below the top of the stem and gives each layer a radius of two or
  one from a three roll, three for the lower layers of a tall hat, and one more for a
  thick stem. A cell inside the hat layer takes the decor state, the hat state or nothing
  from two float rolls, and the hat state can spawn a weeping vine column. A cell on the
  bottom layer of the hat takes the hat state when the cell below is already the hat or
  on a fifteen percent roll. When the hat state is the nether wart block, the vines hang
  as plant segments with an age 23 to 25 head, at a goal height of one to five that
  doubles one roll in seven.

## 20. Geodes

- `minecraft:geode` reads its layer block states, its inner placement list, the
  cannot-replace and invalid block sets, the four layer distances, the crack settings,
  the two probability rolls and the generation offsets with the game's defaults.
- The feature rolls the cluster point count, the crack size adjustment, the crack flag
  and the crack size. It picks that many points at positive offsets from the anchor, each
  with its own point offset, and stops when more points than the threshold land in air or
  an invalid block. The crack points come from one of four edges of the box around the
  anchor.
- The generation cube runs from the anchor plus the minimum offset to the anchor plus the
  maximum offset, in x, y, z order. Every cell sums the inverse square root of the squared
  distance to each cluster point plus its offset, with the geode noise offset added once
  per point. A cell outside the outer crust is left alone. A cell inside the filling
  radius takes the filling block. The remaining cells take the air crack, the inner or
  alternate inner layer, the middle layer or the outer layer by their distance bands. An
  inner layer cell rolls the alternate provider, and a qualifying cell rolls for a crystal
  placement when the data allows it.
- Crystal placements pick one inner placement state, then try the six faces in the game's
  direction order and write the bud state with that facing and the waterlogged flag taken
  from the fluid source of the neighbour, into the first neighbour that is air or source
  water. The shell noise is the parity noise at octave minus four with amplitude one,
  seeded from the level seed through the positional factory.

## 21. Huge mushrooms

- `minecraft:huge_brown_mushroom` and `minecraft:huge_red_mushroom` read the cap and stem
  states, the foliage radius and the `can_place_on` predicate. The cap states are resolved
  for every combination of the five faces the game sets: the four side faces for the brown
  cap, the top and four side faces for the red cap. The stem uses its configured state as
  is.
- The feature rolls the stem height of four to seven and doubles it one roll in twelve. It
  checks that the origin is inside the build height, the block below passes the ground
  predicate and every canopy cell over the height holds air or a block in the leaves tag.
  The brown canopy radius is zero up to the fourth layer and the foliage radius above it;
  the red validity check only tests the trunk column.
- The brown cap covers its square minus the corners, with the side faces set toward the
  inner cells and the rim rows. The red cap runs the top four layers, the top layer with a
  radius one smaller, and writes the ring cells on the lower layers, the full top layer and
  the edge cells of the layers below, setting the top and side faces by position. Cap and
  stem cells are written only into air or a block in the `minecraft:replaceable_by_mushrooms`
  tag. The cap is built before the stem.
- `minecraft:random_boolean_selector` flips one boolean draw and runs the chosen branch
  placed feature. The mushroom island vegetation feature uses it to pick the red or the
  brown giant from the anchor in the chunk.

## 22. Overlays

- `minecraft:overlay` reads a list of inline placed features. Each component is run in
  order from the overlay origin, with its own placement chain and with the overlay random
  source shared through the whole list. A component type this pass does not grow rejects
  the whole overlay, so a skipped component cannot shift the stream of a later one.
- The components read are `minecraft:random_neighbor_spread`, which stamps and spreads its
  block into cells that touch exactly one accepted neighbor, and `minecraft:block_column`,
  which samples every layer height, cuts the layers where the allowed placement test fails
  and writes the states in order along its direction.
- The crimson forest `minecraft:weeping_vines` overlay spreads nether wart blocks and hangs
  weeping vine columns downward from air cells under netherrack or a wart block. The desert
  well and basalt pillar overlays use components this pass does not grow yet and stay off.

## 23. Sequences

- `minecraft:sequence` reads a non-empty list of inline placed features. Each component runs
  in order from the sequence origin through its own placement chain and with the shared
  random source. The first component that places nothing stops the rest. Ore, scattered
  ore, lake and single block components are grown here; a sequence with any other component
  is left out whole so its later components never run out of step.
- A vein now reports whether it wrote a block, which is what the stop rule reads. A
  scattered ore always counts as placed, and a single block component counts as placed when
  its write fits the zone and writes its resolved `to_place` state at the anchor. The ice
  cave ore sequences place their two ore bodies in order; the deep dark sculk patch
  sequence uses a component this pass does not grow yet and stays off.

## 24. Fossils

- `minecraft:fossil` reads two equal template lists for its base and overlay pieces, the
  processor lists of each and the allowed empty corner count. The bone and coal templates
  are read from the extracted structure templates with their states resolved for all four
  quarter turns, and their cells are sorted by y, x, z the way the game processes them.
- A placement rolls the quarter turn and the template index, scans the footprint for its
  lowest floor column, lowers the piece below the surface and refuses the site when more
  than the allowed corners of its bounding box are air, lava or water. The base piece then
  runs its processor list and the overlay piece runs its own over the same cells. The rot
  processor draws one float per cell against its integrity, the protected block step hides
  a cell whose world block is in the protected tag, and a block match rule rewrites the
  template state; a template placement starts with its palette draw. The desert, swamp and
  mangrove swamp fossils now grow.

## 25. Sulfur pools

- A `minecraft:simple_block` sequence component resolves its `to_place` state and writes
  it at the anchor of its placement chain. The sulfur pool sequence uses it to put the wet
  potent sulfur block under the water after the lake carves the pool.
- The sulfur caves `minecraft:sulfur_pool` sequence runs its water lake first. The lake
  component carves the water body into the sulfur floor, wraps it in the sulfur barrier and
  reports whether it placed; then the single block component scans down for the solid block
  under the water to place the potent sulfur.
