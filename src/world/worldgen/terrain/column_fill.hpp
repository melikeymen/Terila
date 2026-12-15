#pragma once

// The top-down fill walk of one chunk column: the aquifer classifies every block as rock,
// air or fluid, and the material rules paint the rock that is exposed to the sky, to a cave
// or to water. The walk is driven by callbacks because the rules and the plants live in the
// generator; the column and the block storage are all this stage owns.

#include "world/terrain_biomes.hpp"
#include "world/worldgen/aquifer.hpp"
#include "world/worldgen/column.hpp"
#include "world/worldgen/density_grid.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace terila::world::worldgen {

    // A level no ceiling scan reaches, the same "nothing here" marker the aquifer uses.
    inline constexpr int kNoCeiling = -1000000;

    template<class Builder, class SubstanceFn, class PaintedFn, class PlantFn, class FrozenFn>
    void fill_column(Builder& builder, int lx, int lz, std::int32_t wx, std::int32_t wz,
        const Column& col, int min_y, int world_top, int sea_level, int fluid,
        const ::terila::world::terrain::Blocks& blocks,
        const DensityGrid::Column& density_column,
        SubstanceFn&& substance, PaintedFn&& painted, PlantFn&& plant, FrozenFn&& frozen) {
        const int height_count = world_top - min_y;

        // Rock, air or a fluid: the aquifer decides what the density leaves open, so a cave
        // deep under the sea can hold water and one inside a mountain stays dry. The column
        // reads the density field down one line, so its cell indices are paid once for all
        // the blocks of the column.
        std::array<unsigned char, 512> matter{};
        std::array<unsigned char, 512> solid{};
        for (int index = 0; index < height_count; ++index) {
            const int y = min_y + index;
            const Substance kind = substance(wx, y, wz, density_column.at(y));
            matter[static_cast<std::size_t>(index)] = static_cast<unsigned char>(kind);
            solid[static_cast<std::size_t>(index)] = kind == Substance::Solid ? 1 : 0;
        }

        int stone_above = 0;
        int water_height = std::numeric_limits<int>::min();
        int next_ceiling = kNoCeiling;

        for (int y = world_top - 1; y >= min_y; --y) {
            const int index = y - min_y;
            const Substance kind =
                static_cast<Substance>(matter[static_cast<std::size_t>(index)]);

            std::int32_t state = blocks.air;
            if (kind == Substance::Solid) {
                if (next_ceiling >= y) {
                    next_ceiling = kNoCeiling;
                    for (int below = y - 1; below >= min_y; --below) {
                        if (solid[static_cast<std::size_t>(below - min_y)] == 0) {
                            next_ceiling = below + 1;
                            break;
                        }
                    }
                }
                ++stone_above;
                const int stone_below = y - next_ceiling + 1;
                state = painted(wx, y, wz, col, stone_above, stone_below, water_height);
            }
            else if (kind == Substance::Water || kind == Substance::Lava) {
                if (water_height == std::numeric_limits<int>::min()) {
                    water_height = y + 1;
                }
                // A frozen sea keeps its lid at the water line, on the first open block of
                // the column.
                state = kind == Substance::Water ? fluid : blocks.lava;
                if (kind == Substance::Water && y == sea_level - 1 && frozen(col, y)) {
                    state = blocks.ice;
                }
                if (state == fluid) {
                    const std::int32_t ground = plant(wx, y, wz, col);
                    if (ground != blocks.air) {
                        state = ground;
                    }
                }
            }
            else {
                stone_above = 0;
                water_height = std::numeric_limits<int>::min();
            }

            builder.set_local(lx, index, lz, state);
        }
    }

} // namespace terila::world::worldgen
