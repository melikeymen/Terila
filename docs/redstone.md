# Redstone — audit, parity plan and performance design

Scope: `src/world/redstone.hpp` (commit `f8c6063`), its wiring in `src/main.cpp`
and `src/network/connection*.cpp`, and `tests/world/redstone_test.cpp`.
Vanilla reference: the redstone behaviour of Minecraft 26.4
(`net.minecraft.world.level.redstone.*`, `block.RedStoneWireBlock`,
`block.piston.*`, `block.ObserverBlock`, `level.block.Blocks`).

## Module layout

`src/world/redstone.hpp` is the single entry point and includes the engine from
`src/world/redstone/`:

- `types.hpp` — directions, entity positions, variants and the state pairing tables.
- `tables.hpp` — builders that turn registry variants into `RedstoneStates`.
- `state_index.hpp` — the flattened state lookup tables (`StateIndex`), built once per
  `set_states` and shared by the engine and the piston resolver.
- `scheduler.hpp` — the due-tick ring queue (`RedstoneScheduler`), with far-job draining.
- `piston.hpp` — the push and pull group resolver (`PistonResolver`).
- `engine.hpp` — the `Redstone` simulation that ties the modules together.

The engine also exposes a comparator analog source hook (`set_analog_source`) for
containers whose storage lives outside the simulation, and tick counters through
`stats()` and `reset_stats()`.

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
| 4 | Piston push rules | **Expanded in `feat/redstone-coverage`.** Loose redstone parts (torches, wire, buttons, levers, pressure plates, tripwire and hooks) are marked `popped`: a piston breaks them at the start of a run or ahead of it, while a sticky side branch ignores them. Blocks with a block entity (`has_block_entity` in the block data) never move, a retracted piston can be pushed and an extended one holds, and an immovable cell beside a slime block is ignored instead of stopping the whole push. The `immovable` name list still stands for the rest of the game's rules. | Vanilla decides via `PushReaction` (`PUSH_PULL`/`PUSH`/`POPPED`/`IMMOVEABLE`/`IGNORE_ENTITY`) plus `PistonStructureResolver` rules: popped blocks break only when moving into them and never on a side branch, block entities never move, extended pistons block and retracted ones move. | Mostly resolved — `PUSH`-only reaction and bed-style special cases remain open |
| 5 | Button duration | **Fixed in `fix/button-hold`.** A wooden button holds 30 ticks by the `minecraft:wooden_buttons` tag, a stone one 20. | Stone/wood/polished variants differ (wood ≈ 30? verify per material in `AbstractBlockSetButtonBlock`/`ButtonBlock`). | Low |
| 6 | Torch delay | **Fixed in `fix/torch-timing`.** The two ticks now count from the block change that woke the torch, not from the tick that evaluates it: the change time travels with the queued job in `changed_at_`. A repeater that writes mid-tick used to shorten the answer to one tick. **Burnout added in `feat/redstone-burnout`:** eight off-flips inside sixty ticks hold the torch dark for a hundred and sixty ticks, and it relights as soon as the signal is gone after that wait. | `RedStoneTorchBlock.neighborChanged` calls `scheduleTick(pos, this, 2)`, so the lit state flips two game ticks after the neighbour update; a fast clock beyond eight toggles in sixty ticks schedules the 160 tick restart instead of lighting at once. | Resolved |
| 7 | Lamp off delay | `kLampDelay = 4`. | Verify (`RedstoneLampBlock` scheduled tick). | Low |
| 8 | Comparator inputs | **Expanded in `feat/redstone-coverage`.** `input_signal` reads wire, sources, strong power, the analog source callback for stored containers, and a state-driven analog table built from the block data: composter and cauldron levels, cake bites and a lit copper bulb. A comparator whose nonzero output level changes between two levels now wakes its neighbours so downstream dust gets the new strength. | Vanilla comparator reads **containers**, item frames, and `hasAnalogOutputSignal` blocks; the server still needs its own analog callback over its storage for chests, furnaces, jukeboxes and lecterns. | Medium — callback still unwired in the server |
| 9 | Observer semantics | **Fixed in `fix/observer-placement`.** The memory in `observer_seen_` is seeded when the observer arrives and re-seeded when its facing changes, so a block placed in the same tick as the observer still counts as a change. Placement now follows the game: `placed_state` faces the observer along the player's look direction, pitch included, instead of keeping the item's default state that a neighbour update then showed turned the wrong way. **Strong power added in `feat/redstone-strong-power`:** a powered observer strongly powers the block behind it (`ObserverBlock.getDirectSignal`), so dust on that block and a mechanism touching it read the pulse. | Observer triggers on *block updates*, which include some same-state changes (e.g. certain property-neutral updates are rare, but also fires when the watched block is updated by pistons moving *through*). Also: observer output is a fixed 2-tick pulse; retrigger extends — terila matches. Missed case: observer should also pulse when the watched cell changes **chunk residency** or is replaced by an equal-state different block (bed→bed same id? edge). Mostly OK; document. | Low |
| 10 | Wire connection rules | **Connection rule fixed in `fix/wire-connections`.** `wire_joins` follows vanilla `shouldRedstoneWireConnectTo`: wire always, repeater along its line, observer behind its face, the other sources anywhere, plain blocks never. **Shapes fixed in `fix/redstone-repeater-wire`:** all eighty one wire shapes are loaded, a placed dust starts as a cross, a lone dot stays a dot, a shape with no crossing pair fills its missing opposite sides, a climb up a solid block with dust on top becomes the `up` side, a wire only emits sideways along a drawn side and never upward, and power arrives from horizontal dust or from dust on a solid block beside it, never directly from dust above or below. A block change also wakes diagonal dust. **Still open:** survival/pop-off (needs per-face shape data, `input/blocks/shapes.json` is not loaded yet) and slabs/stairs/trapdoors per-face connection rules. | Vanilla `RedStoneWireBlock.getConnectionState`/`getConnectingSide`, `RedstoneWireEvaluator.getIncomingWireSignal`: dust does **not** connect to a plain block, has the `dot` state and forced pairs, and cannot exist on blocks it can't survive on (pop-off). | Low — survival still open |
| 11 | Update ordering | Single global queue, FIFO-ish. | Vanilla has the infamous locational/alternative update order (dust updates in a specific scan order). Deliberately **not** replicating is fine, but quasi-random-order bugs in player builds will differ. Document as known divergence. | Info |
| 12 | Dimensions | `simulates_here()` = Overworld only. | Nether has full redstone. | Low (design choice, document) |
| 13 | Persistence | All timers (`torch_timer_`, `pending_`, `observer_seen_`, `pulse_until_`, `button_timer_`, `lamp_timer_`) are memory-only. | Vanilla serialises scheduled ticks; a restart mid-pulse loses them. Terila's claim "no half-powered circuit" holds for steady state, but a repeater mid-delay or observer mid-pulse resets. Acceptable; document. Chunk-unload: queued cells in unloaded chunks fall back to `state_at_` (terrain) and may `world_->set` into unloaded space — **needs residency gating** (see B.4). | Medium |
| 14 | Entities | Pistons don't push mobs/items. | Vanilla pushes entities, pops items. | Deferred (needs entity physics) |
| 15 | Diode orientation | **Fixed in `fix/redstone-repeater-wire`.** The `facing` state is the input side as in vanilla `DiodeBlock`: a repeater or comparator reads its back input from the cell it faces, emits out of the opposite side, strongly powers the block in front of it, and a diode locks a neighbour only when its output faces that neighbour. Placement already stored the opposite of the player's look. | `DiodeBlock.getInputSignal` reads `pos.relative(FACING)`, `getSignal` answers when `FACING == direction`, `getAlternateSignal` checks the two sides. | Resolved |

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
4. **Tripwire hook + string** — **Done in `feat/redstone-modules`:** strings and hooks
   join the tables through `build_tripwire` and `build_tripwire_hook`. Two hooks less than
   forty two cells apart with strings between attach, attached strings take their lower
   shape, and a string with a body on it turns on from the tick's entity pass and checks
   again every ten ticks. A disarmed string still shows its press but never powers the
   hooks. A powered hook sends fifteen to all neighbours, strongly powers the block along
   its facing and plays the vanilla attach, click, detach and click-off sounds.
