# Changelog

All notable changes to Terila, newest first. Format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [Unreleased]

### Added

- `configs/terila.config` has a new `[network]` section that tunes the connection
  layer: `max-read-bytes`, `chunks-per-batch`, `chunk-group-bytes`, `max-write-queue`,
  `max-write-pool` and `max-pending-saves`. The values are clamped on load and copied to
  the connection config at startup; a default config keeps the old limits.

- `configs/terila.config` has a new `[light]` section: `rule-memo-slots` sizes the light
  rule memo that maps a block state to its light properties, and `property-memo-slots`
  sizes the per-pass packed property memo. Both values are rounded to a power of two and
  clamped on load, and the light engine resizes its memos from the config at startup. A
  default config keeps the old sizes.

- `configs/terila.config` now exposes more worldgen cache sizes under
  `[worldgen.cache]`: terrain grid slots, carving mask slots, finished terrain slots,
  climate column memo slots, depth column memo slots, structure plan slots, density
  column cache slots and dense lattice count in addition to the earlier ten knobs. All
  values are clamped and rounded to a power of two on load, and the per-thread tables
  resize themselves when the config changes. `runtime_config_test` covers reading and
  rounding the new keys.

- The worldgen memo caches are now tunable from `configs/terila.config` under a new
  `[worldgen.cache]` section: decoration surface height slots, raw biome slots, block biome
  slots, carver biome slots, column cache sets, ore biome ring width, ore height slots,
  column retain margin, halo block sample slots and shared cell slots. Slot counts are
  rounded to a power of two and clamped on load, and the server copies the values into the
  generator cache config before any generator starts. A default config keeps the previous
  sizes. `runtime_config_test` covers reading, aliases, rounding and the copy step.

### Performance

- Finished terrain blocks kept by the decoration pass now use a per-chunk palette with one,
  two or four bytes per block instead of a raw int32 array, cutting a cached chunk from about
  384 KiB to about 96 KiB for typical terrain while keeping the same block reads. The density
  grid cache drops fields outside the three by three ring of the chunk in flight instead of
  retaining a whole region of grids and aquifers, and the decoration pass no longer copies
  its per-origin heights into a second per-pass hash cache that repeated the generator's
  surface height memo; the unused height cache seeding helper is gone too. On square 8,
  the change measured 53.6 ms per chunk against a 61.8-62.6 ms per chunk baseline, and
  `worldgen_tests` passes.

- Ore decoration split its speleothem, ice and geode method implementations out of
  `ore_decoration.hpp` into `decoration_speleothem.hpp`, `decoration_ice.hpp` and
  `decoration_geode.hpp`, cutting the main header by about 1170 lines without changing the
  feature order, seed stream or the decoration pass.

- Ore vein placement now checks its reach against one dense floor table covering the five
  by five chunk ring around the view, and rejects a vein whose whole box lies below a chunk's
  floor maximum before scanning any column. The ore biome zoom keeps the winning corner per
  block inside each quart cell instead of a large block cache, and the decoration surface
  height memo now hashes its keys with full mixing, keeps 131072 compact slots and computes
  the height straight from the density walk. In alternating runs on square 8, base was
  34.1-34.6 ms per chunk and the change was 32.0-33.6 ms per chunk; the fastest round went
  from 2.13-2.17 to 2.03-2.09 seconds. `worldgen_tests` passes all 109 cases.

- Ore feature placement now answers its zoomed biome queries without rebuilding the eight
  corner fiddle offsets for every anchor. The offsets live in the chunk ring table beside the
  dense biome ids, and a small block cache keeps the answer across neighbouring chunk
  generations that decorate the same origin again. In alternating runs, square 8 went from
  49.2-51.5 to 48.2-50.5 ms per chunk, and the fastest round went from 3.10-3.25 to
  3.04-3.12 seconds.

- The geode shell now samples its two noise octaves over the whole block cube at once.
  The lattice floor changes only a few times per axis inside the cube, so the corner hashes
  are prepared once instead of being recomputed for each shell cell. In a back-to-back run,
  square 8 went from 48.4-49.0 to 47.8-48.8 ms per chunk.

- World generation reuses climate samples across the whole chunk ring, stores the decoration
  write overlay in one small table per chunk instead of one large shared table, replaces the
  geode shell square roots with a lookup table, and rejects above-surface veins from the ring
  maximum floor height before probing columns. In a back-to-back run on the loaded test
  machine, square 8 went from 52.4 to 47.5-49.1 ms per chunk and spread 32 went from 204.5 to
  195.6-202.6 ms per chunk.

- The chunk cache now packs cached columns with LZ4 and accounts for the real heap of each
  entry instead of only the chunk struct and the wire payload. A compressed entry keeps the
  packed block arrays, the packed payload and the light arrays the spawner reads; a light
  query no longer decodes the block arrays. The cache therefore holds far more columns in
  the same byte budget and drops most of the hundreds of megabytes the old uncompressed
  entries kept.

### Fixed

- Redstone queued cells are now gated on chunk residency: the engine only
  schedules and evaluates positions inside a column some player actually holds,
  like vanilla's ticking chunks. A job whose column unloads mid-delay is dropped
  with its timers instead of reading generated terrain and writing overlay
  entries nobody reads; all redstone timers stay memory-only, so a restart
  mid-pulse still loses them (documented in the engine).

- The redstone lamp off delay is verified against the vanilla `RedstoneLampBlock`
  scheduled tick: the lamp still takes four ticks to go dark after losing power,
  matching the `scheduleTick(..., 4)` the game uses, and the scheduled turn-off
  re-checks the signal so a lamp powered again inside the window stays lit. A new
  timing-exact test covers the hold restarting when power returns mid-window.

- Edited and not-fully-lit chunks no longer regenerate on restart: the chunk worker now
  carries the stored column bytes it already read to the io thread, which decodes, diffs
  them against the generated baseline and relights what needs it, instead of streaming a
  pristine regenerated column over the player's changes. The region is also no longer read
  a second time for the same column.

### Added

- `configs/terila.config` has a `[cache]` section: `compression=lz4|none` selects the cache
  storage, `max-megabytes` overrides the per-dimension byte ceiling (0 uses the memory
  budget share) and `columns` overrides the per-dimension column count (0 derives it from
  the byte ceiling). Existing config files keep working because missing keys use the
  defaults, with LZ4 on.

### Changed

- Privileged commands now require an entry in the per-world `ops.json` permission store
  at `world/<name>/ops.json`, with capability levels 0 Everyone, 1 Helper, 2 Operator
  and 3 Owner. Previously every joined player ran commands as Owner because no
  permission store existed, so `stop`, `fill`, `plugins`, `give` and `kick` were
  reachable by anyone who could connect. `/op <targets> [level]` and
  `/deop <targets>` are Owner only (`/deop` refuses to remove the last remaining
  Owner), and `/ops` lists the store, readable by Operator. Hand edits apply without a
  restart: the store reloads when the file changes at the next command dispatch, and a
  deleted file empties the store.

- **Breaking change:** an existing world with no `ops.json` starts with nobody op. The
  first admin has to bootstrap through the file: stop the server, add an entry, start
  it again. That stays the only way to grant the first Owner until the stdin console
  lands (#322).

### Security

- The permission store fails closed: a missing file grants nobody, and a malformed file
  warns and grants nobody, so a broken file costs privileges instead of granting them.
  Capability is derived from the uuid the server resolved at login, never from one a
  client claims, and saves are atomic, so a crash never leaves a half-written
  `ops.json`.

## [v0.27.0] — 2026-12-31

### Performance

- Overworld chunk generation is about 2.2x faster on the 26.4.1 benchmark: square 8 went
  from 214.3 to 95.4 ms per chunk and spread 32 from 333.0 to 157.6 ms per chunk on the
  development machine. The density graph splits the column-only depth part of the terrain
  shape into a per-column cache, cache nodes without a height input are answered once per
  column, and interpolated/upscale nodes read a dense corner lattice per chunk with the last
  queried cell kept per thread. Climate lookups keep a per-column memo for the nearest biome
  search, biome names resolve to indices and ore biome ids through pointer caches, and the
  ore pass keeps one small dense table of zoomed biome ids per chunk ring instead of
  recomputing the zoom for every feature anchor. The block tag tests used by feature bodies
  now index dense tables, and the decoration pass remembers the three height arrays of an
  origin across chunks in the ring instead of scanning its 256 columns for every view chunk.

- The terrain and density grid caches now keep 128 terrain chunks and 32 grids per worker
  instead of 16 and 9, so a chunk decorating its 3 by 3 ring reuses the neighbour terrain
  already built instead of regenerating it. Square 8 went from 95.4 to about 45 ms per
  chunk on the development machine, roughly 2x faster than the previous pass.

- The ore vein target checks now scan a sorted flat state list built once at load instead
  of hashing every vein cell in a set, and the decoration pass keeps a small per-thread
  memo of the surface heights it asks for border columns just outside the chunk ring.

- The ore pass no longer runs the target rule tree for every vein cell: ore features whose
  targets are plain block or tag rules get a sorted state-to-output table built once at load,
  applied to both veins and scattered ore. Block predicates from placement modifiers also use
  a flat state list, the solid and sturdy-face tests read a dense tag table instead of a hash
  set, and the decoration pass now looks up the memoized height arrays of all nine ring
  origins before scanning any column, so vein probes outside their origin chunk no longer
  rescan full terrain columns. The per-thread memo of surface heights for columns outside
  the decoration ring now holds 32768 entries, so a full benchmark region keeps its border
  heights instead of evicting them between chunks.

- The decoration pass resolves the three height arrays of the nine ring chunks once per chunk
  and reads them directly, so a vein probe on a ring column skips the column cache probe
  and the memo lookup. The border column cache seeding is no longer done because those
  ring columns never reach the cache now.

- The decoration overlay is now a flat open-addressed table cleared by an epoch stamp instead of
  a node map, which removes tens of thousands of node allocations and hash misses per chunk.
  The vein reach probe reads the ring height arrays in a row-major pass without calling
  floor_height for every column, and vein cells check the write zone once per column and clamp
  the y span instead of testing bounds for every block. Square 8 drops from 44.4 to 41.0 ms
  per chunk in a back-to-back run on the loaded test machine.

### Fixed

- `/effect give` and `/effect clear` now ask the server for the effect names, so the effect
  argument suggests the registry ids while typing instead of staying empty. The client
  completes the argument through the `minecraft:ask_server` provider, and the server
  answers with the matching `minecraft:mob_effect` ids, with or without a namespace.
- The server now sends the player's own model customisation data on join, so the client
  turns on the cape and all outer skin layers for its own player. Previously only other
  players got the layer byte while the local player stayed at zero, which hid the cape and
  every extra layer; the owner now receives the same entity data packet right after the
  player list entry. `PlayerHubTest` covers the self metadata packet.
- The login finished packet now carries the account's full profile properties (skin, cape
  and outer layer textures), and the profile lookup explicitly requests signed textures.
  The packet used to write an empty property list, so the client kept the default skin and
  showed no cape even after a verified online-mode login; the player list already carried
  the properties. `LoginTest` covers the profile property layout in the login success
  packet.
- The player list update packet now writes its action set as the fixed one-byte bit set the
  client reads, not as a varint. The extra varint byte shifted every entry field, so the
  client failed to decode the packet with a player name length error when joining.

### Added

- Online mode and network encryption now work, including the 26.4 login key exchange. A
  login in online mode asks the Mojang session server whether the account owns the server
  hash and plays with the verified profile (UUID, name and signed skin properties); a
  rejected join is disconnected with "Failed to verify username!" and an unreachable session
  server with "Authentication servers are down. Please try again later!". Encryption is
  negotiated for `online_mode` or `network_encryption`: on 26.4+ the server sends an X25519
  public key with a connection salt, verifies the client's key with its HMAC-SHA256
  signature, derives AES-128 keys and IVs through HKDF-SHA256 with per-direction seeds from
  the signature, and turns the stream ciphers on through `apply_options` and
  `options_applied`; on 26.3 it falls back to the RSA-1024 hello with a four-byte challenge
  and an RSA-wrapped AES key. Both directions use AES-128/CFB8 with the stream state kept
  across reads and writes. The fallback blocks that forced both settings off in `main.cpp`
  are gone, the login timeout still covers the session check, and the login options handed to
  connections now come from the parsed server configuration. New `SessionCryptoTest` cases
  cover the Base32 hex alphabet, the Java `Random` IV seeds, chunked CFB8 round trips, the
  fixed X25519/HKDF/HMAC reference exchange, signature rejection and the login packet
  layouts. The crypto lives in `src/network/session_crypto.hpp/.cpp`, profile verification in
  `mojang_profile.cpp` and the login state machine in `connection_login.cpp`.
- Players now track status effects and `/effect` gives and clears them. `/effect give
  <targets> <effect> [seconds|infinite] [amplifier] [hideParticles]` takes a mob effect
  registry name, defaults to thirty seconds (one tick for instant effects), amplifier 0 and
  visible particles, and `infinite` keeps it forever; `/effect clear [targets] [effect]`
  removes one effect or all of them, and with no targets clears the caller. The effect id is
  read from `mob_effect.json`, the update and remove packets are sent to the player and the
  other clients, the client receives the saved set on join and the effect ages out with a
  remove packet on the server tick. Instant health, instant damage and saturation resolve
  directly into health or food. Active effects live on the connection, persist in the
  player file under `active_effects` by registry name, and are dropped on death. The effect
  set rule (stronger amplifier wins, equal needs an equal or longer duration, finite ticks
  count down and infinite ones stay) lives in `src/world/status_effect.hpp`. New
  `StatusEffectTest` cases cover replacement, ticks and clearing; `PlayerStateTest` covers
  the update and remove packet layouts; `CommandDispatchTest` covers the give, instant,
  infinite, selector, clear and unknown-name paths; `PlayerDataTest` covers saved effects
  and the session name-to-id mapping.
- Desert pyramids and jungle temples now generate in the overworld. Both are read from
  `structures.json` and `structure_sets.json` and build their single piece from a code plan:
  sandstone stepped pyramids with four chests, a TNT ring under the pressure plate and a
  cellar whose sand hides suspicious sand (the collapsed roof cell plus five to seven
  shuffled cells of the potential list), and mossy cobblestone jungle temples with a stair
  shaft, two tripwire traps with dispensers, three levers, sticky pistons, a repeater and two
  chests. Piece states follow the horizontal turn and mirror transform, chests and
  dispensers face their neighbours like the game, and sites reject footprints below sea
  level. `TemplateStructureTest` gains desert pyramid, jungle temple and catalog cases.
- Redstone now understands tripwire strings, tripwire hooks and target blocks. Strings draw
  their sides from their neighbours, attach to hooks up to forty two cells apart, lower to
  their attached shape and turn on when a body stands on them, with disarmed strings shown
  but ignored by the hooks. Hooks attach, power each other, send fifteen to their
  neighbours, strongly power the block along their facing and play the vanilla tripwire
  sounds. `Redstone::hit_target` turns a projectile hit face and point into a target block
  level 1..15 that lasts twenty ticks for an arrow and eight for anything else, and a
  second hit during the window leaves the level and timer alone. Further cases cover the
  comparator mode click, note block replay and note wrap, weighted plate load caps, target
  placement and misses, piston retract and obsidian pull, observer rewrite and pulse
  extension, wall lever click, wire side shapes and piston resolver edges. The redstone
  suite grows from 65 to 93 cases with tripwire, target, state index and resolver coverage.
- Redstone is split into modules under `src/world/redstone/`: shared types, the registry
  table builders, the flattened `StateIndex` lookups, the `RedstoneScheduler` due-tick
  queue, the `PistonResolver` move resolver and the `Redstone` engine, with
  `src/world/redstone.hpp` kept as the single include. A comparator now reads an analog
  container signal through `set_analog_source`, so chests and furnaces can feed compare
  and subtract circuits, and `stats()` / `reset_stats()` expose tick, evaluation, schedule
  and write counters. The redstone suite grows from 53 to 65 cases with analog comparator,
  scheduler, state index, piston resolver and stats coverage.
- Version-specific tests now cover what changes between 26.3, 26.4 and 26.4.1. A new
  `release_test.cpp` checks the version table rows, protocol and data version values, the
  26.4 feature flags, the login connection options byte, the spawn info with or without a
  seed in login and respawn, and the 26.4 command argument and suggestion entries. The chunk
  tests check the per-block biome container on 26.4 against the four-block cells on 26.3,
  the direct palette markers and malformed containers; the TRF tests check that the stored
  protocol version follows the target and rejects other releases. Further cases cover login,
  respawn and status field edges for the compiled release. `protocol_tests` grows from 354
  to 447 cases, `chunk_tests` from 365 to 394 and `trf_tests` from 52 to 62.
