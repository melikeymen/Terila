#pragma once

// The jigsaw structure type: one type for every structure the data builds from a start pool
// (villages, outposts, ancient cities, trial chambers, trail ruins, bastions). What differs
// between them is data, not code: the pool to start from, the height to start at, how far the
// pieces may grow and how the terrain is made to meet them. The start stands at the first
// block of the site chunk, and a structure that projects its start onto the heightmap takes
// its bottom height from the first free block of the world surface under its center.

#include "world/worldgen/structures/catalog.hpp"
#include "world/worldgen/structures/jigsaw.hpp"
#include "world/worldgen/structures/site.hpp"

#include <cstdint>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    class JigsawStructureType {
    public:
        JigsawStructureType(const JigsawSpec& spec, StructureSpread spread,
            std::vector<int> biomes, StateTextResolver state, StateRotator rotate = {})
            : spec_(spec), spread_(std::move(spread)), biomes_(std::move(biomes)),
              state_(std::move(state)), rotate_(std::move(rotate)) {
            max_depth_ = spec_.size > 0 ? spec_.size : kJigsawDepth;
            max_distance_ = spec_.max_distance > 0 ? spec_.max_distance : kJigsawReach;
            max_pieces_ = kJigsawPieces + max_depth_ * kJigsawPiecesPerLayer;
        }

        const StructureSpread& spread() const { return spread_; }

        std::int32_t reach_chunks() const { return (max_distance_ + 64) / 16 + 1; }

        TerrainAdaptation adaptation() const {
            return terrain_adaptation_from(spec_.terrain_adaptation);
        }

        bool wants(const SiteQuery& site) const {
            return site_in_biomes(site, biomes_);
        }

        StructurePlan plan(const SiteQuery& site) const {
            std::int32_t start_height = spec_.has_height ? spec_.height_min : 0;
            int pre_draws = 0;
            if (spec_.has_height && spec_.height_max > spec_.height_min) {
                LegacyRandom random;
                random.set_large_feature_seed(static_cast<std::int64_t>(site.seed),
                    site.chunk_x, site.chunk_z);
                const int span = spec_.height_max - spec_.height_min + 1;
                start_height = spec_.height_min + random.next_int(span);
                pre_draws = 1;
            }

            JigsawPlacementContext context;
            context.resolve = &state_;
            context.start_pool_id = spec_.start_pool;
            context.seed = site.seed;
            context.chunk_x = site.chunk_x;
            context.chunk_z = site.chunk_z;
            context.start_y = start_height;
            context.random_pre_draws = pre_draws;
            context.project_start_to_heightmap = spec_.project_start_to_heightmap;
            context.max_depth = max_depth_;
            context.max_pieces = 2048;
            context.max_horizontal = max_distance_;
            context.max_vertical = 384;
            context.world_min_y = -64;
            context.world_max_y = 320;
            context.expansion_hack = spec_.use_expansion_hack;
            context.start_jigsaw_name = spec_.start_jigsaw_name;
            context.world_surface_first_free = site.world_surface_first_free
                ? site.world_surface_first_free
                : std::function<int(std::int32_t, std::int32_t)>(
                      [](std::int32_t, std::int32_t) { return 0; });

            JigsawPlacementResult result = assemble_jigsaw_planned(context);
            StructurePlan plan = plan_of(std::move(result.pieces));
            plan.anchor_x = result.anchor_x;
            plan.anchor_y = result.anchor_y;
            plan.anchor_z = result.anchor_z;
            plan.has_anchor = result.has_anchor;
            return plan;
        }

    private:
        JigsawSpec spec_;
        StructureSpread spread_;
        std::vector<int> biomes_;
        StateTextResolver state_;
        StateRotator rotate_;
        int max_depth_ = kJigsawDepth;
        int max_distance_ = kJigsawReach;
        int max_pieces_ = kJigsawPieces;
    };

} // namespace terila::world::worldgen