5. **Target block** — **Done in `feat/redstone-modules`:** `minecraft:target` joins through
   `build_plate_levels`, and `Redstone::hit_target` takes the hit face and local point and
   turns distance from the middle into a level 1..15. An arrow holds the level twenty ticks
   and anything else eight, a second hit while active leaves the level and timer alone,
   and the target powers dust, diodes and mechanisms for the window.
6. **Comparator container mode** — **state-driven half done in `feat/redstone-coverage`:** composter, cauldron, cake and copper bulb analog readings come from the block data table. Chests, furnaces, jukeboxes and lecterns still need the server's `set_analog_source` callback (see A.1.8).
6a. **Copper bulbs** — **Done in `feat/redstone-coverage`:** every `*copper_bulb` joins the tables; a rising signal flips `lit` and the next rise flips it back, the bulb keeps its light while unpowered, plays the vanilla turn-on and turn-off sounds, and a lit bulb answers a comparator with 15.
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
2. **`wire_connection_code()` allocates no `std::string` per wire update.** The
   four connection values are encoded as one base-three code and looked up in the fixed
   `faces[81][16]` table, so the hot path allocates nothing.
3. **Every table is an `unordered_map<int32_t,…>`.** **Resolved in
   `fix/redstone-repeater-wire`:** `kind_of`, the wire power and shape code, the five block
   flags (solid, replaceable, immovable, slime, honey), the toggle bits of every component,
   the repeater/comparator/observer facing, the lever and button attachment, the repeater
   delay and the weighted plate and daylight levels all read flat vectors built once in
   `set_states`. The maps remain only for cold write paths such as clicks and placement.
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
6. **`state_at` cost.** **Resolved in `fix/redstone-repeater-wire`:** the edit overlay
   is asked first and the terrain callback only runs on a miss, and a 1024-slot
   direct-mapped cache answers repeated reads of the same cells until a write, an
   external `block_changed`, a click or a new tick bumps the epoch. The tick queue also
   reuses its two scratch vectors instead of allocating per drain.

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