- The protocol test suite covers more of the wire layer: primitive and varint boundaries,
  string length limits and NUL rejection, UUID hex parsing and formatting, packet framing
  errors, status response escaping and malformed JSON, handshake port and payload edges,
  login name rules and disconnect escaping, entity and vehicle packet layouts, block
  position packing and section updates, chat command reading, player state readers and
  writers, player list properties and timing fields, command suggestions and advancement
  wire packets. `protocol_tests` grows from 271 to 354 cases.
- Minecraft 26.4.1 is a target next to 26.3 and 26.4. The version table carries protocol
  779, world data version 5141 and core pack 26.4.1, and `TERILA_MC_TARGET=26.4.1` is
  accepted alongside two-part targets. Version codes now carry a two-digit patch field
  (`26.4` is `260400`, `26.4.1` is `260401`), and the version macros take a patch component,
  with zero for releases that have none. 26.4.1 inherits every 26.4 feature flag; the
  release changes the game rule setter and bounds identifiers in the mod list custom payload,
  neither of which this tree
  handles yet. The build, fuzz and Update Status workflows include 26.4.1 with extractor tag
  `1.2.0-rc`, and the status index sorts releases numerically so a patch report follows its
  base release.
- Client information is now read on entering configuration and again when the player changes
  an option in play. The skin customisation mask (cape, jacket, left and right sleeves,
  left and right pants and hat) and the main hand travel as player entity data for the owner
  and every viewer who can see the player, and are paired with the entity as it appears.
  The hat layer also rides in player list entries, and its toggle is broadcast as the player
  list hat update to everyone, so capes and outer skin layers show on other players.
- Igloos, ocean ruins and swamp huts now generate from the 26.3 structure data. Igloos
  stack the top, ladder pieces and hidden laboratory below the entrance surface; the
  laboratory roll, depth, pivots and per-piece entrance heights follow the game, and the
  floor trapdoor turns into snow when no ladder reaches it. Ocean ruins pick warm or cold
  templates, large and small shapes, weather templates by their integrity, turn up to five
  sand or gravel cells into the matching suspicious block, and grow the surrounding cluster
  of small ruins with the game's position draws. Swamp huts take one of the four horizontal
  orientations, sit at the average surface height of their footprint in the start chunk and
  lengthen their corner posts down to lower ground. Structure blocks in extracted
  templates are now treated as markers and never written as blocks. The new structure types
  are read from `structures.json` and `structure_sets.json`, so a data change adds or
  retunes them without new code.
- Nether fossils and buried treasure now generate from the 26.3 data. Nether fossils use the
  data's height provider (absolute, above-bottom and below-top anchors), scan down to the
  first air cell over soul sand or sturdy floor, skip sites that reach the lava sea and pick
  one of the fourteen fossil templates; buried treasure scans down for hard ground under the
  ocean floor, softens the loose cells around the chest and places it facing the single
  solid side. Structure runners now filter their members by dimension: the nether gets the
  bastion jigsaw and its nether structure types, while the overworld keeps its own list.
  The structure query also carries the terrain block state and world height bounds so
  column-scanning types plan before the chunk is generated.

### Fixed

- Structures now use the vanilla 26.3 placement and jigsaw rules, so they sit in the
  ground instead of floating over a square hole. Sites draw from the game's spread seeds,
  frequency rolls and exclusion zones; jigsaw pieces follow the game's start height,
  rotation, pool and set member draws, bounding boxes, attachment and free-area tests, and
  joint offsets. Terrain adaptation (`beard_thin`, `beard_box`, `bury`, `encapsulate`) now
  runs through a beardifier in the density field, terrain-matching pieces sit column by
  column on the surface, rigid pieces keep their connection height, and the old filler
  blocks are gone. Ruined portals and shipwrecks use the vanilla height, rotation, mirror
  and pivot. Block states in structures now follow the game's mirror-then-rotation
  transform, so stairs, doors, signs, rails and window panes keep the right directions
  after a piece is turned or mirrored. `TemplateRotatorTest` and the structure tests cover
  the new state rules, and the trial chamber and trail ruin ingame check stays green.
- Cached structure plans and cached jigsaw templates no longer leak between structure
  runners or state resolvers: the plan cache is keyed to its runner instance, and the
  template cache key carries a fingerprint of the resolver.
- The 26.4 material chain now runs the `minecraft:ore_vein` rules, so the copper and
  iron veins paint the deep rock the way the game does. Before, these rules were parsed as
  "no material", leaving the deepslate iron ore, tuff, raw blocks and granite of the
  overworld veins to the standalone ore features, which never matched the game's volume,
  density and gap draws. Ore-vein mismatches over the nine chunk parity sample fell out of
  the top list: `tuff -> deepslate` 1,669 and `deepslate_iron_ore -> deepslate` 365 are
  gone, raw iron and raw copper blocks now match exactly, and the total mismatch count fell
  from 14,631 to 11,425. The leftover vein differences sit on cells where the cave and
  terrain shape already differs. The decoration pass also walks ore veins with the game's
  column hull instead of a clipped per-sphere test, keeping the feature stream in step for
  neighbouring chunk writes; the pinned moss, pale moss, cave vine and ore counts follow.
- A 26.3 client no longer crashes while the chunks load. Stored chunk payloads are tagged
  with the wire layout that wrote them, and a save from before the tag is decoded once
  before it is streamed. A world written while the 26.3 encoder packed 26.4 biome
  containers is regenerated in the current layout instead of being sent as the old bytes,
  which desynced the client's section reader and ended in an IndexOutOfBoundsException.
- The amethyst geode shell noise is now built from the game's legacy generator with the
  Java hash of the octave name, as the game builds it. Before, the noise came from the
  xoroshiro source and a different positional factory, so every geode shape and layer
  differed by a block or more and the crystal buds landed on other cells. Over the nine
  chunk parity sample the mismatched blocks fell from 15,566 to 14,631, and the geode
  itself went from 888 mismatched cells to four bud cells.
- Carvers and ore veins now use the game's exact sine table: the rounded double-precision
  index with the special quarter entries, and a negative branch for the sign. Before, the
  float scale and truncation moved cave radii and vein radii by a block at some points.
- A waterlogged vegetation patch now plants on the water cells it keeps, in the game's
  hash-set order, after flooding the patch. Before, clay pools never grew their dripleaves.
- Revoking an advancement criterion converts the criterion name to a string before it
  erases it from the map. The C++ standard library on Linux has no string_view overload
  for map erase, so the CI build failed while MSVC accepted it.
- The other dimensions' features keep every slot in the decoration order, parsed or not,
  so a new feature body no longer moves the seed position of an older one. The pinned
  nether ore counts follow the full order: magma 383, gravel 237, blackstone 218, gold 87
  and quartz 218.
- The solid block predicate behind `environment_scan` now matches the game's solid
  test: a block without collision, such as a plant or glow lichen, no longer counts as
  a solid target. Before, a scan stopped at plants above the floor or at glow lichen
  below the ceiling, which moved later patch anchors and the pinned moss floor and cave
  vine counts.
- A jigsaw block orientation now turns both of its faces. `up_north` and `down_west`
  keep a vertical front face, so a quarter turn moves the horizontal top face; before the
  rotator only turned the first half and left every `up_*` and `down_*` orientation still.
  Sign and banner rotations also turn on every quarter turn now instead of only on odd
  quarters.
- The decoration pass now reads the heightmap kind of each placement modifier. The
  ocean-floor heightmaps still ignore fluids, while `MOTION_BLOCKING` and
  `MOTION_BLOCKING_NO_LEAVES` count a water or lava surface as the top of the column.
  Before every heightmap used the ocean-floor rule, so an ice patch placed over water on
  the wrong height and the pale moss patch ignored flooded columns.

- Lush cave moss patches now grow the vegetation named by their `vegetation_feature`.
  The weighted `moss_vegetation` list is read from the 26.4 data for short grass, tall
  grass, ferns, moss carpet and azaleas; each plant is placed with its survival support
  tag and double plants write both halves. Patch surface columns are visited in the
  game's `HashSet` order, so the per-column chance rolls match the game's stream. The
  nine chunk parity sample went from 16171 to 16159 mismatched blocks; the remaining
  difference comes from patch ground positions that already differ where the cave floor
  terrain differs.
- Moss carpet now uses the carpet survival rule: any block below that is not air keeps
  it in place, water and lava included. Patch columns also draw their state even when a
  cell falls outside the feature write zone, keeping the feature stream in step.
- Block state lookups by string_view now compile with the GCC standard library too. The
  transparent block state hash carries the `is_transparent` marker the library checks, and
  `template_state_id` accepts any default-state table instead of one fixed map type. The
  command parser pointer and the worldgen tools use the same `BlockStateIds` type.
- The decoration pass now keeps the writes of every origin in its 3x3 ring, including the
  cells of neighbouring chunks, and lets later origins read them back. The write guard is
  now the game's write zone check around the origin chunk instead of the target chunk.
  Before, a feature in a neighbour origin read raw terrain for a border cell that another
  feature had already changed, which shifted later placements and their random streams.
  The nine chunk sample fell from 16361 to 16171 mismatched blocks and the kelp/seagrass
  mismatch pairs fell from 533 to 361.
- Sea-floor vegetation is now placed by the data-driven decoration pass instead of the old
  coordinate hash. Kelp and the seven seagrass feature types are parsed from the 26.4
  worldgen data with their placement modifiers (`noise_based_count`, `count`, `in_square`,
  `offset`, `heightmap`, `block_predicate_filter`, `biome`), and the pass grows kelp columns
  and weighted short or tall seagrass in feature order. The terrain-time `underwater_plant`
  hash is removed; block reads return the decorated cells through the overlay. The nine
  chunk parity sample went from 22834 to 16361 mismatched blocks.
- The vanilla parity dump tool now reads the 26.4 palette entry shape with `id` and
  `properties` keys, so non-default block states such as kelp tips and tall seagrass halves
  are no longer decoded as air. Older name/properties and string palette entries still parse.
- Chunk section biome containers are now filled at full block resolution. The section
  container keeps one biome per 16x16x16 block cell, so the generator builds the corner
  quart grid with a one cell margin, precomputes each corner's fiddle offsets once, and
  picks the closest corner for every block instead of repeating one climate sample over a
  4x4x4 block cell.
- Lush cave `vegetation_patch` and `waterlogged_vegetation_patch` features now run from the
  data. The pass places moss and clay floors, honours the ground replacement tag, floods the
  enclosed surface cells of waterlogged patches, and steps the `environment_scan` placement
  down from the anchor. The block match of the nine chunk parity sample rose from 97.33% to
  97.42%.
- Vein placement now uses the block-resolution zoomed biome the 26.x chunk container holds
  instead of the raw quart-cell biome. The eight corner fiddle offsets are evaluated at the
  block's fractional position inside its quart cell, the same way the game tests a feature
  anchor, and a per-thread cache keeps each raw quart corner once.
- The ore air-exposure check now treats neighbours outside the build height as air and stops
  testing further targets after the first matching target, as the game does. This keeps the
  random stream and the buried ore counts in step.
- Aquifer fluid blending now matches vanilla. The similarity helper named a parameter `far`,
  which the Windows headers define as an empty macro, so the expression compiled as `-close`
  and every blended cell pushed rock over the cave. The parameters are renamed, the aquifer
  cell stream is forked from the hashed `minecraft:aquifer` positional factory, and
  `find_top_surface` now returns the cell lattice probe height without interpolation. Over the
  nine chunk parity sample the block match rose from 96.48% to 97.33%, and cave water and air
  volumes moved from 7k/12k to 14k/12.5k against vanilla's 14.6k/13.5k.
- The vanilla parity dump tool reads the 26.x block-resolution biome container (16x16x16)
  instead of treating its first 64 entries as 4x4x4 cells, so biome differences are now real.
- A structure whose biomes the generator cannot name no longer sits in every biome. The list
  of a structure is read from its data tag, which names the full biome registry - `deep_dark`
  for an ancient city, `lush_caves` for a trial chamber - but the id resolver handed to the
  structure pass only knew the thirty three surface biomes the terrain paints with. Every
  name of an ancient city failed, the resolved list came out empty, and an empty list means
  "anywhere" in `site_in_biomes`, so an ancient city was assembled in every overworld chunk.
  The resolver now asks the biome registry first and keeps the folded table as its fallback,
  and a structure whose data names biomes but none of them resolve is left out at load with
  a warning instead of being placed everywhere.

### Added

- The water lake and the sequence single block component let the sulfur pool feature grow.
  `minecraft:lake` now accepts a water fluid with the ice pass that follows the barrier
  step, and `minecraft:sequence` grows lake and `minecraft:simple_block` components, the
  single block writing its resolved state at its anchor. The sulfur caves sulfur pool sequence now carves its water
  pool and places the wet potent sulfur block under it. A new test covers the sulfur pool.
- The fossil feature grows the desert, swamp and mangrove swamp fossils from the placed
  feature data. `minecraft:fossil` reads its base and overlay template lists from the
  extracted structure templates, rolls the quarter turn and the template index, lowers the
  piece below the lowest column of its footprint and refuses a site with too many open
  corners. The base and overlay pieces then run their processor lists in cell order: the
  rot step rolls one float per cell against its integrity, the protected block step hides a
  cell whose world block is in the protected tag, and the overlay rule rewrites coal ore to
  deepslate diamond ore for the diamond variant. A new test covers a desert fossil.
- The sequence feature places the ice cave ores from the placed feature data. `minecraft:sequence`
  runs its inline placed features in order at the same origin, each through its own placement
  chain and with the shared random source, and stops at the first component that places
  nothing. A vein reports whether it wrote a block, which is what the stop rule reads, and a
  scattered ore always counts as placed. Only ore and scattered ore components are read; a
  sequence with any other component is left out whole so its later components never run out
  of step. A new test covers ice cave coal ore from its two component sequence.
- The overlay feature grows the weeping vines of the crimson forest from the placed feature
  data. `minecraft:overlay` runs its inline placed components in order at the same origin,
  each through its own placement chain. A neighbor spread component and a block column
  component are read; an overlay with any other component type is left out so the later
  components never run out of step. Weeping vine columns hang downward from the
  placement filter and share the overlay random stream. A new test covers weeping vines
  hanging under the netherrack of a crimson forest ceiling.
- Huge mushrooms grow in the data-driven decoration pass from the placed feature data of
  the mushroom fields biome. `minecraft:huge_brown_mushroom` and
  `minecraft:huge_red_mushroom` roll the stem height with the rare doubled roll, check the
  canopy space above the configured ground predicate and write the cap first and the stem
  second. The brown cap sets its four side faces and the red cap sets its top and four side
  faces on the cap block state. `minecraft:random_boolean_selector` flips one coin and runs
  the chosen inline mushroom branch with its own placement chain. New tests cover a red
  and a brown giant standing on a mycelium floor.
- `minecraft:geode` grows amethyst geodes in the data-driven decoration pass from the
  placed feature data of the overworld biomes. On the anchor it picks the cluster points
  on the positive octant with their offsets, rolls the crack flag, size and orientation,
  then walks the generation cube in x, y, z order. Each cell sums the inverse square
  distance to the points plus the parity noise offset and takes the filling block, the
  air crack, the inner or budding amethyst layer, the calcite middle layer or the smooth
  basalt outer layer. Crystal bud candidates take the first facing neighbour that is air
  or source water. New tests cover a geode with its three shell layers, bedding amethyst
  and an air cavity.
- `minecraft:huge_fungus` grows in the data-driven decoration pass from the placed
  feature data of the crimson and warped forests. On a valid nylium base below the anchor
  the feature rolls the stem height with the rare doubled and thick rolls, grows the stem
  cells that the replaceable predicate accepts, then builds the layered hat with its
  decor, hat and hanging vine rolls. The crimson variant hangs weeping vines with ages
  23 to 25 under its nether wart hat, and the planted variant grows every stem cell and
  skips the height limit. New tests cover a crimson fungus with its stem, hat, decor and
  weeping vines and a warped fungus without vines.
- `minecraft:delta_feature` and the `minecraft:count_on_every_layer` placement modifier
  work in the data-driven decoration pass. The modifier rolls a count per ground layer
  under the start height and repeats down the column while a layer yields a position.
  The delta feature walks its box in Manhattan depth order, keeps a cell only when its
  ceiling is air and its other five faces are not air, places the rim block there and the
  contents block at the shifted rim offset. The basalt deltas biome now grows its lava
  deltas with magma rims. New tests cover the multi-layer count and the delta pocket.
- `minecraft:freeze_top_layer` runs in the data-driven decoration pass and again after
  the chunk's trees and plants are placed, where the game runs it. Each column reads its
  motion blocking height, freezes exposed water below the surface into ice and leaves a
  snow layer on air when the biome is cold enough and the block below accepts snow. The
  block below also takes its `snowy=true` state when it is grass, mycelium or podzol. The
  temperature uses the biome base value, the frozen modifier patch noise for the frozen
  ocean biomes and the height falloff above sea level plus 17 with the game's temperature
  noise. Snow no longer comes from the terrain fill, so plants can grow first and the
  snow sits on the final surface. New tests cover snowy grass and ice on exposed water.
