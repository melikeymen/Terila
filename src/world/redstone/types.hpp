#pragma once

// Shared redstone building blocks: directions, variants and the state pairing tables that
// the registry-derived tables fill.

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>

namespace terila::world {

    // The six directions in the order the placement packet numbers its faces.
    inline constexpr int kDirDown = 0;
    inline constexpr int kDirUp = 1;
    inline constexpr int kDirNorth = 2;
    inline constexpr int kDirSouth = 3;
    inline constexpr int kDirWest = 4;
    inline constexpr int kDirEast = 5;

    inline constexpr int kDirDx[6] = { 0, 0, 0, 0, -1, 1 };
    inline constexpr int kDirDy[6] = { -1, 1, 0, 0, 0, 0 };
    inline constexpr int kDirDz[6] = { 0, 0, -1, 1, 0, 0 };

    // The axis a direction moves along: zero for y, one for z and two for x.
    inline int axis_of(int dir) noexcept {
        if (dir == kDirDown || dir == kDirUp) return 0;
        if (dir == kDirNorth || dir == kDirSouth) return 1;
        return 2;
    }

    inline int opposite_direction(int dir) noexcept {
        switch (dir) {
        case kDirDown: return kDirUp;
        case kDirUp: return kDirDown;
        case kDirNorth: return kDirSouth;
        case kDirSouth: return kDirNorth;
        case kDirWest: return kDirEast;
        default: return kDirWest;
        }
    }

    // A facing property names where a block points: north is -z and west is -x.
    inline int direction_of_facing(std::string_view facing) noexcept {
        if (facing == "north") return kDirNorth;
        if (facing == "south") return kDirSouth;
        if (facing == "west") return kDirWest;
        if (facing == "east") return kDirEast;
        if (facing == "up") return kDirUp;
        if (facing == "down") return kDirDown;
        return -1;
    }

    // Where an entity stands. A pressure plate is the one component that reads the world's
    // entities, so the caller hands their positions in with every tick.
    struct EntityPos {
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
    };

    // One variant of a block as the registry lists it. The builders below only look at
    // ids and properties, so the loader stays in charge of where they come from.
    struct RedstoneVariant {
        std::int32_t id = -1;
        // The transparent comparator lets find() take a string_view, so callers do not
        // build a temporary std::string for the property name.
        std::map<std::string, std::string, std::less<>> properties;
    };

    // A block whose single boolean property flips between two values. Both directions are
    // kept, so a lever can be toggled without the caller knowing its face or facing.
    struct RedstoneSwitch {
        std::unordered_map<std::int32_t, std::int32_t> on;
        std::unordered_map<std::int32_t, std::int32_t> off;

        bool contains(std::int32_t state) const {
            return on.find(state) != on.end() || off.find(state) != off.end();
        }
        // `on` is keyed by the idle state and `off` by the active one, so a state is on
        // exactly when it is a key of the second table.
        bool is_on(std::int32_t state) const { return off.find(state) != off.end(); }
        std::int32_t turned_on(std::int32_t state) const {
            const auto it = on.find(state);
            return it == on.end() ? -1 : it->second;
        }
        std::int32_t turned_off(std::int32_t state) const {
            const auto it = off.find(state);
            return it == off.end() ? -1 : it->second;
        }
        void merge(RedstoneSwitch other) {
            on.insert(other.on.begin(), other.on.end());
            off.insert(other.off.begin(), other.off.end());
        }
    };

    // A comparator's mode is named instead of boolean, so it gets its own pair of tables.
    struct RedstoneModes {
        std::unordered_map<std::int32_t, std::int32_t> to_subtract;
        std::unordered_map<std::int32_t, std::int32_t> to_compare;

        bool contains(std::int32_t state) const {
            return to_subtract.find(state) != to_subtract.end() ||
                to_compare.find(state) != to_compare.end();
        }
        bool subtracting(std::int32_t state) const {
            return to_compare.find(state) != to_compare.end();
        }
        std::int32_t toggled(std::int32_t state) const {
            if (const auto it = to_subtract.find(state); it != to_subtract.end()) {
                return it->second;
            }
            const auto it = to_compare.find(state);
            return it == to_compare.end() ? -1 : it->second;
        }
    };

    // Wire keeps its connection shape while the power changes, so every state of a shape is
    // paired with the same shape at each of the sixteen levels.
    struct RedstoneWireStates {
        std::unordered_map<std::int32_t, int> power;
        std::array<std::unordered_map<std::int32_t, std::int32_t>, 16> at_power;
        // The same shape at every level, keyed by the connection properties, so a wire can
        // be redrawn when a neighbour appears or goes away.
        std::unordered_map<std::string, std::array<std::int32_t, 16>> by_shape;
        std::unordered_map<std::int32_t, std::string> shape_of;
        // The same table keyed by the four sides as one number (see wire_face_code), which is
        // what a wire update builds without a string and a hash.
        std::array<std::array<std::int32_t, 16>, 81> faces{};
        std::unordered_map<std::int32_t, int> code_of;

        bool contains(std::int32_t state) const { return power.find(state) != power.end(); }
        std::int32_t state_for(int code, int level) const {
            if (level < 0 || level >= 16 || code < 0 || code >= 81) {
                return -1;
            }
            return faces[static_cast<std::size_t>(code)][static_cast<std::size_t>(level)];
        }
        std::int32_t state_for(const std::string& shape, int level) const {
            if (level < 0 || level >= 16) {
                return -1;
            }
            const auto it = by_shape.find(shape);
            return it == by_shape.end() ? -1 : it->second[static_cast<std::size_t>(level)];
        }
        int power_of(std::int32_t state) const {
            const auto it = power.find(state);
            return it == power.end() ? 0 : it->second;
        }
        std::int32_t with_power(std::int32_t state, int level) const {
            if (level < 0 || level >= 16) {
                return -1;
            }
            const auto it = at_power[static_cast<std::size_t>(level)].find(state);
            return it == at_power[static_cast<std::size_t>(level)].end() ? -1 : it->second;
        }
    };

    // A weighted plate's states belong to one block, so a level can be written without
    // leaving that block: every state keeps the state of the same block at each of the
    // sixteen loads. Two plate blocks must not share a table, or a gold plate would take an
    // iron one's state.
    struct RedstonePlateLevels {
        std::unordered_map<std::int32_t, int> power;
        std::unordered_map<std::int32_t, std::array<std::int32_t, 16>> levels;

        int power_of(std::int32_t state) const {
            const auto it = power.find(state);
            return it == power.end() ? 0 : it->second;
        }
        std::int32_t with_power(std::int32_t state, int level) const {
            if (level < 0 || level >= 16) {
                return -1;
            }
            const auto it = levels.find(state);
            return it == levels.end() ? -1 : it->second[static_cast<std::size_t>(level)];
        }
        void merge(RedstonePlateLevels other) {
            power.insert(other.power.begin(), other.power.end());
            levels.insert(other.levels.begin(), other.levels.end());
        }
    };

} // namespace terila::world
