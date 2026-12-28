#pragma once

// Desert pyramids are one piece built from a fixed block plan: a sandstone stepped pyramid
// on the lowest ground of its footprint, a four-way entrance, a treasure chamber with four
// chests and a TNT trap, and a cellar with a collapsed roof that also hides archaeology.
// The piece picks one of four horizontal orientations and sits a couple of blocks below the
// lowest column so its foundation always meets the sand.

#include "world/worldgen/structures/types/piece_layout.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    class DesertPyramidType {
    public:
        static constexpr int kWidth = 21;
        static constexpr int kHeight = 15;
        static constexpr int kDepth = 21;

        DesertPyramidType(StructureSpread spread, std::vector<int> biomes,
            StateTextResolver resolve)
            : spread_(std::move(spread)), biomes_(std::move(biomes)),
              resolve_(std::move(resolve)) {}

        const StructureSpread& spread() const { return spread_; }

        std::int32_t reach_chunks() const { return 2; }

        TerrainAdaptation adaptation() const { return TerrainAdaptation::None; }

        bool wants(const SiteQuery& site) const {
            return site_in_biomes(site, biomes_);
        }

        StructurePlan plan(const SiteQuery& site) const {
            if (!resolve_) {
                return StructurePlan{};
            }
            const auto top_at = [&site](std::int32_t x, std::int32_t z) {
                if (site.world_surface_top) {
                    return site.world_surface_top(x, z);
                }
                if (site.terrain_top) {
                    return site.terrain_top(x, z);
                }
                return site.ground;
            };
            const auto column_height = [&site](std::int32_t x, std::int32_t z) {
                if (site.terrain_top) {
                    return site.terrain_top(x, z) + 1;
                }
                if (site.world_surface_top) {
                    return site.world_surface_top(x, z) + 1;
                }
                return site.ground + 1;
            };

            // The single piece site check: the four corners of the unrotated footprint
            // must all stand above sea level.
            const std::int32_t lowest = std::min(
                std::min(top_at(site.origin_x, site.origin_z),
                    top_at(site.origin_x, site.origin_z + kDepth)),
                std::min(top_at(site.origin_x + kWidth, site.origin_z),
                    top_at(site.origin_x + kWidth, site.origin_z + kDepth)));
            if (lowest < site.sea_level) {
                return StructurePlan{};
            }

            LegacyRandom random;
            random.set_large_feature_seed(static_cast<std::int64_t>(site.seed), site.chunk_x,
                site.chunk_z);
            const int orientation = random.next_int(4);
            const int sink = random.next_int(3);

            std::int32_t lowest_ground = 1000000;
            for (int z = 0; z < kDepth; ++z) {
                for (int x = 0; x < kWidth; ++x) {
                    lowest_ground = std::min(lowest_ground,
                        static_cast<std::int32_t>(column_height(site.origin_x + x,
                            site.origin_z + z)));
                }
            }
            const std::int32_t base_y = lowest_ground - sink;

            BlockLayout layout;
            const std::string sandstone = "minecraft:sandstone";
            const std::string cut = "minecraft:cut_sandstone";
            const std::string chiseled = "minecraft:chiseled_sandstone";
            const std::string orange = "minecraft:orange_terracotta";
            const std::string blue = "minecraft:blue_terracotta";
            const std::string air = "minecraft:air";
            const std::string sand = "minecraft:sand";
            const std::string tnt = "minecraft:tnt[unstable=false]";
            const std::string pressure_plate = "minecraft:stone_pressure_plate[powered=false]";
            const std::string slab =
                "minecraft:sandstone_slab[type=bottom,waterlogged=false]";
            const auto stairs = [](const char* facing) {
                return std::string("minecraft:sandstone_stairs[facing=") + facing +
                    ",half=bottom,shape=straight,waterlogged=false]";
            };
            const std::string north_stairs = stairs("north");
            const std::string south_stairs = stairs("south");
            const std::string east_stairs = stairs("east");
            const std::string west_stairs = stairs("west");
            const std::string west_turn = stairs("west");

            layout.box(0, -4, 0, kWidth - 1, 0, kDepth - 1, sandstone, sandstone);
            for (int step = 1; step <= 9; ++step) {
                layout.box(step, step, step, kWidth - 1 - step, step, kDepth - 1 - step,
                    sandstone, sandstone);
                layout.box(step + 1, step, step + 1, kWidth - 2 - step, step,
                    kDepth - 2 - step, air, air);
            }

            // The foundation drops through air and fluids to the ground under each column.
            if (site.state_at) {
                const std::int32_t air_id = resolve_("minecraft:air");
                const std::int32_t cave_air_id = resolve_("minecraft:cave_air");
                const std::int32_t water_id = resolve_("minecraft:water");
                const std::int32_t lava_id = resolve_("minecraft:lava");
                const std::int32_t lichen_id = resolve_("minecraft:glow_lichen");
                const std::int32_t seagrass_id = resolve_("minecraft:seagrass");
                const std::int32_t tall_seagrass_id = resolve_("minecraft:tall_seagrass");
                const auto replaceable = [&](std::int32_t state) {
                    return state == air_id || state == cave_air_id || state == water_id ||
                        state == lava_id || state == lichen_id || state == seagrass_id ||
                        state == tall_seagrass_id;
                };
                for (int x = 0; x < kWidth; ++x) {
                    for (int z = 0; z < kDepth; ++z) {
                        int wx = 0;
                        int wz = 0;
                        piece_local_to_world(x, z, orientation, kDepth, wx, wz);
                        const std::int32_t world_x = site.origin_x + wx;
                        const std::int32_t world_z = site.origin_z + wz;
                        int y = -5;
                        while (y > site.world_min_y + 1) {
                            if (!replaceable(site.state_at(world_x, base_y + y, world_z))) {
                                break;
                            }
                            layout.place(x, y, z, sandstone);
                            --y;
                        }
                    }
                }
            }

            layout.box(0, 0, 0, 4, 9, 4, sandstone, air);
            layout.box(1, 10, 1, 3, 10, 3, sandstone, sandstone);
            layout.place(2, 10, 0, north_stairs);
            layout.place(2, 10, 4, south_stairs);
            layout.place(0, 10, 2, east_stairs);
            layout.place(4, 10, 2, west_stairs);
            layout.box(kWidth - 5, 0, 0, kWidth - 1, 9, 4, sandstone, air);
            layout.box(kWidth - 4, 10, 1, kWidth - 2, 10, 3, sandstone, sandstone);
            layout.place(kWidth - 3, 10, 0, north_stairs);
            layout.place(kWidth - 3, 10, 4, south_stairs);
            layout.place(kWidth - 5, 10, 2, east_stairs);
            layout.place(kWidth - 1, 10, 2, west_stairs);
            layout.box(8, 0, 0, 12, 4, 4, sandstone, air);
            layout.box(9, 1, 0, 11, 3, 4, air, air);
            layout.place(9, 1, 1, cut);
            layout.place(9, 2, 1, cut);
            layout.place(9, 3, 1, cut);
            layout.place(10, 3, 1, cut);
            layout.place(11, 3, 1, cut);
            layout.place(11, 2, 1, cut);
            layout.place(11, 1, 1, cut);
            layout.box(4, 1, 1, 8, 3, 3, sandstone, air);
            layout.box(4, 1, 2, 8, 2, 2, air, air);
            layout.box(12, 1, 1, 16, 3, 3, sandstone, air);
            layout.box(12, 1, 2, 16, 2, 2, air, air);
            layout.box(5, 4, 5, kWidth - 6, 4, kDepth - 6, sandstone, sandstone);
            layout.box(9, 4, 9, 11, 4, 11, air, air);
            layout.box(8, 1, 8, 8, 3, 8, cut, cut);
            layout.box(12, 1, 8, 12, 3, 8, cut, cut);
            layout.box(8, 1, 12, 8, 3, 12, cut, cut);
            layout.box(12, 1, 12, 12, 3, 12, cut, cut);
            layout.box(1, 1, 5, 4, 4, 11, sandstone, sandstone);
            layout.box(kWidth - 5, 1, 5, kWidth - 2, 4, 11, sandstone, sandstone);
            layout.box(6, 7, 9, 6, 7, 11, sandstone, sandstone);
            layout.box(kWidth - 7, 7, 9, kWidth - 7, 7, 11, sandstone, sandstone);
            layout.box(5, 5, 9, 5, 7, 11, cut, cut);
            layout.box(kWidth - 6, 5, 9, kWidth - 6, 7, 11, cut, cut);
            layout.place(5, 5, 10, air);
            layout.place(5, 6, 10, air);
            layout.place(6, 6, 10, air);
            layout.place(kWidth - 6, 5, 10, air);
            layout.place(kWidth - 6, 6, 10, air);
            layout.place(kWidth - 7, 6, 10, air);
            layout.box(2, 4, 4, 2, 6, 4, air, air);
            layout.box(kWidth - 3, 4, 4, kWidth - 3, 6, 4, air, air);
            layout.place(2, 4, 5, north_stairs);
            layout.place(2, 3, 4, north_stairs);
            layout.place(kWidth - 3, 4, 5, north_stairs);
            layout.place(kWidth - 3, 3, 4, north_stairs);
            layout.box(1, 1, 3, 2, 2, 3, sandstone, sandstone);
            layout.box(kWidth - 3, 1, 3, kWidth - 2, 2, 3, sandstone, sandstone);
            layout.place(1, 1, 2, sandstone);
            layout.place(kWidth - 2, 1, 2, sandstone);
            layout.place(1, 2, 2, slab);
            layout.place(kWidth - 2, 2, 2, slab);
            layout.place(2, 1, 2, west_stairs);
            layout.place(kWidth - 3, 1, 2, east_stairs);
            layout.box(4, 3, 5, 4, 3, 17, sandstone, sandstone);
            layout.box(kWidth - 5, 3, 5, kWidth - 5, 3, 17, sandstone, sandstone);
            layout.box(3, 1, 5, 4, 2, 16, air, air);
            layout.box(kWidth - 6, 1, 5, kWidth - 5, 2, 16, air, air);
            for (int z = 5; z <= 17; z += 2) {
                layout.place(4, 1, z, cut);
                layout.place(4, 2, z, chiseled);
                layout.place(kWidth - 5, 1, z, cut);
                layout.place(kWidth - 5, 2, z, chiseled);
            }

            const int orange_cells[][3] = {
                { 10, 0, 7 }, { 10, 0, 8 }, { 9, 0, 9 }, { 11, 0, 9 }, { 8, 0, 10 },
                { 12, 0, 10 }, { 7, 0, 10 }, { 13, 0, 10 }, { 9, 0, 11 }, { 11, 0, 11 },
                { 10, 0, 12 }, { 10, 0, 13 }
            };
            for (const auto& cell : orange_cells) {
                layout.place(cell[0], cell[1], cell[2], orange);
            }
            layout.place(10, 0, 10, blue);

            for (int x : { 0, kWidth - 1 }) {
                layout.place(x, 2, 1, cut);
                layout.place(x, 2, 2, orange);
                layout.place(x, 2, 3, cut);
                layout.place(x, 3, 1, cut);
                layout.place(x, 3, 2, orange);
                layout.place(x, 3, 3, cut);
                layout.place(x, 4, 1, orange);
                layout.place(x, 4, 2, chiseled);
                layout.place(x, 4, 3, orange);
                layout.place(x, 5, 1, cut);
                layout.place(x, 5, 2, orange);
                layout.place(x, 5, 3, cut);
                layout.place(x, 6, 1, orange);
                layout.place(x, 6, 2, chiseled);
                layout.place(x, 6, 3, orange);
                layout.place(x, 7, 1, orange);
                layout.place(x, 7, 2, orange);
                layout.place(x, 7, 3, orange);
                layout.place(x, 8, 1, cut);
                layout.place(x, 8, 2, cut);
                layout.place(x, 8, 3, cut);
            }

            for (int x : { 2, kWidth - 3 }) {
                layout.place(x - 1, 2, 0, cut);
                layout.place(x, 2, 0, orange);
                layout.place(x + 1, 2, 0, cut);
                layout.place(x - 1, 3, 0, cut);
                layout.place(x, 3, 0, orange);
                layout.place(x + 1, 3, 0, cut);
                layout.place(x - 1, 4, 0, orange);
                layout.place(x, 4, 0, chiseled);
                layout.place(x + 1, 4, 0, orange);
                layout.place(x - 1, 5, 0, cut);
                layout.place(x, 5, 0, orange);
                layout.place(x + 1, 5, 0, cut);
                layout.place(x - 1, 6, 0, orange);
                layout.place(x, 6, 0, chiseled);
                layout.place(x + 1, 6, 0, orange);
                layout.place(x - 1, 7, 0, orange);
                layout.place(x, 7, 0, orange);
                layout.place(x + 1, 7, 0, orange);
                layout.place(x - 1, 8, 0, cut);
                layout.place(x, 8, 0, cut);
                layout.place(x + 1, 8, 0, cut);
            }
            layout.box(8, 4, 0, 12, 6, 0, cut, cut);
            layout.place(8, 6, 0, air);
            layout.place(12, 6, 0, air);
            layout.place(9, 5, 0, orange);
            layout.place(10, 5, 0, chiseled);
            layout.place(11, 5, 0, orange);

            layout.box(8, -14, 8, 12, -11, 12, cut, cut);
            layout.box(8, -10, 8, 12, -10, 12, chiseled, chiseled);
            layout.box(8, -9, 8, 12, -9, 12, cut, cut);
            layout.box(8, -8, 8, 12, -1, 12, sandstone, sandstone);
            layout.box(9, -11, 9, 11, -1, 11, air, air);
            layout.place(10, -11, 10, pressure_plate);
            layout.box(9, -13, 9, 11, -13, 11, tnt, air);
            layout.place(8, -11, 10, air);
            layout.place(8, -10, 10, air);
            layout.place(7, -10, 10, chiseled);
            layout.place(7, -11, 10, cut);
            layout.place(12, -11, 10, air);
            layout.place(12, -10, 10, air);
            layout.place(13, -10, 10, chiseled);
            layout.place(13, -11, 10, cut);
            layout.place(10, -11, 8, air);
            layout.place(10, -10, 8, air);
            layout.place(10, -10, 7, chiseled);
            layout.place(10, -11,7, cut);
            layout.place(10, -11, 12, air);
            layout.place(10, -10, 12, air);
            layout.place(10, -10, 13, chiseled);
            layout.place(10, -11, 13, cut);

            for (int side = 0; side < 4; ++side) {
                int dx = 0, dz = 0;
                if (side == kPieceNorth) dz = -1;
                else if (side == kPieceEast) dx = 1;
                else if (side == kPieceSouth) dz = 1;
                else dx = -1;
                const int chest_x = 10 + dx * 2;
                const int chest_z = 10 + dz * 2;
                layout.place(chest_x, -11, chest_z,
                    piece_chest_state(layout, chest_x, -11, chest_z));
                random.next_long();
            }

            // The cellar under the north-east corner.
            const std::int32_t room_x = 16;
            const std::int32_t room_y = -4;
            const std::int32_t room_z = 13;
            layout.place(13, -1, 17, west_turn);
            layout.place(14, -2, 17, west_turn);
            layout.place(15, -3, 17, west_turn);
            const bool variant = random_next_boolean(random);
            layout.place(room_x - 4, room_y + 4, room_z + 4, sand);
            layout.place(room_x - 3, room_y + 4, room_z + 4, sand);
            layout.place(room_x - 2, room_y + 4, room_z + 4, sand);
            layout.place(room_x - 1, room_y + 4, room_z + 4, sand);
            layout.place(room_x, room_y + 4, room_z + 4, sand);
            layout.place(room_x - 2, room_y + 3, room_z + 4, sand);
            layout.place(room_x - 1, room_y + 3, room_z + 4, variant ? sand : sandstone);
            layout.place(room_x, room_y + 3, room_z + 4, variant ? sandstone : sand);
            layout.place(room_x - 1, room_y + 2, room_z + 4, sand);
            layout.place(room_x, room_y + 2, room_z + 4, sandstone);
            layout.place(room_x, room_y + 1, room_z + 4, sand);

            const auto box_skip_air = [&](int x0, int y0, int z0, int x1, int y1, int z1,
                                          const std::string& state) {
                if (x0 > x1 || y0 > y1 || z0 > z1) {
                    return;
                }
                for (int y = y0; y <= y1; ++y) {
                    for (int x = x0; x <= x1; ++x) {
                        for (int z = z0; z <= z1; ++z) {
                            const std::string* current = layout.find(x, y, z);
                            const bool air = current == nullptr
                                ? false
                                : piece_block_name(*current) == "minecraft:air";
                            if (!air) {
                                layout.place(x, y, z, state);
                            }
                        }
                    }
                }
            };
            const int cx = room_x;
            const int cy = room_y;
            const int cz = room_z;
            box_skip_air(cx - 3, cy + 1, cz - 3, cx - 3, cy + 1, cz + 2, cut);
            box_skip_air(cx + 3, cy + 1, cz - 3, cx + 3, cy + 1, cz + 2, cut);
            box_skip_air(cx - 3, cy + 1, cz - 3, cx + 3, cy + 1, cz - 2, cut);
            box_skip_air(cx - 3, cy + 1, cz + 3, cx + 3, cy + 1, cz + 3, cut);
            box_skip_air(cx - 3, cy + 2, cz - 3, cx - 3, cy + 2, cz + 2, chiseled);
            box_skip_air(cx + 3, cy + 2, cz - 3, cx + 3, cy + 2, cz + 2, chiseled);
            box_skip_air(cx - 3, cy + 2, cz - 3, cx + 3, cy + 2, cz - 2, chiseled);
            box_skip_air(cx - 3, cy + 2, cz + 3, cx + 3, cy + 2, cz + 3, chiseled);
            box_skip_air(cx - 3, -1, cz - 3, cx - 3, -1, cz + 2, cut);
            box_skip_air(cx + 3, -1, cz - 3, cx + 3, -1, cz + 2, cut);
            box_skip_air(cx - 3, -1, cz - 3, cx + 3, -1, cz - 2, cut);
            box_skip_air(cx - 3, -1, cz + 3, cx + 3, -1, cz + 3, cut);

            std::vector<std::tuple<int, int, int>> sand_local;
            const auto mark_sand = [&sand_local](int x, int y, int z) {
                sand_local.emplace_back(x, y, z);
            };
            for (int y = cy + 1; y <= cy + 3; ++y) {
                for (int x = cx - 2; x <= cx + 2; ++x) {
                    for (int z = cz - 2; z <= cz + 2; ++z) {
                        mark_sand(x, y, z);
                    }
                }
            }
            for (int x = cx - 2; x <= cx + 2; ++x) {
                for (int z = cz - 2; z <= cz + 2; ++z) {
                    layout.place(x, 0, z, random.next_float() < 0.33f ? sandstone : sand);
                }
            }
            LegacyRandom roof_random;
            int roof_world_x = 0, roof_world_z = 0;
            piece_local_to_world(cx - 2, cz - 2, orientation, kDepth, roof_world_x,
                roof_world_z);
            seed_positional_random(roof_random, site.seed, site.origin_x + roof_world_x,
                base_y, site.origin_z + roof_world_z);
            const int roof_local_x = (cx - 2) + roof_random.next_int(5);
            const int roof_local_z = (cz - 2) + roof_random.next_int(5);

            layout.place(cx, cy, cz, blue);
            layout.place(cx + 1, cy, cz - 1, orange);
            layout.place(cx + 1, cy, cz + 1, orange);
            layout.place(cx - 1, cy, cz - 1, orange);
            layout.place(cx - 1, cy, cz + 1, orange);
            layout.place(cx + 2, cy, cz, orange);
            layout.place(cx - 2, cy, cz, orange);
            layout.place(cx, cy, cz + 2, orange);
            layout.place(cx, cy, cz - 2, orange);
            layout.place(cx + 3, cy, cz, orange);
            mark_sand(cx + 3, cy + 1, cz);
            mark_sand(cx + 3, cy + 2, cz);
            layout.place(cx + 4, cy + 1, cz, cut);
            layout.place(cx + 4, cy + 2, cz, chiseled);
            layout.place(cx - 3, cy, cz, orange);
            mark_sand(cx - 3, cy + 1, cz);
            mark_sand(cx - 3, cy + 2, cz);
            layout.place(cx - 4, cy + 1, cz, cut);
            layout.place(cx - 4, cy + 2, cz, chiseled);
            layout.place(cx, cy, cz + 3, orange);
            mark_sand(cx, cy + 1, cz + 3);
            mark_sand(cx, cy + 2, cz + 3);
            layout.place(cx, cy, cz - 3, orange);
            mark_sand(cx, cy + 1, cz - 3);
            mark_sand(cx, cy + 2, cz - 3);
            layout.place(cx, cy + 1, cz - 4, cut);
            layout.place(cx, cy + 2, cz - 4, chiseled);

            // Archaeology: the collapsed roof cell is always suspicious sand, and a shuffled
            // part of the buried sand cells turns suspicious while the rest stays plain sand.
            const auto to_world = [&](int x, int y, int z) {
                int wx = 0, wz = 0;
                piece_local_to_world(x, z, orientation, kDepth, wx, wz);
                return std::array<std::int32_t, 3>{ site.origin_x + wx, base_y + y,
                    site.origin_z + wz };
            };
            std::vector<std::array<std::int32_t, 3>> potential;
            potential.reserve(sand_local.size());
            for (const auto& [x, y, z] : sand_local) {
                potential.push_back(to_world(x, y, z));
            }
            std::sort(potential.begin(), potential.end(),
                [](const auto& a, const auto& b) {
                    if (a[1] != b[1]) return a[1] < b[1];
                    if (a[2] != b[2]) return a[2] < b[2];
                    return a[0] < b[0];
                });
            potential.erase(std::unique(potential.begin(), potential.end()), potential.end());
            LegacyRandom shovel;
            seed_positional_random(shovel, site.seed, site.origin_x + kWidth / 2,
                base_y + kHeight / 2, site.origin_z + kDepth / 2);
            for (std::size_t i = potential.size(); i > 1; --i) {
                const std::size_t swap_to = static_cast<std::size_t>(shovel.next_int(
                    static_cast<int>(i)));
                std::swap(potential[i - 1], potential[swap_to]);
            }
            const int suspicious_left = std::min(static_cast<int>(potential.size()),
                5 + shovel.next_int(3));
            const std::string suspicious = "minecraft:suspicious_sand";
            for (std::size_t index = 0; index < potential.size(); ++index) {
                const auto& pos = potential[index];
                int lx = 0, lz = 0;
                piece_world_to_local(pos[0] - site.origin_x, pos[2] - site.origin_z,
                    orientation, kDepth, lx, lz);
                layout.place(lx, pos[1] - base_y, lz,
                    static_cast<int>(index) < suspicious_left ? suspicious : sand);
            }
            // The collapsed roof cell is turned into suspicious sand after the shuffle.
            layout.place(roof_local_x, 0, roof_local_z, suspicious);

            PlacedPiece piece = layout.oriented_piece(orientation, kWidth, kDepth,
                site.origin_x, base_y, site.origin_z, resolve_);
            return plan_of(std::vector<PlacedPiece>{ std::move(piece) });
        }

    private:
        StructureSpread spread_;
        std::vector<int> biomes_;
        StateTextResolver resolve_;
    };

} // namespace terila::world::worldgen