- Icebergs and ice spikes grow in the data-driven decoration pass. `minecraft:iceberg`
  builds a rounded or elliptical body of packed or blue ice around sea level from the
  height curves for the cap and the underwater part, smooths loose edges, carves a
  branch out of one flank with the round and steep radius rolls and caps the top with
  snow. `minecraft:spike` walks down from its anchor to the block that accepts
  `can_place_on`, then grows a tapering square spire with cut corners mirrored below
  the base and a support pillar that runs down toward y 50 in bursts. `minecraft:crevasse`
  grows two twisting branches of surface columns from the brittle ice layer, drops the
  columns that are cut off from the origin, fills the low cells with the fill block,
  seals open sides and the filled bottom with the original surface block and puts the
  surface block on top. The legacy random stream also exposes the coin roll the game
  uses for boolean draws. The nine chunk parity sample matched 868,737 of 884,736 blocks
  (98.19%, 15,999 mismatched blocks); the sample has no cold biome, so the number stays
  where it was. The worldgen feature tests grow from 96 to 98 cases.
- The speleothem family runs in the data-driven decoration pass. `minecraft:speleothem`
  grows a pointed column from the base block above or below the anchor, first spreading a
  patch of base blocks over the horizontal neighbours with the directional and radius
  rolls, then writing the base, middle, frustum and tip states with the height and
  waterlogging rules. `minecraft:simple_random_selector` picks one inline placed speleothem
  branch and runs its placement chain from the same origin. `minecraft:speleothem_cluster`
  scans each column for the floor and ceiling, applies the placement mode, fills optional
  floor pools, replaces the roof and floor layers with base blocks, and grows stalactites
  and stalagmites with the clamped normal density height, height difference and tip
  merge rolls. `minecraft:large_speleothem` grows the wind bent ceiling and floor cones,
  shrinking the radius while its circle embeds in stone and honouring the height ratio,
  bluntness and world surface limits. The placement providers now read the `clamped`,
  `clamped_normal` integer and `uniform` or `clamped_normal` float types, and the legacy
  random stream carries the Marsaglia polar Gaussian. The nine chunk parity sample still
  matched 868,737 of 884,736 blocks (98.19%, 15,999 mismatched blocks).
- The worldgen feature tests grow from 93 to 96 cases. New cases cover pointed dripstone
  on a cave floor, an icicle cluster under a packed ice ceiling and a large dripstone cone
  filling a cave between a stone floor and roof.

- Lava lakes, forest rocks and blue ice blobs run in the data-driven decoration pass.
  `minecraft:lake` grows the merged ellipsoid spots of the lava lake config, checks the
  boundary ring for liquid above and solid rock below the waterline and the
  `can_place_feature` predicate, fills the spots with lava and cave air, and wraps the
  solid ring in a stone barrier with the barrier roll taken only on the upper half.
  `minecraft:block_blob` walks down until `can_place_on` accepts the cell below the anchor
  and grows three overlapping mossy cobblestone clumps while drifting the centre.
  `minecraft:blue_ice` starts where water touches packed ice below sea level, places blue
  ice and runs the 200 step random growth over air, water, packed ice and ice cells next
  to blue ice. Block predicates now read the `minecraft:true` and
  `minecraft:inside_world_bounds` types. The nine chunk parity sample still matched
  868,737 of 884,736 blocks (98.19%, 15,999 mismatched blocks).
- The worldgen feature tests grow from 90 to 93 cases. New cases cover a forest rock on
  taiga ground, blue ice growing around a packed ice sheet in a frozen ocean and an
  underground lava lake in flat rock.

- Monster rooms, underwater magma and vines run in the data-driven decoration pass.
  `minecraft:monster_room` checks the solid floor and ceiling and the one to five wall
  openings, clears the room interior, builds cobblestone and mossy cobblestone walls,
  places up to two chests against a single solid wall with the reoriented chest facing,
  and puts a spawner at the anchor with the mob roll kept in step. The pinned cave vine
  counts of the synthetic lush cave ceiling moved from 99 and 9 to 151 and 13 because
  rooms now carve that ceiling before the patch stage. `minecraft:underwater_magma` scans
  the water column down to the floor and tests a box around the floor, drawing the chance
  roll for every cell and filling solid rock whose faces toward the water are covered with
  magma. `minecraft:vines` grows a single vine face on the first full-face neighbour in the
  game's direction order, skipping the down face. The nine chunk parity sample matched
  868,737 of 884,736 blocks (98.19%, 15,999 mismatched blocks).
- The worldgen feature tests grow from 87 to 90 cases. New cases cover a dungeon room with
  its walls, mossy floor and spawner in pre-carved tunnels, underwater magma hidden under
  a stone roof and the water pond, and vines hanging under a jungle ceiling.

- Four more feature bodies run in the data-driven decoration pass.
  `minecraft:spring_feature` drops a water or lava source into a rock pocket when the
  rock and hole counts around the anchor match the data, `minecraft:netherrack_replace_blobs`
  replaces netherrack with basalt or blackstone blobs in the game's Manhattan-depth
  order, `minecraft:scattered_ore` places ancient debris spots near the anchor with the
  air-exposure roll, and `minecraft:random_neighbor_spread` grows glowstone from the
  origin and from air cells that touch exactly one glowstone neighbour. The placement
  chain now reads the `biased_to_bottom` count, the `very_biased_to_bottom` height
  provider and the trapezoid offsets these features use. The nine chunk parity sample
  matched 868,728 of 884,736 blocks (98.19%, 16,008 mismatched blocks).
- The worldgen feature tests grow from 84 to 87 cases. New cases cover basalt and
  blackstone blobs with ancient debris in basalt deltas, glowstone spreading under the
  nether roof, and water springs filling rock pockets with the exact rock and hole
  counts.

- Glow lichen is now placed by the data-driven decoration pass. The
  `minecraft:multiface_growth` feature is read from the 26.4 features and placed
  features data with its placement chain (`count`, `height_range`, `in_square`, the new
  `surface_relative_threshold_filter` and `biome`). The pass resolves all 64 face masks
  for both waterlogged states, places a face on an allowed host block and spreads from
  a face to same-block, same-plane and wrap-around neighbours with the game's spread
  chance and random stream. The sculk vein keeps its feature order slot but is not
  placed because it has its own spreader. The nine chunk parity sample went from 16292
  to 16007 mismatched blocks.

- The worldgen feature tests grow from 67 to 84 cases. New cases cover the template
  rotator for stairs facing and corner shape, sign rotation steps, both faces of jigsaw
  orientations, identity and unknown states, the upper limits of the ore bands, the
  decoration overlay against the written chunk cells, the base stone blobs in deepslate,
  the large copper veins of dripstone caves, lukewarm and deep ocean plants,
  the cold ocean gravel disk, the clay disk water gate, ice patches under water and on
  stone, the mangrove grass disk on a grass floor, an obsidian floor in lush caves, and
  cave vines with both berry states.

- The worldgen feature tests grow from 41 to 67 cases. New cases cover the template path
  helper, empty and partial property lists in the state resolver, unknown biomes and
  unloaded or null-chunk decorations, replay at a fixed chunk offset, emerald veins in
  meadow with their deepslate variant, soul sand veins in the soul sand valley, the
  packed ice disk of the ice spikes and its snow filter, the mangrove grass disk on dry
  mud and under water, mud left alone outside the mangrove, warm and frozen ocean plant
  gating, deep cold and deep lukewarm ocean kelp with seagrass, no kelp in shallow water,
  floor and ceiling patch separation in lush caves, pale garden hanging no lush plants,
  and clay spreading below the lush cave floor.
- The worldgen feature tests grow from 22 to 41 cases. New cases cover the template state
  resolver (default state, property order, unknown block, fallback on a mismatched
  property list), the `HashSet` order on empty, single and large position sets, ore target
  tags on netherrack, the stone blob ores, the lush cave clay ore, reusing one decoration,
  seed sensitivity, dry ocean floors, the disk sandstone rule under air pockets, disks on
  a netherrack floor, short-only seagrass in shallow water, kelp roots on the floor,
  bedrock floors in lush and pale garden patches, pinned cave vine counts, and the enclosed
  water of the clay pool.
- The worldgen feature tests now also cover deepslate ore variants, the extra gold veins of
  the badlands, the absence of nether ores in the overworld, cold ocean kelp columns, the
  absence of kelp and seagrass in dry biomes, the absence of moss patches outside lush
  caves, and the untouched terrain of the end biomes. The stone and nether ore counts and
  the ocean disk case were updated to the current 26.4 data and to scan chunks for the clay
  disk.
- Lush cave ceiling patches now hang `cave_vines_in_moss` block columns. The patch
  vegetation parser reads `block_column` features with weighted height lists and the
  `block_state_provider` registry dump, rolls a weighted body state or a randomized head
  state with its age property, tests the air placement predicate, and cuts the body
  layer before shortening the head when the column hits the floor. Pale garden patches
  now grow `pale_moss_vegetation`: pale moss carpet is placed with its bottom and the wall
  sides its solid neighbours support, plus short and tall grass. A new `worldgen_tests`
  target decorates synthetic floor, ceiling, pale garden and clay pool chunks with the
  real 26.4 data and checks plant support, tall plant halves, wall masks, cave vine age
  and height states, waterlogged flooding, the `HashSet` surface order, and a pinned
  decoration replay.
- Redstone torches burn out. Eight power flips inside sixty ticks send the torch dark for
  the game's longer wait of a hundred and sixty ticks; a signal released during that wait
  no longer relights it, and when the wait ends the torch lights again as soon as the
  signal is gone. Floor and wall torches share the same count, so a fast clock stops on
  its own instead of clicking forever.
- Redstone runs a larger and cheaper simulation. The tick queue is a ring of buckets keyed
  by due tick instead of a linear scan of every pending job, and the hottest state lookups
  - the component kind, the wire power and the solid, replaceable, immovable, slime and
  honey flags - are flat vectors built once when the state tables arrive instead of hash
  probes per affected cell. Jobs queued between ticks land in the next tick's bucket, so a
  component placed before the first tick is still evaluated on that tick.
- Note blocks are redstone components: a signal rising on one plays its instrument at the
  pitch its note selects, and a click cycles the note and plays it at once. The sound goes
  out through the connection's named-sound packet with the record source to every player in
  the overworld, and the instrument and note tables come from the registry states.
- Daylight detectors join the simulation: every twenty ticks, and whenever the block is
  used to flip its inverted flag, the detector reads the sky above its column and the day
  cycle, writes the level 0..15 into its power property, and drives dust, repeaters and
  lamps like any other source. A solid block overhead hides the sun, and the server hands
  its clock's time of day to the simulation each tick.
- Tests for two serverbound play readers that had none: `read_use_item` must carry the hand,
  the sequence and both angles, and a packet that stops inside the angles is rejected;
  `read_player_command` must answer the action after the entity, and a packet with no action
  byte is rejected instead of read as a shift press.

### Changed

- Redstone simulation does far less work per tick. Hot per-state lookups (component
  toggles, diode and observer facing, lever and button attachment, repeater delay, wire
  shape code and plate and daylight levels) are flat arrays built once with the state
  tables instead of hash probes. Cell reads ask the edit overlay first and keep repeated
  reads in a small direct-mapped cache that a write or an external change invalidates at
  once, so the terrain callback only runs for untouched cells. The tick queue reuses its
  scratch buffers instead of allocating on every drain, and each component reads a
  neighbour's state once.
- Features rooted in a neighbouring chunk can read the carved terrain of the eight chunks
  around it, so veins and vegetation patches that cross a chunk border land on the same cave
  floor as vanilla. The terrain of chunks farther than one chunk away is no longer built for
  these reads, which cuts the extra terrain work to the ring the game's feature stage can
  actually write into.
- Plugins can read and change player inventories through the new `items` service:
  `items.read` opens `Items::read`, which copies one slot's item id and count into an
  `abi::ItemSlot`, while `items.write` adds `Items::write` and `Items::give`. Slots 0..8 are
  the hotbar and 9..35 the main inventory; a write validates the stack and sends the changed
  slot to the client, and giving goes through the same path `/give` uses. The server wires
  the service to the connection that owns each player's inventory.
- Plugins can now watch and cancel block edits: the `block.events` capability calls the
  plugin's `terila_block_break` or `terila_block_place` export with the player's entity id,
  the block coordinates and the affected block state before the connection changes the
  world. A non-zero answer cancels the edit and the client gets the unchanged block back.
  The server wires the hook through `PlayerHub`, and the SDK documents the two exports.
- Density `cache` nodes whose input does not read the height now keep one slot per column
  instead of one per block position. The height-dependent depth field shares its offset
  term across every height of a column, and the chunk grid, the ore biome gating and the
  section biome grid all read the same column at many heights. The column slot pool grew
  from 256 to 1024 entries so a whole chunk margin fits without evicting its own columns.
  On the test machine the release `worldgen_bench` medians of `--chunks 8 --rounds 3
  --seed 1337` went from about 24.6 ms/chunk to about 22.8 ms/chunk (the machine is
  noisy), and the grid, ores and sections stage logs dropped in the same runs.
- The chunk build got the first modules of the worldgen redesign plan: `ChunkBuilder` in
  `worldgen/pipeline/chunk_builder.hpp` owns the flat block array and the bounds check every
  writer uses, and the per-column fill walk moved out of the generator into
  `worldgen/terrain/column_fill.hpp`. The builder keeps its storage on the worker thread, so
  a chunk no longer allocates a fresh 393 KiB block array, and the fill writes every cell of
  the column instead of clearing the array first and then patching only the non-air cells.
  The light halo's column-top vector is reused the same way. The vegetation RNG streams were
  checked against the plan's P11: every tree, species and cactus draw is a positional hash
  of the column, so chunk borders do not depend on iteration order.
- A chunk stream hands the workers eight chunks at a time instead of forty eight. A player
  now queues less work ahead of the other players and wastes less when moving away, while
  the batch order inside the ring stays the same. The protocol carries no batch size, so a
  client needs no change.
- The light pass works on a padded grid with one solid cell on every side of the halo, so
the flood fill steps to its six neighbours by fixed index offsets without bounds checks and
queues one index per cell instead of three coordinates. The packing walk reads sky and block
light together and fills the open-sky and dark parts of the band in one step. The generator
also tells the pass when a halo cell above a column's sky source is plain open air, and when
no halo column lies under the lava level there is no halo emitter to seed. A chunk with an
emitter section used to sample nearly the whole halo band for the block light seeds, about
266 000 halo cells in one of the seed 1337 chunks; the light stage averaged 15.5 ms per chunk
before and 3.2 ms after, and chunks with lava emitter sections fell from 25 to 30 ms to 1 to
4 ms. `worldgen_bench --chunks 8 --rounds 3 --seed 1337`, three runs: 38.2 to 40.2 ms per
chunk before, 26.6 to 28.1 ms after; `--square 6` moves from 38.0 to 38.7 ms to 28.7 to
29.1 ms, and `--chunks 32` from 42.6 to 43.1 ms to 35.6 to 36.1 ms. The test that compares
the lit field with a plain flood fill over the whole height and halo keeps passing.
- The column cache keeps the columns of the chunks around the one being built and drops far
chunks at the start of a build, and holds eight ways per bucket instead of four. Without
that, a worker that had generated far apart chunks filled the table with old columns and the
light pass rebuilt thousands of halo columns it had just asked for: one seed 1337 chunk had
1 582 density walks in its light stage, and a full bucket could evict the same halo column
again and again. It also clears in place instead of assigning a temporary cache, which put
the larger table on the worker thread's stack. The light stage now reports no column
rebuilds. `terila_bench`, light engine compute and packing, eight chunks, five rounds: 1.08
to 1.21 ms per chunk before, 0.61 to 0.64 ms after.
- Packing a section into the client's biome grid asks the same sixteen quarter columns at 96
heights, 1 536 climate points per chunk, and every one of them scanned the whole climate
bucket and built a temporary string for the biome name map. The bucket is now filtered once
per quarter column by its five fixed axes, each height only tests the depth range of the
boxes that match, and the name map hashes a string view directly. With
`TERILA_WORLDGEN_TIME=1`, eight chunks: the sections stage goes from 4.3 to 4.6 ms per chunk
to 2.6 to 2.9 ms. The 63 terrain, light, relight, structure, dimension, column and chunk job
tests pass against both `input/26.3` and `input/26.4`.
- A chunk's margin no longer walks the density field of all eight neighbours. The tree
  margin and the light halo only read the surface band of the chunks around the one being
  built, but every neighbour built a full five by five by forty nine grid - about 1 200
  graph samples each, eight times over - before the surface walk even started. The generator
  now keeps one lazy grid over the chunk and the five cells on every side it is read from,
  and samples a lattice point the first time a column asks for it, starting from the
  preliminary surface estimate the game already uses. A point above or below that band is
  never evaluated. The chunk's own five by five grid is copied into the middle of the lazy
  one, so the margin no longer resamples it. `worldgen_bench --chunks 8 --rounds 3 --seed
  1337`, three runs on this machine: 109.7 ms per chunk before, 32 to 40 ms after, and
  `--chunks 32 --rounds 3` reports 37.1 to 41.5 ms against 91.9 to 92.7 ms, about two and a
  half times as fast. The square case the streaming client asks for moves less because its
  neighbours already shared their grids: 55 ms per chunk before, about 33 to 35 ms after.
