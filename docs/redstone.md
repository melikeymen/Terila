# Redstone — audit, parity plan and performance design

Scope: `src/world/redstone.hpp` (commit `f8c6063`), its wiring in `src/main.cpp`
and `src/network/connection*.cpp`, and `tests/world/redstone_test.cpp`.
Vanilla reference: decompiled 26.4 client sources (`mc/client/26.4/decompiled`),
primarily `net.minecraft.world.level.redstone.*`, `block.RedStoneWireBlock`,
`block.piston.*`, `block.ObserverBlock`, `level.block.Blocks`.

The current design is sound: an overlay simulation like the fluid one, fed by
`block_changed` notifications, with all delayed behaviour expressed as
scheduled jobs. What follows is (A) where it diverges from vanilla, (B) where
it burns CPU, and (C) the order to fix both.

---

## A. Vanilla parity audit

### A.1 Confirmed or suspected divergences

| # | Area | Terila today | Vanilla | Severity |
|---|------|--------------|---------|----------|
| 1 | Strong power through opaque blocks | Resolved: `weak_power_at()` reads the strong power of a solid neighbour, which is the rule `SignalGetter.getSignal` follows, so a torch, lever or diode feeding a block lights the lamp beside that block and tops the dust on it (`APoweredBlockLightsTheLampBesideIt`, `APoweredBlockTopsTheDustBesideIt`). | A strongly powered opaque block powers every adjacent mechanism. | Resolved |
| 2 | Redstone block strong power | Matches 26.3. `PoweredBlock` overrides `ownSignal` (15) but not `getDirectSignal` (0), so the block is a source for what touches it and carries nothing through another block. Terila's `source_signal` already answers the same. | Verified in `PoweredBlock.java` and `SignalGetter.java`: no direct signal. | Not a divergence |
| 3 | Sticky piston chain pull | **Fixed in `feat/sticky-chain`.** A move is collected as one group: the run in front, plus the runs that slime/honey hold on their sides, pulled back as a chain. Slime and honey never hold each other, and an unmovable cell stops the group. Tests cover push, pull, the two kinds side by side and a slime block on the ground. | Sticky piston pulls the front block **plus everything attached to it** — slime/honey blocks drag their neighbours, creating multi-block pulls. | Resolved |
| 4 | Piston push rules | Hand-maintained `immovable` name list + `blocked_push` (piston body/head). | Vanilla decides via `PushReaction` (`BLOCK`/`DESTROY`/`IGNORE`/`NORMAL`/`PUSH_ONLY`) plus `PistonStructureResolver` rules: e.g. beds explode (`DESTROY`), water/lava cells are `IGNORE`-ish replaceable, piston heads with `short=true` behave differently. Name lists drift every content update. | Medium — data-driven fix exists in registry dumps? verify |
| 5 | Button duration | **Fixed in `fix/button-hold`.** A wooden button holds 30 ticks by the `minecraft:wooden_buttons` tag, a stone one 20. | Stone/wood/polished variants differ (wood ≈ 30? verify per material in `AbstractBlockSetButtonBlock`/`ButtonBlock`). | Low |
| 6 | Torch delay | **Fixed in `fix/torch-timing`.** The two ticks now count from the block change that woke the torch, not from the tick that evaluates it: the change time travels with the queued job in `changed_at_`. A repeater that writes mid-tick used to shorten the answer to one tick. **Burnout added in `feat/redstone-burnout`:** eight off-flips inside sixty ticks hold the torch dark for a hundred and sixty ticks, and it relights as soon as the signal is gone after that wait. | `RedStoneTorchBlock.neighborChanged` calls `scheduleTick(pos, this, 2)`, so the lit state flips two game ticks after the neighbour update; a fast clock beyond eight toggles in sixty ticks schedules the 160 tick restart instead of lighting at once. | Resolved |
| 7 | Lamp off delay | `kLampDelay = 4`. | Verify (`RedstoneLampBlock` scheduled tick). | Low |
| 8 | Comparator inputs | `input_signal` covers wire/sources/strong power only. | Vanilla comparator also reads **containers** (chest/furnace analog signal), item frames, and `hasAnalogOutputSignal` blocks (jukebox, note? target?). Chest/furnace menus already exist — the data path is the gap. | Medium |
| 9 | Observer semantics | **Fixed in `fix/observer-placement`.** The memory in `observer_seen_` is seeded when the observer arrives and re-seeded when its facing changes, so a block placed in the same tick as the observer still counts as a change. Placement now follows the game: `placed_state` faces the observer along the player's look direction, pitch included, instead of keeping the item's default state that a neighbour update then showed turned the wrong way. **Strong power added in `feat/redstone-strong-power`:** a powered observer strongly powers the block behind it (`ObserverBlock.getDirectSignal`), so dust on that block and a mechanism touching it read the pulse. | Observer triggers on *block updates*, which include some same-state changes (e.g. certain property-neutral updates are rare, but also fires when the watched block is updated by pistons moving *through*). Also: observer output is a fixed 2-tick pulse; retrigger extends — terila matches. Missed case: observer should also pulse when the watched cell changes **chunk residency** or is replaced by an equal-state different block (bed→bed same id? edge). Mostly OK; document. | Low |
| 10 | Wire connection rules | **Connection rule fixed in `fix/wire-connections`.** `wire_joins` follows vanilla `shouldRedstoneWireConnectTo`: wire always, repeater along its line, observer behind its face, the other sources anywhere, plain blocks never; the climb and the solid block above the dust are handled, with tests. **Still open:** survival/pop-off (needs per-face shape data, `input/blocks/shapes.json` is not loaded yet) and the `dot`/forced-pair shape of an odd wire. | Vanilla `shouldConnectTo`/`canSurviveOn`: dust does **not** connect to a plain block, connects to slabs/stairs/trapdoors per face rules, has the `dot` state, and cannot exist on blocks it can't survive on (pop-off). | Medium — survival still open |
| 11 | Update ordering | Single global queue, FIFO-ish. | Vanilla has the infamous locational/alternative update order (dust updates in a specific scan order). Deliberately **not** replicating is fine, but quasi-random-order bugs in player builds will differ. Document as known divergence. | Info |
| 12 | Dimensions | `simulates_here()` = Overworld only. | Nether has full redstone. | Low (design choice, document) |
| 13 | Persistence | All timers (`torch_timer_`, `pending_`, `observer_seen_`, `pulse_until_`, `button_timer_`, `lamp_timer_`) are memory-only. | Vanilla serialises scheduled ticks; a restart mid-pulse loses them. Terila's claim "no half-powered circuit" holds for steady state, but a repeater mid-delay or observer mid-pulse resets. Acceptable; document. Chunk-unload: queued cells in unloaded chunks fall back to `state_at_` (terrain) and may `world_->set` into unloaded space — **needs residency gating** (see B.4). | Medium |
| 14 | Entities | Pistons don't push mobs/items. | Vanilla pushes entities, pops items. | Deferred (needs entity physics) |

