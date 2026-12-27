#pragma once

// Buried treasure is one chest under a beach. The site starts at the chunk offset (9, 90, 9)
// and walks down the column from the ocean floor at the first free block until the block
// under the current cell is sandstone, stone, andesite, granite or diorite. It then softens
// the air and liquid around that cell with the cell's own block or sand, fills the hole under
// the loose neighbours with the block below, and puts the chest at the cell. Chest loot stays
// out because structure pieces here do not write block entities.

#include "world/worldgen/structures/site.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    class BuriedTreasureType {
    public:
        BuriedTreasureType(StructureSpread spread, std::vector<int> biomes,
            StateTextResolver resolve)
            : spread_(std::move(spread)), biomes_(std::move(biomes)),
              resolve_(std::move(resolve)) {}

        const StructureSpread& spread() const { return spread_; }

        std::int32_t reach_chunks() const { return 1; }

        TerrainAdaptation adaptation() const { return TerrainAdaptation::None; }

        bool wants(const SiteQuery& site) const {
            return site_in_biomes(site, biomes_);
        }

        StructurePlan plan(const SiteQuery& site) const {
            if (!site.state_at) {
                return StructurePlan{};
            }
            const std::int32_t x = site.origin_x + 9;
            const std::int32_t z = site.origin_z + 9;
            const std::int32_t air = resolve_ ? resolve_("minecraft:air") : 0;
            const std::int32_t water = resolve_ ? resolve_("minecraft:water") : 0;
            const std::int32_t lava = resolve_ ? resolve_("minecraft:lava") : 0;
            const std::int32_t sand = resolve_ ? resolve_("minecraft:sand") : 0;
            const std::int32_t sandstone = resolve_ ? resolve_("minecraft:sandstone") : 0;
            const std::int32_t stone = resolve_ ? resolve_("minecraft:stone") : 0;
            const std::int32_t andesite = resolve_ ? resolve_("minecraft:andesite") : 0;
            const std::int32_t granite = resolve_ ? resolve_("minecraft:granite") : 0;
            const std::int32_t diorite = resolve_ ? resolve_("minecraft:diorite") : 0;
            const auto hard = [&](std::int32_t state) {
                return state == sandstone || state == stone || state == andesite ||
                    state == granite || state == diorite;
            };
            const auto loose = [&](std::int32_t state) {
                return state == air || state == water || state == lava;
            };

            int y = site.terrain_top ? site.terrain_top(x, z) + 1
                                     : (site.ocean_floor_first_free
                                               ? site.ocean_floor_first_free(x, z)
                                               : site.ground + 1);
            std::map<std::tuple<std::int32_t, std::int32_t, std::int32_t>, std::int32_t> cells;
            while (y > site.world_min_y) {
                const std::int32_t current = site.state_at(x, y, z);
                const std::int32_t below = site.state_at(x, y - 1, z);
                if (!hard(below)) {
                    --y;
                    continue;
                }
                const std::int32_t soft = loose(current) ? sand : current;
                // The six neighbours in the game's direction order, with the cell relative
                // to the chest.
                const int offsets[6][3] = { { 0, -1, 0 }, { 0, 1, 0 }, { 0, 0, -1 },
                    { 0, 0, 1 }, { -1, 0, 0 }, { 1, 0, 0 } };
                for (const auto& offset : offsets) {
                    const std::int32_t rx = x + offset[0];
                    const std::int32_t ry = y + offset[1];
                    const std::int32_t rz = z + offset[2];
                    if (!loose(site.state_at(rx, ry, rz))) {
                        continue;
                    }
                    const std::int32_t under = site.state_at(rx, ry - 1, rz);
                    const bool up = offset[1] == 1;
                    if (!up && loose(under)) {
                        cells[{ rx, ry, rz }] = below;
                    }
                    else {
                        cells[{ rx, ry, rz }] = soft;
                    }
                }
                cells[{ x, y, z }] = chest_state(site, cells, x, y, z);
                return single_piece(std::move(cells), x, y, z);
            }
            return StructurePlan{};
        }

    private:
        std::int32_t chest_state(const SiteQuery& site,
            const std::map<std::tuple<std::int32_t, std::int32_t, std::int32_t>, std::int32_t>&
                cells,
            std::int32_t chest_x, int chest_y, std::int32_t chest_z) const {
            if (!resolve_) {
                return 0;
            }
            const std::int32_t air = resolve_("minecraft:air");
            const std::int32_t water = resolve_("minecraft:water");
            const std::int32_t lava = resolve_("minecraft:lava");
            const std::int32_t chest = resolve_("minecraft:chest");
            const auto solid = [&](std::int32_t state) {
                return state != air && state != water && state != lava && state != chest;
            };
            // Reorientation only needs the horizontals; the game checks them in this order.
            const int dx[4] = { 0, 1, 0, -1 };
            const int dz[4] = { -1, 0, 1, 0 };
            const char* opposite[4] = { "south", "west", "north", "east" };
            const auto state_of = [&](std::int32_t x, int y, std::int32_t z) {
                const auto found = cells.find({ x, y, z });
                if (found != cells.end()) {
                    return found->second;
                }
                return site.state_at ? site.state_at(x, y, z) : std::int32_t{ 0 };
            };
            const std::int32_t chest_state = resolve_("minecraft:chest");
            int solid_count = 0;
            int solid_side = -1;
            for (int index = 0; index < 4; ++index) {
                const std::int32_t state =
                    state_of(chest_x + dx[index], chest_y, chest_z + dz[index]);
                if (state == chest_state) {
                    return resolve_("minecraft:chest[facing=north,type=single,waterlogged=false]");
                }
                if (solid(state)) {
                    ++solid_count;
                    solid_side = index;
                }
            }
            if (solid_count == 1) {
                const std::string text = std::string("minecraft:chest[facing=") +
                    opposite[solid_side] + ",type=single,waterlogged=false]";
                return resolve_(text);
            }
            return resolve_("minecraft:chest[facing=north,type=single,waterlogged=false]");
        }

        StructurePlan single_piece(
            std::map<std::tuple<std::int32_t, std::int32_t, std::int32_t>, std::int32_t> cells,
            std::int32_t anchor_x, std::int32_t anchor_y, std::int32_t anchor_z) const {
            (void)anchor_x;
            (void)anchor_y;
            (void)anchor_z;
            std::int32_t low_x = 0, high_x = 0, low_y = 0, high_y = 0, low_z = 0, high_z = 0;
            bool first = true;
            for (const auto& [position, state] : cells) {
                (void)state;
                if (first) {
                    low_x = high_x = std::get<0>(position);
                    low_y = high_y = std::get<1>(position);
                    low_z = high_z = std::get<2>(position);
                    first = false;
                }
                low_x = std::min(low_x, std::get<0>(position));
                high_x = std::max(high_x, std::get<0>(position));
                low_y = std::min(low_y, std::get<1>(position));
                high_y = std::max(high_y, std::get<1>(position));
                low_z = std::min(low_z, std::get<2>(position));
                high_z = std::max(high_z, std::get<2>(position));
            }
            StructureTemplate tmpl;
            tmpl.size_x = high_x - low_x + 1;
            tmpl.size_y = high_y - low_y + 1;
            tmpl.size_z = high_z - low_z + 1;
            tmpl.cells.reserve(cells.size());
            for (const auto& [position, state] : cells) {
                TemplateCell cell;
                cell.x = std::get<0>(position) - low_x;
                cell.y = std::get<1>(position) - low_y;
                cell.z = std::get<2>(position) - low_z;
                cell.state = state;
                tmpl.cells.push_back(cell);
            }
            PlacedPiece piece;
            piece.tmpl = std::move(tmpl);
            piece.origin_x = low_x;
            piece.origin_y = low_y;
            piece.origin_z = low_z;
            piece.ground_delta = 1;
            return plan_of(std::vector<PlacedPiece>{ std::move(piece) });
        }

        StructureSpread spread_;
        std::vector<int> biomes_;
        StateTextResolver resolve_;
    };

} // namespace terila::world::worldgen
