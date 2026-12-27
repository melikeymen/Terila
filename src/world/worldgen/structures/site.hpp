#pragma once

// What a structure type is asked at one site, what the terrain does around the pieces it
// puts there, and the pieces themselves. The runner in structures.hpp walks the spread grid
// and hands each candidate site to a type; the type answers with a plan and writer.hpp lays
// that plan into a chunk. A plan keeps the templates of an assembly alive and points at
// them, so a type placing one whole template of the catalogue does not copy it for every
// chunk that asks.

#include "world/worldgen/structures/placement.hpp"
#include "world/worldgen/structures/template.hpp"
#include "world/worldgen/beardifier.hpp"
#include "world/worldgen/json_alias.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    // `terrain_adaptation` of a structure. The game feeds it into the density of the chunk
    // as a beard around every rigid piece, so the terrain meets the structure instead of
    // being stamped over by it.
    enum class TerrainAdaptation { None = 0, Bury = 1, BeardThin = 2, BeardBox = 3, Encapsulate = 4 };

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

    // A jigsaw block entity from a template's NBT.
    struct JigsawBlock {
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::int32_t z = 0;
        std::string name;
        std::string target_pool;
        std::string target_name;
        std::string final_state;
        std::string joint;
        std::string orientation;
        int placement_priority = 0;
        int selection_priority = 0;
        // Front and top directions as the game orders them (down, up, north, south, west, east).
        int front = kDirNorth;
        int top = kDirUp;
        bool has_orientation = false;
    };

    // Orientation of a jigsaw block, parsed from state properties. Kept for the tests that
    // pin the orientation text and the rotation table.
    enum class JigsawOrientation : std::uint8_t {
        NorthUp,
        SouthUp,
        EastUp,
        WestUp,
        UpNorth,
        UpSouth,
        UpEast,
        UpWest,
        DownNorth,
        DownSouth,
        DownEast,
        DownWest,
        Unknown
    };

    inline JigsawOrientation parse_orientation(std::string_view state) {
        const std::size_t orient_pos = state.find("orientation=");
        if (orient_pos == std::string_view::npos) {
            return JigsawOrientation::Unknown;
        }
        const std::size_t start = orient_pos + std::string_view("orientation=").size();
        const std::size_t end = state.find_first_of(",]", start);
        const std::string_view orient = state.substr(start, end - start);

        if (orient == "north_up") return JigsawOrientation::NorthUp;
        if (orient == "south_up") return JigsawOrientation::SouthUp;
        if (orient == "east_up") return JigsawOrientation::EastUp;
        if (orient == "west_up") return JigsawOrientation::WestUp;
        if (orient == "up_north") return JigsawOrientation::UpNorth;
        if (orient == "up_south") return JigsawOrientation::UpSouth;
        if (orient == "up_east") return JigsawOrientation::UpEast;
        if (orient == "up_west") return JigsawOrientation::UpWest;
        if (orient == "down_north") return JigsawOrientation::DownNorth;
        if (orient == "down_south") return JigsawOrientation::DownSouth;
        if (orient == "down_east") return JigsawOrientation::DownEast;
        if (orient == "down_west") return JigsawOrientation::DownWest;
        return JigsawOrientation::Unknown;
    }

    inline bool parse_direction(std::string_view name, int& out) {
        if (name == "down") { out = kDirDown; return true; }
        if (name == "up") { out = kDirUp; return true; }
        if (name == "north") { out = kDirNorth; return true; }
        if (name == "south") { out = kDirSouth; return true; }
        if (name == "west") { out = kDirWest; return true; }
        if (name == "east") { out = kDirEast; return true; }
        return false;
    }

    inline void parse_jigsaw_orientation(std::string_view state, int& front, int& top,
        bool& known) {
        known = false;
        front = kDirNorth;
        top = kDirUp;
        const std::size_t orient_pos = state.find("orientation=");
        if (orient_pos == std::string_view::npos) {
            return;
        }
        const std::size_t start = orient_pos + std::string_view("orientation=").size();
        const std::size_t end = state.find_first_of(",]", start);
        const std::string_view orient = state.substr(start, end - start);
        const std::size_t split = orient.find('_');
        if (split == std::string_view::npos) {
            return;
        }
        int first = 0;
        int second = 0;
        if (!parse_direction(orient.substr(0, split), first) ||
            !parse_direction(orient.substr(split + 1), second)) {
            return;
        }
        front = first;
        top = second;
        known = true;
    }

    // Opposite orientation for jigsaw alignment (aligned joint).
    inline JigsawOrientation opposite(JigsawOrientation o) {
        switch (o) {
            case JigsawOrientation::NorthUp: return JigsawOrientation::SouthUp;
            case JigsawOrientation::SouthUp: return JigsawOrientation::NorthUp;
            case JigsawOrientation::EastUp: return JigsawOrientation::WestUp;
            case JigsawOrientation::WestUp: return JigsawOrientation::EastUp;
            case JigsawOrientation::UpNorth: return JigsawOrientation::DownSouth;
            case JigsawOrientation::UpSouth: return JigsawOrientation::DownNorth;
            case JigsawOrientation::UpEast: return JigsawOrientation::DownWest;
            case JigsawOrientation::UpWest: return JigsawOrientation::DownEast;
            case JigsawOrientation::DownNorth: return JigsawOrientation::UpSouth;
            case JigsawOrientation::DownSouth: return JigsawOrientation::UpNorth;
            case JigsawOrientation::DownEast: return JigsawOrientation::UpWest;
            case JigsawOrientation::DownWest: return JigsawOrientation::UpEast;
            default: return JigsawOrientation::Unknown;
        }
    }

    // A quarter turn clockwise on a jigsaw orientation: the side it faces turns with the
    // piece while up and down stay on the vertical axis.
    inline JigsawOrientation rotate_orientation(JigsawOrientation orientation,
        int quarter_turns) {
        const auto turn = [](JigsawOrientation side) {
            switch (side) {
                case JigsawOrientation::NorthUp: return JigsawOrientation::EastUp;
                case JigsawOrientation::EastUp: return JigsawOrientation::SouthUp;
                case JigsawOrientation::SouthUp: return JigsawOrientation::WestUp;
                case JigsawOrientation::WestUp: return JigsawOrientation::NorthUp;
                case JigsawOrientation::UpNorth: return JigsawOrientation::UpEast;
                case JigsawOrientation::UpEast: return JigsawOrientation::UpSouth;
                case JigsawOrientation::UpSouth: return JigsawOrientation::UpWest;
                case JigsawOrientation::UpWest: return JigsawOrientation::UpNorth;
                case JigsawOrientation::DownNorth: return JigsawOrientation::DownEast;
                case JigsawOrientation::DownEast: return JigsawOrientation::DownSouth;
                case JigsawOrientation::DownSouth: return JigsawOrientation::DownWest;
                case JigsawOrientation::DownWest: return JigsawOrientation::DownNorth;
                default: return side;
            }
        };
        JigsawOrientation turned = orientation;
        for (int index = 0; index < (quarter_turns & 3); ++index) {
            turned = turn(turned);
        }
        return turned;
    }

    // One junction between two pieces, used to smooth the terrain seam between them.
    struct PieceJunction {
        std::int32_t source_x = 0;
        std::int32_t source_ground_y = 0;
        std::int32_t source_z = 0;
        std::int32_t delta_y = 0;
        bool target_rigid = false;
    };

    // A piece placed in the world during jigsaw assembly.
    struct PlacedPiece {
        StructureTemplate tmpl;
        std::int32_t origin_x = 0;
        std::int32_t origin_y = 0;
        std::int32_t origin_z = 0;
        int rotation = 0;
        int mirror = 0;
        std::int32_t pivot_x = 0;
        std::int32_t pivot_z = 0;
        int ground_delta = 0;
        bool terrain_matching = false;
        bool ignore_air = false;
        std::vector<JigsawBlock> jigsaws;
        std::vector<PieceJunction> junctions;
    };

    inline std::int32_t piece_size_x(const PlacedPiece& piece) {
        return rotated_size_x(piece.rotation, piece.tmpl.size_x, piece.tmpl.size_z);
    }

    inline std::int32_t piece_size_z(const PlacedPiece& piece) {
        return rotated_size_z(piece.rotation, piece.tmpl.size_x, piece.tmpl.size_z);
    }

    inline BeardBox piece_box(int origin_x, int origin_y, int origin_z, int rotation,
        int mirror, int pivot_x, int pivot_z, std::int32_t size_x, std::int32_t size_y,
        std::int32_t size_z);

    inline BeardBox piece_box(const PlacedPiece& piece) {
        return piece_box(piece.origin_x, piece.origin_y, piece.origin_z, piece.rotation,
            piece.mirror, piece.pivot_x, piece.pivot_z, piece.tmpl.size_x, piece.tmpl.size_y,
            piece.tmpl.size_z);
    }

    inline const StructureTemplate& template_of(const PlacedPiece& piece) {
        return piece.tmpl;
    }

    // One site of the spread grid, reduced to the numbers a type needs: where the structure
    // would stand, the ground under that point, the sea line and the biome there.
    struct SiteQuery {
        std::uint64_t seed = 0;
        std::int32_t chunk_x = 0;
        std::int32_t chunk_z = 0;
        // The block at the middle of the site chunk, where the biome is checked for the
        // structures that start on the chunk centre.
        std::int32_t centre_x = 0;
        std::int32_t centre_z = 0;
        // The first block of the site chunk, where the game starts jigsaw structures and
        // lays out whole templates.
        std::int32_t origin_x = 0;
        std::int32_t origin_z = 0;
        // The top solid block under the centre block.
        std::int32_t ground = 0;
        std::int32_t sea_level = 0;
        int biome = -1;
        // Worldgen heightmap lookups: the top non-air block of a column (water included)
        // and the first free height above it, the top solid block and the first free height
        // above the ocean floor.
        std::function<int(std::int32_t, std::int32_t)> world_surface_top;
        std::function<int(std::int32_t, std::int32_t)> world_surface_first_free;
        std::function<int(std::int32_t, std::int32_t)> ocean_floor_first_free;
        std::function<int(std::int32_t, std::int32_t)> terrain_top;
        // The terrain state of one block, before structures and features, for the types that
        // scan a column of the world while planning.
        std::function<std::int32_t(std::int32_t, int, std::int32_t)> state_at;
        std::int32_t world_min_y = -64;
        std::int32_t world_top_y = 320;
        std::function<bool(std::int32_t, int, std::int32_t)> world_opaque_at;
        std::function<bool(std::int32_t, int, std::int32_t)> floor_opaque_at;
    };

    // A number that belongs to this site alone: the turn a template is laid down with, the
    // shape picked out of a family, the seed the jigsaw assembly grows from.
    inline std::uint64_t site_hash(const SiteQuery& site, std::uint64_t salt) {
        return site_seed(site.seed, site.chunk_x, site.chunk_z, salt);
    }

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
        int mirror = 0;
        std::int32_t pivot_x = 0;
        std::int32_t pivot_z = 0;
        int ground_delta = 0;
        bool terrain_matching = false;
        bool ignore_air = false;
        std::vector<PieceJunction> junctions;
    };

    inline const StructureTemplate& template_of(const PieceView& piece) {
        return *piece.tmpl;
    }

    inline BeardBox piece_box(int origin_x, int origin_y, int origin_z, int rotation,
        int mirror, int pivot_x, int pivot_z, std::int32_t size_x, std::int32_t size_y,
        std::int32_t size_z) {
        int ax = 0, ay = 0, az = 0;
        int bx = 0, by = 0, bz = 0;
        transform_position(mirror, rotation, pivot_x, pivot_z, 0, 0, 0, ax, ay, az);
        transform_position(mirror, rotation, pivot_x, pivot_z, size_x - 1, size_y - 1,
            size_z - 1, bx, by, bz);
        BeardBox box;
        box.min_x = origin_x + std::min(ax, bx);
        box.max_x = origin_x + std::max(ax, bx);
        box.min_y = origin_y + std::min(ay, by);
        box.max_y = origin_y + std::max(ay, by);
        box.min_z = origin_z + std::min(az, bz);
        box.max_z = origin_z + std::max(az, bz);
        return box;
    }

    inline BeardBox piece_box(const PieceView& piece) {
        const StructureTemplate& tmpl = template_of(piece);
        return piece_box(piece.origin_x, piece.origin_y, piece.origin_z, piece.rotation,
            piece.mirror, piece.pivot_x, piece.pivot_z, tmpl.size_x, tmpl.size_y,
            tmpl.size_z);
    }

    // What a type decided on at a site: the assembly it had to build, plus the pieces the
    // writer lays down. The views point into `assembled`, whose buffer a move keeps.
    struct StructurePlan {
        std::vector<PlacedPiece> assembled;
        std::vector<PieceView> pieces;
        std::int32_t anchor_x = 0;
        std::int32_t anchor_y = 0;
        std::int32_t anchor_z = 0;
        bool has_anchor = false;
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
            view.mirror = piece.mirror;
            view.pivot_x = piece.pivot_x;
            view.pivot_z = piece.pivot_z;
            view.ground_delta = piece.ground_delta;
            view.terrain_matching = piece.terrain_matching;
            view.ignore_air = piece.ignore_air;
            view.junctions = piece.junctions;
            views.push_back(std::move(view));
        }
        return views;
    }

    inline StructurePlan plan_of(std::vector<PlacedPiece> assembled) {
        StructurePlan plan;
        plan.assembled = std::move(assembled);
        plan.pieces = piece_views_of(plan.assembled);
        return plan;
    }

    inline StructurePlan plan_of(std::vector<PieceView> pieces) {
        StructurePlan plan;
        plan.pieces = std::move(pieces);
        return plan;
    }

    inline const StructureTemplate& shape_for(const SiteQuery& site,
        const std::vector<StructureTemplate>& shapes) {
        return shapes[site_hash(site, 0xC2B2AE3Dull) % shapes.size()];
    }

    // A random whole number in the closed range the game's Mth.nextInt draws.
    inline int random_range(LegacyRandom& random, int min_inclusive, int max_inclusive) {
        return min_inclusive + random.next_int(max_inclusive - min_inclusive + 1);
    }

    // The world position of one template cell of a piece.
    inline void cell_world_position(const PieceView& piece, const TemplateCell& cell,
        std::int32_t& x, std::int32_t& y, std::int32_t& z) {
        int local_x = 0, local_y = 0, local_z = 0;
        transform_position(piece.mirror, piece.rotation, piece.pivot_x, piece.pivot_z, cell.x,
            cell.y, cell.z, local_x, local_y, local_z);
        x = piece.origin_x + local_x;
        y = piece.origin_y + local_y;
        z = piece.origin_z + local_z;
    }

    inline PieceView whole_piece(const StructureTemplate& tmpl, std::int32_t origin_x,
        std::int32_t origin_y, std::int32_t origin_z, int rotation, int mirror,
        std::int32_t pivot_x, std::int32_t pivot_z, bool ignore_air) {
        PieceView piece;
        piece.tmpl = &tmpl;
        piece.origin_x = origin_x;
        piece.origin_y = origin_y;
        piece.origin_z = origin_z;
        piece.rotation = rotation & 3;
        piece.mirror = mirror;
        piece.pivot_x = pivot_x;
        piece.pivot_z = pivot_z;
        piece.ignore_air = ignore_air;
        return piece;
    }

} // namespace terila::world::worldgen