---

## E. Known divergence: update order

Vanilla redstone does **not** have a single global queue. `Level.updateNeighborsAt`
and the tick scheduler produce the infamous *locational* update order (the
alternative order can be enabled in vanilla's options and changes outcomes in
edge-case circuits). Wire updates propagate in a position-dependent scan order,
so two circuits that race — a repeater feeding dust that also feeds a comparator,
an observer pulse crossing a wire update, a piston moving a block mid-evaluation
— resolve differently depending on *where* they sit in the world.

Terila uses one global FIFO-ish queue (`RedstoneScheduler`, due-tick buckets).
Every queued cell is evaluated in the order its jobs come due, regardless of
position. This is deterministic — the same build always behaves the same way —
but it is a *different* deterministic order than vanilla's.

### Circuits where the difference is observable

- **Racing paths of different lengths.** Vanilla's locational order can let a
  "wrong-side" wire win a race that Terila resolves the other way, e.g. a pulse
  that should arrive via dust before a repeater tick vs. after it.
- **Observer vs. wire updates.** A block change notifies observers and wire
  neighbours in vanilla's fixed sub-order; Terila queues them as independent
  jobs, so an observer pulse and a wire propagation that overlap in vanilla can
  interleave differently here.
- **Piston moves during evaluation.** Vanilla resolves a push against the
  locational order of the cells it touches; Terila's resolver runs as one group
  job, so a piston crossing another circuit's update frontier settles at a
  different point in the tick.
- **Same-tick retriggers.** Edge cases where two signals reach a component in
  the same tick (torch burnout boundary, repeater lock release) depend on which
  notification is processed first; vanilla's order is positional, Terila's is
  queue order.

### Triage guidance

If a circuit "works in vanilla but not here" (or vice versa) and every
component's delay, strength and orientation check out, suspect update order
before suspecting a component bug. The practical workaround for player builds
is the same one vanilla players use for order-sensitive circuits: add explicit
delays (repeaters) so the intended winner does not depend on engine ordering.

Deliberately **not** replicating vanilla's locational order: it is expensive,
fragile across versions, and buys correctness only for circuits that already
depend on undocumented engine internals.
