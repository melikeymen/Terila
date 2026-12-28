# Worldgen — vanilla parity notes

Loose notes on what the worldgen actually does and where it stands against
vanilla 26.4. Not a plan and not maintained as a changelog — just the current
state of the feature coverage, written down once. `worldgen.md` holds the
design and the gap analysis; this file is the "what exists" side.

## 1. Lush cave patches and border features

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

## 2. Underwater vegetation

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

## 3. Multiface growth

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

## 4. Springs, blobs, scattered ore and glowstone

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

## 5. Monster rooms, underwater magma and vines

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

## 6. Lava lakes, forest rocks and blue ice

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

## 7. Speleothems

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

## 8. Icebergs and ice spikes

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

## 9. Freeze top layer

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

## 10. Deltas and every-layer counts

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

## 11. Huge fungi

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

## 12. Geodes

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

## 13. Huge mushrooms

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

## 14. Overlays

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

## 15. Sequences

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

## 16. Fossils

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

## 17. Sulfur pools

- A `minecraft:simple_block` sequence component resolves its `to_place` state and writes
  it at the anchor of its placement chain. The sulfur pool sequence uses it to put the wet
  potent sulfur block under the water after the lake carves the pool.
- The sulfur caves `minecraft:sulfur_pool` sequence runs its water lake first. The lake
  component carves the water body into the sulfur floor, wraps it in the sulfur barrier and
  reports whether it placed; then the single block component scans down for the solid block
  under the water to place the potent sulfur.

## 18. Structures (26.3)

- Structure sets are read from the 26.3 data: `random_spread` with its salt, spacing,
  separation, spread type, frequency and legacy frequency methods, exclusion zones, and the
  weighted set members. Sites use `setLargeFeatureWithSalt` for the default spread, the
  legacy pillager `sourceX >> 4` seed, salt 10387320 and `setLargeFeatureSeed`. A set draws
  its member with `setLargeFeatureSeed`; a member whose biomes reject the site hands the
  draw back, and a single-member set skips the draw.
- Jigsaw structures follow `JigsawPlacement` for 26.3: the start chunk corner is the start
  position, the start height is sampled from the same random the placer continues with,
  the start rotation and pool element are drawn in the game's order, `start_jigsaw_name`
  anchors the start, and the start piece sits `bottomY - (box.minY + groundLevelDelta)` with
  `groundLevelDelta` one. The bounding box is checked against the max distance from the
  center, pieces may attach inside the source piece or in the free area of the max box,
  and the `joinIsNotEmpty` deflated test keeps new pieces apart from earlier children, the
  source and the center. Source-local and context-local free areas are kept separately.
- Jigsaw joints use `sourceJigsawLocalY = sourcePos.y - sourceBox.minY` and the target
  template's local y; the shared ground offset is carried along rigid chains and reset to
  one when a terrain-matching piece takes over. The target box y comes from the source box
  plus the joint delta for a rigid chain, and from the world surface first free height for
  a terrain-matching piece. Piece junctions are passed to the beardifier with their
  vanilla source and delta values.
- `element_jigsaws` returns the element's jigsaws turned by the piece rotation and sorted
  by selection priority after the game's shuffle; the shuffled pool templates keep their
  own copies, and the empty pool element stops expansion. Beard boxes are invalid until a
  real box is added, so an element without cells does not collide at the origin.
- Terrain adaptation comes from the data (`none`, `bury`, `beard_thin`, `beard_box`,
  `encapsulate`) and runs through `Beardifier` in the density context: ground and air are
  buried or bearded around rigid pieces, and junctions smooth the seam between pieces.
  Portal and shipwreck pieces adapt none. A terrain-matching piece is laid column by
  column with `surface(x, z) + cell.y`; a rigid piece keeps `origin_y + local_y`. Air cells
  are skipped only where the element says `legacy_single`; structure void cells are always
  skipped. No filler blocks are written under a structure; the terrain adaptation shapes
  the ground before the chunk is filled.
