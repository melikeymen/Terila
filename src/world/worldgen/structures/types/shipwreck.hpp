#pragma once

// Shipwrecks ship as whole hulls, so this is a type of its own rather than a jigsaw
// structure: the data names three hulls and the shipwreck set places them. A wreck lies on
// the sea floor; the beached set uses the same hulls on dry ground.

#include "world/worldgen/structures/site.hpp"

#include <cstdint>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    class ShipwreckType {
    public:
        ShipwreckType(StructureSpread spread, bool underwater,
            std::vector<StructureTemplate> hulls, std::vector<int> biomes)
            : spread_(spread), underwater_(underwater), hulls_(std::move(hulls)),
              biomes_(std::move(biomes)) {}

        const StructureSpread& spread() const { return spread_; }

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

        std::vector<PieceView> plan(const SiteQuery& site) const {
            std::vector<PieceView> pieces;
            if (hulls_.empty()) {
                return pieces;
            }
            const StructureTemplate& hull = hulls_[site_hash(site, 0xC2B2AE3Dull) % hulls_.size()];
            const int rotation = static_cast<int>(site_hash(site, 0x51ED270Bull) % 4);
            PieceView piece;
            piece.tmpl = &hull;
            piece.rotation = rotation;
            piece.origin_x = site.centre_x -
                rotated_size_x(rotation, hull.size_x, hull.size_z) / 2;
            piece.origin_z = site.centre_z -
                rotated_size_z(rotation, hull.size_x, hull.size_z) / 2;
            // The hull rests on the ground, with the lower third of its box under it, so a
            // wreck sits in the sand instead of hovering over it.
            piece.origin_y = site.ground - hull.size_y * 2 / 3;
            pieces.push_back(piece);
            return pieces;
        }

    private:
        StructureSpread spread_;
        bool underwater_ = false;
        std::vector<StructureTemplate> hulls_;
        std::vector<int> biomes_;
    };

} // namespace terila::world::worldgen
