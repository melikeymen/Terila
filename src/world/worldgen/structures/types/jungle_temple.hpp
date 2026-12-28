#pragma once

// Jungle temples are one piece built from a fixed block plan: a mossy cobblestone tower on
// the average ground height of its footprint inside the start chunk, with a stair shaft down
// to two tripwire traps, a hidden puzzle room with pistons, and two chests. Every stone box
// rolls cobblestone or mossy cobblestone per cell, so the random stream stays in the order
// the game lays the boxes down.

#include "world/worldgen/structures/types/piece_layout.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    class JungleTempleType {
    public:
        static constexpr int kWidth = 12;
        static constexpr int kHeight = 10;
        static constexpr int kDepth = 15;

        JungleTempleType(StructureSpread spread, std::vector<int> biomes,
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

            // Average the first free height over the footprint columns in the start chunk.
            std::int64_t total = 0;
            int count = 0;
            for (int z = 0; z < kDepth; ++z) {
                for (int x = 0; x < kWidth; ++x) {
                    int wx = 0, wz = 0;
                    piece_local_to_world(x, z, orientation, kDepth, wx, wz);
                    const std::int32_t world_x = site.origin_x + wx;
                    const std::int32_t world_z = site.origin_z + wz;
                    if ((world_x >> 4) == site.chunk_x && (world_z >> 4) == site.chunk_z) {
                        total += column_height(world_x, world_z);
                        ++count;
                    }
                }
            }
            if (count == 0) {
                for (int z = 0; z < kDepth; ++z) {
                    for (int x = 0; x < kWidth; ++x) {
                        int wx = 0, wz = 0;
                        piece_local_to_world(x, z, orientation, kDepth, wx, wz);
                        total += column_height(site.origin_x + wx, site.origin_z + wz);
                        ++count;
                    }
                }
            }
            const std::int32_t base_y =
                count > 0 ? static_cast<std::int32_t>(total / count) : site.ground + 1;

            BlockLayout layout;
            const std::string air = "minecraft:air";
            const std::string cobble = "minecraft:cobblestone";
            const std::string mossy = "minecraft:mossy_cobblestone";
            const std::string chiseled = "minecraft:chiseled_stone_bricks";
            const auto stone_box = [&](int x0, int y0, int z0, int x1, int y1, int z1) {
                if (x0 > x1 || y0 > y1 || z0 > z1) {
                    return;
                }
                for (int y = y0; y <= y1; ++y) {
                    for (int x = x0; x <= x1; ++x) {
                        for (int z = z0; z <= z1; ++z) {
                            layout.place(x, y, z, random.next_float() < 0.4f ? cobble : mossy);
                        }
                    }
                }
            };
            const auto stairs = [](const char* facing) {
                return std::string("minecraft:cobblestone_stairs[facing=") + facing +
                    ",half=bottom,shape=straight,waterlogged=false]";
            };
            const std::string north_stairs = stairs("north");
            const std::string south_stairs = stairs("south");
            const std::string east_stairs = stairs("east");
            const std::string west_stairs = stairs("west");
            const auto wire = [](const char* north, const char* east, const char* south,
                                  const char* west) {
                return std::string("minecraft:redstone_wire[east=") + east + ",north=" + north +
                    ",power=0,south=" + south + ",west=" + west + "]";
            };
            const std::string wire_ns = wire("side", "none", "side", "none");
            const std::string wire_ew = wire("none", "side", "none", "side");
            const auto tripwire = [](bool north, bool south, bool east, bool west) {
                return std::string("minecraft:tripwire[attached=true,disarmed=false,east=") +
                    (east ? "true" : "false") + ",north=" + (north ? "true" : "false") +
                    ",powered=false,south=" + (south ? "true" : "false") + ",west=" +
                    (west ? "true" : "false") + "]";
            };
            const auto hook = [](const char* facing) {
                return std::string("minecraft:tripwire_hook[attached=true,facing=") + facing +
                    ",powered=false]";
            };
            const auto vine = [](const char* side) {
                return std::string("minecraft:vine[east=") +
                    (std::string(side) == "east" ? "true" : "false") + ",north=" +
                    (std::string(side) == "north" ? "true" : "false") + ",south=" +
                    (std::string(side) == "south" ? "true" : "false") + ",up=false,west=" +
                    (std::string(side) == "west" ? "true" : "false") + "]";
            };
            const auto lever = [](const char* facing) {
                return std::string("minecraft:lever[face=wall,facing=") + facing +
                    ",powered=false]";
            };
            const auto piston = [](const char* facing) {
                return std::string("minecraft:sticky_piston[extended=false,facing=") + facing +
                    "]";
            };
            const auto dispenser = [](const char* facing) {
                return std::string("minecraft:dispenser[facing=") + facing +
                    ",triggered=false]";
            };

            stone_box(0, -4, 0, kWidth - 1, 0, kDepth - 1);
            stone_box(2, 1, 2, 9, 2, 2);
            stone_box(2, 1, 12, 9, 2, 12);
            stone_box(2, 1, 3, 2, 2, 11);
            stone_box(9, 1, 3, 9, 2, 11);
            stone_box(1, 3, 1, 10, 6, 1);
            stone_box(1, 3, 13, 10, 6, 13);
            stone_box(1, 3, 2, 1, 6, 12);
            stone_box(10, 3, 2, 10, 6, 12);
            stone_box(2, 3, 2, 9, 3, 12);
            stone_box(2, 6, 2, 9, 6, 12);
            stone_box(3, 7, 3, 8, 7, 11);
            stone_box(4, 8, 4, 7, 8, 10);
            layout.air_box(3, 1, 3, 8, 2, 11);
            layout.air_box(4, 3, 6, 7, 3, 9);
            layout.air_box(2, 4, 2, 9, 5, 12);
            layout.air_box(4, 6, 5, 7, 6, 9);
            layout.air_box(5, 7, 6, 6, 7, 8);
            layout.air_box(5, 1, 2, 6, 2, 2);
            layout.air_box(5, 2, 12, 6, 2, 12);
            layout.air_box(5, 5, 1, 6, 5, 1);
            layout.air_box(5, 5, 13, 6, 5, 13);
            layout.place(1, 5, 5, air);
            layout.place(10, 5, 5, air);
            layout.place(1, 5, 9, air);
            layout.place(10, 5, 9, air);
            for (int z : { 0, 14 }) {
                stone_box(2, 4, z, 2, 5, z);
                stone_box(4, 4, z, 4, 5, z);
                stone_box(7, 4, z, 7, 5, z);
                stone_box(9, 4, z, 9, 5, z);
            }
            stone_box(5, 6, 0, 6, 6, 0);
            for (int x : { 0, 11 }) {
                for (int z = 2; z <= 12; z += 2) {
                    stone_box(x, 4, z, x, 5, z);
                }
                stone_box(x, 6, 5, x, 6, 5);
                stone_box(x, 6, 9, x, 6, 9);
            }
            stone_box(2, 7, 2, 2, 9, 2);
            stone_box(9, 7, 2, 9, 9, 2);
            stone_box(2, 7, 12, 2, 9, 12);
            stone_box(9, 7, 12, 9, 9, 12);
            stone_box(4, 9, 4, 4, 9, 4);
            stone_box(7, 9, 4, 7, 9, 4);
            stone_box(4, 9, 10, 4, 9, 10);
            stone_box(7, 9, 10, 7, 9, 10);
            stone_box(5, 9, 7, 6, 9, 7);
            layout.place(5, 9, 6, north_stairs);
            layout.place(6, 9, 6, north_stairs);
            layout.place(5, 9, 8, south_stairs);
            layout.place(6, 9, 8, south_stairs);
            layout.place(4, 0, 0, north_stairs);
            layout.place(5, 0, 0, north_stairs);
            layout.place(6, 0, 0, north_stairs);
            layout.place(7, 0, 0, north_stairs);
            layout.place(4, 1, 8, north_stairs);
            layout.place(4, 2, 9, north_stairs);
            layout.place(4, 3, 10, north_stairs);
            layout.place(7, 1, 8, north_stairs);
            layout.place(7, 2, 9, north_stairs);
            layout.place(7, 3, 10, north_stairs);
            stone_box(4, 1, 9, 4, 1, 9);
            stone_box(7, 1, 9, 7, 1, 9);
            stone_box(4, 1, 10, 7, 2, 10);
            stone_box(5, 4, 5, 6, 4, 5);
            layout.place(4, 4, 5, east_stairs);
            layout.place(7, 4, 5, west_stairs);
            for (int step = 0; step < 4; ++step) {
                layout.place(5, -step, 6 + step, south_stairs);
                layout.place(6, -step, 6 + step, south_stairs);
                layout.air_box(5, -step, 7 + step, 6, -step, 9 + step);
            }
            layout.air_box(1, -3, 12, 10, -1, 13);
            layout.air_box(1, -3, 1, 3, -1, 13);
            layout.air_box(1, -3, 1, 9, -1, 5);
            for (int z = 1; z <= 13; z += 2) {
                stone_box(1, -3, z, 1, -2, z);
            }
            for (int z = 2; z <= 12; z += 2) {
                stone_box(1, -1, z, 3, -1, z);
            }
            stone_box(2, -2, 1, 5, -2, 1);
            stone_box(7, -2, 1, 9, -2, 1);
            stone_box(6, -3, 1, 6, -3, 1);
            stone_box(6, -1, 1, 6, -1, 1);

            layout.place(1, -3, 8, hook("east"));
            layout.place(4, -3, 8, hook("west"));
            layout.place(2, -3, 8, tripwire(false, false, true, true));
            layout.place(3, -3, 8, tripwire(false, false, true, true));
            for (int z = 7; z >= 2; --z) {
                layout.place(5, -3, z, wire_ns);
            }
            layout.place(5, -3, 1, wire("side", "none", "none", "side"));
            layout.place(4, -3, 1, wire("none", "side", "none", "side"));
            layout.place(3, -3, 1, mossy);
            layout.place(3, -2, 1, dispenser("north"));
            random.next_long();
            layout.place(3, -2, 2, vine("south"));
            layout.place(7, -3, 1, hook("north"));
            layout.place(7, -3, 5, hook("south"));
            layout.place(7, -3, 2, tripwire(true, true, false, false));
            layout.place(7, -3, 3, tripwire(true, true, false, false));
            layout.place(7, -3, 4, tripwire(true, true, false, false));
            layout.place(8, -3, 6, wire_ew);
            layout.place(9, -3, 6, wire("none", "none", "side", "side"));
            layout.place(9, -3, 5, wire("side", "none", "up", "none"));
            layout.place(9, -3, 4, mossy);
            layout.place(9, -2, 4, wire_ns);
            layout.place(9, -2, 3, dispenser("west"));
            random.next_long();
            layout.place(8, -1, 3, vine("east"));
            layout.place(8, -2, 3, vine("east"));
            layout.place(8, -3, 3, piece_chest_state(layout, 8, -3, 3));
            random.next_long();
            layout.place(9, -3, 2, mossy);
            layout.place(8, -3, 1, mossy);
            layout.place(4, -3, 5, mossy);
            layout.place(5, -2, 5, mossy);
            layout.place(5, -1, 5, mossy);
            layout.place(6, -3, 5, mossy);
            layout.place(7, -2, 5, mossy);
            layout.place(7, -1, 5, mossy);
            layout.place(8, -3, 5, mossy);
            stone_box(9, -1, 1, 9, -1, 5);
            layout.air_box(8, -3, 8, 10, -1, 10);
            layout.place(8, -2, 11, chiseled);
            layout.place(9, -2, 11, chiseled);
            layout.place(10, -2, 11, chiseled);
            layout.place(8, -2, 12, lever("north"));
            layout.place(9, -2, 12, lever("north"));
            layout.place(10, -2, 12, lever("north"));
            stone_box(8, -3, 8, 8, -3, 10);
            stone_box(10, -3, 8, 10, -3, 10);
            layout.place(10, -2, 9, mossy);
            layout.place(8, -2, 9, wire_ns);
            layout.place(8, -2, 10, wire_ns);
            layout.place(10, -1, 9, wire("side", "side", "side", "side"));
            layout.place(9, -2, 8, piston("up"));
            layout.place(10, -2, 8, piston("west"));
            layout.place(10, -1, 8, piston("west"));
            layout.place(10, -2, 10,
                std::string("minecraft:repeater[delay=1,facing=north,locked=false,"
                            "powered=false]"));
            layout.place(9, -3, 10, piece_chest_state(layout, 9, -3, 10));
            random.next_long();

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