- Ruined portals and shipwrecks use their vanilla start height, rotation, mirror and pivot;
  the portal scans for a fitting y and the wreck settles on the floor under the water or
  the beach. Piece positions and bounds use the game's mirror-then-rotation transform around
  the pivot.
- Block states follow the same mirror-then-rotation transform as the game. A state keeps
  its direction for facing blocks (doors, trapdoors, stairs, furnaces, chests, ladders),
  pillars, signs and banners (sixteenths of a turn), jigsaw and crafter orientations, stair
  corners, door hinges, rail shapes, and pane, iron bar, fence, wall, wire, vine and
  multiface connections. Mirroring swaps the matching sides (`left_right` flips z,
  `front_back` flips x) and turns that follow rotate the sides clockwise. The state table
  is built from the registry variants once and indexed by state id, mirror and quarter
  turn.
- The structure runner collects every structure that reaches a chunk before the density
  grid is sampled, sets the beardifier on the density context, samples the grid on the CPU
  while a beard is active, writes the pieces after fill and carving, then clears the
  beardifier and the cell cache. The cached plan of a runner is keyed to that runner
  instance, and cached jigsaw templates carry a fingerprint of the state resolver so two
  resolvers never share resolved states.

## 19. Template structures (26.3)

- Igloos, ocean ruins and swamp huts are read from `structures.json` and
  `structure_sets.json` instead of being listed in code. The catalog carries their type,
  placement set, biome tag and, for ocean ruins, the warmth, large chance and cluster
  chance. They join the same weighted set-member draw as the other structure types.
- Extracted templates mark structure blocks as markers, so the loader reads them as
  structure void and the writer never places them. Template structure types still keep the
  air cells they place: an igloo clears the snow inside it, while an ocean ruin ignores air
  and markers.
- An igloo site draws its turn, then rolls the hidden basement. With the basement it adds
  the laboratory piece at offset (0, -3, -2) below `depth * 3` and `depth - 1` ladder pieces
  at offset (2, -3, 4) below `i * 3`; the top igloo is added last. Every piece sets its
  pivot from the data ((3, 5, 5) top, (1, 1, 1) middle, (3, 6, 7) bottom), reads the world
  surface height at its entrance column and shifts by `height - 90 - 1`. The trapdoor cell
  (3, 0, 5) of the top piece becomes a snow block when no ladder piece reaches the cell
  below it and the ground fills that cell.
- An ocean ruin site draws its turn, whether the ruin is large (base integrity 0.9) or
  small (0.8), then the template: warm ruins pick one of eight small or four big warm
  shapes, cold ruins pick one brick, cracked and mossy shape index from the small or big
  arrays with integrities 0.8/0.7/0.5. Each piece drops cells by the block rot integrity,
  then turns at most five surviving sand (warm) or gravel (cold) cells into suspicious
  sand or gravel after shuffling the surviving cells the way the capped processor does. A
  large ruin that passes the cluster chance lays out the eight candidate positions with the
  game's inclusive range draws, picks four to eight satellites, turns each and keeps those
  whose footprint misses the parent ruin's box.
- An ocean ruin piece takes its y from the ocean floor at its corner, then scans every
  column of its rotated footprint for the lowest floor. When the floor drops more than two
  blocks below the corner column and more than `width - 2` columns sit below it, the piece
  drops to the lowest floor plus one.
- A swamp hut site draws one of the four horizontal orientations (north, east, south,
  west). The bounding box is 7 by 9 on the z axis or 9 by 7 on the x axis, the floor sits
  at the average surface height of the footprint columns inside the start chunk, and the
  block plan is laid out in local coordinates mapped through the piece orientation: local x
  runs toward east/west and local z toward north/south, with the same spruce planks, logs,
  fences, stairs, air, crafting table, cauldron and potted red mushroom the game places.
  Stairs keep the directions the game names. Corner posts at local (1, 2), (5, 2), (1, 7) and
  (5, 7) reach down through air and fluid to the ground.
