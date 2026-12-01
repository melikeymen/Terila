#pragma once

// Shipwrecks ship as whole hulls, so this is a type of its own rather than a jigsaw
// structure: the data names three hulls and the shipwreck set places them. A wreck lies on
// the sea floor; the beached set uses the same hulls on dry ground.

#include "world/worldgen/structures/site.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    class ShipwreckType {
    public:
        ShipwreckType(StructureSpread spread, bool underwater,
            std::vector<StructureTemplate> hulls, std::vector<int> biomes)
            : spread_(spread), underwater_(underwater), hulls_(std::move(hulls)),
              biomes_(std::move(biomes)) {
            // A hull is laid centred on its site, so it reaches half its longer side, rounded
            // up to whole chunks. The runner skips the sites farther than this before it asks
            // the terrain for their ground.
            for (const StructureTemplate& hull : hulls_) {
                const std::int32_t span = std::max(hull.size_x, hull.size_z);
                reach_chunks_ = std::max(reach_chunks_, (span / 2 + 8) / 16 + 1);
            }
        }

        const StructureSpread& spread() const { return spread_; }

        std::int32_t reach_chunks() const { return reach_chunks_; }

        // A hull on the sea floor is buried by the sand around it, one on the beach meets
        // the ground it was left on.
        TerrainAdaptation adaptation() const { return TerrainAdaptation::BeardThin; }

        // The waterline decides which of the two wrecks a site may hold.
        bool wants(const SiteQuery& site) const {
            if (hulls_.empty()) {
                return false;
            }
            if (underwater_ ? (site.ground >= site.sea_level)
                            : (site.ground < site.sea_level)) {
                return false;
            }
            return site_in_biomes(site, biomes_);
        }

        StructurePlan plan(const SiteQuery& site) const {
            if (hulls_.empty()) {
                return StructurePlan{};
            }
            return plan_of(std::vector<PieceView>{ centred_ruin(shape_for(site, hulls_), site) });
        }

    private:
        StructureSpread spread_;
        bool underwater_ = false;
        std::vector<StructureTemplate> hulls_;
        std::vector<int> biomes_;
        std::int32_t reach_chunks_ = 1;
    };

} // namespace terila::world::worldgen