- The column cache keeps four ways per bucket instead of one. The light pass reads the
  sky and the blocks of a fifteen block halo, about 2 500 columns around the chunk, and a
  direct-mapped table let two columns that hash to the same slot evict each other on every
  read: a chunk with lava in it saw tens of thousands of column misses and up to 59 000 in
  one light pass. Four ways over the same 8 192 slots cut the misses of a lava chunk to
  under two thousand and its light stage from about 55 ms to about 12 to 14 ms. The tree
  column cache uses the same four way buckets.
- The ore pass asks for a biome only when the feature can reach the chunk being built. It
  runs the placed features of the nine chunks around its own, and every start asked the
  generator for the biome of its cell before the body found that the vein or disk box
  misses this chunk. The reach of the box is known from the feature size, so a start whose
  box - after any offset still to come - cannot touch the chunk skips the biome query. Its
  random draws still run, so the feature's stream and the blocks it writes do not change.
  In a chunk of seed 1337 the pass asks for 1 260 to 1 280 biomes instead of 4 490, and the
  ore stage falls from about 11 ms to about 5 ms.
- A chunk takes over the density field the tree margin already built for it instead of
  walking the noise a second time. The margin pass keeps a small cache of neighbour grids,
  so when the stream reaches a chunk its grid is usually ready; the generator copies that
  grid into its own slot, because the neighbours still read it as their margin. Far apart
  chunks share nothing and the time is unchanged. `worldgen_bench --square 6 --rounds 3`,
  three runs: 2269, 2284 and 2310 ms before, 1950, 1950 and 1981 ms after, about 55 ms per
  chunk instead of 63 ms. `--chunks 32 --rounds 3` stays at 91.9 to 92.7 ms per chunk. The
  bench gains `--square N` for this: an N by N block of neighbouring chunks.
- Packing a column into sections no longer allocates an index array for a section that
  carries one state. Every section built a 4096 cell block index array before the palette was
  known, dropped it when the palette held one state, and built a second 4096 cell array for
  the biome indices the same way. The indices now go into the section they belong to, so a
  chunk that reuses its section array keeps those buffers, and the global palette path
  resolves the one state of each cell in place. `TERILA_WORLDGEN_TIME=1`, eight chunks, three
  runs: the sections stage goes from 62.9, 63.2 and 66.9 ms to 62.5, 62.9 and 61.9 ms.
- A `noise_threshold` condition of the surface rules remembers the value it sampled for the
  column it is walking. The field is two dimensional and a chain names the condition a dozen
  times over the height of one column, so every one of those blocks paid for the same Perlin
  sample. `TERILA_WORLDGEN_TIME=1`, eight chunks, three runs: the fill stage goes from 208.1,
  210.3 and 201.0 ms to 188.1, 200.1 and 195.1 ms, about six percent of the stage. The whole
  chunk times of the same runs overlap, so the change is small next to the rest of a chunk.
- The ore store gives an old layer's veins back outside its lock. Taking a layer over for a
  new chunk destroyed the map of the chunk it replaced while the lock was held, which made a
  block read of any other chunk wait for thousands of frees. The map is moved out inside the
  lock and freed after it. No timing is claimed for this one: the pass it touches is a single
  lock per chunk.
- The ore pass walks only the cells of the chunk it decorates. A vein reaches across a chunk
  border, so the pass runs its walk for the eight chunks around the one being built and
  filters every cell against the border afterwards; a vein of a neighbour whose body misses
  the chunk still rolled every sphere and every cell inside them. Its rolls are drawn before
  the walk, so a vein whose box misses the chunk now leaves after the last roll, and the
  spheres that do reach it are clipped to the sixteen blocks the pass may write.
  `worldgen_bench` with `TERILA_WORLDGEN_TIME=1`, eight chunks, three runs: the ore stage goes
  from 196.7, 204.5 and 216.1 ms to 159.7, 161.3 and 163.3 ms, about a fifth of the stage.
  Thirty two chunks over five rounds go from 87.4 and 87.9 ms per chunk to 84.6 and 85.4 ms.
- A block read of the ore pass no longer probes the overlay map first. Every write of the
  pass lands in the chunk array too, so the two always agree and the hash lookup only
  repeated a read that was already there.

- The light pass of a chunk that holds a source no longer covers the whole height. A chunk
  with lava anywhere took the band from the bottom of the world to the top, which is 812k
  cells of a 46 by 46 column, 714k of them in the halo. The palette of each section already
  says whether it holds an emitter and light loses a level per block, so the band now stops
  fifteen blocks past the outermost emitter section. In the overworld, where lava sits below
  y -54, a band that used to reach y 319 stops near y -34. A chunk without an emitter section
  also skips the terrain read above its own ground while the sky floods sideways.
  `worldgen_bench --input input/26.3 --chunks 32 --rounds 5` on this machine reports 3.31 to
  3.34 s for 32 chunks against 4.40 to 4.44 s before, two runs each, so a chunk goes from
  about 138 ms to about 104 ms. `all_tests` keeps 629 passing, including the test that
  compares the lit field with a plain flood fill over the whole height and halo.

- The chunk area a player is sent follows the game's own test instead of a full square.
  `queue_chunk_area` kept every column with `max(|dx|, |dz|) <= view_distance`, so a view of
  ten queued 441 columns where the game's `ChunkTrackingView` asks for the square with the
  corners cut off - 385 at the same distance - and a generated corner column sat more than
  twenty chunks from the player. The test now takes one chunk of slack on each axis and
  compares the squared distance, which is what the game does, so no column the client needs
  is left out. In one ring the half the player is moving into is queued first: the walk used
  to start at the north-west corner of every ring, which put the ground ahead of him at the
  back of the ring no matter where he flew.
- A save no longer walks all 1024 index entries to keep the dead-space total. The region kept
  the sum of its live record sizes nowhere, so every save and every delete re-read the whole
  index to clamp `dead_bytes`; it now keeps that sum in memory and moves it by the one slot that
  changed. The alignment padding between two records counts as dead space too, so a reopen,
  which sizes the dead space from the gap between the first record and the last, no longer
  reports a larger total than the file it just had open. A new test saves, rewrites and
  deletes, then reopens, and checks that both counters match the rebuilt ones.
  `TERILA_BENCH=1 trf_tests --gtest_filter=TrfBench.ReadSpeed` on this machine reports 24.1 to
  25.2 us per 32 KiB save against 24.9 to 29.9 before, ranges that overlap, so the index walk
  was not where the save time went; the change bounds the work per save instead of shortening
  it.
- Two threads load columns of one region at the same time. The region lock is a
  reader/writer lock now: a load and a peek hold it for reading, and only a save, a delete,
  a compaction, a seal or a flush takes it alone. The index lookup and the record read still
  run under it, because the file handle belongs to the region and a compaction swaps that
  handle, but a load no longer waits for the load in front of it. A new test keeps three
  readers loading while one writer saves and checks that every column a reader gets back is
  the column that was saved. `TERILA_BENCH=1 trf_tests --gtest_filter=TrfBench.ConcurrentReadSpeed`
  on this machine reports 5.5 GB/s with eight threads, 5.6 to 5.7 us per 32 KiB column,
  against 4.3 to 4.5 GB/s (6.9 to 7.3 us) before. One thread reads a column in 5.9 us
  (7.1 to 7.9 before), two threads stay where they were at 4.2 to 4.4 us, and four threads
  move between 5.2 and 6.0 us against 5.1 to 5.5, which is inside the noise of this machine.
- A region file is read and written at the offset the call names, through the OS handle
  itself (`ReadFile`/`WriteFile`, `pread`/`pwrite`) instead of a `std::FILE*` that had to
  seek first and drop the four kilobyte CRT buffer after every flush. A read no longer moves
  a cursor a write in flight would use, so the two paths no longer share anything but the
  handle, and `flush_stream()` is gone because an unbuffered write is already at the OS.
  `TERILA_BENCH=1 trf_tests --gtest_filter=TrfBench.*` stays inside its noise band on this
  machine across three runs: 24.4 to 27.9 us per 32 KiB save and 8.6 to 12.9 us per
  sequential read, against 25.0 and 11.7 before. The gain this enables is a read that runs
  while another thread appends, not a faster single read.
- A chunk store evicts in constant time. The cache used to scan all 64 open regions for the
  lowest counter on every insert; it now keeps a least-recently-used list and moves a hit to
  the front, so an insert costs one list splice. The evicted region is closed outside the
  cache lock and only when no worker still holds it, and it no longer forces a disk barrier:
  the bytes reach the OS cache, a region that comes back is written again, and `flush()`
  syncs what is still cached when the store shuts down. A new test saves into 72 regions,
  checks that the cache stops at 64, and reads every column back after the evictions.
- A region keeps its index in memory for as long as the file is open. A save or a delete
  rewrites the one 64-byte slot that changed, and the footer takes the checksum from that
  buffer, so writing the footer no longer encodes all 1024 entries and 128 KiB of index on
  every call. The buffer is built once at open, or after compaction, and a region whose
  slots were rejected at open rebuilds it before the next footer. A new test reads the
  footer and the on-disk index back and compares their checksums after 50 saves and five
  deletes.
- A region holds its lock only for the index lookup and the file read of a column. The
  stored-byte CRC and the LZ4 expansion now run with the lock released, using the copy in
  the thread's buffer, so workers loading from the same region no longer queue behind each
  other's decompression. A damaged record still falls back to the older half of the index.
- The persist writer takes the finished column off the front of its queue with a `pop_front`
  instead of scanning up to 512 entries for its sequence, and the drop rule never removes the
  entry the writer thread is writing.
- A region stops copying a chunk twice on the way to the disk and to the caller. A save
  writes its eight byte prefix and the payload as two transfers instead of building one
  record buffer, and it writes the index half once: the zero pass before it only doubled
  the writes, because a slot is written whole and carries its own CRC. A load reuses one
  buffer per thread instead of allocating the stored size on every read, and compaction
  reads through the same buffer. `TERILA_BENCH=1 trf_tests --gtest_filter=TrfBench.*` on
  this machine reports 25.0 us per 32 KiB save (26.2 before) and 11.7 us per sequential read
  (17.6 before).
- A region compresses its chunks with a match table it keeps instead of allocating and
  clearing one for every chunk, and it copies a long match eight bytes at a time. The
  encoder emits the same bytes as before; only the work it does to find them changes.
- The persist writer answers its per-tick `pending()` check with one atomic read while the
  sequence is already on disk, instead of taking the queue lock and scanning up to 512
  entries, and `completed()` no longer locks at all.

- The overworld has a lava sea under the water one. The game picks the default fluid by
  height, lava under y = -54 and the dimension's own fluid above it, and a block the density
  leaves open takes that fluid. The aquifer carried a single sea level, so every open block
  deep in the world stayed rock or air where the game pours lava. `Aquifer::init()` takes the
  lava height next to the sea status; the nether passes a height under the world, because its
  sea already is lava. `matter_at()` answers the same way for a chunk it did not generate.
- Ores come only from the placed features the data names. The deep filler also kept a
  second, invented vein layer: a hash per 8x8x8 cell that painted coal, copper, iron, gold,
  redstone, lapis and diamond on its own. The ore features already write those veins, and
  the invented layer put roughly twice the game's ore into the same rock (copper 944 against
  392 blocks over nine compared chunks, coal 689 against 360). Removing it leaves the counts
  within a few percent (copper 404, coal 376, iron 474 against 392, 360 and 438) and also
  fixes the deepslate iron ore the layer used to hide, which the placement pass now fills in.
- Measured against a real 26.4 server on seed 12345, nine chunks: 32,702 mismatched blocks
  before, 30,926 after. `all_tests` passes 666 tests; `PopulationTest.RealTerrainIsSpawned`
  `InItsOwnLight` still fails on this branch for the input-directory reason fixed on
  `feat/worldgen-parity`.

- A powered observer now strongly powers the block behind it, as the game does:
  `ObserverBlock.getDirectSignal` hands the pulse to that block, so dust standing on
  it and a mechanism touching it both answer. The observer's output cell is also woken
  when the pulse starts and ends, which is what carried the signal to those cells in
  the first place. `AnObserverStronglyPowersTheBlockBehindIt` covers the lamp and the
  dust, the pulse end and an empty queue.
- Every worldgen loader now finds its files and keeps its documents the same way. The four
  copies of the input-directory search are one `input::read_text_anywhere()`, and the four
  copies of the long-lived document list are one `json::parse_shared()`, which takes a lock
  so a template parsed on a worker thread cannot race another. `read_worldgen_doc()` parses
  a file once instead of once for every registry that reads it, and `settings.hpp`,
  `ore_decoration.hpp`, `vegetation.hpp`, `entity_table.hpp`, `catalog.hpp` and `jigsaw.hpp`
  call both. The includes that only served the removed copies are gone.
- The simdjson layer has one shape. `json::Value` alone reads members, lists and numbers:
  the free helpers (`has`, `member`, `string_or`, `number_or`, `integer_or`, `bool_or`,
  `array_or_empty`), `Document::load_file`, `json::empty_array()`, `Value::items()` and the
  free `dump` are gone, and the entity, packet id, block light and block registry loaders
  use the same reader as the rest of the code. A value is its own array, so `for (const json::Value x : v)`
  is the only loop, and a value of another type runs it empty instead of tripping a simdjson
  check. The placement readers treat a feature without a placement list as having none, and
  `settings.hpp` names the worldgen alias directly instead of inheriting it from another
  header.
- `nlohmann/json` is gone from the build. The remaining readers use `json::Document` and
  `json::Value`: `data/registry_loader.hpp`, `data/recipe_book.cpp`, `world/advancements.cpp`,
  `world/worldgen/structures/catalog.hpp`, `world/worldgen/structures/jigsaw.hpp`,
  `protocol/status.hpp`, `plugin/manifest.hpp`, `plugin/plugin_host.cpp`,
  `network/mojang_profile.cpp` and `main.cpp`. The four tests that built or read documents the
  same way follow: they parse with `json::Document` and build their fixtures as JSON text,
  because simdjson writes nothing. `json::Value` gained `is_integer()`, `is_number_float()`
  and `dump()`, `protocol/status.hpp` builds its status reply with `json::quote()`, and the
  `FetchContent(nlohmann_json)` block and its link lines are removed from `CMakeLists.txt` and
  `cmake/parity_dump.cmake`.
- The worldgen loaders read with simdjson instead of `nlohmann/json`. `settings.hpp` reads
  the preset files as text and hands the text to the loader that owns it, so `density`,
  `noise`, `climate`, `surface/material`, `carver`, `state_provider`, `ore_decoration` and
  the vegetation planner each keep the `json::Document` that owns their buffer. `read_json`
  in the two feature planners stores its documents for the life of the server for the same
  reason.   `json::Value` gained `at(key)`, `operator[](index)`, `begin`/`end`, `is_boolean`
  and `json::empty_array()`, so a body that read a member or looped a list barely changed.
  `json::Document` can now be moved, which lets `WorldGenerator` move out of a factory.
- `json::Value::value(key, fallback)` also takes a `json::Value` fallback and gives back the
  member, which the surface rules need for `true_at_and_below` and its kin; without it the
  deepslate gradient read an empty anchor and no deepslate reached the world. `number()` and
  `integer()` now read either spelling of a number, as `nlohmann/json` did.
- `src/world/worldgen/feature/vegetation_plan.hpp` is `feature/vegetation.hpp` and
  `src/world/worldgen/gpu/density_plan.hpp` is `gpu/density.hpp`; the includes and
  `docs/worldgen.md` follow the new names.
- `BiomeParameters` reads its table from text: `load(text, preset)` replaces the overload
  that took a parsed document, and `BiomeParametersTest` passes the dumped table.

### Fixed

- A column the player has left no longer keeps its place in the chunk queue. `forget_far_chunks`
  dropped the column from `sent_chunks_` but left it in `pending_chunks_`, and the queue is
  what the stream reads, so a column behind the player was still generated and sent, and a
  column he came back to could be queued twice. Walking away for a few seconds filled the
  queue with work nobody would see while the ground ahead waited behind it. The same walk now
  removes those entries, with the distance test the stream itself uses, and the column is
  queued again only when he returns.
