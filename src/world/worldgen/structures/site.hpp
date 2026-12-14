#pragma once

// What a structure type is asked at one site, what the terrain does around the pieces it
// puts there, and the pieces themselves. The runner in structures.hpp walks the spread grid
// and hands each candidate site to a type; the type answers with a plan and writer.hpp lays
// that plan into a chunk. A plan keeps the templates of an assembly alive and points at
// them, so a type placing one whole template of the catalogue does not copy it for every
// chunk that asks.

#include "world/worldgen/structures/jigsaw.hpp"
#include "world/worldgen/structures/placement.hpp"
#include "world/worldgen/structures/template.hpp"

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    // `terrain_adaptation` of a structure. The game feeds it into the density of the chunk
    // as a beard around every piece; a generator that writes its structures after the
    // terrain can only raise the ground to a piece's floor and seal the space above it,
    // which is what the writer does with these values.
    enum class TerrainAdaptation { None, Bury, BeardThin, BeardBox, Encapsulate };

    inline TerrainAdaptation terrain_adaptation_from(std::string_view name) {
        if (name.rfind("minecraft:", 0) == 0) {
            name.remove_prefix(10);
        }
        if (name == "bury") {
            return TerrainAdaptation::Bury;
        }
        if (name == "beard_thin") {
            return TerrainAdaptation::BeardThin;
        }
        if (name == "beard_box") {
            return TerrainAdaptation::BeardBox;
        }
        if (name == "encapsulate") {
            return TerrainAdaptation::Encapsulate;
        }
        return TerrainAdaptation::None;
    }

    // One site of the spread grid, reduced to the numbers a type needs: where the structure
    // would stand, the ground under that point, the sea line and the biome there.
    struct SiteQuery {
        std::uint64_t seed = 0;
        std::int32_t chunk_x = 0;
        std::int32_t chunk_z = 0;
        std::int32_t centre_x = 0;
        std::int32_t centre_z = 0;
        std::int32_t ground = 0;
        std::int32_t sea_level = 0;
        int biome = -1;
    };

    // A number that belongs to this site alone: the turn a template is laid down with, the
    // shape picked out of a family, the seed the jigsaw assembly grows from.
    inline std::uint64_t site_hash(const SiteQuery& site, std::uint64_t salt) {
        return site_seed(site.seed, site.chunk_x, site.chunk_z, salt);
    }

    // A structure whose data names no biome at all goes anywhere; otherwise the site's biome
    // has to be one of the ids its data names. A structure that names biomes none of which
    // resolved is not the same thing and never reaches this point: it is left out at load.
    inline bool site_in_biomes(const SiteQuery& site, const std::vector<int>& biomes) {
        return biomes.empty() ||
            std::find(biomes.begin(), biomes.end(), site.biome) != biomes.end();
    }

    // A piece laid where it stands, pointing at the template it is drawn from.
    struct PieceView {
        const StructureTemplate* tmpl = nullptr;
        std::int32_t origin_x = 0;
        std::int32_t origin_y = 0;
        std::int32_t origin_z = 0;
        int rotation = 0;
        bool terrain_matching = false;
    };

    // The template a piece is drawn from, so the writer reads an assembled piece and a
    // catalogue piece the same way.
    inline const StructureTemplate& template_of(const PieceView& piece) {
        return *piece.tmpl;
    }

    inline const StructureTemplate& template_of(const PlacedPiece& piece) {
        return piece.tmpl;
    }

    // What a type decided on at a site: the assembly it had to build, plus the pieces the
    // writer lays down. The views point into `assembled`, whose buffer a move keeps.
    struct StructurePlan {
        std::vector<PlacedPiece> assembled;
        std::vector<PieceView> pieces;
    };

    inline std::vector<PieceView> piece_views_of(const std::vector<PlacedPiece>& pieces) {
        std::vector<PieceView> views;
        views.reserve(pieces.size());
        for (const PlacedPiece& piece : pieces) {
            PieceView view;
            view.tmpl = &piece.tmpl;
            view.origin_x = piece.origin_x;
            view.origin_y = piece.origin_y;
            view.origin_z = piece.origin_z;
            view.rotation = piece.rotation;
            view.terrain_matching = piece.terrain_matching;
            views.push_back(view);
        }
        return views;
    }

    // An assembled plan: the pieces are moved in first, because the views point into them.
    inline StructurePlan plan_of(std::vector<PlacedPiece> assembled) {
        StructurePlan plan;
        plan.assembled = std::move(assembled);
        plan.pieces = piece_views_of(plan.assembled);
        return plan;
    }

    // A plan whose pieces point at templates the type keeps itself, such as a catalogue of
    // whole shapes loaded at startup.
    inline StructurePlan plan_of(std::vector<PieceView> pieces) {
        StructurePlan plan;
        plan.pieces = std::move(pieces);
        return plan;
    }

    // The shape a site draws from a family of whole templates. The draw is the site's own
    // hash, so a site keeps the same shape however often it is asked.
    inline const StructureTemplate& shape_for(const SiteQuery& site,
        const std::vector<StructureTemplate>& shapes) {
        return shapes[site_hash(site, 0xC2B2AE3Dull) % shapes.size()];
    }

    // A whole template laid centred on the site with two thirds of its box under the ground:
    // the buried part stays buried and the top stands proud of the surface.
    inline PieceView centred_ruin(const StructureTemplate& shape, const SiteQuery& site) {
        const int rotation = static_cast<int>(site_hash(site, 0x51ED270Bull) % 4);
        PieceView piece;
        piece.tmpl = &shape;
        piece.rotation = rotation;
        piece.origin_x = site.centre_x -
            rotated_size_x(rotation, shape.size_x, shape.size_z) / 2;
        piece.origin_z = site.centre_z -
            rotated_size_z(rotation, shape.size_x, shape.size_z) / 2;
        piece.origin_y = site.ground - shape.size_y * 2 / 3;
        return piece;
    }

} // namespace terila::world::worldgen
