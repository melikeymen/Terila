#pragma once

// Ruined portals are the structures the game places from whole templates instead of
// assembling them from pools, so they get their own type: the data names thirteen portal
// shapes, the set places one every few hundred blocks, and a portal only stands on dry land
// in the biomes its tag names.

#include "world/worldgen/structures/site.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    class RuinedPortalType {
    public:
        RuinedPortalType(StructureSpread spread, std::vector<StructureTemplate> shapes,
            std::vector<int> biomes)
            : spread_(spread), shapes_(std::move(shapes)), biomes_(std::move(biomes)) {
            // A shape is laid centred on its site, so it reaches half its wider side, rounded
            // up to whole chunks. The runner skips the sites farther than this before it asks
            // the terrain for their ground.
            for (const StructureTemplate& shape : shapes_) {
                const std::int32_t span = std::max(shape.size_x, shape.size_z);
                reach_chunks_ = std::max(reach_chunks_, (span / 2 + 8) / 16 + 1);
            }
        }

        const StructureSpread& spread() const { return spread_; }

        std::int32_t reach_chunks() const { return reach_chunks_; }

        // A portal is a surface ruin: its buried part stays buried and the ground around it
        // meets its floor.
        TerrainAdaptation adaptation() const { return TerrainAdaptation::BeardThin; }

        // Dry land only, and only in a biome the structure's tag expands to.
        bool wants(const SiteQuery& site) const {
            if (shapes_.empty() || site.ground < site.sea_level) {
                return false;
            }
            return site_in_biomes(site, biomes_);
        }

        StructurePlan plan(const SiteQuery& site) const {
            if (shapes_.empty()) {
                return StructurePlan{};
            }
            return plan_of(std::vector<PieceView>{ centred_ruin(shape_for(site, shapes_), site) });
        }

    private:
        StructureSpread spread_;
        std::vector<StructureTemplate> shapes_;
        std::vector<int> biomes_;
        std::int32_t reach_chunks_ = 1;
    };

} // namespace terila::world::worldgen