- A region reclaims its dead space before it reaches the 4 GiB cap. Compaction used to run
  only when a record no longer fit, so a column rewritten many times carried every older
  copy until the file hit the cap, which is when the rewrite is largest and the wait
  longest. A save or a delete now rewrites the file once it is at least 32 MiB and more
  than half of it is dead, and the rewrite keeps the region near its live size. The copy is
  best effort: the record that triggered it is already on disk, so a failed rewrite leaves
  the file untouched and the next save tries again. A test rewrites one column with random
  payloads until the file passes the threshold and checks that the file shrank, that it
  holds less than half dead bytes and that the newest payload still reads back.
- `compact()` never leaves a region without a file handle. The swap closed the old handle
  and then reopened the renamed file, so a failed replace, a failed reopen or a file the
  swap did not actually write left every later save answering an I/O error. The reopen is
  one helper now: it takes the exclusive lock again, refuses a file shorter than its
  metadata, and reads the header back to check the generation it just wrote. A failed
  replace reopens the untouched original, and a failed check opens the file without the
  check so the region stays usable. The compaction test saves a column after the swap and
  reads it back.
- A region file whose header no longer decodes keeps its chunk index. The rebuild from a
  valid footer returned before the index was read, so the counter rebuild saw an empty
  region and wrote `chunk_count = 0` and `data_end = data_start` over a file that still held
  every column: the next open answered "absent" for all of them and the bytes were orphaned.
  The rebuilt header now falls through to the index with the sealed checks skipped. A test
  tears the header magic of a saved region and reads its two columns back.
- `load_chunk()` falls back to the older index half when the newer one points at bytes that
  no longer match their CRC. A power cut between the record and its slot used to fail the
  chunk as `CrcMismatch` even when the previous generation was intact; an I/O error or a
  damaged codec still reports the failure, and a tombstone still wins over the old copy.
- `compact()` sizes the copy with the eight-byte padding it writes. The old sum added the
  record sizes alone, so a region close to a grow-quantum boundary could place the footer
  over the tail of its last record; a region that cannot fit under the 4 GiB cap now reports
  `TooLarge` instead of writing past the last record.
- A torn index pair is rebuilt by dropping the younger generation of an overlap, the record
  a crashed append left unfinished, instead of both. Equal generations still drop both,
  because nothing in the file tells them apart.
- The `read_only` header flag is honoured. `save_chunk()`, `delete_chunk()`, `compact()` and
  `seal()` answer `ReadOnly`, and `flush()` writes nothing, instead of appending to a region
  the file itself marks as finished.
- Reading a chunk that was never written no longer creates its region. `load_chunk()` and
  `delete_chunk()` opened the region with `create = true`, so probing an untouched area
  built a four megabyte file and flushed its directory before answering "absent".
- Two workers asking for the same new region open it once. The cache released its lock
  before `TrfRegion::open()`, so both opened the same file and the second lost the exclusive
  lock with `TrfErrorCode::Locked`; the store now lets one thread open a key and the others
  wait for it.

- The surface rules test the biome the game data names, not the entry of this build's
  smaller biome table. A column now carries the registry id of its climate biome, and a
  rule's biome condition is resolved through the same registry, so a warm ocean is no
  longer read as the plain ocean entry. Ocean floors painted sand where the game paints
  gravel; the known case at seed 12345, chunk 0,0 moves from 97.54% to 97.80% matching
  blocks, and the nine chunk strip of the parity run from 96.30% to 96.52%.
- The `minecraft:hole` surface condition answers the way the game does, from the surface
  depth of the column, instead of always failing.
- A reader that runs before anything mounts the game data finds the directory of its own
  release. `input::read_text_anywhere()` tries `input/<version>/` next to every prefix it
  already walked, so a test binary reads `input/26.4/entities/mob_traits.json` instead of a
  stale flat copy beside the build. The mob catalog is read once per mounted root rather
  than once per process, and a spawn list lookup made before the catalog was read is not
  kept, so `PopulationTest.RealTerrainIsSpawnedInItsOwnLight` no longer walks an empty
  spawn table.
- `plugin_tests` links `simdjson::simdjson`. The plugin host reads manifests through
  `src/data/json_dom.hpp`, so the target needs the library as well as the header path;
  without it the link step reported undefined `simdjson::internal::error_codes` and
  `simdjson::get_active_implementation`.

### Added

- `worldgen_bench` times whole chunk generation on a fixed set of chunk positions and
  prints the median, mean and minimum of the rounds with the cost of one chunk. It takes
  the dimension, the seed, the chunk count and the round count, so the first number of the
  worldgen plan (`docs/worldgen.md`, section 5.3) can be reproduced and a later change can
  be compared with it.

- Pressure plates are a redstone source. Every `*_pressure_plate` in the registry joins the
  tables, and the simulation takes the positions of the bodies in the world with each tick,
  so a plate can read the load in its own cell. A wooden, stone or polished blackstone plate
  is on while at least one body stands on it; a weighted one turns its load into a level,
  gold counting one a step up to fifteen and iron one every ten up to fifteen, which is
  what makes a weighted plate a scale. A plate keeps its signal for its own hold after the
  load leaves - twenty ticks, ten for a weighted one - and it powers the block it stands on
  strongly, so a lamp beside that block lights with no wire in sight. The playable proof is
  a wooden plate at a door; the tests cover the hold, both weighted caps and the block under
  the plate.
- Pistons move the world, observers watch it, and a lamp no longer goes dark at once.
  `minecraft:piston` and `minecraft:sticky_piston` are consumers like a lamp: power in,
  and the run of blocks in front of them moves one cell forward, up to the game's twelve,
  with the head written into the cell the piston now owns. A retracting sticky piston brings
  the block behind its head back with it. The cells a piston may push into are the air, the
  fluids and whatever a fluid washes away, and what it may never move is named one block at
  a time - obsidian, bedrock, the anvils, the command blocks, the portals, the end frame -
  next to pistons and their heads, so a machine cannot swallow the blocks the game itself
  refuses to move. A run of thirteen blocks is refused whole rather than pushed part way.
  `minecraft:observer` is a source with a memory: it remembers the state of the cell it
  faces, a change there turns it on for two ticks out of its back, and a second change inside
  that window holds it on, which is what makes an observer a clock as well as a detector. A
  redstone lamp keeps its light for four ticks after the power leaves it, as the game's lamp
  does, so a pulse that ends is still visible. All three read their state tables from the
  registry by the same builders as the rest, so a piston's six facings and a head's short
  form are the ids the dump carries
- Minecraft 26.4 is a target: `src/version/mc_version.hpp` carries the row (protocol 778,
  world data version 5136, core pack 26.4) next to 26.3, and the login path follows the two
  payload changes the release made. `ClientboundLoginFinishedPacket` now names the connection
  options after the session id — a byte whose bits say whether encryption and compression were
  applied, zero here because this server runs with neither — and the common spawn info dropped
  the world seed and the debug flag, so the join and respawn packets are shorter by nine bytes.
  New packet ids and the shifted play ids come from `input/packets/ids.json` as before, so the
  added `add_entity_motion` packet and the configuration-phase command packet need no code.
  `TERILA_HAS_CONNECTION_OPTIONS` and `TERILA_HAS_SPAWN_INFO_WITHOUT_SEED` are the flags the
  two writers ask, and 26.4 is the default target.
- The build and the report take one Minecraft release at a time. `input/<version>/` holds the
  game data of each release (`input/26.3`, `input/26.4`), the input store reads the directory
  of the compiled target and still accepts a flat `input/`, and `TERILA_INPUT_DIR` defaults to
  that directory. The build & test workflow runs six jobs — 26.3 and 26.4 on gcc, clang and
  cl — and the Update Status workflow measures each release in its own job, clones the data
  extractor at the tag that speaks it (`1.0.0-beta.1+26.3` for 26.3, `1.1.0-rc` for 26.4),
  writes `status/<version>.md` from its own measurement and lets `status.md` index both.
- The embedded build carries the whole of `input/`, not a list of the files the code reads
  today. That list had to be kept in step with every new read, and a file it missed appeared
  only on a running server as "not compiled in" — a missing features dump meant no
  vegetation, no carvers and no structures. `CMakeLists.txt` now takes every file under
  `TERILA_INPUT_DIR` with one recursive glob, sorts it, and leaves an empty file out with a
  configure-time warning, so the embedded set follows the data pack by itself. Chunks share a
  translation unit up to 2 MiB of data, so the 10 878 files of the current pack become 133
  compile units instead of one per file.
- The 26.4 command tree is the packet that client reads. 26.4 names an argument by its entry
  in `minecraft:command_argument_type` and sends that entry's own bytes: the three text
  arguments are separate entries with no payload, and `minecraft:vec3` carries one flag for a
  bare coordinate. A suggestion is an entry of `minecraft:command_suggestion_type` instead of a
  name. The old layout moved every byte after the first argument, so a 26.4 client stopped
  with "Failed to decode packet 'clientbound/minecraft:commands'";
  `TERILA_HAS_SERIALIZABLE_ARGUMENTS` picks the new layout, and a 26.3 build keeps the parser
  id, its property bytes and the suggestion name.
- 26.4 syncs two more registries, `minecraft:block_sound_set` and `minecraft:dispense_behavior`,
  and the client builds the item components from them: without the dispense behavior its own
  `Item.Properties.initDefault` asks for the `default` entry, finds nothing and the join stops
  with "Missing element ResourceKey[minecraft:dispense_behavior / minecraft:default]" before the
  first play packet. Both are in the data dump (`registries/nbt/minecraft/…`), so they now pass
  the registry filter that decides what goes to a client; the filter is guarded so a 26.3
  build keeps sending exactly the registries a 26.3 client knows.
- A login from a client of another release is refused with a reason. The handshake's protocol
  number is kept on the connection, and when it is not the number this build speaks the login
  is answered with a `login_disconnect` that says both figures, instead of the packets of a
  different release, which a newer client reports as "failed to decode login finished packet".