- Witch and cat spawns and loot tables stay out, as the other structure pieces in this
  checkout do not place entities or block entities.

## 20. Nether fossils and buried treasure (26.3)

- Structure runners now take the dimension they build for. The overworld keeps its portals,
  wrecks, jigsaw structures and surface template types; the nether gets its own member list
  with the bastion jigsaw, nether fossils and the nether structures whose biomes resolve,
  and the end keeps no structures until its types are ported. The dimension filter shares the
  same data-driven catalog: structure specs and template specs are chosen by their 26.3 type.
- The structure query carries the terrain state of a block, the world minimum y and the world
  top y. The generator hands it a callback over its own base terrain state, so a structure
  can scan a column while planning without generating the chunk first.
- A nether fossil site draws a column inside its chunk and a height from its height provider
  on the same random stream. The provider reads absolute, above-bottom, below-top and
  sea-level anchors: `below_top` resolves to `world_top - 1 - offset`, `above_bottom` to
  `world_min - offset` from the bottom, and the uniform range draws an inclusive whole number.
  The scan walks down from that height while the cell is above the dimension's sea level and
  stops at the first air cell whose block below is sturdy (soul sand included); a fossil that
  reaches the sea level is left out. The piece then draws its turn, picks one of the fourteen
  `nether_fossils/fossil_*` templates and places it ignoring air and structure markers. Its
  terrain adaptation is the data's `beard_thin`. The dried ghast decoration of the game is not
  placed, like the other entity and block entity decorations.
- Buried treasure starts at the chunk offset (9, 90, 9) and walks down from the first free
  block over the ocean floor while the block under the current cell is sandstone, stone,
  andesite, granite or diorite. At the first such cell it softens every loose (air, water,
  lava) neighbour: a neighbour whose own block below is loose and is not the upper neighbour
  takes the hard block below the chest, every other loose neighbour takes the cell's own
  block or sand, and the chest goes into the scanned cell. The chest faces the opposite of
  the single solid horizontal neighbour, or falls back to the game's default facing when
  several sides are solid. Chest loot is not written.

## 21. Desert pyramids and jungle temples (26.4.1)

- Both types are single-piece structures read from `structures.json`: `minecraft:desert_pyramid`
  with the `desert_pyramids` set (salt 14357617, spacing 32, separation 8) and
  `minecraft:jungle_temple` with `jungle_temples` (salt 14357619); neither adapts terrain.
  A site rejects the structure when the lowest of the four footprint corner surface
  heights is below sea level.
- The piece draws one of four horizontal orientations on the large feature random stream.
  The desert pyramid sinks by the random 0..2 blocks the data names below the lowest ground
  of its 21 by 21 footprint, keeps a sandstone foundation down to the first solid block, and
  lays the stepped pyramid, entrances, orange and blue terracotta bands, the treasure
  chamber with its four chests around the pressure plate over the TNT ring (the game's
  one-layer cut box fills the whole ring) and the cellar with its collapsed roof wall.
  The jungle temple sits on the averaged first free height of its 12 by 15 footprint columns
  inside the start chunk and rolls cobblestone or mossy cobblestone per stone box cell.
- Block states pass through the same mirror and quarter-turn table as template pieces, so
  stairs, tripwire hooks, wires, levers, pistons, repeaters, dispensers, vines and chests
  turn with the piece. Chest and dispenser facing is chosen from the solid horizontal
  neighbours when exactly one side is solid, with the game's fallback chain otherwise.
- Desert archaeology uses the positional seed at the local (14, 0, 11) corner: the collapsed
  roof cell is suspicious sand, five to seven more come from the shuffled list of 83 buried
  sand cells (the 75-cell box plus the eight side pillars), and the rest stays sand. The
  jungle temple's random chest loot rolls consume one long each before the next switch,
  keeping the random stream aligned with the game.