### A.2 Missing components (registry data already present)

Ordered by player-visible value:

1. **Pressure plates** — stone/wood/gold/iron + weighted. **Done in `feat/pressure-plates`:**
   every `*_pressure_plate` joins the tables, `Redstone::tick` takes the positions of the
   bodies in the world, and a plate reads the load in its own cell. A plain plate is on or
   off, a weighted one turns its load into a level (gold caps at fifteen, iron at a hundred
   and fifty), keeps its signal for its hold after the load leaves and strongly powers the
   block below. Players are the bodies today; mobs and items can be added to the same list.
2. **Note blocks** — **Done in `feat/redstone-upgrade`:** `minecraft:note_block` joins the
   tables through `build_notes`, a rising signal plays the state's instrument sound at the
   note's pitch, and a click cycles the note 0..24 and plays it at once. The simulation
   hands the sound name and pitch to a sink, and the server sends the named-sound packet
   with the record source to every player in the overworld.
3. **Daylight detector** — **Done in `feat/redstone-upgrade`:** `minecraft:daylight_detector`
   joins the tables through `build_daylight`. Every twenty ticks, and on a click that flips
   the inverted flag, it reads the sky above its column (a solid block hides the sun) and
   the time of day from the geometry of the sun, writes the 0..15 level into its power
   property and is a source for dust, diodes and mechanisms. The server passes the clock's
   time of day to the simulation each tick.
4. **Tripwire hook + string** — entity crossing detection.
5. **Target block** — projectile hits.
6. **Comparator container mode** — chest/furnace analog output (see A.1.8).
7. **Dispenser/dropper** — needs inventory + item ejection (furnace menus exist).
8. **TNT / primed TNT** — needs explosion + block destroy.
9. **Powered/detector/activator rails** — needs minecart entities (defer with entities).
10. **Sculk sensor/shrieker/catalyst, calibrated sculk** — newer content, defer.
11. **Redstone in the Nether** — instantiate a second `Redstone` per dimension
    (the class is already dimension-agnostic; only `simulates_here` gates it).

---

## B. Performance audit

`redstone.tick()` runs every server tick on the main thread. Costs today:

### B.1 Algorithmic

1. **`tick()` queue scan is O(n²).** **Resolved in `feat/redstone-upgrade`:** the queue is
   a ring of 64 buckets keyed by due tick, with a side map for jobs scheduled further
   ahead; a tick drains its own bucket, so the work is proportional to the jobs whose turn
   has come instead of every pending job in the world.
