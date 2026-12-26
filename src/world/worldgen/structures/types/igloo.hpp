#pragma once

// Igloos are a small stack of templates. The top igloo sits at the chunk corner, and half
// the time a hidden basement of ladder pieces and a laboratory is dug below it. Every piece
// takes its own height from the world surface above its entrance, and the trapdoor in the
// igloo floor stays only when a ladder reaches it; otherwise the game swaps it for snow.

#include "world/worldgen/structures/site.hpp"

#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    class IglooType {
    public:
        IglooType(StructureSpread spread, std::vector<int> biomes, StateTextResolver resolve)
            : spread_(std::move(spread)), biomes_(std::move(biomes)),
              resolve_(std::move(resolve)) {
            loaded_ = load("minecraft:igloo/top", top_) &&
                load("minecraft:igloo/middle", middle_) &&
                load("minecraft:igloo/bottom", bottom_);
        }

        const StructureSpread& spread() const { return spread_; }

        bool loaded() const { return loaded_; }

        std::int32_t reach_chunks() const { return 2; }

        TerrainAdaptation adaptation() const { return TerrainAdaptation::None; }

        bool wants(const SiteQuery& site) const {
            return loaded_ && site_in_biomes(site, biomes_);
        }

        StructurePlan plan(const SiteQuery& site) const {
            if (!loaded_) {
                return StructurePlan{};
            }
            LegacyRandom random;
            random.set_large_feature_seed(static_cast<std::int64_t>(site.seed), site.chunk_x,
                site.chunk_z);
            const int rotation = random.next_int(4);
            const bool basement = random.next_double() < 0.5;
            int depth = 0;
            if (basement) {
                depth = random.next_int(8) + 4;
            }

            struct Request {
                const StructureTemplate* tmpl;
                std::int32_t pivot_x;
                std::int32_t pivot_z;
                std::int32_t offset_x;
                std::int32_t offset_y;
                std::int32_t offset_z;
                int below;
            };
            std::vector<Request> requests;
            if (basement) {
                requests.push_back(Request{ &bottom_, 3, 7, 0, -3, -2, depth * 3 });
                for (int index = 0; index < depth - 1; ++index) {
                    requests.push_back(Request{ &middle_, 1, 1, 2, -3, 4, index * 3 });
                }
            }
            requests.push_back(Request{ &top_, 3, 5, 0, 0, 0, 0 });

            std::vector<PlacedPiece> pieces;
            for (const Request& request : requests) {
                const std::int32_t origin_x = site.origin_x + request.offset_x;
                const std::int32_t origin_z = site.origin_z + request.offset_z;
                int rel_x = 0, rel_y = 0, rel_z = 0;
                transform_position(0, rotation, request.pivot_x, request.pivot_z,
                    3 - request.offset_x, 0, -request.offset_z, rel_x, rel_y, rel_z);
                const std::int32_t entrance_x = origin_x + rel_x;
                const std::int32_t entrance_z = origin_z + rel_z;
                const int height = site.world_surface_top
                    ? site.world_surface_top(entrance_x, entrance_z)
                    : site.ground;
                PlacedPiece piece;
                piece.tmpl = *request.tmpl;
                piece.origin_x = origin_x;
                piece.origin_y = height - 1 + request.offset_y - request.below;
                piece.origin_z = origin_z;
                piece.rotation = rotation;
                piece.pivot_x = request.pivot_x;
                piece.pivot_z = request.pivot_z;
                piece.ground_delta = 1;
                pieces.push_back(std::move(piece));
            }

            // The trapdoor of the igloo floor is sealed with snow unless a ladder from the
            // hidden basement reaches it.
            PlacedPiece& top = pieces.back();
            const TemplateCell* trapdoor = nullptr;
            std::int32_t trapdoor_x = 0, trapdoor_y = 0, trapdoor_z = 0;
            for (const TemplateCell& cell : top.tmpl.cells) {
                if (cell.x == 3 && cell.y == 0 && cell.z == 5) {
                    trapdoor = &cell;
                    break;
                }
            }
            if (trapdoor != nullptr) {
                int local_x = 0, local_y = 0, local_z = 0;
                transform_position(0, top.rotation, top.pivot_x, top.pivot_z, 3, 0, 5,
                    local_x, local_y, local_z);
                trapdoor_x = top.origin_x + local_x;
                trapdoor_y = top.origin_y + local_y;
                trapdoor_z = top.origin_z + local_z;
                bool ladder_below = false;
                for (std::size_t index = 0; index + 1 < pieces.size() && !ladder_below;
                     ++index) {
                    const PieceView view = view_of(pieces[index]);
                    for (const TemplateCell& cell : view.tmpl->cells) {
                        if (cell.state == 0 || cell.state == kStructureVoid) {
                            continue;
                        }
                        std::int32_t wx = 0, wy = 0, wz = 0;
                        cell_world_position(view, cell, wx, wy, wz);
                        if (wx == trapdoor_x && wy == trapdoor_y - 1 && wz == trapdoor_z) {
                            ladder_below = true;
                            break;
                        }
                    }
                }
                const bool ground_below = site.terrain_top
                    ? site.terrain_top(trapdoor_x, trapdoor_z) >= trapdoor_y - 1
                    : site.ground >= trapdoor_y - 1;
                if (!ladder_below && ground_below) {
                    const std::int32_t snow = resolve_ ? resolve_("minecraft:snow_block") : 0;
                    for (TemplateCell& cell : top.tmpl.cells) {
                        if (&cell == trapdoor) {
                            cell.state = snow;
                            break;
                        }
                    }
                }
            }
            return plan_of(std::move(pieces));
        }

    private:
        static PieceView view_of(const PlacedPiece& piece) {
            PieceView view;
            view.tmpl = &piece.tmpl;
            view.origin_x = piece.origin_x;
            view.origin_y = piece.origin_y;
            view.origin_z = piece.origin_z;
            view.rotation = piece.rotation;
            view.mirror = piece.mirror;
            view.pivot_x = piece.pivot_x;
            view.pivot_z = piece.pivot_z;
            view.ground_delta = piece.ground_delta;
            view.terrain_matching = piece.terrain_matching;
            view.ignore_air = piece.ignore_air;
            return view;
        }

        bool load(std::string_view id, StructureTemplate& out) const {
            return load_template(id, resolve_, out) && !out.empty();
        }

        StructureSpread spread_;
        std::vector<int> biomes_;
        StateTextResolver resolve_;
        StructureTemplate top_;
        StructureTemplate middle_;
        StructureTemplate bottom_;
        bool loaded_ = false;
    };

} // namespace terila::world::worldgen
