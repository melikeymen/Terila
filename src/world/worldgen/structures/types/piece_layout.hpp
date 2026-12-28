#pragma once

// Shared helpers for the single-piece structures that are built from a fixed block plan
// instead of an extracted template. A layout holds block state text in the piece's own
// unrotated frame; when the plan is finished it is turned onto the world with the same
// quarter turn and mirror the game gives a piece of that orientation, and every state that
// names a horizontal direction is turned with it.

#include "world/worldgen/structures/site.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    // Orientations in the game's horizontal plane order: north, east, south, west.
    inline constexpr int kPieceNorth = 0;
    inline constexpr int kPieceEast = 1;
    inline constexpr int kPieceSouth = 2;
    inline constexpr int kPieceWest = 3;

    inline std::string piece_direction_name(int side) {
        switch (side & 3) {
            case 0: return "north";
            case 1: return "east";
            case 2: return "south";
            default: return "west";
        }
    }

    inline int piece_opposite_side(int side) {
        return (side + 2) & 3;
    }

    inline int piece_clockwise_side(int side) {
        return (side + 1) & 3;
    }

    // The mirror and clockwise quarter turns a piece orientation carries.
    inline int piece_mirror_of(int orientation) {
        return orientation == kPieceSouth || orientation == kPieceWest ? 1 : 0;
    }

    inline int piece_rotation_of(int orientation) {
        return orientation == kPieceEast || orientation == kPieceWest ? 1 : 0;
    }

    inline std::string transform_piece_direction(std::string side, int mirror, int rotation) {
        if (mirror == 1) {
            if (side == "north") side = "south";
            else if (side == "south") side = "north";
        }
        else if (mirror == 2) {
            if (side == "east") side = "west";
            else if (side == "west") side = "east";
        }
        if ((rotation & 3) == 1) {
            if (side == "north") side = "east";
            else if (side == "east") side = "south";
            else if (side == "south") side = "west";
            else if (side == "west") side = "north";
        }
        else if ((rotation & 3) == 2) {
            if (side == "north") side = "south";
            else if (side == "south") side = "north";
            else if (side == "east") side = "west";
            else if (side == "west") side = "east";
        }
        else if ((rotation & 3) == 3) {
            if (side == "north") side = "west";
            else if (side == "west") side = "south";
            else if (side == "south") side = "east";
            else if (side == "east") side = "north";
        }
        return side;
    }

    inline std::string transform_piece_state(const std::string& text, int mirror, int rotation) {
        if (mirror == 0 && (rotation & 3) == 0) {
            return text;
        }
        const std::size_t bracket = text.find('[');
        if (bracket == std::string::npos) {
            return text;
        }
        std::string out = text.substr(0, bracket);
        out.push_back('[');
        std::size_t at = bracket + 1;
        bool first = true;
        while (at < text.size()) {
            const std::size_t end = text.find_first_of(",]", at);
            if (end == std::string::npos) {
                break;
            }
            const std::string_view pair(text.data() + at, end - at);
            const std::size_t equals = pair.find('=');
            if (equals != std::string_view::npos) {
                std::string key(pair.substr(0, equals));
                std::string value(pair.substr(equals + 1));
                if (key == "north" || key == "south" || key == "east" || key == "west") {
                    key = transform_piece_direction(key, mirror, rotation);
                }
                else if (key == "facing") {
                    value = transform_piece_direction(value, mirror, rotation);
                }
                if (!first) {
                    out.push_back(',');
                }
                first = false;
                out += key;
                out.push_back('=');
                out += value;
            }
            at = end + 1;
        }
        out.push_back(']');
        return out;
    }

    inline std::string piece_block_name(std::string_view text) {
        const std::size_t bracket = text.find('[');
        return std::string(bracket == std::string_view::npos ? text : text.substr(0, bracket));
    }

    // Maps a local coordinate of a width x depth plan onto the world offsets the game's
    // structure piece rules give that orientation.
    inline void piece_local_to_world(int x, int z, int orientation, int depth, int& wx,
        int& wz) {
        switch (orientation & 3) {
            case kPieceNorth:
                wx = x;
                wz = depth - 1 - z;
                break;
            case kPieceEast:
                wx = z;
                wz = x;
                break;
            case kPieceSouth:
                wx = x;
                wz = z;
                break;
            default:
                wx = depth - 1 - z;
                wz = x;
                break;
        }
    }

    inline void piece_world_to_local(int wx, int wz, int orientation, int depth, int& x,
        int& z) {
        switch (orientation & 3) {
            case kPieceNorth:
                x = wx;
                z = depth - 1 - wz;
                break;
            case kPieceEast:
                x = wz;
                z = wx;
                break;
            case kPieceSouth:
                x = wx;
                z = wz;
                break;
            default:
                x = wz;
                z = depth - 1 - wx;
                break;
        }
    }

    // True for the blocks a structure piece sees as a full solid face when it reorients a
    // chest or reads a wall. Everything not named here and present in the plan counts as
    // solid, which matches the stone, sandstone and plank builds the layouts make.
    inline bool piece_state_is_solid(const std::string& text) {
        if (text.empty()) {
            return false;
        }
        const std::string name = piece_block_name(text);
        return name != "minecraft:air" && name != "minecraft:cave_air" &&
            name != "minecraft:water" && name != "minecraft:lava" &&
            name != "minecraft:vine" && name != "minecraft:tripwire" &&
            name != "minecraft:tripwire_hook" && name != "minecraft:redstone_wire" &&
            name != "minecraft:lever" && name != "minecraft:repeater" &&
            name != "minecraft:chest" && name != "minecraft:seagrass" &&
            name != "minecraft:tall_seagrass" && name != "minecraft:glow_lichen";
    }

    inline std::string chest_block_state(const char* facing) {
        return std::string("minecraft:chest[facing=") + facing +
            ",type=single,waterlogged=false]";
    }

    // The state a chest takes in a plan: the first horizontal solid neighbour faces it, and
    // when several sides are solid the game's fallback turn walks the same four sides.
    inline std::string piece_chest_state(const class BlockLayout& layout, int x, int y, int z);

    class BlockLayout {
    public:
        void place(int x, int y, int z, std::string state) {
            cells_[{ x, y, z }] = std::move(state);
        }

        void box(int x0, int y0, int z0, int x1, int y1, int z1, const std::string& edge,
            const std::string& fill) {
            if (x0 > x1 || y0 > y1 || z0 > z1) {
                return;
            }
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    for (int z = z0; z <= z1; ++z) {
                        const bool inside = y != y0 && y != y1 && x != x0 && x != x1 &&
                            z != z0 && z != z1;
                        place(x, y, z, inside ? fill : edge);
                    }
                }
            }
        }

        void air_box(int x0, int y0, int z0, int x1, int y1, int z1) {
            const std::string air = "minecraft:air";
            box(x0, y0, z0, x1, y1, z1, air, air);
        }

        const std::string* find(int x, int y, int z) const {
            const auto found = cells_.find({ x, y, z });
            return found == cells_.end() ? nullptr : &found->second;
        }

        std::string state_or_empty(int x, int y, int z) const {
            const std::string* state = find(x, y, z);
            return state == nullptr ? std::string() : *state;
        }

        bool solid_at(int x, int y, int z) const {
            const std::string* state = find(x, y, z);
            return state != nullptr && piece_state_is_solid(*state);
        }

        bool empty_at(int x, int y, int z) const {
            const std::string* state = find(x, y, z);
            return state == nullptr || piece_block_name(*state) == "minecraft:air";
        }

        // Turns the local plan onto the world. `origin_x`/`origin_z` are the chunk corner
        // and `base_y` is world y of local y zero. Returns a piece whose template cells
        // start at the piece origin.
        PlacedPiece oriented_piece(int orientation, int width, int depth,
            std::int32_t origin_x, std::int32_t base_y, std::int32_t origin_z,
            const StateTextResolver& resolve) const {
            (void)width;
            const int mirror = piece_mirror_of(orientation);
            const int rotation = piece_rotation_of(orientation);
            struct Placed {
                int wx = 0;
                int wy = 0;
                int wz = 0;
                std::int32_t state = 0;
            };
            std::vector<Placed> world_cells;
            world_cells.reserve(cells_.size());
            bool first = true;
            int low_x = 0, low_y = 0, low_z = 0, high_x = 0, high_y = 0, high_z = 0;
            for (const auto& [position, text] : cells_) {
                int wx = 0;
                int wz = 0;
                piece_local_to_world(std::get<0>(position), std::get<2>(position), orientation,
                    depth, wx, wz);
                const std::string turned =
                    transform_piece_state(text, mirror, rotation);
                const std::int32_t state = resolve ? resolve(turned) : 0;
                Placed placed;
                placed.wx = wx;
                placed.wy = std::get<1>(position);
                placed.wz = wz;
                placed.state = state;
                world_cells.push_back(placed);
                if (first) {
                    low_x = high_x = wx;
                    low_y = high_y = placed.wy;
                    low_z = high_z = wz;
                    first = false;
                }
                else {
                    low_x = std::min(low_x, wx);
                    high_x = std::max(high_x, wx);
                    low_y = std::min(low_y, placed.wy);
                    high_y = std::max(high_y, placed.wy);
                    low_z = std::min(low_z, wz);
                    high_z = std::max(high_z, wz);
                }
            }
            (void)high_y;
            StructureTemplate tmpl;
            tmpl.size_x = high_x - low_x + 1;
            tmpl.size_y = high_y - low_y + 1;
            tmpl.size_z = high_z - low_z + 1;
            tmpl.cells.reserve(world_cells.size());
            for (const Placed& placed : world_cells) {
                TemplateCell cell;
                cell.x = placed.wx - low_x;
                cell.y = placed.wy - low_y;
                cell.z = placed.wz - low_z;
                cell.state = placed.state;
                tmpl.cells.push_back(cell);
            }
            PlacedPiece piece;
            piece.tmpl = std::move(tmpl);
            piece.origin_x = origin_x + low_x;
            piece.origin_y = base_y + low_y;
            piece.origin_z = origin_z + low_z;
            piece.ground_delta = 1;
            return piece;
        }

        const std::map<std::tuple<int, int, int>, std::string>& cells() const {
            return cells_;
        }

    private:
        std::map<std::tuple<int, int, int>, std::string> cells_;
    };

    inline std::string piece_chest_state(const BlockLayout& layout, int x, int y, int z) {
        static const int dx[4] = { 0, 1, 0, -1 };
        static const int dz[4] = { -1, 0, 1, 0 };
        int solid_count = 0;
        int solid_side = 0;
        for (int side = 0; side < 4; ++side) {
            const std::string* neighbor = layout.find(x + dx[side], y, z + dz[side]);
            if (neighbor != nullptr && piece_block_name(*neighbor) == "minecraft:chest") {
                return chest_block_state("north");
            }
            if (neighbor != nullptr && piece_state_is_solid(*neighbor)) {
                ++solid_count;
                solid_side = side;
            }
        }
        if (solid_count == 1) {
            return chest_block_state(piece_direction_name(piece_opposite_side(solid_side)).c_str());
        }
        const auto solid_side_at = [&](int side) {
            const std::string* neighbor = layout.find(x + dx[side], y, z + dz[side]);
            return neighbor != nullptr && piece_state_is_solid(*neighbor);
        };
        int lock = kPieceNorth;
        if (solid_side_at(lock)) {
            lock = piece_opposite_side(lock);
            if (solid_side_at(lock)) {
                lock = piece_clockwise_side(lock);
                if (solid_side_at(lock)) {
                    lock = piece_opposite_side(lock);
                }
            }
        }
        return chest_block_state(piece_direction_name(lock).c_str());
    }

    // A positional random at one world position, the way the game seeds a structure's
    // archaeology and collapsed roof rolls.
    inline void seed_positional_random(LegacyRandom& out, std::uint64_t world_seed, int x,
        int y, int z) {
        LegacyRandom root(world_seed);
        const std::uint64_t factory_seed = static_cast<std::uint64_t>(root.next_long());
        const std::uint64_t seed = static_cast<std::uint64_t>(
            static_cast<std::int64_t>(x * 3129871) ^
            (static_cast<std::int64_t>(z) * 116129781ll) ^ static_cast<std::int64_t>(y));
        const std::uint64_t mixed =
            seed * seed * 42317861ull + seed * 11ull;
        const std::uint64_t positional =
            static_cast<std::uint64_t>(static_cast<std::int64_t>(mixed) >> 16);
        out.set_seed(positional ^ factory_seed);
    }

    inline bool random_next_boolean(LegacyRandom& random) {
        return random.next_bits(1) != 0;
    }

} // namespace terila::world::worldgen