- Enchantments are data now, and `/enchant` writes them: `tools/extract_enchantment_data.py`
  builds `src/item/enchantment_data.hpp` from the game's enchantment registry, the item
  enchantability table and the `#minecraft:enchantable/...` item tags — 43 enchantments with
  their level cap, weight, anvil cost, cost window and the sets they refuse to share an item
  with. `src/item/enchanting.cpp` reads that the way the game does: a level's cost window is a
  formula, `supported_items` decides whether an enchantment goes on an item at all and
  `primary_items` decides whether the table offers it there, and an exclusive set keeps the
  damage, protection, boot and crossbow families apart. The table's three slots are drawn like
  `EnchantmentHelper` draws them: bookshelves counted up to fifteen, the slot's own multiplier
  over the draw, then the item's enchantment value nudging the cost, a weighted first pick, and
  each further pick rolled against a halved cost once the pool has dropped what clashes with
  what is already chosen. `/enchant <targets> <enchantment> [level]` is the command side: it
  works on the main-hand stack, refuses a level past the enchantment's cap, refuses an item the
  enchantment does not go on and an enchantment that clashes with one already on it (the same
  enchantment twice included, which is how the command's own compatibility check reads it),
  and a level of zero drops it from the list. Reading and writing the hand travels to the
  connection that owns the inventory, so a named player is reached the way `/clear` reaches
  them.
- The hot loops have numbers now, and a tool that produces them again: `terila_bench`
  (`tools/bench_hot_loops.cpp`) times column generation against the real generator and the
  checked-in data, chunk section packing, the light engine's flood fill and nibble packing,
  the heightmap settle scan, the noise sampler, and the chunk encode, packet write and decode
  path — each case builds its input once, warms up, then reports the median of several rounds,
  so a single slow round on a shared machine cannot move the number. `--backend
  scalar|sse2|avx2|avx512` pins the integer vector layer through `simd::pin_backend`, so a
  kernel change can be compared against the same machine's other sets, and
  `TERILA_WORLDGEN_TIME=1` adds the generator's own stage timers. `docs/performance.md` holds
  the baseline table with the machine it was taken on: ~144 ms per generated column, 0.275 ms
  per 192 packed sections, 8.5 ms for eight full light passes, and the settle scan as the one
  loop where width already pays (0.435 ms scalar against 0.193 ms dispatched). Column
  generation is dominated by the structure, ore and column-top stages, which is where a change
  aimed at whole-chunk time has to look
- Villagers live in the world: `/summon villager` places a person with a career, an offer list
  built from the game's own trade data, and a day of its own. A career rolls its level's trade
  set the way the game does — `amount` distinct offers out of the level's tag — so an armorer
  who appears is not a walking table but one of the armorer's possible shopfronts, and the two
  careers without trades, `none` and `nitwit`, really have nothing to sell. Prices are live:
  the first cost grows with the offer's demand and shrinks with the reputation the village
  holds of the player, both at the trade's own `reputation_discount` scale, and never leaves
  the one-item floor. A sale takes both costs and hands back the result, refuses before it
  takes anything when the inventory is full, and runs an offer out of stock at its `max_uses`;
  a restock comes at most twice a day, the second one 2400 ticks after the first, rolls each
  offer's demand forward the way `MerchantOffer#updateDemand` does, and starts the day over
  once a full day has passed. Trading pays the villager the trade's xp, and the five career
  levels (10, 70, 150, 250 xp) each add their own offers, so a master sells what a novice
  cannot. The day decides how a villager behaves: work from morning to noon at its own stroll,
  the noon meeting, then the evening rest and the night's sleep, where it stays exactly where
  it is instead of wandering off. The tables come from a new generator,
  `tools/extract_villager_data.py`, which reads `villager_profession.json`, `trade_set.json`,
  `villager_trade.json` and the villager trade tags; the 27 trades that only some villagers may
  offer (`merchant_predicate`) and the 34 whose result carries more than its item
  (`given_item_modifier`, the explorer maps and random enchantments) need systems this server
  does not have, so the generator leaves them out and says how many on every run; a level whose
  whole list went that way keeps its row in the ladder and simply offers nothing (the armorer's
  last two, and the smiths' last levels, are the seven that are empty today). The mob table
  now carries the villager as well: `tools/extract_mob_data.py` used to drop every Misc type,
  and a Misc type that thinks (the villager runs on brain activities, not a goal selector) is
  now a row of its own
- An operator can see what the plugins did and re-read them without a restart: `/plugins`
  answers one line per package, id and version first, with what the gate decided about it, and
  `/plugins reload <id>` — or `/plugins reload` for every package — releases that instance,
  writes its store, and takes the folder through the same gate again. A module that was
  rebuilt or a grant that was edited therefore takes effect on a running server, and a package
  whose grant went away comes back disabled with the reason instead of vanishing. `/plugins
  disable <id>` stops one package without touching its files, which is the switch an operator
  reaches for when a plugin misbehaves: its instance, windows, commands and timers go at once,
  the list keeps saying why nothing answers, and a reload starts it again. A stop is written to
  `plugins-state.json` beside the pack directory, so the next start of the server reads the
  package and leaves it disabled without instantiating it; `/plugins reload <id>` is the answer
  that lifts the stop, and `/plugins reload` keeps it, since reading every package is not the
  same request as wanting this one back. `/plugins info <id>` answers that one package in full:
  the gate's line, the directory it was read from, and the three capability sets side by side —
  what the package asked for, what the grant allowed and the intersection that actually runs —
  with its fuel and event budgets and what it holds right now: the commands it registered, its
  timers and windows, and how many keys its store has and where. An operator writing a grant
  therefore reads the request here instead of guessing capability names

- A plugin's registered command reaches it as a command: `command.register` also grants the
  `terila_command` export, and a line naming a registered word goes to the plugin that
  registered it — the word in a window of its own and the arguments after the first space in
  the event window — before any chat listener sees the line, so a plugin answers `/greet hello`
  without cutting a sentence apart and without also asking for chat.receive. Only the owner of
  the word is called, an answer other than zero keeps the server's own registry from reading
  the line, and a module without the export, or one that answers zero, leaves everything as it
  was
- A plugin can stop a client packet: `packet.cancel` gives the `packets` service a
  `Packets::cancel` that names an id the plugin may drop, and an answer other than zero from
  its `terila_packet` export keeps the server from handling that packet. A named id is
  delivered like a watched one, the first plugin that answers stops the delivery, and a
  plugin without the grant cannot link the import at all, so watching alone never drops a
  packet by accident
- A plugin can ask the host to call it later: `scheduler.timer` opens a `scheduler`
  service whose `after` and `every` take a count of server ticks — a twentieth of a second
  each — and answer the id the host gave the timer. The host moves every countdown on its own
  tick and calls the plugin's `terila_tick` export with that id, so an announcement loop or a
  delayed kick is a timer rather than a thread the plugin had to start. A repeating timer
  keeps its interval instead of restarting from zero, `cancel` stops one, a plugin holds at
  most sixteen, and a timer leaves with the plugin that started it
- A plugin can see a client packet: `packet.read` opens a `packets` service whose
  `watch` names the packet ids the plugin cares about, and the host calls its
  `terila_packet` export with one of them before the server handles it. The payload is
  copied into the host's event window for that call, cut to the window when it does not
  fit, so the plugin never holds a pointer into a connection. The list is bounded per
  plugin and leaves with it, and every delivery draws from the same per-plugin budget
- A plugin can change the world: `world.write` gives the `world` service a
  `World::set_block_at` that puts a registry state id at a cell. The edit travels the way a
  command's does — the connection that holds the world writes the overlay, tells the physics
  and saves the column — and every other player standing in that dimension is sent the new
  cell, so no client keeps a ghost block. A dimension nobody is standing in cannot apply it
  and answers a failed status
- A plugin can read the world: `world.read` opens a `world` service whose `block_at`
  answers the state id a player standing in that cell sees, edits included, and whose
  `biome_at` answers the column's biome registry id. Both take the dimension the players
  service reports, and a dimension, a height or an x/z the world does not hold answers
  nothing instead of a zero that would read as air
- A plugin can keep a store of its own across restarts: `storage.kv` opens a `storage`
  service whose `set`, `get` and `erase` work on keys the host scopes to the plugin id, so one
  plugin's data never answers another's. The host keeps it in `plugins-data/<id>/kv.bin`, writes
  it when the plugin unloads or thirty seconds after a change, and sets aside a file it cannot
  read as corrupt rather than refusing to start. A key is 1 to 64 bytes, a value up to 4 KiB and
  the whole store up to 64 KiB, and the first read after a restart already sees what the last
  run left
- A plugin can draw a window for a player: `gui.open` opens one of the client's generic
  containers one to six rows tall, lets the plugin write the slots above the player's own, and
  delivers every click on those slots back as `terila_gui_click`, so a menu is a plugin's own
  screen rather than a chat line. A plugin's window id is the host's counter, never the
  connection's window number, so one plugin cannot name another's frame
- A plugin can remove a player: `player.kick` gives the players service a `Players::kick`
  that takes the entity and the reason, and the reason is what that client is shown as it is
  disconnected. An empty reason is replaced with a line of the host's own, so a disconnect
  never arrives with nothing in it
- A plugin can move a player: `player.teleport` opens the players service for
  `Players::teleport`, which hands the host five doubles — where to put the player and which
  way to face — and the host passes them to the connection that owns that entity. A
  coordinate that is not a number, or one past the world's edge, is refused instead of being
  applied
- A plugin can be told that a player arrived or left: `player.events` grants the
  `terila_join` and `terila_leave` exports, and the hub calls them after its player list has
  been updated, so a listener reading the players record of a player who just joined finds it.
  Both are called with the entity id the players service reports, once per event and for
  every plugin that holds the grant
- A plugin can put its command in front of the player: `command.register` opens a
  `commands` service whose `register_command` names a literal, and the host adds every
  registered name to the command tree each connection receives, so the client lists it under
  `/` and completes it while the player types. The line itself still arrives as a chat line,
  which stays the only path a plugin has to see it. A name is refused unless it is lowercase,
  at most 32 bytes and unused, and it leaves the tree with the plugin that registered it
- The plugin SDK exists as its own header-only library under `sdk/`, which is what a
  plugin compiles against and what the server never links: the service directory the host
  writes into guest memory (magic, ABI version, one entry per opened service), a `Status`
  that tells a missing grant from a host refusal, and the first three services — `log`,
  `chat` and the online `players` — all of which answer without entering the host when
  their grant did not open a handle
- The host half of that ABI: after a package is instantiated the host writes the service
  directory into guest memory and passes its address to the plugin's `terila_main` entry
  point, opens one handle per granted service, and re-checks that handle on every
  `terila_log_write`, `terila_chat_send`, `terila_players_online` and `terila_players_read`
  call, so a number the plugin invented reaches nothing. The player record is the SDK's
  frozen 120-byte view, which carries the stable player id and the game mode as well as the
  entity, name, place and dimension the host already reported
- A plugin can answer a player's command line: the host hands the line, slash included, to
  every enabled plugin that holds `chat.receive`, writes its text into the guest's event
  window before the call, and stops at the first plugin that answers taken, so a plugin owns
  a command the registry has never heard of while every other line stays the server's

### Changed

- The mob tests skip themselves when the checkout has no `input/`, the way the structure
  and dimension tests already do. The mob table is data now, so a CI checkout without the
  game data used to fail 38 tests (`MobTest`, `PopulationTest`, `MobAiTest`, and two villager
  cases) against an empty catalog; with `input/` present they still run.
- `src/protocol/packet_ids_loader.hpp` reads the packet ids with simdjson instead of
  `nlohmann/json`, and `src/data/json_dom.hpp` gained `member()` so nested lookups chain.
- `src/data/json_dom.hpp` gained a `Value` wrapper (member, index and array reads with a
  fallback) and `quote()` for the few files that write JSON text, so a loader reads like
  `root["data"].items()` instead of a chain of `contains`/`value` calls.
- `json::Value` gained `contains`, `is_number`, `value(key, fallback)` and `get<T>()`, so a
  loader written against the old DOM reads the same way after a type change only. The
  worldgen cluster (`settings`, `carver`, `density`, `noise`, `climate`, `material`,
  `state_provider`) is the next batch and needs no other new helper.
- Three more readers moved to simdjson: `src/world/worldgen/dimension.hpp`,
  `src/world/worldgen/structures/template.hpp`, and `src/plugin/plugin_state.cpp` (which also
  writes its stopped list as text now that simdjson can no longer build a document).
- The block light table (`src/data/block_light_loader.hpp`) and the whole mob catalog
  (`src/entity/entity_table.hpp`) read their files with simdjson instead of
  `nlohmann/json`. A new reader, `src/data/json_dom.hpp`, keeps a document and the parser
  that owns its buffer in one object and offers typed reads that fall back to a default on a
  missing member, a null or a wrong type. The chunk, protocol and `all_tests` targets now
  link `simdjson::simdjson` so the shared headers compile there.
- `nlohmann/json` is still linked. Nineteen files under `src/` and four test files use it:
  the worldgen loaders, the plugin host and manifest, the recipe book, the advancements, the
  packet ids, the player profile and the status reply (which builds JSON text, something
  simdjson cannot do). Moving them over is the rest of this refactor.
- No mob number is compiled in any more. `src/entity/mob_data.hpp` is now the shape of the
  catalog and nothing else, and the server fills it at startup (`load_catalog` in
  `src/entity/entity_table.hpp`) from three data files: `input/entities/minecraft.json` for a
  type's size and category, `input/entities/mob_traits.json` for its attributes, goal chain,
  food items, spawn placement and light rule, and `input/worldgen/biomes.json` for the
  weighted spawn list of every biome. The catalog is read once, on first use, so the test
  binary and the server see the same table.
- `tools/extract_mob_data.py` writes `input/entities/mob_traits.json` instead of
  `src/entity/mob_data.hpp` and `src/world/biome_spawns.hpp`; both headers are gone. The
  script still reads the sizes from `input/entities/minecraft.json` and the goal chains and
  attribute values from the decompiled classes, and it no longer ignores its `--decompiled`
  argument.
- `input/` is not in the repository (`.gitignore` line 133), so a checkout without it now has
  an empty mob table where the compiled one used to stand. That is the same rule the worldgen
  data already follows: the server logs the failed read and keeps running.
- The worldgen plan records the baseline of the corrected terrain. The first measurement in
  `docs/worldgen.md` was taken while the density field was broken, so the chunks it timed
  were wrong ones; the second table is the same bench after the `upscale` fix (8 chunks,
  three rounds, 567.98 ms per chunk on the debug build). The same note records three plan
  items that were checked and need no work: the material rules use no `surface_gradient`,
  the carver biome is already read at the game's quart corner, and the structure reach test
  already runs before the site's ground is asked for.
- The heightmap stage lives in its own header. The scan and the nine-bit packing that
  turned a chunk into its three heightmaps were written inline in the generator; they are
  now `worldgen/pipeline/heightmap.hpp`, the first module of the worldgen plan's target
  layout. The output is unchanged: same three maps, same numbers.
- The nearest-biome search answers per depth range. The ore pass asks a biome for about four
  thousand cells of one chunk, and every one of them walked a tree over all seven axes of the
  climate table - 27 ms of a chunk that took 110. The table writes four depth ranges for the
  overworld, and every entry of one range lies the same distance from the depth of a query:
  that distance adds the same number to all of them, so it cannot pick the winner inside the
  group. Each range is a tree over the five climate axes and the offset now, the depth is
  added once when the groups are compared, and the answer of a group is kept per thread for
  the five columns, which are the same for every depth of a column. The ore pass pays 7 ms
  instead of 27, and a benchmark of twenty-four columns fell from about 2360 to 1910 ms. The
  result is the same one: a test walks 20000 random points through the tree and the whole
  table and compares them, and the chunks the dump writes are byte for byte unchanged.
- A wire update names its shape with a number. Redrawing a wire built the properties string
  of its four sides - east, north, south and west, each none, side or up - and hashed it to
  find the block state, on every update of every wire in a circuit. The sides are one number
  from zero to eighty now, and the state table is read by that number; the mapper reads the
  same code off a shape key, so the table is built the same way it was.
- The light pass keeps its buffers. A column of the overworld asked for about three megabytes
  of cells on every compute - the two level arrays and the packed properties of the band - and
  each fresh allocation faulted those pages in again for every chunk a worker lit. The three
  buffers and the flood fill's queue now live in a per-thread scratch a worker reuses, so only
  the cells of the current band are cleared. The levels a chunk comes out with are the same:
  the whole light and relight suites still pass. On the bench's light case the median of a run
  fell from about 18.8 to 18.0 ms for twelve columns, roughly five percent, which is close to
  the spread between two runs of one binary.
- A chunk fill no longer asks the vein store about its own blocks. Every deep block of a
  filled column took a shared lock and walked the eight layers of the last decorated chunks,
  which is a cost the fill can never win with: the ore pass of a chunk runs after its fill,
  so the store holds nothing for the chunk being built and an earlier copy of it only has
  stale veins. The deep filler and the deep replace take a flag now; the fill and the light
  halo pass false, a single block read keeps true and still answers with the veins the pass
  drew. What a streamed chunk holds does not change, because its own ore pass still runs on it
- Region writes leave the io thread: a column's payload is handed to one writer thread
  that appends the record, computes its CRC, compresses it and flushes the stream, and the
  io thread only enqueues the payload it already had. A single writer keeps the order the io
  thread produced, so the newest copy of a column is still the one that lands last, the
  queue is bounded and gives up the oldest untouched column instead of an edited one, and
  `/save-all`, a logout and the server's shutdown wait for the writer so the bytes are on
  disk when they return. The tick's persist line now reports what it hands over and how deep
  the writer's queue is
- Re-encoding an edited column — the work every block break and place used to do before it
  returned — runs on a chunk worker: the column's edits travel as a copy taken from the
  overlay, the worker generates the column, puts them on top, relights it and encodes it,
  and the payload joins the save queue when it is done. A column carries the overlay version
  its snapshot was taken at, so a completion whose column changed meanwhile is thrown away
  and built again instead of writing bytes older than the edits, and a logout writes the
  columns still building the slow way so a disconnect never drops one
- A column the region file already holds is read on a chunk worker instead of on the io
  thread: the read, the CRC check and the payload copy no longer sit in front of every other
  player's packets during a revisit, and only the per-player bookkeeping (the save queue, the
  cache, the overlay) stays there. A column the overlay edited is still never answered from
  disk, because those edits are newer than the stored bytes
- A chunk batch reports where its `chunk_at` time went — region read, decode, baseline
  generation, overlay write, relight and encode — and how many columns passed 2 ms on their
  own, so the next bottleneck is picked from numbers instead of from the total. The tick
  reports region writes the same way: how many landed, what draining the queue cost, what
  building an edited column cost before it could be queued, and how many are still waiting
- A log line no longer holds the thread that logged it: it is formatted where it is
  written and handed to a writer thread through a bounded queue, so the io thread that
  serves the players does not wait for `fwrite`, `fflush` or the file's own flush. A queue
  past its 10 000 lines drops its oldest entry instead of blocking, a critical or fatal
  line — and anything the exit level turns into one — is still written before the call
  returns, and `terila::log::shutdown` drains what is still queued. The API, the `LOG_*`
  macros and the scope filter are unchanged; `Config` gains a `queue_capacity`
- A tick that runs past 20 ms, and the time a chunk batch spends inside `chunk_at`, are
  now in the log: the tick report is a warn throttled to one line a second, the batch
  total rides the existing debug line, so the next bottleneck shows itself before it is
  fixed
- The plugin import names carry their service: `log_write`, `chat_send`, `player_count` and
  `player_read` became `terila_*` functions whose first argument is the handle the host
  handed out, and the lifecycle export `on_load(api_version, memory_pages)` became
  `terila_main(directory)`, whose return value is the plugin's status instead of being
  ignored — a plugin that answers anything but zero is refused and the code is reported

- The server's side of the plugin boundary lives in one file instead of `main`:
  loading the packs next to the executable, handing the host the online players and
  the chat delivery, and releasing the instances on shutdown moved to
  `server/plugin_runtime`, and the player record the host reads is described in a
  header of its own
- The contributor agreement grants its licence to the project's copyright holder, who is
  named in the document, instead of an unnamed maintainer group, so the grant has a party
  that can actually hold it while the copyright stays with the contributor. The document
  carries its version and date, and signatures are now recorded under version 2
- Worldgen, lighting and chunk streaming share one integer vector layer that picks its
  instruction set at run time: an SSE2 set on every x86 build, AVX2 and AVX-512 sets that
  are only used when the machine can run them, and a plain scalar set as the reference,
  every one of them answering bit for bit the same so an encoded chunk never depends on the
  machine that made it. A section maps its palette, counts its air and fluids, skips a whole
  run of one state and compares itself against the stored copy this way, the heightmap scan
  reads a row of sixteen columns per step and drops the ones already settled, the light pass
  counts a row of cells and packs its nibbles in one step, and a fill pass or a height walk
  reads the density field down a column once instead of repeating the cell arithmetic for
  every block of it

### Fixed

- A region file a killed writer left as a block of zeroes no longer stops the world from
  saving. Its header and footer are both gone, so there is nothing to rebuild from and the
  region failed with `CorruptHeader` on every start. Opening such a file now checks that
  every byte is zero and, only then, writes the header and footer again from the region
  options. A file with any byte in it is still refused, so no column is thrown away. Test:
  a zero-filled region file opens, takes a chunk, and reads the same bytes back.
- The nether has caves. Carvers were read only for the overworld, and their table was
  indexed by the generator's own biome table, which has no nether entries, so the
  `minecraft:nether_cave` a nether biome names never ran. The table is now keyed by the
  biome's name, which every dimension has, and it is read for every dimension, so the
  nether biomes carve the cave they list. Ores and surface structures stay with the
  overworld. A test generates a nether chunk and counts the cells the density still fills
  while the chunk holds them open: none before, more than a hundred after.
- 26.4 terrain has ground again. The version moved the cell resampling of the density
  field into a node of its own, `minecraft:upscale`, which names the cell of each axis
  separately; an unknown node compiled to a constant zero, so the final density was zero in
  every cell, nothing was solid, and a whole column became water down to the bottom. The
  node now reads the three cell sizes and blends the eight corners of its cell, which puts
  bedrock back under the surface, water back at sea level and the surface height back on
  the blocks the chunk paints. The cheap top-surface estimate is also read under the 26.4
  name, `chunk_surface_level`.
- The server names itself to the client. The brand custom payload was never sent, so the
  client kept no server brand, and a 26.4 client that opened the debug screen with F3 crashed
  on the empty name while it built the tick rate line. The brand is now written in the first
  configuration packet, before the known packs, and the client carries it into the game, so
  the debug screen shows `terila`.
- Bodies no longer share an id. Mobs counted from one, dropped items from five thousand,
  thrown bottles from six and boats from seven, so a session that spawned four thousand mobs
  reached the numbers the drops were handing out and two bodies answered to one handle - a
  client then moved the wrong one and a pickup could mark the wrong drop. Every kind now
  draws from one atomic counter, so the number a body gets is the next free one whatever it
  is.
- A worker keeps one column cache per dimension. The cache was cleared only when the seed
  changed, and the overworld, the Nether and the End share their seed, so a thread that had
  just built an overworld column could answer the Nether with it - the same coordinates but
  another terrain, and with them the wrong heights, biomes and structure sites. The
  generator's own id now decides, as the density, grid and carver caches already did.
- A returning player streams the chunks around his saved spot. The join packet already
  sent him to his saved position, but the centre chunk and the first chunk area came from
  the world spawn, so a player who resumed far from spawn received the wrong region and had
  to walk until his own chunks asked for themselves.
- A dimension change puts the player in the column he stands in. The centre chunk was
  taken from a position cut towards zero, so a player at x = -0.5 was told to stream the
  column at 0 and its neighbour on the other side of the border never arrived.
- A column read back from the region writes its blocks into its own dimension. The load
  path called the overlay without a dimension, so every edited cell of a Nether or End
  column landed in the overworld overlay and the column it belonged to kept the generated
  block instead.
- An observer placed in front of a cell keeps the direction the player looked and pulses on
  the first change under its face. The state it was placed with kept the item's default
  facing, so the next block update turned the eye to a fixed side, and its memory of the
  watched cell was filled on the first evaluation rather than when it arrived, so a block
  placed in that same tick was swallowed and only the break after it pulsed. Placement now
  takes yaw and pitch into account, like the game's own observer, and the memory starts and
  follows the face.
- A redstone torch waits the game's two ticks. The delay is now counted from the block
  change the torch heard, not from the tick that evaluates it, so a repeater, a piston or
  any other component that writes in the middle of a tick no longer makes the torch answer
  after a single tick. A torch tower built on diodes runs at the speed of the game again,
  and a test holds the two-tick answer for both a lever and a repeater.
- Redstone dust draws its connections the way the game does. It joins another wire in every
  direction, a repeater only along its own line, an observer only behind its face, and the
  sources that drive it - torches, levers, buttons, comparators and the redstone block. A
  plain block is no connection: dust beside stone used to draw a line into it and now stops,
  while a climb up the side of a block with wire on top still holds, and a solid block above
  the dust stops that climb. Lamp, door and piston are not sources, so dust no longer runs a
  line into them either, but they still take the power.
- A piston now moves a slime or honey block together with the blocks that block holds, and
  a sticky piston pulls the same group back. Every sticky block on the moved run takes the
  runs that hold on to its sides with it, so a slime block carries a machine and a chain of
  two slime blocks comes back as one piece. Slime and honey never hold each other, and a
  block that cannot move - the ground under a slime block, for one - stops the whole group,
  as the game's own resolver does. Until now a sticky piston pulled exactly one block back
  and a pushed slime block left every neighbour behind.
- A wooden button holds its signal for thirty ticks and a stone one for twenty, as the
  game's own button registration says. Every button used to release after twenty ticks, so
  a wooden button cut a pulse short by ten ticks and a door or a piston timed from it moved
  early. The hold comes from the `minecraft:wooden_buttons` block tag in the data, and a
  button the tag does not name keeps the twenty-tick hold.
- A block that a torch, lever or diode strongly powers now hands that power to what
  touches it, so the classic contraptions work: a torch under a stone block lights the
  lamp beside the block, and dust beside that block takes the full fifteen instead of
  staying dark. Before this, a mechanism only saw the sources that touched it directly,
  so a circuit that powered a block and read it from the side did nothing. A block that
  only has dust running into it stays weak, as the game's own distinction says, so dust
  still does not jump a block that is merely dust-powered.
- The WebAssembly side builds again: the host split had left `guest_abi.cpp` holding a second
  copy of its own helpers along with the constants the header already declares, and the
  `windows.h` include the `HMODULE` cast needs was missing, so a build with `TERILA_WASMTIME_DIR`
  set failed before a plugin could ever be linked. The store count is a function the reporter
  can reach instead of a file-local counter, the little-endian writers are declared once and
  defined once, and the resolved C API table is inline
- Every MSVC target compiles with `/bigobj`: without optimization a translation unit keeps a
  section per function and writes more of them than an object file holds by default, so the
  terrain generator test, the chunk pipeline and the worldgen dump stopped a Debug build with
  C1128 before the tests could run. The flag is set once where the whole build can see it, not
  in a preset, because a runner configures with a plain `cmake -B build`
- The despawn test keeps its target inside the world: the zombie's player stood 200 blocks
  away, past the 128 block despawn radius, so the mob left on the first tick and the test read
  a goal from a list that no longer held one. The player now stands beyond the zombie's follow
  range and inside the radius, which is what the test meant to show
- The CLA check no longer sits out a signature it was given: the step matched the comment
  sentence exactly, so a contributor who wrote it inside a longer comment was recorded
  nowhere and nothing said why. The trigger now looks for the sentence, re-checks a pull
  request that is reopened, un-drafted or edited, and the signature commit message dropped
  `$pullRequestNo`, which the action never substitutes
- The region store says so where it deliberately ignores a checked result: a close-time
  flush, the rollback that clears a slot after a failed write and the advisory directory
  flush now discard their value explicitly, so the Windows build stops warning about them
- The build defines `_WIN32_WINNT` once instead of letting MSVC assume a target version
  whenever a translation unit pulls in the Windows headers
- Advancements: the icon's component patch travels as an added and a removed count, so the
  update packet no longer lands a byte short and the client stops dropping the connection
  while it decodes the tree
- The ore pass kept its biome cells in a table on the generating thread but keyed a slot by
  XORing the world id with the cell's height, so one world at one height and the next world
  nine cells higher could answer the same entry. A generator then read another world's
  biome and grew its veins under the wrong gate, and two generators of one seed produced
  different chunks once earlier tests had filled that table. A slot now compares the world
  and the three cell coordinates it holds

### Added

- Advancements: the pack's tree reaches every client at login with the display each one
  carries, a finished criterion is kept with the moment it was met and only the advancement
  that moved is sent again, and a pickup, a craft or a smelt finishes the criteria its items
  match. The client's own copy of what it finished or opened is remembered, so a resumed
  player keeps both
- `/advancement grant|revoke <targets> everything|only|from|until|through [advancement]
  [criterion]`: everything walks the whole pack, only names one advancement or one criterion
  of it, from walks what grew out of the named one, until walks the chain above it and through
  takes both ends of that line. The advancement ids and the criteria are offered to the
  client while it types
- Redstone: wire carries a strength of 0..15 and loses one level per block, levers, buttons
  and torches feed it and a block of redstone powers it directly. A torch inverts the block
  it hangs on, a repeater holds its signal for two to eight ticks and locks from the side,
  a comparator compares or subtracts its back and side inputs, and lamps, doors, trapdoors
  and fence gates follow the power they receive. Clicking a lever, button or diode works it,
  the components and their states come from the block registry, and every change reaches
  the clients and is saved with its column

### Fixed

- `/advancement` completes its two names: the argument now tells the client to ask the
  server for its words, and the server answers with the ids the pack holds, narrowed to
  what was typed, then with the criteria of the id already named, so the list no longer
  comes back empty whatever is typed into it
- The protocol test binary compiles and links the advancement tree its command tests
  walk, so the build no longer stops on the missing symbols before a test can run
- The plugin host's printable answers and the operator's stop list are modules of their own:
  `plugin_report` turns one loaded package into the lines `/plugins` and `/plugins info` show,
  and `plugin_state` owns the stops file — reading it, adding and removing ids, and writing it
  through a temporary file — so `plugin_host.cpp` is left with admitting, releasing and calling
  packages instead of holding their wording and their file format too

### Performance

- Overworld chunk generation is about a third faster on streamed chunks and about a fifth
  faster on far chunks: `worldgen_bench`, seed 1337, 64 chunks in an 8 by 8 square drops
  from 207.96 to 136.55 ms per chunk, and 32 far chunks drop from 273.96 to 215.98 ms per
  chunk. The decoration pass now reads the nine terrain chunks around a chunk through direct
  block pointers, reuses its scratch lists and region table between calls, caches the
  block-resolution biome names, and skips features whose biome list has no overworld biome
  before their placement modifiers run. Neighbour terrain built ahead of time is reused as
  the chunk's own base when no structure beard changes the density field, and the terrain
  cache keeps its slots in least-recently-used order. `worldgen_tests` passes all 109 cases.

## [v0.26.0] — 2026-11-30

### Added

- Boats: a boat item places its own hull at the point it was aimed at, keeping the yaw the
  player faced, and a hand click on that hull seats him in it. The client steers the hull it
  sits in and reports where it got to, the server refuses a step no tick explains, the shift
  key climbs back out beside the boat, and blows add up until the hull gives way and leaves
  its item behind. A hull dropped into water is put down on the surface and stays there; an
  empty one sinks only when it is pushed under and left there
- A bottle o' enchanting: using one throws it from the eye with the game's own
  spread, it falls under its own gravity and shatters on the first surface or player
  it reaches, drawing the splash and the glass for everyone nearby. The break leaves
  an orb worth three points plus two rolls of zero to four, which drifts, then flies
  into the nearest player within eight blocks and adds its points to the bar
- `/xp add|set|query <targets> ... [points|levels]`: a player's experience, kept as the
  total points and the level they add up to, with the bar derived from the two and sent
  to the client after every change; `add` moves a negative amount the other way and
  nothing goes below zero
- `/execute if|unless <entity|dimension|block> ...`: a test that decides whether the rest of
  the chain runs, naming a selector, a dimension or one block at a position. A block
  written without properties matches every variant of it, `execute in` sets the dimension
  the test reads, and a test this build cannot run is reported instead of silently passing
- `/setidletimeout <minutes>`: one shared timeout drops a player who stops sending play
  packets, with keep-alive replies and the client's empty tick marker left out of the
  clock; zero disables the check, and every new value is printed back as vanilla prints it
- `/save-all [flush]`: every joined player's connection writes the columns its dimension
  edited in memory and then everything still queued, and the region metadata of each
  dimension is flushed once afterwards. The write is complete when the command returns, so
  the `flush` spelling asks for nothing extra; it stays because that is what a player types
- A contributor license agreement for pull requests: `.github/workflows/cla.yml` asks the
  authors to sign `CLA.md`, records the signature in `signatures/version1/cla.json` and
  reports the result as a pull request status
- `/setblock ... destroy` and `/fill ... destroy` break the block they replace through
  the same drop path a player's pick uses, so the item lands on the ground instead of
  vanishing
- `/clone <begin> <end> <destination> [replace|masked|filtered <block>]
  [force|move|normal]`: the game's 32768-block ceiling, a copy that overlaps its own
  source refused unless forced, `move` emptying the source, and `masked`/`filtered`
  choosing which source cells are copied
- `/spawnpoint [<targets>] [<pos>] [<rotation>]` and `/setworldspawn [<pos>]
  [<rotation>]`: a point and facing are kept by the connection that owns the player, and
  the world point is one shared value every joining player reads
- A joining player now starts at the world point when a command set one, and dies back
  into their own spawn instead of the surface above the world column
- `/clear [<targets>] [<item>] [<max_count>]`: empties matching stacks in the inventory
  the owning connection holds, counting what left and stopping at `max_count`
- `/stop`: closes every connection so their queued edits still flush, then ends the tick
  loop and the process
- `/weather <clear|rain|thunder> [<duration>]`: a shared rain/thunder state with a tick
  duration that clears itself, synced to every client with the sky game events and to a
  joining player with the state it walked into
- `/kick <targets> [<reason>]`: the client receives the reason in a disconnect packet and
  the socket closes once it has been written
- A refused login is answered instead of parked: a hello with a name the protocol will not
  take, or a connection that never finishes logging in, gets a disconnect packet with the
  reason and is closed, so the client is never left waiting on a server that stopped
  talking to it

### Changed

- Structures are placed by a type per file under `world/worldgen/structures/types/` (a
  ruined portal, a shipwreck, a jigsaw structure) instead of one block of code shared by
  all of them, and every structure goes through one writer, so the beard and the cells of
  a wreck and of a village cannot drift apart. A jigsaw piece is also laid down turned to
  face the jigsaw it joins, which is how a house that does not already face a street still
  meets it. Every type answers with one plan and the writer reads it whole, the placement,
  biome and tag data is parsed once instead of per structure kind, and the old single
  template writer and its beard that only the tests still called are gone

### Fixed

- Jigsaw structures now start at the height their data names instead of on the ground
  under their site. A trial chamber draws from the same -40 to -20 range the game uses and
  stays under the surface, where before the range was read as no height at all and the
  chambers were built on the grass the player walks on. A structure that projects its
  start onto the heightmap adds the ground to its own height, so a trail ruin is buried the
  fifteen blocks below the surface its data asks for rather than standing on it, and a
  village still stands on the surface. The terrain adaptation is read too: an encapsulated
  structure gets the rock above its roof back instead of leaving it open to the first cave
- A boat aimed at water started part way down the water cell, so its deck was already
  under the surface, it counted as submerged and slowly sank to the bottom instead of
  staying on the water. A hull now starts on the water surface the aim stopped at, which
  is what the game's own ray gives it
- `/stop` no longer leaves the connections to be torn down by the io context: every
  socket is closed and the completions already queued are run before the loop ends,
  which removes the access violation on the way out. The close is also what flushes
  the edits of a player whose socket still had a write in flight, so a stop no longer
  drops the last blocks that player changed
- `/execute` is no longer offered to the client as one `arguments` placeholder: its
  modifiers are spelled out in the command tree, so typing it suggests `run`, `as`, `at`,
  `in`, `positioned`, `rotated` and `align` while the server still reads the chain itself
- The commands packet no longer throws the client out on join: a `brigadier:double`
  argument (`/damage`'s amount) now spells its bounds as doubles, so the argument
  properties keep their width and the payload ends where the client expects it
- The server reads `ServerboundPlayerAbilities` instead of ignoring it, so a creative or
  spectator player whose client toggles flight is not answered with a stale state
- An abilities packet is sent only when that belief actually changes. It also overwrites
  the flying speed the player picked, so answering every toggle used to reset a
  spectator's scroll-wheel speed to the default before they could feel it
- Spectator players are told `flying`, `mayfly` and `invulnerable`; a game mode that
  cannot fly is answered with the truth rather than the claim

## [v0.25.0] — 2026-11-27

### Added

- `/kill [<targets>]`, `/seed`, `/list`, `/version`, `/help [<command>]` with its `/?`
  spelling, `/say <message>`, `/me <action>`, `/setblock <pos> <block>
  [replace|keep]`, `/fill <from> <to> <block> [replace|keep|outline|hollow]`,
  `/difficulty [peaceful|easy|normal|hard]`, `/defaultgamemode <gamemode>` and
  `/damage <target> <amount> [<damageType>]`
- `@e` names every entity the source can see: a connection hands the command layer its
  live mobs next to the player list, so `/kill @e` and `/damage` reach a zombie
- `/kill` is not a damage hit: it reaches a creative player as well, through the owning
  connection's own death path, while `/damage` keeps armour and game mode in the way
- A block argument reading `<id>` or `<id>[<property>=<value>,...]`: the property list is
  matched against the block's own variant table, and a state no variant carries is
  refused before anything is written
- A `minecraft:message` argument beside the generic greedy string, so chat commands carry
  the parser the client expects; the wire tree no longer writes a reading mode for a
  parser that has no such property
- `/help` is generated from the registry itself: the top-level names, and the executable
  forms of one command written as `/give <item> <count>`
- `/fill` holds the game's own 32768-block ceiling, and `outline`/`hollow` decide per cell
  whether it is shell, interior or untouched
- A command that edits the world goes through one path: the state lands in the shared
  overlay, the falling and fluid simulations are told about the cell, the column is
  queued for saving and every client holding it receives the block update
- The world difficulty and the default game mode are one shared value the server loop
  reads: `/difficulty` changes what the spawner and the mobs tick see and broadcasts
  `change_difficulty` to every client, `/defaultgamemode` changes the mode a joining
  player starts in
- A naturally spawned monster wears the armour its chunk's threat level earned: the
  difficulty's special multiplier decides the chance, the tier and whether only some slots
  are filled, and the per-slot defence points are summed into the one armour scalar the
  damage path already reads
- `WorldClock::moon_phase()` and `moon_brightness()`: the eight phases counted from a full
  moon, and the brightness the monster rule reads in place of the old darkening stand-in

### Changed

- The natural spawner counts monster groups from the world's threat level: peaceful
  spawns none, and any other level earns `ceil(3 * share)` groups while the peaceful
  categories keep their own count
- The first population of a world follows the same share, so a fresh normal world starts
  with the monsters it earned instead of a fixed percentage
- `spawn_at` takes the threat level of the chunk the mob is born in, which is what the
  population's own placement passes in

## [v0.24.0] — 2026-11-24

### Added

- The plugin API's first slice: `plugins/` is scanned at start, and a folder counts as a
  plugin only when it carries both `plugin.json` and `permissions.json`. Ids, capability
  names and the module path are validated, and the folder must be named after the id
- A plugin runs only when the operator's own `config/plugin-grants/<id>.json` grants some of
  what it asked for. What it holds is `requested ∩ granted`, never the request, and a
  package can never grant itself anything
- The WebAssembly runtime is found by name at run time, like the OpenCL device, so the server
  builds and starts without one; a build without the Wasmtime C API header still enforces the
  gate and says in the log why nothing was loaded. Every refusal is one line under the new
  PLUGIN scope
- The first host function of ABI version 1: `terila.log_write` is linked only when the
  plugin actually holds `log.write`, so a module that imports more than it was granted fails
  to instantiate and the refusal names the missing import. Text is copied out of guest memory
  with a size and range check, folded to one line, and logged under the plugin's id
- The grant's `limits` are read: `fuel_per_call` (default 200000) bounds every call into a
  plugin, and `events_per_second` (default 100) throttles `log.write`, which drops the extra
  lines and hands the guest the documented `-2`. A grant without `limits` gets the defaults,
  and a value outside the ceiling is a refusal, not a silent clamp
- A module the runtime cannot compile now reports the runtime's own reason (opcode and
  offset) instead of only "not valid WebAssembly".
- `player.read` adds `terila.player_count()` and
  `terila.player_read(pointer, capacity, index)`: the host writes one fixed 64-byte record
  (entity id, 32-byte NUL-padded name, dimension, x, y, z) into the guest's own memory and
  answers with its size. A bad index is -1, a capacity below one record is -4, a range
  outside guest memory is -5. The server supplies the list through `set_player_source`, in
  ascending entity id order, so an index stays valid across joins and leaves.
- The second host function, `terila.chat_send(pointer, length, target)`, linked only for
  `chat.send`: target 0 reaches every joined player and a positive id reaches one of them,
  through the server's own system-chat packet. A target that names no online player is a bad
  argument (-1), not a delivery, and a call with no sink answers "unavailable" (-3) instead
  of failing. Both host functions draw from the plugin's one `events_per_second` budget
- Trap policy: a trapping call is dropped and counted, and after 32 traps the instance is
  released and the plugin is listed as disabled with the reason, so a broken plugin cannot
  keep failing on every event for the rest of the run
- `plugin_tests` covers the gate without a runtime: unknown capabilities, duplicate requests,
  module paths that escape the package, missing grants, and folder/id mismatch. With a
  runtime present it also drives real modules: an accepted `on_load`, a refused one that
  leaves no store or reachable instance, and the `log.write` import on both sides of the gate
- `configs/terila.config` carries `[worldgen] backend=cpu|gpu|auto` (cpu unless it is
  changed): the density field of every chunk can be evaluated on an OpenCL device
- The chunk grid and a single block read blend the eight corners of a density cell through
  one shared function, so the interpolation cannot drift between the streamed chunk and the
  block an edit reads
- The device path walks the same density graph as the chunk workers, node by node, on an
  explicit stack, and every pool, template and noise table travels to the device as plain
  arrays. A graph with a node the kernel does not carry keeps the CPU path
- The device is opened through the system OpenCL loader at runtime, so no build dependency
  and no SDK are needed; a machine without a device that computes in doubles keeps the CPU
  field, and `backend=gpu` says why in the log
- Round-trip tests build every branch of the tree and whole chunks on both sides and compare
  them: the density values must match bit for bit, and so must the block array of a chunk
- `backend=auto` is a measurement instead of a guess: the first generator samples one chunk
  of field through both paths and the faster side keeps the work for the rest of the process
- The device binds its buffers once per graph instead of once per chunk, hands its tables
  back when the last generator that holds them goes away, and parks itself after a batch it
  cannot complete instead of retrying every chunk
- Caves and canyons are carved by each biome's own carvers instead of being left to the
  density field: a carver runs on the chunk the data assigns it, with its own range, chance
  and mask, so tunnels and ravines open where the preset says
- The preset's aquifer fills them: a cell asks for the fluid at its own position, so a deep
  cave holds lava below the lava level and a cave or a sea that reaches the water table holds
  water, from the height the preset names instead of a fixed sea level
- A biome's vegetation is read from its placed features instead of a hand-written table: the
  count, rarity, noise threshold and patch modifiers of the chain are folded into how many
  plants and trees a chunk grows, and the species list is the biome's own selector, so a
  forest mixes birch into oak and a taiga stands in spruce
- The ground cover and the flowers follow the data's block state providers: a named provider
  is followed through its registry entry, a weighted list keeps its weights, and the noise,
  noise-threshold and dual-noise forms are sampled at the block, so a plains rolls its
  one-in-three poppy and a meadow drifts between its flowers and its grass
- Sugar cane grows on the banks next to open water, and seagrass and kelp cover the floor of
  the sea, each from the column's own hash so a streamed chunk and a single block read agree
  about it

### Changed

- A player who disconnects stops the chunk jobs still queued for him instead of leaving the
  workers generating a whole view distance nobody will stream, so the next player's columns
  no longer wait behind the queue of the player who left
- Measured on an RTX 3050 Ti: one chunk's density field takes 2.35 ms on the device against
  roughly 28 ms on a worker, which makes a chunk 85.0 → 59.4 ms with one generator and
  24.6 → 18.1 ms with eight (`TERILA_BENCH=1 chunk_tests --gtest_filter='TerrainGeneratorGpuBench.*'`)
- The benchmark also times sixteen chunks in a single dispatch: 3.8 ms/chunk one after
  another against 0.4 ms/chunk together, so the device's per-dispatch cost is most of what
  a single chunk pays. Batching the chunk workers' requests was measured and does not pay
  at eight workers, where the device is busy about an eighth of the time

### Fixed

- A chunk worker that generates two dimensions no longer answers one of them with the
  other's interpolated lattice points: the per-thread lattice cache is cleared when the
  world it was filled for changes
- `worldgen_dump` links again: the parity tool needs the device backend unit as well, which
  the Linux build of the tool was missing
- The shared world generator no longer holds the connection that happened to initialise a
  dimension: the block, biome and template-state resolvers it keeps for its chunk workers
  now capture the block registry instead of the connection, so a player logging out while
  those workers are placing structures no longer leaves them reading a destroyed object
- The device binds the kernel arguments whenever the density graph changes, so an overworld
  and a nether generator alternating on the same kernel no longer evaluate one dimension's
  field with the other's tables, and the device object is never destroyed while a plan can
  still hand its tables back
- A joining player receives the chunks around the spawn instead of an empty world: the
  template pools, templates, processor lists and jigsaw candidate lists that generation
  fills in are now shared between the chunk workers safely, so a worker no longer stops
  while another one was writing the same cache
- A chunk stream that dies because one of its chunks failed is logged and the batch is
  closed instead of leaving the client waiting on a batch that never finishes
- A column's surface height comes from the same field its chunk is painted from, so a single
  block read and the streamed chunk no longer disagree about where the ground is

## [v0.23.0] — 2026-11-22

### Added

- The overworld, the nether and the end each keep their own generator, chunk cache and
  region files, so a column saved in one dimension is never served in another
- `execute in <dimension> run tp` moves a player between the dimensions, streaming the new
  world and sending a respawn packet with that dimension's type, name and sea level
- Flint and steel and the fire charge open an obsidian frame into a nether portal: the
  opening is 2..21 blocks wide and 3..21 tall, and lighting any cell inside it fills the
  opening with portal blocks of the right axis
- A frame that is not complete leaves a fire on the block that was used, like the item
  does in the open
- The login and respawn packets carry the dimension type the client was handed during
  configuration, instead of always claiming the overworld
- `configs/terila.config` holds the runtime resource limits: the memory ceiling, the memory
  kept free for the machine, and the floor and ceiling of the chunk worker pool. The
  directory and the file are created on the first start and an existing file is never
  rewritten
- The chunk generation pool takes its worker count from that config, and each dimension's
  chunk cache is sized from its memory budget instead of a fixed 96 columns

### Changed

- The block overlay is keyed by dimension: the nether and the overworld share their x/z, so
  a single table put one world's edit on top of the other's column
- The light engine drains its flood fill from a flat queue it reads forward instead of a
  deque it pops, which takes about a fifth of the chunk's lighting time off the generator
- A connection writes the first few packets waiting in its queue as one gathered write
  instead of one write per packet
- Players only see each other inside one dimension, both as entities and through selectors

### Fixed

- A village, outpost or any other assembled structure sits on the ground under its own
  pieces instead of on one height taken at its centre, and the gap a piece leaves over a
  slope is filled, so no building hangs in the air
- A ruined portal, a shipwreck or any other single-template structure fills the gap under
  its lowest layer on a slope, so it no longer hangs over the drop
- A `rollable` jigsaw joint is joined like an aligned one, so the pieces a village hangs
  under its meeting point (the well, its villagers, its cats) are placed instead of dropped
- A whole template is laid down with one of the four quarter turns picked from its site, so
  a wreck or a portal is not always built the same way round; the stairs and rails of the
  turned template turn with it
- A village, outpost or city grows as deep as the structure's `size` and no farther from
  its centre than `max_distance_from_center`, both read from the structure data instead of
  a fixed cap
- A jigsaw piece is laid down with the quarter turn that faces the piece it joins, and its
  stairs, doors, pillars and signs are turned with it, so a house joins a street whichever
  way the street runs
- A jigsaw connection reads its orientation from the right offset of the block state, so a
  piece must actually face the connection instead of being accepted whatever way it faced
- A connection that drew a piece which does not fit tries the rest of the pool before it is
  given up, instead of dropping the street
- Respawn after a death returns the player to the dimension and spawn they died in
- A save queued before a dimension change is written to the region files of the dimension
  it was generated in, not to the new one's
- A chunk batch left in flight by a dimension change is dropped instead of streaming the
  old world's columns over the new one
- Terrain stopped streaming partway through the view distance: a stream that had already
  taken its batch out of the queue was only resumed when the queue was non-empty, so the
  last chunks of a login were never sent and the client stayed on "Loading terrain"
- The stream is also pumped by the server tick, so a batch waiting on a worker while the
  socket is quiet still finishes instead of waiting for a write that never comes
- A column queued for saving in one dimension is no longer handed to a player asking for
  the same coordinate in another
- The block and biome ids and the generator are resolved once per dimension instead of
  once per streamed chunk
- A finished chunk task wakes its stream on the io thread at once instead of the stream
  polling its future once a tick, which alone tripled the streamed chunk rate
- The natural spawner runs ten times a second and stays out of the way while a player is
  still receiving the initial view distance, so join time is not spent on mob sampling
- A connection disables Nagle, which was holding packets back for the peer's delayed ack
- The listener no longer sets `SO_REUSEADDR` on Windows, where it let a second server bind
  the same port and answer alongside the first
- The chunk pool's default ceiling is sixteen workers, so a machine with more than a few
  cores generates its view distance in parallel
- A dimension change and a death respawn now send the game event that starts chunk loading;
  without it the client stayed on "Loading terrain" for its full thirty second timeout even
  though the new world was already streaming

## [v0.22.0] — 2026-11-21

### Added

- Jigsaw structures: template pools (`template_pools.json`) and jigsaw block entities are
  read from the vanilla dump, and pieces are joined by name/orientation into a whole
  structure, capped like the game's `size` field
- Pillager outposts, all five village types and ancient cities are built from their pools,
  next to the single-template ruined portals and shipwrecks
- Processor lists: block rot, rule replacements and protected blocks weather a piece
  (cracked stone brick, mossy cobble, missing blocks) before it is written
- Structures stay inside the biomes their tag names, and shipwrecks land on the sea floor
  or the shore
- Templates carry the exact block states their palette names, not just the default state
- Jigsaw and processor test suites
- Nether and End dimensions: dimension types and their noise settings are read from the dump,
  so each dimension builds with its own height, sea level, fluid and skylight
- The nether floods everything under its lava sea, not only the columns below the sea level
- Nether and End biomes are resolved from their own parameter sets, the End from its island
  noise around the central island

### Fixed

- Template caches are keyed by the mounted input root, so a test that points the store at a
  different directory no longer poisons the real template table
- The structure palette resolver is captured by value instead of a reference to a caller
  frame that is gone by generation time

## [v0.21.0] — 2026-11-21

### Added

- Structure templates load from the vanilla dump, with their palettes resolved to states
- Structure sites are placed on the spread grid and each template is written per chunk
- Ruined portals built from their templates
- The deep filler gets vanilla stone blobs, and stone fades into deepslate above y zero
- Parity is measured over an area of chunks with the status tool

### Changed

- Generator split into density, surface and stage headers

### Fixed

- Placed light sources emit light again, and halo cells stay shared

## [v0.20.0] — 2026-11-20

### Added

- Mobs spawn on a chunk cycle, and the world carries a difficulty level
- Mob AI covers more of the vanilla goal registrations

### Changed

- Mobs are looked up by id instead of scanning the whole list
- A mob's attack fallback and undead flag are derived at spawn
- The spawn area and biome scan are no longer rebuilt every tick
- The light halo's sky tops are built once per chunk instead of per column
- Streamed chunks are no longer relit and rewritten

### Fixed

- `wait()` continues from the child that suspended, and the coroutine that actually
  suspended is resumed
- Idle despawn timers reset when a player comes close
- The per-chunk difficulty time no longer grows without bound

## [v0.19.0] — 2026-11-20

### Added

- Command system rebuilt on a registry, with `/tp`, `/summon`, `/msg` and `/gamemode`

## [v0.18.2] — 2026-11-19

### Added

- Vanilla parity harness

### Fixed

- The sea level water surface matches vanilla

### Testing

- Terrain generator tests skip when the extracted input data is missing

## [v0.18.1] — 2026-11-19

### Changed

- Command handling moved to `src/commands`, with shared selectors and `/time` in the tree

## [v0.18.0] — 2026-11-19

### Added

- Water and lava flow, with buckets and fluid mixing

## [v0.17.0] — 2026-11-19

### Added

- Terrain driven by the game's noise, climate and material data
- Sand, gravel and concrete powder fall like vanilla
- LZ4 compression in region files
- Roadmap, security policy and public release documentation

### Fixed

- `ChunkStore` is thread-safe with shared ownership and a cache mutex
- Version macros, table fields and protocol checks documented

## [v0.16.0] — 2026-11-17

### Added

- Mob AI driven by the game's data, with player health, death, respawn and a day cycle
- `/execute` runs a command as another player
- Light engine caches halo block samples

### Fixed

- Regions stay sparse on Windows (`SetEndOfFile` replaces `_chsize_s`)
- A world keeps the seed it was created with
- Edited chunks keep their lighting, so dug blocks are no longer black

### Testing

- TRF region read and write benchmark

## [v0.15.1] — 2026-11-17

### Fixed

- Edits, dropped items and block placements stay in sync with the client

## [v0.15.0] — 2026-11-16

### Added

- Block breaking takes the data-driven hardness and tool into account

### Fixed

- Every world carries its own identity; region seals stay verifiable

## [v0.14.3] — 2026-11-16

### Added

- Minecraft protocol chosen at build time, differences behind feature flags

### Changed

- Generated chunks are shared instead of copied on the packet path

## [v0.14.2] — 2026-11-16

### Fixed

- `/give` accepts a target selector before the item

## [v0.14.1] — 2026-11-16

### Changed

- NBT tree layer renamed to `nbt`, chunks stream via coroutines

## [v0.14.0] — 2026-11-15

### Changed

- Unified `TagValue` tree replaces the old `NbtValue` system

## [v0.13.1] — 2026-11-15

### Added

- Players identified by their real account, skins sent to clients
- Items given by SNBT component

### Fixed

- Chunks lit like vanilla

## [v0.13.0] — 2026-11-15

### Added

- Command tree sent to the client
- Fresh install no longer dropped

## [v0.12.4] — 2026-11-14

### Fixed

- System chat uses Classic NBT for network NBT

## [v0.12.3] — 2026-11-14

### Changed

- All NBT callers migrated to `Writer`; inline helpers removed

## [v0.12.2] — 2026-11-14

### Added

- Network and Classic NBT reader and writer

## [v0.12.1] — 2026-11-14

### Fixed

- Chunk decoder unbounded allocation and SIGFPE
- Fuzz regression corpus and sanitizer presets added

## [v0.12.0] — 2026-11-14

### Fixed

- Spawn on land near sea level
- Mobs stand on the terrain

## [v0.11.0] — 2026-11-14

### Added

- Data component item stacks
- Slash commands
- Selectable world type
- Real terrain with biomes generated from a world seed
- Crafting table and furnace menus with recipes

## [v0.10.1] — 2026-11-13

### Added

- Collected drops go to the player inventory
- Every gamemode supported
- Broken blocks drop as items, picked up with the mouse

## [v0.10.0] — 2026-11-13

### Added

- Terila Region Format: worlds persist in `.trf` region files
- Players see each other; player count is real

### Fixed

- CRC32C intrinsics compiled for the `sse4.2` target

## [v0.9.0] — 2026-11-12

### Added

- Players hit mobs
- Every living mob type spawns with AI

### Fixed

- Serverbound configuration ids resolved; connection closes on write failures

## [v0.8.0] — 2026-11-11

### Added

- Wandering mobs spawn and their movement streams to clients

## [v0.7.0] — 2026-11-11

### Added

- Chunks stream around the player by view distance

## [v0.6.0] and earlier

Not yet documented. See `git log` for the history.