2. **`wire_shape()` allocates a `std::string` per wire update.** Already avoided: the
   four connection values are encoded as one base-three code and looked up in the fixed
   `faces[81][16]` table, so the hot path allocates nothing.
3. **Every table is an `unordered_map<int32_t,…>`.** **Partly resolved in
   `feat/redstone-upgrade`:** `kind_of`, the wire power and the five block flags (solid,
   replaceable, immovable, slime, honey) now read flat vectors built once in
   `set_states`. The remaining switch, facing, attachment and delay tables still use
   their maps and can be flattened the same way next.
4. **Chunk residency.** `schedule()` accepts positions in unloaded chunks;
   `state_at` then reads generated terrain and `world_->set` writes overlay for
   chunks nobody has. Vanilla only ticks loaded chunks. → Gate `evaluate` /
   `block_changed` on chunk residency (the dirty-chunk set already exists for
   persistence; reuse or add a loaded-set check).
5. **`block_changed` fan-out.** Up to 13 `schedule()` calls per write, each a
   hash insert + vector push. After dedup via `queued_` this is OK, but every
   wire power change re-evaluates 6 neighbours which each rescan 6 neighbours —
   inherent O(frontier). Acceptable once lookups are flat; measure before
   redesigning propagation.
6. **`state_at` cost.** `world_->get(pos, generated)` per call — overlay hash +
   chunk lookup. After flat LUTs the remaining cost is this. If profiling still
   shows it hot, add a per-tick memo keyed by `key_of` with a write-version
   stamp (invalidated by `write_raw`). Only if needed — vanilla doesn't cache.

### B.2 Memory

- `queue_`/`queued_`/timers keyed by `u64` pos — fine at current scale; revisit
  only if a benchmark shows allocation pressure.
- Flat LUTs (B.1.3) *reduce* memory vs ~20 hash maps.

### B.3 Benchmarks to add (`tools/bench_hot_loops.cpp`)

- 64×64 wire grid powered at one corner (worst-case frontier).
- Torch tower / repeater clock (sustained pending jobs).
- Observer 2×2 clock.
- Piston pushing a 12-block run per tick.
- Target: report `tick()` ms; keep a baseline like the existing benches.

---

## C. Work plan

### Phase 1 — Correctness (parity fixes)

1. Strong power through opaque blocks is in place (A.1.1): `weak_power_at` reads
   the strong power of a solid neighbour, as `SignalGetter.getSignal` does.
2. The redstone block needed no change (A.1.2): 26.3 gives it an own signal but
   no direct signal, so it powers only what touches it.
- Observer strong power is done in `feat/redstone-strong-power` (A.1.9): the
  block behind a powered observer carries its pulse to dust and mechanisms.
3. Sticky-piston chain pull via slime/honey attachment (A.1.3) — needs an
   "attached-to" rule (`PistonStructureResolver` equivalent, small BFS).
4. Replace `immovable` name list with registry-driven push reaction if the dump
   carries it; otherwise extend list per vanilla `isPushable` audit (A.1.4).
5. Verify and fix timings: torch delay, button per-material, lamp off (A.1.5–7).
6. Chunk-residency gating (B.1.4) — prevents unloaded-chunk writes.
7. Wire connection/survival rules vs `shouldConnectTo`/`canSurviveOn` (A.1.10).

Each fix lands with a regression test in `tests/world/redstone_test.cpp`
(tests already use synthetic state ids — extend the fixture tables).

### Phase 2 — Performance

1. Flat LUTs for all state→data tables (B.1.3).
2. Bitmask wire shape (B.1.2).
3. Bucketed tick queue (B.1.1).
4. Add the four redstone benches; record baseline before/after.

### Phase 3 — New components

Pressure plates (done) → note blocks → daylight detector → comparator container
signal → tripwire/target → (defer: dispensers, TNT, rails, sculk, nether).

### Phase 4 — Hardening & docs

- Document known divergences (update order, entity pushing, persistence of
  mid-pulse state) in `src/world/redstone.hpp` header comment.
- Fuzz target `fuzz_redstone` (random placements + ticks; assert queue bounded,
  no OOB) — fuzz infra already exists.
- Status/CHANGELOG updates per repo convention.

---

## D. Test strategy

- **Unit (existing style):** every Phase-1 fix gets a synthetic-state test.
- **Timing-exact tests:** torch tower delay, repeater clock period, observer
  retrigger extension, lamp off delay — assert on `tick()` counts, not just
  final state.
- **Circuit tests:** RB→block→lamp (A.1.1/2), sticky chain pull, piston into
  water, comparator subtract through dust, door powered-flag both halves.
- **Bench regression:** benches must not regress >10% after Phase 2.
- **Manual checklist** for the client: lever→lamp, torch tower, repeater lock,
  observer clock, sticky flying machine — before calling Phase 1 done.
