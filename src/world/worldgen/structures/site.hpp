#pragma once

// What a structure type is asked at one site, and what the terrain does around the pieces it
// puts there. The runner in structures.hpp walks the spread grid and hands each candidate
// site to a type; the type decides whether it wants that site and which pieces stand on it.
// A piece is passed to the writer as a view, so a type that places one whole template does
// not copy it for every chunk that asks.

#include "world/worldgen/structures/jigsaw.hpp"
#include "world/worldgen/structures/placement.hpp"
#include "world/worldgen/structures/template.hpp"

#include <algorithm>
#include <cstdint>
#include <string_view>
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
        return terrain::detail::hash64(site.seed ^
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(site.chunk_x)) << 32) ^
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(site.chunk_z)) ^ salt);
    }

    // A structure with an empty biome list goes anywhere; otherwise the site's biome has to
    // be one of the ids its data names.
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

        bool empty() const { return tmpl == nullptr || tmpl->cells.empty(); }
    };

    inline PieceView piece_view_of(const PlacedPiece& piece) {
        PieceView view;
        view.tmpl = &piece.tmpl;
        view.origin_x = piece.origin_x;
        view.origin_y = piece.origin_y;
        view.origin_z = piece.origin_z;
        view.rotation = piece.rotation;
        view.terrain_matching = piece.terrain_matching;
        return view;
    }

    inline std::vector<PieceView> piece_views_of(const std::vector<PlacedPiece>& pieces) {
        std::vector<PieceView> views;
        views.reserve(pieces.size());
        for (const PlacedPiece& piece : pieces) {
            views.push_back(piece_view_of(piece));
        }
        return views;
    }

    inline std::int32_t view_size_x(const PieceView& piece) {
        return rotated_size_x(piece.rotation, piece.tmpl->size_x, piece.tmpl->size_z);
    }

    inline std::int32_t view_size_z(const PieceView& piece) {
        return rotated_size_z(piece.rotation, piece.tmpl->size_x, piece.tmpl->size_z);
    }

} // namespace terila::world::worldgen
