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

        std::vector<PieceView> plan(const SiteQuery& site) const {
            std::vector<PieceView> pieces;
            if (shapes_.empty()) {
                return pieces;
            }
            const StructureTemplate& shape =
                shapes_[site_hash(site, 0xC2B2AE3Dull) % shapes_.size()];
            const int rotation = static_cast<int>(site_hash(site, 0x51ED270Bull) % 4);
            PieceView piece;
            piece.tmpl = &shape;
            piece.rotation = rotation;
            piece.origin_x = site.centre_x -
                rotated_size_x(rotation, shape.size_x, shape.size_z) / 2;
            piece.origin_z = site.centre_z -
                rotated_size_z(rotation, shape.size_x, shape.size_z) / 2;
            // Two thirds of the shape stand above the ground, the rest is the buried part
            // the game's own portal placement leaves in the dirt.
            piece.origin_y = site.ground - shape.size_y * 2 / 3;
            pieces.push_back(piece);
            return pieces;
        }

    private:
        StructureSpread spread_;
        std::vector<StructureTemplate> shapes_;
        std::vector<int> biomes_;
    };

} // namespace terila::world::worldgen
