#pragma once

// Swamp huts are built from a fixed plan of blocks instead of a template. The site picks one
// of the four horizontal orientations, the hut is placed at the average surface height of
// its footprint in the start chunk, and the four corner posts are lengthened down to the
// ground wherever the ground falls away.

#include "world/worldgen/structures/site.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    class SwampHutType {
    public:
        SwampHutType(StructureSpread spread, std::vector<int> biomes, StateTextResolver resolve)
            : spread_(std::move(spread)), biomes_(std::move(biomes)),
              resolve_(std::move(resolve)) {}

        const StructureSpread& spread() const { return spread_; }

        std::int32_t reach_chunks() const { return 2; }

        TerrainAdaptation adaptation() const { return TerrainAdaptation::None; }

        bool wants(const SiteQuery& site) const {
            return site_in_biomes(site, biomes_);
        }

        StructurePlan plan(const SiteQuery& site) const {
            LegacyRandom random;
            random.set_large_feature_seed(static_cast<std::int64_t>(site.seed), site.chunk_x,
                site.chunk_z);
            // North, east, south, west as the game's horizontal plane orders them.
            const int orientation = random.next_int(4);
            const bool along_z = orientation == 0 || orientation == 2;
            const std::int32_t width = 7;
            const std::int32_t depth = 9;
            const std::int32_t size_x = along_z ? width : depth;
            const std::int32_t size_z = along_z ? depth : width;
            const std::int32_t min_x = site.origin_x;
            const std::int32_t min_z = site.origin_z;
            const std::int32_t max_x = min_x + size_x - 1;
            const std::int32_t max_z = min_z + size_z - 1;

            // The average surface height over the footprint columns in the start chunk.
            std::int64_t total = 0;
            int count = 0;
            const auto add_column = [&](std::int32_t x, std::int32_t z) {
                const int height = site.terrain_top ? site.terrain_top(x, z) + 1
                                                    : site.ground + 1;
                total += height;
                ++count;
            };
            for (std::int32_t z = min_z; z <= max_z; ++z) {
                for (std::int32_t x = min_x; x <= max_x; ++x) {
                    if ((x >> 4) == site.chunk_x && (z >> 4) == site.chunk_z) {
                        add_column(x, z);
                    }
                }
            }
            if (count == 0) {
                for (std::int32_t z = min_z; z <= max_z; ++z) {
                    for (std::int32_t x = min_x; x <= max_x; ++x) {
                        add_column(x, z);
                    }
                }
            }
            const std::int32_t floor_y =
                count > 0 ? static_cast<std::int32_t>(total / count) : site.ground + 1;

            const auto world_x = [&](int local_x, int local_z) {
                switch (orientation) {
                    case 0:
                    case 2:
                        return min_x + local_x;
                    case 3:
                        return max_x - local_z;
                    default:
                        return min_x + local_z;
                }
            };
            const auto world_z = [&](int local_x, int local_z) {
                switch (orientation) {
                    case 0:
                        return max_z - local_z;
                    case 2:
                        return min_z + local_z;
                    default:
                        return min_z + local_x;
                }
            };

            std::map<std::tuple<std::int32_t, std::int32_t, std::int32_t>, std::int32_t> cells;
            const auto put = [&](int local_x, int local_y, int local_z, std::int32_t state) {
                cells[{ world_x(local_x, local_z), floor_y + local_y, world_z(local_x, local_z) }] =
                    state;
            };
            const auto box = [&](int x0, int y0, int z0, int x1, int y1, int z1,
                                std::int32_t state) {
                for (int y = y0; y <= y1; ++y) {
                    for (int x = x0; x <= x1; ++x) {
                        for (int z = z0; z <= z1; ++z) {
                            put(x, y, z, state);
                        }
                    }
                }
            };

            const std::int32_t air = resolve_ ? resolve_("minecraft:air") : 0;
            const std::int32_t planks =
                resolve_ ? resolve_("minecraft:spruce_planks") : 0;
            const std::int32_t log = resolve_ ? resolve_("minecraft:oak_log") : 0;
            const std::int32_t fence = resolve_ ? resolve_("minecraft:oak_fence") : 0;
            const auto stairs = [&](const char* facing, const char* shape) {
                if (!resolve_) {
                    return std::int32_t{ 0 };
                }
                const std::string text = std::string("minecraft:spruce_stairs[facing=") +
                    facing + ",half=bottom,shape=" + shape + ",waterlogged=false]";
                return resolve_(text);
            };
            const std::int32_t north_straight = stairs("north", "straight");
            const std::int32_t east_straight = stairs("east", "straight");
            const std::int32_t west_straight = stairs("west", "straight");
            const std::int32_t south_straight = stairs("south", "straight");

            box(1, 1, 1, 5, 1, 7, planks);
            box(1, 4, 2, 5, 4, 7, planks);
            box(2, 1, 0, 4, 1, 0, planks);
            box(2, 2, 2, 3, 3, 2, planks);
            box(1, 2, 3, 1, 3, 6, planks);
            box(5, 2, 3, 5, 3, 6, planks);
            box(2, 2, 7, 4, 3, 7, planks);
            box(1, 0, 2, 1, 3, 2, log);
            box(5, 0, 2, 5, 3, 2, log);
            box(1, 0, 7, 1, 3, 7, log);
            box(5, 0, 7, 5, 3, 7, log);
            put(2, 3, 2, fence);
            put(3, 3, 7, fence);
            put(1, 3, 4, air);
            put(5, 3, 4, air);
            put(5, 3, 5, air);
            put(1, 3, 5, resolve_ ? resolve_("minecraft:potted_red_mushroom") : 0);
            put(3, 2, 6, resolve_ ? resolve_("minecraft:crafting_table") : 0);
            put(4, 2, 6, resolve_ ? resolve_("minecraft:cauldron") : 0);
            put(1, 2, 1, fence);
            put(5, 2, 1, fence);
            box(0, 4, 1, 6, 4, 1, north_straight);
            box(0, 4, 2, 0, 4, 7, east_straight);
            box(6, 4, 2, 6, 4, 7, west_straight);
            box(0, 4, 8, 6, 4, 8, south_straight);
            put(0, 4, 1, stairs("north", "outer_right"));
            put(6, 4, 1, stairs("north", "outer_left"));
            put(0, 4, 8, stairs("south", "outer_left"));
            put(6, 4, 8, stairs("south", "outer_right"));

            // The four corner posts reach down to whatever ground lies under them.
            if (site.terrain_top) {
                const int corner_x[4] = { 1, 5, 1, 5 };
                const int corner_z[4] = { 2, 2, 7, 7 };
                for (int corner = 0; corner < 4; ++corner) {
                    const std::int32_t wx = world_x(corner_x[corner], corner_z[corner]);
                    const std::int32_t wz = world_z(corner_x[corner], corner_z[corner]);
                    std::int32_t y = floor_y - 1;
                    const std::int32_t ground = site.terrain_top(wx, wz);
                    while (y > ground && y > -63) {
                        cells[{ wx, y, wz }] = log;
                        --y;
                    }
                }
            }

            StructureTemplate tmpl;
            std::int32_t base_y = floor_y;
            std::int32_t top_y = floor_y + 6;
            std::int32_t low_x = min_x;
            std::int32_t high_x = max_x;
            std::int32_t low_z = min_z;
            std::int32_t high_z = max_z;
            for (const auto& [position, state] : cells) {
                (void)state;
                base_y = std::min(base_y, std::get<1>(position));
                top_y = std::max(top_y, std::get<1>(position));
                low_x = std::min(low_x, std::get<0>(position));
                high_x = std::max(high_x, std::get<0>(position));
                low_z = std::min(low_z, std::get<2>(position));
                high_z = std::max(high_z, std::get<2>(position));
            }
            tmpl.size_x = high_x - low_x + 1;
            tmpl.size_y = top_y - base_y + 1;
            tmpl.size_z = high_z - low_z + 1;
            tmpl.cells.reserve(cells.size());
            for (const auto& [position, state] : cells) {
                TemplateCell cell;
                cell.x = std::get<0>(position) - low_x;
                cell.y = std::get<1>(position) - base_y;
                cell.z = std::get<2>(position) - low_z;
                cell.state = state;
                tmpl.cells.push_back(cell);
            }

            PlacedPiece piece;
            piece.tmpl = std::move(tmpl);
            piece.origin_x = low_x;
            piece.origin_y = base_y;
            piece.origin_z = low_z;
            piece.ground_delta = 1;
            return plan_of(std::vector<PlacedPiece>{ std::move(piece) });
        }

    private:
        StructureSpread spread_;
        std::vector<int> biomes_;
        StateTextResolver resolve_;
    };

} // namespace terila::world::worldgen
