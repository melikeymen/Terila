#pragma once

// Ruined portals are the structures the game places from whole templates instead of
// assembling them from pools, so they get their own type: the data names thirteen portal
// shapes, the set places one every few hundred blocks, and a portal only stands on dry land
// in the biomes its tag names.

#include "world/worldgen/structures/site.hpp"

#include <cstdint>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    class RuinedPortalType {
    public:
        RuinedPortalType(StructureSpread spread, std::vector<StructureTemplate> shapes,
            std::vector<int> biomes)
            : spread_(spread), shapes_(std::move(shapes)), biomes_(std::move(biomes)) {}

        const StructureSpread& spread() const { return spread_; }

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
    };

} // namespace terila::world::worldgen
