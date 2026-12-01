#pragma once

// The jigsaw structure type: one type for every structure the data builds from a start pool
// (villages, outposts, ancient cities, trial chambers, trail ruins, bastions). What differs
// between them is data, not code: the pool to start from, the height to start at, how far the
// pieces may grow and how the terrain is made to meet them.
//
// The start height matters for more than looks. A structure that names no range sits at its
// absolute height (ancient cities at -27, bastions at 33); trial chambers name a uniform
// range from -40 to -20, so they are always under the ground; and a structure that projects
// its start onto the heightmap adds the ground under the site to its own height, which is
// what lifts a village onto the surface and keeps a trail ruin fifteen blocks below it.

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
            : spec_(spec), spread_(spread), biomes_(std::move(biomes)),
              state_(std::move(state)), rotate_(std::move(rotate)) {
            max_depth_ = spec_.size > 0 ? spec_.size : kJigsawDepth;
            max_distance_ = spec_.max_distance > 0 ? spec_.max_distance : kJigsawReach;
            max_pieces_ = kJigsawPieces + max_depth_ * kJigsawPiecesPerLayer;
        }

        const StructureSpread& spread() const { return spread_; }

        // How far from the site a piece of this assembly can put a block: the reach every piece
        // centre stays inside, plus the widest template a pool of this build carries. The runner
        // skips the sites farther than this before it asks the terrain for their ground.
        std::int32_t reach_chunks() const { return (max_distance_ + 64) / 16 + 1; }

        TerrainAdaptation adaptation() const {
            return terrain_adaptation_from(spec_.terrain_adaptation);
        }

        bool wants(const SiteQuery& site) const {
            return site_in_biomes(site, biomes_);
        }

        StructurePlan plan(const SiteQuery& site) const {
            std::int32_t origin_y =
                spec_.sample_start_height(site.seed, site.chunk_x, site.chunk_z);
            if (spec_.project_start_to_heightmap) {
                // The game adds the first free height under the site to the start height, so
                // the same number means "on the surface" for a village and "this far below
                // it" for a ruin.
                origin_y += site.ground;
            }
            return plan_of(assemble_jigsaw(spec_.start_pool, state_, site.centre_x, origin_y,
                site.centre_z, site_hash(site, 0x9E3779B97F4A7C15ull), max_pieces_, max_depth_,
                max_distance_, rotate_));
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
