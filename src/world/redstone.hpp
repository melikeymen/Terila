#pragma once

// Redstone runs on the block overlay like the fluids do: a component that hears about a
// change is queued and re-evaluated, and the state it settles on is written back into the
// world. Nothing is stored per component between ticks except the timers a diode, a button
// and a torch need, so a server restart leaves no half-powered circuit behind.
//
// Power is the 0..15 strength of the game. A source (lever, button, torch, redstone block,
// diode, observer) emits toward the cells it faces, a solid block carries strong power from
// whatever is attached to it, and wire loses one level per block it travels. Consumers -
// lamps, doors, trapdoors and fence gates - look at the power they receive and follow it.
//
// A piston is a consumer that moves the world instead: it pushes the run of blocks in front
// of it, up to the game's twelve, and a slime or honey block on that run drags the blocks it
// holds along. A sticky one pulls the same group back. An observer is a source that watches
// the cell it faces and answers a change there with a two tick pulse out of its back.
// A note block answers power rising with its instrument's sound and a click cycles its note,
// a daylight detector reads the sky and the day cycle every twenty ticks, and the tick queue
// is a ring of due-tick buckets so one tick only looks at the jobs whose turn has come.

#include "world/block_world.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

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

    inline std::string key_without(const RedstoneVariant& variant, std::string_view skip) {
        std::string key;
        for (const auto& [name, value] : variant.properties) {
            if (name == skip) {
                continue;
            }
            key.append(name);
            key.push_back('=');
            key.append(value);
            key.push_back(';');
        }
        return key;
    }

    inline RedstoneSwitch build_switch(const std::vector<RedstoneVariant>& variants,
        std::string_view property) {
        std::unordered_map<std::string, std::int32_t> offs;
        std::unordered_map<std::string, std::int32_t> ons;
        for (const auto& variant : variants) {
            const auto it = variant.properties.find(property);
            if (it == variant.properties.end()) {
                continue;
            }
            const std::string key = key_without(variant, property);
            if (it->second == "true") {
                ons[key] = variant.id;
            }
            else if (it->second == "false") {
                offs[key] = variant.id;
            }
        }

        RedstoneSwitch out;
        for (const auto& [key, off] : offs) {
            const auto on = ons.find(key);
            if (on == ons.end()) {
                continue;
            }
            out.on[off] = on->second;
            out.off[on->second] = off;
        }
        return out;
    }

    inline RedstoneModes build_modes(const std::vector<RedstoneVariant>& variants,
        std::string_view first, std::string_view second) {
        std::unordered_map<std::string, std::int32_t> left;
        std::unordered_map<std::string, std::int32_t> right;
        for (const auto& variant : variants) {
            const auto it = variant.properties.find("mode");
            if (it == variant.properties.end()) {
                continue;
            }
            const std::string key = key_without(variant, "mode");
            if (it->second == first) {
                left[key] = variant.id;
            }
            else if (it->second == second) {
                right[key] = variant.id;
            }
        }

        RedstoneModes out;
        for (const auto& [key, state] : left) {
            const auto other = right.find(key);
            if (other == right.end()) {
                continue;
            }
            out.to_subtract[state] = other->second;
            out.to_compare[other->second] = state;
        }
        return out;
    }

    inline RedstonePlateLevels build_plate_levels(
        const std::vector<RedstoneVariant>& variants) {
        RedstonePlateLevels out;
        std::unordered_map<std::string, std::array<std::int32_t, 16>> by_key;
        std::unordered_map<std::int32_t, std::string> keys;
        for (const auto& variant : variants) {
            const auto it = variant.properties.find("power");
            if (it == variant.properties.end()) {
                continue;
            }
            int level = 0;
            try {
                level = std::stoi(it->second);
            }
            catch (...) {
                continue;
            }
            if (level < 0 || level >= 16) {
                continue;
            }
            out.power[variant.id] = level;
            const std::string key = key_without(variant, "power");
            by_key[key][static_cast<std::size_t>(level)] = variant.id;
            keys[variant.id] = key;
        }
        for (const auto& [state, key] : keys) {
            out.levels[state] = by_key[key];
        }
        return out;
    }

    // A wire's four sides as one number in the order the shape key lists them: east, north,
    // south, west. Each side is none, a side connection or a climb up the block beside it.
    inline int wire_face_code(const std::string& shape) {
        static constexpr const char* kNames[4] = { "east=", "north=", "south=", "west=" };
        int code = 0;
        for (const char* name : kNames) {
            int value = 0;
            const std::size_t at = shape.find(name);
            if (at != std::string::npos) {
                const std::size_t start = at + std::string_view(name).size();
                if (shape.compare(start, 4, "side") == 0) {
                    value = 1;
                }
                else if (shape.compare(start, 2, "up") == 0) {
                    value = 2;
                }
            }
            code = code * 3 + value;
        }
        return code;
    }

    inline RedstoneWireStates build_wire_states(const std::vector<RedstoneVariant>& variants) {
        RedstoneWireStates out;
        for (auto& face : out.faces) {
            face.fill(-1);
        }
        std::unordered_map<std::int32_t, std::string> shapes;
        std::unordered_map<std::string, std::array<std::int32_t, 16>> levels;
        for (const auto& variant : variants) {
            const auto it = variant.properties.find("power");
            if (it == variant.properties.end()) {
                continue;
            }
            int level = 0;
            try {
                level = std::stoi(it->second);
            }
            catch (...) {
                continue;
            }
            if (level < 0 || level >= 16) {
                continue;
            }
            out.power[variant.id] = level;
            const std::string key = key_without(variant, "power");
            shapes[variant.id] = key;
            out.shape_of[variant.id] = key;
            levels[key][static_cast<std::size_t>(level)] = variant.id;
        }

        for (const auto& [key, state_ids] : levels) {
            out.by_shape[key] = state_ids;
            const int code = wire_face_code(key);
            out.faces[static_cast<std::size_t>(code)] = state_ids;
            for (const std::int32_t id : state_ids) {
                if (id >= 0) {
                    out.code_of[id] = code;
                }
            }
        }
        for (const auto& [state, key] : shapes) {
            const auto& shape = levels[key];
            for (int level = 0; level < 16; ++level) {
                out.at_power[static_cast<std::size_t>(level)][state] =
                    shape[static_cast<std::size_t>(level)];
            }
        }
        return out;
    }

    // Where a torch, lever or button hangs: a floor block points down, a ceiling one up and
    // a wall one at the block behind its facing. A floor torch has no facing at all.
    inline std::unordered_map<std::int32_t, int> build_attachment(
        const std::vector<RedstoneVariant>& variants) {
        std::unordered_map<std::int32_t, int> out;
        for (const auto& variant : variants) {
            int dir = kDirDown;
            if (const auto face = variant.properties.find("face");
                face != variant.properties.end()) {
                if (face->second == "ceiling") {
                    dir = kDirUp;
                }
                else if (face->second == "wall") {
                    const auto facing = variant.properties.find("facing");
                    const int side = facing == variant.properties.end()
                        ? kDirNorth : direction_of_facing(facing->second);
                    dir = opposite_direction(side);
                }
            }
            else if (const auto facing = variant.properties.find("facing");
                facing != variant.properties.end()) {
                dir = opposite_direction(direction_of_facing(facing->second));
            }
            out[variant.id] = dir;
        }
        return out;
    }

    // A diode's output direction straight from its facing property.
    inline std::unordered_map<std::int32_t, int> build_facing(
        const std::vector<RedstoneVariant>& variants) {
        std::unordered_map<std::int32_t, int> out;
        for (const auto& variant : variants) {
            const auto it = variant.properties.find("facing");
            if (it == variant.properties.end()) {
                continue;
            }
            const int dir = direction_of_facing(it->second);
            if (dir >= 0) {
                out[variant.id] = dir;
            }
        }
        return out;
    }

    // The delay property of a repeater, plus the state that comes from clicking it: one
    // step longer, wrapping back to one tick.
    struct RedstoneDelays {
        std::unordered_map<std::int32_t, int> delay;
        std::unordered_map<std::int32_t, std::int32_t> next;
    };

    inline RedstoneDelays build_delays(const std::vector<RedstoneVariant>& variants) {
        RedstoneDelays out;
        std::unordered_map<std::int32_t, std::string> keys;
        std::unordered_map<std::string, std::array<std::int32_t, 5>> states;
        for (const auto& variant : variants) {
            const auto it = variant.properties.find("delay");
            if (it == variant.properties.end()) {
                continue;
            }
            int delay = 1;
            try {
                delay = std::stoi(it->second);
            }
            catch (...) {
                continue;
            }
            if (delay < 1 || delay > 4) {
                continue;
            }
            out.delay[variant.id] = delay;
            const std::string key = key_without(variant, "delay");
            keys[variant.id] = key;
            states[key][static_cast<std::size_t>(delay)] = variant.id;
        }
        for (const auto& [state, key] : keys) {
            const auto& shape = states[key];
            const int delay = out.delay[state];
            out.next[state] = shape[static_cast<std::size_t>(delay == 4 ? 1 : delay + 1)];
        }
        return out;
    }

    // Which states of a two block door are its upper half.
    inline std::unordered_map<std::int32_t, bool> build_upper_half(
        const std::vector<RedstoneVariant>& variants) {
        std::unordered_map<std::int32_t, bool> out;
        for (const auto& variant : variants) {
            const auto it = variant.properties.find("half");
            if (it == variant.properties.end()) {
                continue;
            }
            out[variant.id] = it->second == "upper";
        }
        return out;
    }

    // Note blocks: their powered switch, the note each state carries, the state a click
    // moves to and the instrument name the state records.
    struct RedstoneNotes {
        RedstoneSwitch powered;
        std::unordered_map<std::int32_t, int> note;
        std::unordered_map<std::int32_t, std::int32_t> next;
        std::unordered_map<std::int32_t, std::string> instrument;
    };

    inline RedstoneNotes build_notes(const std::vector<RedstoneVariant>& variants) {
        RedstoneNotes out;
        out.powered = build_switch(variants, "powered");
        std::unordered_map<std::string, std::array<std::int32_t, 25>> grouped;
        std::unordered_map<std::int32_t, std::string> keys;
        for (const auto& variant : variants) {
            const auto note = variant.properties.find("note");
            if (note == variant.properties.end()) {
                continue;
            }
            int value = 0;
            try {
                value = std::stoi(note->second);
            }
            catch (...) {
                continue;
            }
            if (value < 0 || value >= 25) {
                continue;
            }
            out.note[variant.id] = value;
            if (const auto instrument = variant.properties.find("instrument");
                instrument != variant.properties.end()) {
                out.instrument[variant.id] = instrument->second;
            }
            const std::string key = key_without(variant, "note");
            keys[variant.id] = key;
            grouped[key][static_cast<std::size_t>(value)] = variant.id;
        }
        for (const auto& [state, key] : keys) {
            const int next_note = (out.note[state] + 1) % 25;
            out.next[state] = grouped[key][static_cast<std::size_t>(next_note)];
        }
        return out;
    }

    // The sound name the game gives an instrument. Mob heads imitate their mob, a custom
    // head falls back to the UI click, and every other instrument is a block note sound.
    inline std::string note_sound_name(const std::string& instrument) {
        if (instrument == "custom_head") {
            return "minecraft:ui.button.click";
        }
        if (instrument == "zombie" || instrument == "skeleton" || instrument == "creeper" ||
            instrument == "wither_skeleton" || instrument == "piglin") {
            return "minecraft:block.note_block.imitate." + instrument;
        }
        if (instrument == "dragon") {
            return "minecraft:block.note_block.imitate.ender_dragon";
        }
        return "minecraft:block.note_block." +
            (instrument.empty() ? std::string("harp") : instrument);
    }

    // Two octaves counted from note twelve at the middle, one semitone a step.
    inline float note_pitch(int note) noexcept {
        const int clamped = note < 0 ? 0 : (note > 24 ? 24 : note);
        return static_cast<float>(std::pow(2.0, static_cast<double>(clamped - 12) / 12.0));
    }

    // A daylight detector owns a level 0..15 and an inverted flag. The level table pairs
    // both flags with every level, and the switch flips the flag.
    struct RedstoneDaylight {
        RedstoneSwitch inverted;
        RedstonePlateLevels levels;
    };

    inline RedstoneDaylight build_daylight(const std::vector<RedstoneVariant>& variants) {
        RedstoneDaylight out;
        out.inverted = build_switch(variants, "inverted");
        out.levels = build_plate_levels(variants);
        return out;
    }

    // A piston body's states, its head states and the pairs between them. The head a piston
    // writes is the long form of its own facing and kind, so a blocked head's short form is
    // never placed by this code.
    struct RedstonePistons {
        RedstoneSwitch extended;
        std::unordered_map<std::int32_t, int> facing;
        std::unordered_map<std::int32_t, std::int32_t> head_of;
        std::unordered_set<std::int32_t> body;
        std::unordered_set<std::int32_t> sticky;
        std::unordered_set<std::int32_t> heads;

        bool is_head(std::int32_t state) const { return heads.count(state) != 0; }
        int facing_of(std::int32_t state) const {
            const auto it = facing.find(state);
            return it == facing.end() ? kDirNorth : it->second;
        }
    };

    inline RedstonePistons build_pistons(const std::vector<RedstoneVariant>& normal,
        const std::vector<RedstoneVariant>& sticky,
        const std::vector<RedstoneVariant>& heads) {
        RedstonePistons out;
        out.extended = build_switch(normal, "extended");
        out.extended.merge(build_switch(sticky, "extended"));

        std::unordered_map<std::string, std::int32_t> long_heads;
        for (const auto& head : heads) {
            const auto facing = head.properties.find("facing");
            const auto type = head.properties.find("type");
            if (facing == head.properties.end() || type == head.properties.end()) {
                continue;
            }
            out.heads.insert(head.id);
            const auto short_form = head.properties.find("short");
            if (short_form != head.properties.end() && short_form->second == "true") {
                continue;
            }
            long_heads[facing->second + ";" + type->second] = head.id;
        }

        const auto link = [&](const std::vector<RedstoneVariant>& list, const char* type) {
            for (const auto& body : list) {
                out.body.insert(body.id);
                const auto facing = body.properties.find("facing");
                if (facing == body.properties.end()) {
                    continue;
                }
                const int dir = direction_of_facing(facing->second);
                if (dir >= 0) {
                    out.facing[body.id] = dir;
                }
                const auto extended = body.properties.find("extended");
                if (extended == body.properties.end() || extended->second != "true") {
                    continue;
                }
                const auto head = long_heads.find(facing->second + ";" + type);
                if (head != long_heads.end()) {
                    out.head_of[body.id] = head->second;
                }
            }
        };
        link(normal, "normal");
        link(sticky, "sticky");
        for (const auto& variant : sticky) {
            out.sticky.insert(variant.id);
        }
        return out;
    }

    struct RedstoneStates {
        RedstoneWireStates wire;
        RedstoneSwitch torch;
        RedstoneSwitch wall_torch;
        RedstoneSwitch lever;
        RedstoneSwitch button;
        // How many ticks a pressed button keeps its signal, per state. A wooden button
        // holds it longer than a stone one, and a state the table does not name keeps
        // the short hold.
        std::unordered_map<std::int32_t, int> button_ticks;
        RedstoneSwitch repeater_powered;
        RedstoneSwitch repeater_locked;
        RedstoneSwitch comparator_powered;
        RedstoneSwitch lamp;
        RedstoneSwitch door;
        RedstoneSwitch door_powered;
        RedstoneSwitch trapdoor;
        RedstoneSwitch trapdoor_powered;
        RedstoneSwitch gate;
        RedstoneSwitch gate_powered;
        RedstonePistons pistons;
        RedstoneSwitch observer_powered;
        std::unordered_map<std::int32_t, int> observer_facing;
        std::unordered_map<std::string, std::int32_t> observer_place;
        // A plain plate is on or off; a weighted one carries the level its load earns.
        RedstoneSwitch plate;
        RedstonePlateLevels weighted_plate;
        // The load a weighted plate caps at: fifteen for gold, a hundred and fifty for iron.
        std::unordered_map<std::int32_t, int> plate_max;
        RedstoneNotes notes;
        RedstoneDaylight daylight;
        RedstoneModes comparator_mode;
        RedstoneDelays repeater_delays;
        std::unordered_map<std::int32_t, int> repeater_facing;
        std::unordered_map<std::int32_t, int> comparator_facing;
        std::unordered_map<std::int32_t, int> attachment;
        std::unordered_map<std::int32_t, bool> door_upper;
        // States a wire connects to on its way along a wall: full blocks from the registry.
        std::unordered_set<std::int32_t> solid;
        // New components are looked up by every property they were placed with, so a
        // lever or diode keeps the face and direction the player chose.
        std::unordered_map<std::string, std::int32_t> lever_place;
        std::unordered_map<std::string, std::int32_t> button_place;
        std::unordered_map<std::string, std::int32_t> repeater_place;
        std::unordered_map<std::string, std::int32_t> comparator_place;
        std::unordered_map<std::string, std::int32_t> piston_place;
        // Cells a piston may push into: air, the fluids and what a fluid washes away.
        std::unordered_set<std::int32_t> replaceable;
        // What a piston may never move: the game's own list, plus pistons and their heads.
        std::unordered_set<std::int32_t> immovable;
        // The two sticky blocks. Slime and honey hold the blocks next to them, but never
        // each other, so the engine keeps the two kinds apart.
        std::unordered_set<std::int32_t> slime;
        std::unordered_set<std::int32_t> honey;
        std::int32_t redstone_block = -1;

        bool active() const { return !wire.power.empty() || !lever.on.empty(); }
    };

    // Every property of a variant, sorted by name, so a placement can name all of them.
    inline std::string variant_key(const std::map<std::string, std::string, std::less<>>& properties) {
        std::string key;
        for (const auto& [name, value] : properties) {
            key.append(name);
            key.push_back('=');
            key.append(value);
            key.push_back(';');
        }
        return key;
    }

    inline const char* direction_name(int dir) noexcept {
        switch (dir) {
        case kDirUp: return "up";
        case kDirDown: return "down";
        case kDirSouth: return "south";
        case kDirWest: return "west";
        case kDirEast: return "east";
        default: return "north";
        }
    }

    // The game's yaw: zero looks south and grows toward the west.
    inline int direction_of_yaw(float yaw) noexcept {
        const int octant = ((static_cast<int>(std::floor(yaw / 90.0f + 0.5f)) % 4) + 4) % 4;
        static constexpr int kDirs[4] = { kDirSouth, kDirWest, kDirNorth, kDirEast };
        return kDirs[octant];
    }

    // The face a player's look points at, up and down included. The game places an observer
    // facing the direction the player looks, so a look steep enough to be mostly vertical
    // picks the vertical face.
    inline int nearest_view_direction(float yaw, float pitch) noexcept {
        static constexpr float kDegreesToRadians = 0.01745329251994329577f;
        const float vertical = -std::sin(pitch * kDegreesToRadians);
        const float horizontal = std::cos(pitch * kDegreesToRadians);
        if (std::abs(vertical) > horizontal) {
            return vertical > 0.0f ? kDirUp : kDirDown;
        }
        return direction_of_yaw(yaw);
    }

    // The components the simulation knows. Anything else is a plain block: it carries
    // strong power but is never queued on its own.
    class Redstone {
    public:
        static constexpr int kMaxStepsPerTick = 200000;
        // A torch answers a signal change two game ticks after the change, which is the
        // delay the game gives the tick it schedules from the neighbour update.
        static constexpr int kTorchDelay = 2;
        static constexpr int kTorchToggleWindow = 60;
        static constexpr int kTorchMaxToggles = 8;
        static constexpr int kTorchBurnoutDelay = 160;
        static constexpr int kButtonTicks = 20;
        static constexpr int kLampDelay = 4;
        static constexpr int kObserverPulse = 2;
        static constexpr int kPistonLimit = 12;
        static constexpr int kPlateHold = 20;
        static constexpr int kWeightedPlateHold = 10;
        static constexpr int kDaylightPeriod = 20;
        static constexpr int kCellCacheBits = 10;
        static constexpr std::size_t kCellCacheSize = std::size_t{ 1 } << kCellCacheBits;
        static constexpr std::int32_t kNotInOverlay = -1;

        using StateAt = std::function<std::int32_t(const BlockPos&)>;
        using ChangeSink = std::function<void(const BlockPos&, std::int32_t)>;
        using SoundSink = std::function<void(const BlockPos&, const std::string&, float)>;

        void set_world(BlockWorld* world, std::int32_t air_state, std::int32_t min_y,
            std::int32_t max_y) {
            world_ = world;
            air_state_ = air_state;
            min_y_ = min_y;
            max_y_ = max_y;
            invalidate_cells();
        }

        void set_states(RedstoneStates states) {
            states_ = std::move(states);
            invalidate_cells();
            rebuild_kind_lookup();
        }

        const RedstoneStates& states() const noexcept { return states_; }
        void set_state_at(StateAt state_at) { state_at_ = std::move(state_at); }
        void set_change_sink(ChangeSink sink) { sink_ = std::move(sink); }
        void set_sound_sink(SoundSink sink) { sound_sink_ = std::move(sink); }
        // The time of day a daylight detector reads, in the clock's own 0..23999 frame.
        void set_time_of_day(std::int64_t ticks) {
            time_of_day_ = ((ticks % 24000) + 24000) % 24000;
        }
        std::int64_t time_of_day() const noexcept { return time_of_day_; }

        std::size_t pending() const noexcept { return pending_count_; }

        // The state a freshly placed component takes. A diode points away from the
        // player, a lever or button hangs on the face it was clicked on, and anything the
        // tables do not know keeps the state it would have been placed with.
        std::int32_t placed_state(std::int32_t state, int face, float yaw,
            float pitch = 0.0f) const {
            const int player = direction_of_yaw(yaw);
            std::map<std::string, std::string, std::less<>> properties;
            switch (kind_of(state)) {
            case Kind::Repeater:
                properties = { { "facing", direction_name(opposite_direction(player)) },
                    { "delay", "1" }, { "locked", "false" }, { "powered", "false" } };
                return lookup_placement(states_.repeater_place, properties, state);
            case Kind::Comparator:
                properties = { { "facing", direction_name(opposite_direction(player)) },
                    { "mode", "compare" }, { "powered", "false" } };
                return lookup_placement(states_.comparator_place, properties, state);
            case Kind::Lever:
            case Kind::Button: {
                if (face == kDirUp || face == kDirDown) {
                    properties = { { "face", face == kDirUp ? "floor" : "ceiling" },
                        { "facing", direction_name(opposite_direction(player)) },
                        { "powered", "false" } };
                }
                else {
                    properties = { { "face", "wall" },
                        { "facing", direction_name(face) }, { "powered", "false" } };
                }
                const auto& table = kind_of(state) == Kind::Lever ? states_.lever_place
                    : states_.button_place;
                return lookup_placement(table, properties, state);
            }
            case Kind::Piston:
                properties = { { "extended", "false" },
                    { "facing", direction_name(opposite_direction(player)) } };
                return lookup_placement(states_.piston_place, properties, state);
            case Kind::Observer:
                properties = { { "facing", direction_name(nearest_view_direction(yaw, pitch)) },
                    { "powered", "false" } };
                return lookup_placement(states_.observer_place, properties, state);
            case Kind::Wire: {
                // A fresh dust starts as a cross and trims its sides when evaluated.
                const std::int32_t cross = states_.wire.state_for(40, 0);
                return cross >= 0 ? cross : state;
            }
            default:
                return state;
            }
        }

        // A block changed: the cell, its six neighbours and the cells around whatever this
        // block strongly powers all get a fresh look.
        void block_changed(const BlockPos& pos) {
            if (!inside(pos)) {
                return;
            }
            invalidate_cells();
            const std::int32_t state = state_at(pos);
            const auto key = key_of(pos);
            if (kind_of(state) == Kind::Observer) {
                remember_observer(pos, state);
            }
            else if (observer_seen_.erase(key) != 0) {
                // A cell that no longer holds an observer keeps no memory of one.
                watched_facing_.erase(key);
                pulse_until_.erase(key);
            }
            const auto touch = [this](const BlockPos& cell) {
                if (!inside(cell)) {
                    return;
                }
                changed_at_.try_emplace(key_of(cell), now_);
                schedule(cell);
                };
            touch(pos);
            for (int dir = 0; dir < 6; ++dir) {
                touch(neighbour(pos, dir));
            }
            // Dust diagonal to a change can gain or lose a climb across the block beside
            // it, so the cells one step sideways and one step up or down look again too.
            for (int dir = kDirNorth; dir <= kDirEast; ++dir) {
                const BlockPos side = neighbour(pos, dir);
                const BlockPos up{ side.x, side.y + 1, side.z };
                if (kind_of(state_at(up)) == Kind::Wire) {
                    touch(up);
                }
                const BlockPos down{ side.x, side.y - 1, side.z };
                if (kind_of(state_at(down)) == Kind::Wire) {
                    touch(down);
                }
            }
            const auto strong = strong_target(pos, state_at(pos));
            if (strong.x != pos.x || strong.y != pos.y || strong.z != pos.z) {
                for (int dir = 0; dir < 6; ++dir) {
                    touch(neighbour(strong, dir));
                }
            }
            if (kind_of(state) == Kind::RedstoneBlock) {
                // A redstone block strongly powers every neighbour, so each solid
                // cell it touches passes the signal on to its own neighbours.
                for (int dir = 0; dir < 6; ++dir) {
                    const BlockPos side = neighbour(pos, dir);
                    if (!has_flag(state_at(side), kFlagSolid)) {
                        continue;
                    }
                    for (int inner = 0; inner < 6; ++inner) {
                        touch(neighbour(side, inner));
                    }
                }
            }
        }

        // A click on a component. False means the block is not interactive and the caller
        // may place against it instead.
        bool use(const BlockPos& pos) {
            if (!inside(pos)) {
                return false;
            }
            invalidate_cells();
            const std::int32_t state = state_at(pos);
            switch (kind_of(state)) {
            case Kind::Lever: {
                const bool lit = state_bit(state, kBitLeverOn);
                const std::int32_t next = lit ? states_.lever.turned_off(state)
                    : states_.lever.turned_on(state);
                return write_block(pos, next);
            }
            case Kind::Button: {
                if (state_bit(state, kBitButtonOn)) {
                    return true;
                }
                const std::int32_t next = states_.button.turned_on(state);
                if (!write_block(pos, next)) {
                    return true;
                }
                const int hold = button_hold(state);
                button_timer_[key_of(pos)] = now_ + hold;
                schedule(pos, hold);
                return true;
            }
            case Kind::Repeater: {
                const auto it = states_.repeater_delays.next.find(state);
                if (it != states_.repeater_delays.next.end()) {
                    pending_.erase(key_of(pos));
                    write_block(pos, it->second);
                }
                return true;
            }
            case Kind::Comparator: {
                write_block(pos, states_.comparator_mode.toggled(state));
                return true;
            }
            case Kind::Door:
                return toggle_door(pos, state);
            case Kind::Trapdoor: {
                const bool open = state_bit(state, kBitTrapdoorOpen);
                std::int32_t next = open ? states_.trapdoor.turned_off(state)
                    : states_.trapdoor.turned_on(state);
                if (next >= 0) {
                    const std::int32_t flag = states_.trapdoor_powered.turned_off(next);
                    if (flag >= 0) {
                        next = flag;
                    }
                }
                return write_block(pos, next);
            }
            case Kind::Gate: {
                const bool open = state_bit(state, kBitGateOpen);
                std::int32_t next = open ? states_.gate.turned_off(state)
                    : states_.gate.turned_on(state);
                if (next >= 0) {
                    const std::int32_t flag = states_.gate_powered.turned_off(next);
                    if (flag >= 0) {
                        next = flag;
                    }
                }
                return write_block(pos, next);
            }
            case Kind::NoteBlock: {
                const auto it = states_.notes.next.find(state);
                if (it == states_.notes.next.end()) {
                    return true;
                }
                if (write_block(pos, it->second)) {
                    play_note(pos, it->second);
                }
                return true;
            }
            case Kind::DaylightDetector: {
                const bool inverted = state_bit(state, kBitDaylightInverted);
                const std::int32_t next = inverted
                    ? states_.daylight.inverted.turned_off(state)
                    : states_.daylight.inverted.turned_on(state);
                return next < 0 ? false : write_block(pos, next);
            }
            default:
                return false;
            }
        }

        // Every component the queue still holds is given its turn, and anything a change
        // wakes up with no delay is handled in the same tick; that is what makes wire look
        // instant while a repeater and a torch keep their own tick counts. The queue is a
        // ring of buckets by due tick, so a tick only looks at the bucket it owns instead of
        // walking every pending job in the world.
        void tick(const std::vector<EntityPos>& entities = {}) {
            ++now_;
            ticking_ = true;
            invalidate_cells();
            press_plates(entities);
            drain_far_jobs();
            if (now_ % kDaylightPeriod == 0) {
                update_daylights();
            }
            std::size_t steps = 0;
            while (steps++ < kMaxStepsPerTick) {
                std::vector<Job>& bucket = buckets_[static_cast<std::size_t>(now_) & kBucketMask];
                if (bucket.empty()) {
                    break;
                }
                batch_.clear();
                keep_.clear();
                for (const auto& job : bucket) {
                    if (job.due <= now_) {
                        batch_.push_back(job);
                    }
                    else {
                        keep_.push_back(job);
                    }
                }
                if (batch_.empty()) {
                    break;
                }
                bucket.swap(keep_);
                pending_count_ -= batch_.size();
                for (const auto& job : batch_) {
                    queued_.erase(key_of(job.pos));
                }
                for (const auto& job : batch_) {
                    evaluate(job.pos);
                }
            }
            ticking_ = false;
        }

    private:
        enum class Kind {
            None,
            Wire,
            Torch,
            WallTorch,
            Lever,
            Button,
            Repeater,
            Comparator,
            Lamp,
            Door,
            Trapdoor,
            Gate,
            Piston,
            Observer,
            RedstoneBlock,
            Plate,
            WeightedPlate,
            NoteBlock,
            DaylightDetector
        };

        struct Job {
            BlockPos pos{};
            std::int64_t due = 0;
        };

        struct PendingPower {
            bool powered = false;
            std::int64_t due = 0;
        };

        static std::uint64_t key_of(const BlockPos& pos) noexcept {
            const auto x = static_cast<std::uint64_t>(
                static_cast<std::uint32_t>(pos.x) & 0x3FFFFFFu);
            const auto z = static_cast<std::uint64_t>(
                static_cast<std::uint32_t>(pos.z) & 0x3FFFFFFu);
            const auto y = static_cast<std::uint64_t>(
                static_cast<std::uint32_t>(pos.y + 4096) & 0xFFFu);
            return (x << 38) | (z << 12) | y;
        }

        static BlockPos neighbour(const BlockPos& pos, int dir) noexcept {
            return BlockPos{ pos.x + kDirDx[dir], pos.y + kDirDy[dir], pos.z + kDirDz[dir] };
        }

        bool inside(const BlockPos& pos) const noexcept {
            return pos.y >= min_y_ && pos.y <= max_y_;
        }

        // Redstone reads the same cells many times per evaluation, so the overlay is asked
        // first and the terrain callback only runs on a miss. A small direct-mapped cache
        // holds the last reads of the current epoch; any write or external change bumps the
        // epoch and makes every old entry stale at once.
        std::int32_t state_at(const BlockPos& pos) const {
            if (world_ == nullptr) {
                return state_at_ ? state_at_(pos) : air_state_;
            }
            const std::uint64_t key = key_of(pos);
            const std::size_t slot = static_cast<std::size_t>(
                (key * 0x9E3779B97F4A7C15ull) >> (64 - kCellCacheBits));
            if (cache_epochs_[slot] == cell_epoch_ && cache_keys_[slot] == key) {
                return cache_states_[slot];
            }
            std::int32_t found = world_->get(pos, kNotInOverlay);
            if (found == kNotInOverlay) {
                found = state_at_ ? state_at_(pos) : air_state_;
            }
            cache_keys_[slot] = key;
            cache_states_[slot] = found;
            cache_epochs_[slot] = cell_epoch_;
            return found;
        }

        void invalidate_cells() const {
            ++cell_epoch_;
            if (cell_epoch_ == 0) {
                cache_epochs_.fill(0);
                cell_epoch_ = 1;
            }
        }

        static constexpr std::uint8_t kFlagSolid = 1u;
        static constexpr std::uint8_t kFlagReplaceable = 2u;
        static constexpr std::uint8_t kFlagImmovable = 4u;
        static constexpr std::uint8_t kFlagSlime = 8u;
        static constexpr std::uint8_t kFlagHoney = 16u;

        enum StateBit : std::uint32_t {
            kBitTorchOn = 1u << 0,
            kBitWallTorchOn = 1u << 1,
            kBitLeverOn = 1u << 2,
            kBitButtonOn = 1u << 3,
            kBitRepeaterPowered = 1u << 4,
            kBitRepeaterLocked = 1u << 5,
            kBitComparatorPowered = 1u << 6,
            kBitComparatorSubtract = 1u << 7,
            kBitLampOn = 1u << 8,
            kBitDoorOpen = 1u << 9,
            kBitDoorPowered = 1u << 10,
            kBitDoorUpper = 1u << 11,
            kBitTrapdoorOpen = 1u << 12,
            kBitTrapdoorPowered = 1u << 13,
            kBitGateOpen = 1u << 14,
            kBitGatePowered = 1u << 15,
            kBitObserverPowered = 1u << 16,
            kBitPlateOn = 1u << 17,
            kBitNotePowered = 1u << 18,
            kBitDaylightInverted = 1u << 19,
            kBitPistonExtended = 1u << 20,
        };

        // kind_of answers the same question for every cell a wire or a torch touches, and
        // it used to cost up to twelve hash probes per call. The tables are fixed once the
        // states arrive, so every state property the hot paths ask for is flattened into a
        // vector indexed by state id at that point. The insert order below is kind_of's own
        // check order, so the first match still wins.
        void rebuild_kind_lookup() {
            std::vector<std::pair<std::int32_t, std::uint8_t>> kinds;
            std::int32_t max_id = 0;
            const auto mark = [&](std::int32_t id, Kind kind) {
                if (id < 0) {
                    return;
                }
                kinds.emplace_back(id, static_cast<std::uint8_t>(kind));
                if (id > max_id) {
                    max_id = id;
                }
            };
            const auto touch_set = [&](const std::unordered_set<std::int32_t>& set) {
                for (const auto id : set) {
                    if (id > max_id) {
                        max_id = id;
                    }
                }
            };
            const auto absorb = [&](const RedstoneSwitch& table, Kind kind) {
                for (const auto& [state, next] : table.on) {
                    mark(state, kind);
                }
                for (const auto& [state, next] : table.off) {
                    mark(state, kind);
                }
            };
            for (const auto& [state, level] : states_.wire.power) {
                mark(state, Kind::Wire);
            }
            absorb(states_.torch, Kind::Torch);
            absorb(states_.wall_torch, Kind::WallTorch);
            absorb(states_.lever, Kind::Lever);
            absorb(states_.button, Kind::Button);
            absorb(states_.repeater_powered, Kind::Repeater);
            absorb(states_.comparator_powered, Kind::Comparator);
            absorb(states_.lamp, Kind::Lamp);
            absorb(states_.door, Kind::Door);
            absorb(states_.trapdoor, Kind::Trapdoor);
            absorb(states_.gate, Kind::Gate);
            for (const auto state : states_.pistons.body) {
                mark(state, Kind::Piston);
            }
            absorb(states_.observer_powered, Kind::Observer);
            if (states_.redstone_block >= 0) {
                mark(states_.redstone_block, Kind::RedstoneBlock);
            }
            absorb(states_.plate, Kind::Plate);
            for (const auto& [state, level] : states_.weighted_plate.power) {
                mark(state, Kind::WeightedPlate);
            }
            absorb(states_.notes.powered, Kind::NoteBlock);
            absorb(states_.daylight.inverted, Kind::DaylightDetector);
            for (const auto& [state, level] : states_.daylight.levels.power) {
                mark(state, Kind::DaylightDetector);
            }
            touch_set(states_.solid);
            touch_set(states_.replaceable);
            touch_set(states_.immovable);
            touch_set(states_.slime);
            touch_set(states_.honey);

            kind_lut_.assign(static_cast<std::size_t>(max_id) + 1, 0);
            for (const auto& [id, kind] : kinds) {
                auto& slot = kind_lut_[static_cast<std::size_t>(id)];
                if (slot == 0) {
                    slot = kind;
                }
            }
            wire_power_lut_.assign(static_cast<std::size_t>(max_id) + 1, -1);
            for (const auto& [state, level] : states_.wire.power) {
                if (state >= 0) {
                    wire_power_lut_[static_cast<std::size_t>(state)] =
                        static_cast<std::int8_t>(level);
                }
            }
            flags_lut_.assign(static_cast<std::size_t>(max_id) + 1, 0);
            const auto flag_set = [&](const std::unordered_set<std::int32_t>& set,
                std::uint8_t bit) {
                for (const auto id : set) {
                    if (id >= 0) {
                        flags_lut_[static_cast<std::size_t>(id)] |= bit;
                    }
                }
            };
            flag_set(states_.solid, kFlagSolid);
            flag_set(states_.replaceable, kFlagReplaceable);
            flag_set(states_.immovable, kFlagImmovable);
            flag_set(states_.slime, kFlagSlime);
            flag_set(states_.honey, kFlagHoney);

            const std::size_t size = static_cast<std::size_t>(max_id) + 1;
            wire_code_lut_.assign(size, -1);
            for (const auto& [state, code] : states_.wire.code_of) {
                if (state >= 0 && state <= max_id) {
                    wire_code_lut_[static_cast<std::size_t>(state)] =
                        static_cast<std::int8_t>(code);
                }
            }
            const auto fill_dirs = [&](std::vector<std::int8_t>& lut,
                const std::unordered_map<std::int32_t, int>& table) {
                lut.assign(size, -1);
                for (const auto& [state, dir] : table) {
                    if (state >= 0 && state <= max_id) {
                        lut[static_cast<std::size_t>(state)] =
                            static_cast<std::int8_t>(dir);
                    }
                }
            };
            fill_dirs(repeater_facing_lut_, states_.repeater_facing);
            fill_dirs(comparator_facing_lut_, states_.comparator_facing);
            fill_dirs(observer_facing_lut_, states_.observer_facing);
            fill_dirs(attachment_lut_, states_.attachment);

            delay_lut_.assign(size, 1);
            for (const auto& [state, delay] : states_.repeater_delays.delay) {
                if (state >= 0 && state <= max_id) {
                    delay_lut_[static_cast<std::size_t>(state)] =
                        static_cast<std::int8_t>(delay);
                }
            }

            state_bits_.assign(size, 0u);
            const auto mark_switch = [&](const RedstoneSwitch& table, std::uint32_t bit) {
                for (const auto& [active, idle] : table.off) {
                    if (active >= 0 && active <= max_id) {
                        state_bits_[static_cast<std::size_t>(active)] |= bit;
                    }
                }
            };
            mark_switch(states_.torch, kBitTorchOn);
            mark_switch(states_.wall_torch, kBitWallTorchOn);
            mark_switch(states_.lever, kBitLeverOn);
            mark_switch(states_.button, kBitButtonOn);
            mark_switch(states_.repeater_powered, kBitRepeaterPowered);
            mark_switch(states_.repeater_locked, kBitRepeaterLocked);
            mark_switch(states_.comparator_powered, kBitComparatorPowered);
            mark_switch(states_.lamp, kBitLampOn);
            mark_switch(states_.door, kBitDoorOpen);
            mark_switch(states_.door_powered, kBitDoorPowered);
            mark_switch(states_.trapdoor, kBitTrapdoorOpen);
            mark_switch(states_.trapdoor_powered, kBitTrapdoorPowered);
            mark_switch(states_.gate, kBitGateOpen);
            mark_switch(states_.gate_powered, kBitGatePowered);
            mark_switch(states_.observer_powered, kBitObserverPowered);
            mark_switch(states_.plate, kBitPlateOn);
            mark_switch(states_.notes.powered, kBitNotePowered);
            mark_switch(states_.daylight.inverted, kBitDaylightInverted);
            mark_switch(states_.pistons.extended, kBitPistonExtended);
            for (const auto& [subtract, compare] : states_.comparator_mode.to_compare) {
                if (subtract >= 0 && subtract <= max_id) {
                    state_bits_[static_cast<std::size_t>(subtract)] |= kBitComparatorSubtract;
                }
            }
            for (const auto& [state, upper] : states_.door_upper) {
                if (upper && state >= 0 && state <= max_id) {
                    state_bits_[static_cast<std::size_t>(state)] |= kBitDoorUpper;
                }
            }

            weighted_power_lut_.assign(size, -1);
            for (const auto& [state, level] : states_.weighted_plate.power) {
                if (state >= 0 && state <= max_id) {
                    weighted_power_lut_[static_cast<std::size_t>(state)] =
                        static_cast<std::int8_t>(level);
                }
            }
            daylight_power_lut_.assign(size, -1);
            for (const auto& [state, level] : states_.daylight.levels.power) {
                if (state >= 0 && state <= max_id) {
                    daylight_power_lut_[static_cast<std::size_t>(state)] =
                        static_cast<std::int8_t>(level);
                }
            }
        }

        int weighted_power_of(std::int32_t state) const {
            if (state < 0 ||
                static_cast<std::size_t>(state) >= weighted_power_lut_.size()) {
                return 0;
            }
            const int level = weighted_power_lut_[static_cast<std::size_t>(state)];
            return level < 0 ? 0 : level;
        }

        int daylight_power_of(std::int32_t state) const {
            if (state < 0 ||
                static_cast<std::size_t>(state) >= daylight_power_lut_.size()) {
                return 0;
            }
            const int level = daylight_power_lut_[static_cast<std::size_t>(state)];
            return level < 0 ? 0 : level;
        }

        bool state_bit(std::int32_t state, std::uint32_t bit) const {
            if (state < 0 || static_cast<std::size_t>(state) >= state_bits_.size()) {
                return false;
            }
            return (state_bits_[static_cast<std::size_t>(state)] & bit) != 0;
        }

        int wire_code_of(std::int32_t state) const {
            if (state < 0 || static_cast<std::size_t>(state) >= wire_code_lut_.size()) {
                return -1;
            }
            return wire_code_lut_[static_cast<std::size_t>(state)];
        }

        int repeater_delay_of(std::int32_t state) const {
            if (state < 0 || static_cast<std::size_t>(state) >= delay_lut_.size()) {
                return 1;
            }
            return delay_lut_[static_cast<std::size_t>(state)];
        }

        int attachment_of(std::int32_t state) const {
            if (state < 0 || static_cast<std::size_t>(state) >= attachment_lut_.size()) {
                return kDirDown;
            }
            const int dir = attachment_lut_[static_cast<std::size_t>(state)];
            return dir < 0 ? kDirDown : dir;
        }

        int observer_facing_of(std::int32_t state) const {
            if (state < 0 ||
                static_cast<std::size_t>(state) >= observer_facing_lut_.size()) {
                return kDirNorth;
            }
            const int dir = observer_facing_lut_[static_cast<std::size_t>(state)];
            return dir < 0 ? kDirNorth : dir;
        }

        Kind kind_of(std::int32_t state) const {
            if (state < 0 || static_cast<std::size_t>(state) >= kind_lut_.size()) {
                return Kind::None;
            }
            return static_cast<Kind>(kind_lut_[static_cast<std::size_t>(state)]);
        }

        std::uint8_t flags_of(std::int32_t state) const {
            if (state < 0 || static_cast<std::size_t>(state) >= flags_lut_.size()) {
                return 0;
            }
            return flags_lut_[static_cast<std::size_t>(state)];
        }

        bool has_flag(std::int32_t state, std::uint8_t bit) const {
            return (flags_of(state) & bit) != 0;
        }

        int wire_power_of(std::int32_t state) const {
            if (state < 0 || static_cast<std::size_t>(state) >= wire_power_lut_.size()) {
                return 0;
            }
            const int level = wire_power_lut_[static_cast<std::size_t>(state)];
            return level < 0 ? 0 : level;
        }

        int button_hold(std::int32_t state) const {
            const auto it = states_.button_ticks.find(state);
            return it == states_.button_ticks.end() ? kButtonTicks : it->second;
        }

        int facing_of(std::int32_t state, bool repeater) const {
            const auto& lut = repeater ? repeater_facing_lut_ : comparator_facing_lut_;
            if (state < 0 || static_cast<std::size_t>(state) >= lut.size()) {
                return kDirNorth;
            }
            const int dir = lut[static_cast<std::size_t>(state)];
            return dir < 0 ? kDirNorth : dir;
        }

        // The block a source pushes its strong power into, which is the block its own
        // neighbours have to ask about when the source flips.
        BlockPos strong_target(const BlockPos& pos, std::int32_t state) const {
            switch (kind_of(state)) {
            case Kind::Torch:
            case Kind::WallTorch:
                return BlockPos{ pos.x, pos.y + 1, pos.z };
            case Kind::Lever:
            case Kind::Button:
                return neighbour(pos, attachment_of(state));
            case Kind::Repeater:
                return neighbour(pos, opposite_direction(facing_of(state, true)));
            case Kind::Comparator:
                return neighbour(pos, opposite_direction(facing_of(state, false)));
            case Kind::Observer:
                return neighbour(pos, observer_output(state));
            case Kind::Plate:
            case Kind::WeightedPlate:
                return neighbour(pos, kDirDown);
            default:
                return pos;
            }
        }

        // The direction an observer sends its pulse: the side away from the cell it watches.
        int observer_output(std::int32_t state) const {
            return opposite_direction(observer_facing_of(state));
        }

        // Whether a wire draws its side toward `dir` in its current shape.
        bool wire_side_connected(std::int32_t state, int dir) const {
            const int code = wire_code_of(state);
            if (code < 0) {
                return false;
            }
            switch (dir) {
            case kDirEast: return (code / 27) % 3 != 0;
            case kDirNorth: return (code / 9) % 3 != 0;
            case kDirSouth: return (code / 3) % 3 != 0;
            case kDirWest: return code % 3 != 0;
            default: return false;
            }
        }

        // The signal a component in `src` sends toward `target`.
        int source_signal_of(std::int32_t state, const BlockPos& src, int dir) const {
            switch (kind_of(state)) {
            case Kind::Wire: {
                const int power = wire_power_of(state);
                if (power == 0) {
                    return 0;
                }
                if (dir == kDirUp) {
                    return 0;
                }
                if (dir == kDirDown) {
                    return power;
                }
                return wire_side_connected(state, dir) ? power : 0;
            }
            case Kind::Torch:
                return state_bit(state, kBitTorchOn) ? 15 : 0;
            case Kind::WallTorch:
                return state_bit(state, kBitWallTorchOn) ? 15 : 0;
            case Kind::Lever:
                return state_bit(state, kBitLeverOn) ? 15 : 0;
            case Kind::Button:
                return state_bit(state, kBitButtonOn) ? 15 : 0;
            case Kind::Repeater:
                return state_bit(state, kBitRepeaterPowered) &&
                    opposite_direction(facing_of(state, true)) == dir ? 15 : 0;
            case Kind::Comparator:
                return state_bit(state, kBitComparatorPowered) &&
                    opposite_direction(facing_of(state, false)) == dir
                    ? comparator_output(src) : 0;
            case Kind::Observer:
                // The observer watches the cell it faces and answers out of its back.
                return state_bit(state, kBitObserverPowered) && observer_output(state) == dir
                    ? 15 : 0;
            case Kind::RedstoneBlock:
                return 15;
            case Kind::Plate:
                return state_bit(state, kBitPlateOn) ? 15 : 0;
            case Kind::WeightedPlate:
                return weighted_power_of(state);
            case Kind::DaylightDetector:
                return daylight_power_of(state);
            default:
                return 0;
            }
        }

        int source_signal(const BlockPos& src, int dir) const {
            return source_signal_of(state_at(src), src, dir);
        }

        // Strong power: what a solid block carries and hands to wire on top of it and to
        // mechanisms touching it. A torch powers the block above it, a lever the block it
        // hangs on and a diode the block it faces.
        int strong_power_at(const BlockPos& pos) const {
            // A plate powers the block it stands on, so the block asks the cell above it.
            const BlockPos above{ pos.x, pos.y + 1, pos.z };
            const std::int32_t over = state_at(above);
            if (kind_of(over) == Kind::Plate && state_bit(over, kBitPlateOn)) {
                return 15;
            }
            if (kind_of(over) == Kind::WeightedPlate) {
                const int carried = weighted_power_of(over);
                if (carried > 0) {
                    return carried;
                }
            }

            const BlockPos below{ pos.x, pos.y - 1, pos.z };
            const std::int32_t under = state_at(below);
            if (kind_of(under) == Kind::Torch && state_bit(under, kBitTorchOn)) {
                return 15;
            }
            if (kind_of(under) == Kind::WallTorch && state_bit(under, kBitWallTorchOn)) {
                return 15;
            }

            for (int dir = 0; dir < 6; ++dir) {
                const BlockPos side = neighbour(pos, dir);
                const std::int32_t state = state_at(side);
                const Kind kind = kind_of(state);
                const int toward = opposite_direction(dir);
                if (kind == Kind::Lever) {
                    if (state_bit(state, kBitLeverOn) && attachment_of(state) == toward) {
                        return 15;
                    }
                }
                else if (kind == Kind::Button) {
                    if (state_bit(state, kBitButtonOn) && attachment_of(state) == toward) {
                        return 15;
                    }
                }
                else if (kind == Kind::Repeater) {
                    if (state_bit(state, kBitRepeaterPowered) &&
                        opposite_direction(facing_of(state, true)) == toward) {
                        return 15;
                    }
                }
                else if (kind == Kind::Comparator) {
                    if (state_bit(state, kBitComparatorPowered) &&
                        opposite_direction(facing_of(state, false)) == toward) {
                        return 15;
                    }
                }
                else if (kind == Kind::Observer) {
                    // A powered observer strongly powers the block behind it, so dust on top
                    // of that block and a mechanism touching it both read the pulse.
                    if (state_bit(state, kBitObserverPowered) &&
                        observer_output(state) == toward) {
                        return 15;
                    }
                }
                else if (kind == Kind::RedstoneBlock) {
                    // The block emits a direct signal to all six neighbours: the block it
                    // touches carries the power onward to dust and mechanisms.
                    return 15;
                }
            }
            return 0;
        }

        // What a mechanism at `pos` receives: strong power of its own block, every source,
        // wire included, that touches it, and the power a solid block beside it carries.
        // The last part is the game's own rule for a powered block: a torch under a stone
        // block lets the lamp next to that block light, even though no source touches the
        // lamp itself.
        int weak_power_at(const BlockPos& pos) const {
            int best = strong_power_at(pos);
            for (int dir = 0; dir < 6; ++dir) {
                const BlockPos side = neighbour(pos, dir);
                const std::int32_t beside = state_at(side);
                const int signal = source_signal_of(beside, side, opposite_direction(dir));
                if (signal > best) {
                    best = signal;
                }
                if (has_flag(beside, kFlagSolid)) {
                    const int carried = strong_power_at(side);
                    if (carried > best) {
                        best = carried;
                    }
                }
            }
            return best;
        }

        // What a diode reads from one of its input cells: a wire's level, what a source in
        // that cell sends this way, or the strong power a solid block carries.
        int input_signal(const BlockPos& pos, int toward) const {
            const std::int32_t state = state_at(pos);
            switch (kind_of(state)) {
            case Kind::Wire:
                return wire_power_of(state);
            case Kind::Torch:
            case Kind::WallTorch:
            case Kind::Lever:
            case Kind::Button:
            case Kind::Repeater:
            case Kind::Comparator:
            case Kind::Observer:
            case Kind::RedstoneBlock:
            case Kind::Plate:
            case Kind::WeightedPlate:
            case Kind::DaylightDetector:
                return source_signal_of(state, pos, toward);
            default:
                return strong_power_at(pos);
            }
        }

        int side_of(int facing, bool left) const {
            switch (facing) {
            case kDirNorth: return left ? kDirWest : kDirEast;
            case kDirSouth: return left ? kDirEast : kDirWest;
            case kDirWest: return left ? kDirSouth : kDirNorth;
            case kDirEast: return left ? kDirNorth : kDirSouth;
            default: return left ? kDirWest : kDirEast;
            }
        }

        int comparator_output(const BlockPos& pos) const {
            if (probe_depth_ > 8) {
                return 0;
            }
            const std::int32_t state = state_at(pos);
            if (kind_of(state) != Kind::Comparator) {
                return 0;
            }
            ++probe_depth_;
            const int facing = facing_of(state, false);
            const int back = input_signal(neighbour(pos, facing),
                opposite_direction(facing));
            const int left_dir = side_of(facing, true);
            const int right_dir = side_of(facing, false);
            const int left = input_signal(neighbour(pos, left_dir),
                opposite_direction(left_dir));
            const int right = input_signal(neighbour(pos, right_dir),
                opposite_direction(right_dir));
            --probe_depth_;
            const int side = left > right ? left : right;
            if (state_bit(state, kBitComparatorSubtract)) {
                return back > side ? back - side : 0;
            }
            return back >= side ? back : 0;
        }

        void schedule(const BlockPos& pos) {
            schedule(pos, 0);
        }

        void schedule(const BlockPos& pos, int delay) {
            if (!inside(pos)) {
                return;
            }
            if (!queued_.insert(key_of(pos)).second) {
                return;
            }
            const std::int64_t due = now_ + (delay < 0 ? 0 : delay);
            // A no-delay job queued between ticks belongs to the next tick's bucket, not
            // the bucket of the tick that has already run.
            std::int64_t slot = due;
            if (due <= now_ && !ticking_) {
                slot = now_ + 1;
            }
            if (slot - now_ >= static_cast<std::int64_t>(kBucketCount)) {
                far_jobs_[due].push_back(Job{ pos, due });
            }
            else {
                buckets_[static_cast<std::size_t>(slot) & kBucketMask].push_back(Job{ pos, due });
            }
            ++pending_count_;
        }

        // A job scheduled further ahead than the ring holds waits in a side map until its
        // tick has a bucket of its own.
        void drain_far_jobs() {
            if (far_jobs_.empty()) {
                return;
            }
            for (auto it = far_jobs_.begin(); it != far_jobs_.end();) {
                if (it->first <= now_) {
                    auto& bucket = buckets_[static_cast<std::size_t>(it->first) & kBucketMask];
                    for (const auto& job : it->second) {
                        bucket.push_back(job);
                    }
                    it = far_jobs_.erase(it);
                }
                else {
                    ++it;
                }
            }
        }

        static std::int32_t lookup_placement(
            const std::unordered_map<std::string, std::int32_t>& table,
            const std::map<std::string, std::string, std::less<>>& properties,
            std::int32_t fallback) {
            const auto it = table.find(variant_key(properties));
            return it == table.end() ? fallback : it->second;
        }

        bool write_raw(const BlockPos& pos, std::int32_t state) {
            if (state < 0 || !inside(pos) || state_at(pos) == state) {
                return false;
            }
            if (world_ == nullptr) {
                return false;
            }
            world_->set(pos, state);
            invalidate_cells();
            if (sink_) {
                sink_(pos, state);
            }
            return true;
        }

        bool write_block(const BlockPos& pos, std::int32_t state) {
            if (!write_raw(pos, state)) {
                return false;
            }
            block_changed(pos);
            return true;
        }

        bool is_replaceable(std::int32_t state) const {
            return state == air_state_ || has_flag(state, kFlagReplaceable);
        }

        bool blocked_push(std::int32_t state) const {
            return states_.pistons.body.count(state) != 0 ||
                states_.pistons.is_head(state) || has_flag(state, kFlagImmovable);
        }

        bool sticky_block(std::int32_t state) const {
            const std::uint8_t flags = flags_of(state);
            return (flags & (kFlagSlime | kFlagHoney)) != 0;
        }

        // Slime grips its own kind and the plain blocks next to it, and honey does the
        // same, but a slime block lets go of a honey block and the other way around.
        bool sticks(std::int32_t held, std::int32_t other) const {
            const std::uint8_t held_flags = flags_of(held);
            const std::uint8_t other_flags = flags_of(other);
            const bool held_slime = (held_flags & kFlagSlime) != 0;
            const bool held_honey = (held_flags & kFlagHoney) != 0;
            const bool other_slime = (other_flags & kFlagSlime) != 0;
            const bool other_honey = (other_flags & kFlagHoney) != 0;
            if ((held_slime && other_honey) || (held_honey && other_slime)) {
                return false;
            }
            return held_slime || held_honey || other_slime || other_honey;
        }

        // The cells that leave as one piece, and the block each of them carries.
        struct PistonMove {
            std::vector<BlockPos> cells;
            std::vector<std::int32_t> blocks;

            bool holds(const BlockPos& pos) const {
                for (const auto& cell : cells) {
                    if (cell.x == pos.x && cell.y == pos.y && cell.z == pos.z) {
                        return true;
                    }
                }
                return false;
            }
        };

        // Collects a run that starts at a cell and goes on along dir. Every sticky block on
        // the run calls back for the runs that hold on to its sides, which is how one slime
        // block takes a whole machine with it. A chain walks back from the head while each
        // block before it is sticky.
        bool collect_run(PistonMove& move, const BlockPos& start, int dir, bool chain) {
            BlockPos cursor = start;
            std::int32_t previous = air_state_;
            bool first = true;
            while (inside(cursor)) {
                const std::int32_t state = state_at(cursor);
                if (!first && chain && (!sticky_block(previous) || !sticks(previous, state))) {
                    break;
                }
                if (is_replaceable(state) || move.holds(cursor)) {
                    break;
                }
                if (blocked_push(state)) {
                    return false;
                }
                if (static_cast<int>(move.cells.size()) >= kPistonLimit) {
                    return false;
                }
                move.cells.push_back(cursor);
                move.blocks.push_back(state);
                if (sticky_block(state)) {
                    for (int side = 0; side < 6; ++side) {
                        if (axis_of(side) == axis_of(dir)) {
                            continue;
                        }
                        const BlockPos next = neighbour(cursor, side);
                        if (!inside(next) || move.holds(next)) {
                            continue;
                        }
                        const std::int32_t held = state_at(next);
                        if (is_replaceable(held) || !sticks(state, held)) {
                            continue;
                        }
                        if (!collect_run(move, next, side, false)) {
                            return false;
                        }
                    }
                }
                previous = state;
                first = false;
                cursor = neighbour(cursor, dir);
            }
            return true;
        }

        // Every cell of the group must be able to take the next cell's place. The cells the
        // group leaves behind are free for it to move into.
        bool group_fits(const PistonMove& move, int dir) const {
            for (const auto& cell : move.cells) {
                const BlockPos next = neighbour(cell, dir);
                if (!inside(next)) {
                    return false;
                }
                if (move.holds(next) || is_replaceable(state_at(next))) {
                    continue;
                }
                return false;
            }
            return true;
        }

        void move_group(const PistonMove& move, int dir) {
            for (const auto& cell : move.cells) {
                write_raw(cell, air_state_);
            }
            for (std::size_t i = 0; i < move.cells.size(); ++i) {
                write_raw(neighbour(move.cells[i], dir), move.blocks[i]);
            }
        }

        // A piston takes the run of blocks in its facing direction as far as the game allows:
        // twelve of them, and only into cells a block may leave.
        void extend_piston(const BlockPos& pos, std::int32_t state) {
            const std::int32_t extended = states_.pistons.extended.turned_on(state);
            if (extended < 0) {
                return;
            }
            const auto head = states_.pistons.head_of.find(extended);
            if (head == states_.pistons.head_of.end()) {
                return;
            }
            const int dir = states_.pistons.facing_of(state);
            PistonMove move;
            if (!collect_run(move, neighbour(pos, dir), dir, false) ||
                !group_fits(move, dir)) {
                return;
            }

            move_group(move, dir);
            write_raw(neighbour(pos, dir), head->second);
            write_raw(pos, extended);
            block_changed(pos);
            for (const auto& cell : move.cells) {
                block_changed(cell);
                block_changed(neighbour(cell, dir));
            }
        }

        void retract_piston(const BlockPos& pos, std::int32_t state) {
            const int dir = states_.pistons.facing_of(state);
            const BlockPos head_cell = neighbour(pos, dir);
            const BlockPos front = neighbour(head_cell, dir);
            const std::int32_t head_state = state_at(head_cell);
            const bool owned = states_.pistons.is_head(head_state);

            // The head lets go of its block first, so the group can move into its cell.
            if (owned) {
                write_raw(head_cell, air_state_);
            }

            PistonMove move;
            if (owned && states_.pistons.sticky.count(state) != 0 && inside(front)) {
                const int back = opposite_direction(dir);
                if (collect_run(move, front, dir, true) && group_fits(move, back)) {
                    move_group(move, back);
                }
                else {
                    move.cells.clear();
                    move.blocks.clear();
                }
            }

            const std::int32_t retracted = states_.pistons.extended.turned_off(state);
            write_raw(pos, retracted < 0 ? state : retracted);
            block_changed(pos);
            block_changed(head_cell);
            for (const auto& cell : move.cells) {
                block_changed(cell);
                block_changed(neighbour(cell, opposite_direction(dir)));
            }
        }

        void step_piston(const BlockPos& pos, std::int32_t state) {
            const bool powered = weak_power_at(pos) > 0;
            const bool extended = state_bit(state, kBitPistonExtended);
            if (powered == extended) {
                return;
            }
            if (powered) {
                extend_piston(pos, state);
            }
            else {
                retract_piston(pos, state);
            }
        }

        // An observer starts from what it sees when it arrives. A lazy first look would
        // swallow the change that arrived before the observer was ever evaluated, which is
        // what a block placed in the same tick as the observer does.
        void remember_observer(const BlockPos& pos, std::int32_t state) {
            const int watched = observer_facing_of(state);
            const auto key = key_of(pos);
            const auto known = watched_facing_.find(key);
            if (known != watched_facing_.end() && known->second == watched) {
                return;
            }
            observer_seen_[key] = state_at(neighbour(pos, watched));
            watched_facing_[key] = watched;
        }

        // An observer remembers what it saw, and a change under its face is a pulse of two
        // ticks out of the back. A second change during the pulse holds it on.
        void step_observer(const BlockPos& pos, std::int32_t state) {
            const auto key = key_of(pos);
            const int watched = observer_facing_of(state);
            const std::int32_t seen = state_at(neighbour(pos, watched));
            const bool powered = state_bit(state, kBitObserverPowered);

            const auto memory = observer_seen_.find(key);
            const auto known = watched_facing_.find(key);
            if (memory == observer_seen_.end() || known == watched_facing_.end()
                || known->second != watched) {
                observer_seen_[key] = seen;
                watched_facing_[key] = watched;
                return;
            }
            if (memory->second != seen) {
                memory->second = seen;
                pulse_until_[key] = now_ + kObserverPulse;
                if (!powered) {
                    write_block(pos, states_.observer_powered.turned_on(state));
                }
                schedule(pos, kObserverPulse);
                return;
            }
            if (!powered) {
                return;
            }
            const auto until = pulse_until_.find(key);
            if (until != pulse_until_.end() && now_ < until->second) {
                schedule(pos, static_cast<int>(until->second - now_));
                return;
            }
            pulse_until_.erase(key);
            write_block(pos, states_.observer_powered.turned_off(state));
        }

        // What a plate reads from the cells under the given entities: nothing, at least one
        // body, or for a weighted one a level that grows with the load up to its cap.
        int plate_signal(std::int32_t state, int load) const {
            if (load <= 0) {
                return 0;
            }
            const auto it = states_.plate_max.find(state);
            if (it == states_.plate_max.end()) {
                return 15;
            }
            const int weight = it->second <= 0 ? 15 : it->second;
            const int capped = load < weight ? load : weight;
            return (capped * 15 + weight - 1) / weight;
        }

        std::int32_t plate_pressed(std::int32_t state, int signal) const {
            if (kind_of(state) == Kind::WeightedPlate) {
                return states_.weighted_plate.with_power(state, signal);
            }
            return signal > 0 ? states_.plate.turned_on(state)
                : states_.plate.turned_off(state);
        }

        // Every cell an entity stands in that holds a plate is looked at, and a plate that
        // lost its last body is looked at once more so it can start its hold. A plate keeps
        // its signal for its own hold after the load leaves, as the game's plates do.
        void press_plates(const std::vector<EntityPos>& entities) {
            std::unordered_map<std::uint64_t, BlockPos> occupied;
            plate_load_.clear();
            for (const auto& entity : entities) {
                const BlockPos cell{ static_cast<int>(std::floor(entity.x)),
                    static_cast<int>(std::floor(entity.y)),
                    static_cast<int>(std::floor(entity.z)) };
                const std::int32_t state = state_at(cell);
                const Kind kind = kind_of(state);
                if (kind != Kind::Plate && kind != Kind::WeightedPlate) {
                    continue;
                }
                const auto key = key_of(cell);
                occupied.emplace(key, cell);
                ++plate_load_[key];
                if (plate_held_.find(key) == plate_held_.end()) {
                    schedule(cell);
                }
            }
            for (const auto& [key, cell] : plate_held_) {
                if (occupied.find(key) == occupied.end()) {
                    schedule(cell);
                }
            }
            plate_held_ = std::move(occupied);
        }

        void step_plate(const BlockPos& pos, std::int32_t state) {
            const auto key = key_of(pos);
            const auto load = plate_load_.find(key);
            const int signal = plate_signal(state, load == plate_load_.end() ? 0 : load->second);
            const bool weighted = kind_of(state) == Kind::WeightedPlate;
            const int active = weighted ? weighted_power_of(state)
                : (state_bit(state, kBitPlateOn) ? 15 : 0);
            const int hold = weighted ? kWeightedPlateHold : kPlateHold;

            if (signal > 0) {
                if (signal != active) {
                    write_block(pos, plate_pressed(state, signal));
                }
                plate_until_[key] = now_ + hold;
                schedule(pos, hold);
                return;
            }
            if (active == 0) {
                plate_until_.erase(key);
                return;
            }
            const auto until = plate_until_.find(key);
            if (until != plate_until_.end() && now_ < until->second) {
                schedule(pos, static_cast<int>(until->second - now_));
                return;
            }
            plate_until_.erase(key);
            write_block(pos, plate_pressed(state, 0));
        }

        // A note block plays its instrument at the pitch its note selects. The sound sink
        // owns the packet; the simulation only names the sound and the pitch.
        void play_note(const BlockPos& pos, std::int32_t state) {
            if (!sound_sink_) {
                return;
            }
            std::string instrument = "harp";
            if (const auto it = states_.notes.instrument.find(state);
                it != states_.notes.instrument.end()) {
                instrument = it->second;
            }
            int note = 0;
            if (const auto it = states_.notes.note.find(state); it != states_.notes.note.end()) {
                note = it->second;
            }
            sound_sink_(pos, note_sound_name(instrument), note_pitch(note));
        }

        // A note block answers power rising with its note; it never plays when the power
        // leaves it. A click cycles the note and plays it right away.
        void step_note(const BlockPos& pos, std::int32_t state) {
            const bool powered = state_bit(state, kBitNotePowered);
            const bool want = weak_power_at(pos) > 0;
            if (want == powered) {
                return;
            }
            const std::int32_t next = want ? states_.notes.powered.turned_on(state)
                : states_.notes.powered.turned_off(state);
            if (next >= 0 && write_block(pos, next) && want) {
                play_note(pos, next);
            }
        }

        // A daylight detector reads the sky directly above it: a solid block anywhere on
        // that column hides the sun, otherwise the day cycle decides the level.
        bool sky_visible(const BlockPos& pos) const {
            for (std::int32_t y = pos.y + 1; y <= max_y_; ++y) {
                if (has_flag(state_at(BlockPos{ pos.x, y, pos.z }), kFlagSolid)) {
                    return false;
                }
            }
            return true;
        }

        // Fifteen at noon, zero at midnight, following the sun's height through the day.
        // The inverted flag mirrors the level, which is the detector's night mode.
        int daylight_signal(const BlockPos& pos, std::int32_t state) const {
            int brightness = 0;
            if (sky_visible(pos)) {
                constexpr double kTwoPi = 6.28318530717958647692;
                const double angle = kTwoPi *
                    static_cast<double>(time_of_day_ - 6000) / 24000.0;
                const double raw = 15.0 * std::cos(angle);
                brightness = std::clamp(static_cast<int>(std::llround(raw)), 0, 15);
            }
            if (state_bit(state, kBitDaylightInverted)) {
                brightness = 15 - brightness;
            }
            return brightness;
        }

        void step_daylight(const BlockPos& pos, std::int32_t state) {
            const int current = daylight_power_of(state);
            const int target = daylight_signal(pos, state);
            if (target == current) {
                return;
            }
            const std::int32_t next = states_.daylight.levels.with_power(state, target);
            if (next >= 0) {
                write_block(pos, next);
            }
        }

        // Every detector that has been seen gets a fresh reading every twenty ticks, the
        // same period the game's detector block entity uses.
        void update_daylights() {
            if (daylight_seen_.empty()) {
                return;
            }
            std::vector<BlockPos> cells;
            cells.reserve(daylight_seen_.size());
            for (const auto& [key, pos] : daylight_seen_) {
                cells.push_back(pos);
            }
            for (const auto& cell : cells) {
                const std::int32_t state = state_at(cell);
                if (kind_of(state) != Kind::DaylightDetector) {
                    daylight_seen_.erase(key_of(cell));
                    continue;
                }
                step_daylight(cell, state);
            }
        }

        void evaluate(const BlockPos& pos) {
            if (!inside(pos)) {
                return;
            }
            const std::int32_t state = state_at(pos);
            const auto heard = changed_at_.find(key_of(pos));
            const std::int64_t changed_at = heard == changed_at_.end() ? now_ : heard->second;
            if (heard != changed_at_.end()) {
                changed_at_.erase(heard);
            }
            switch (kind_of(state)) {
            case Kind::Wire:
                step_wire(pos, state); break;
            case Kind::NoteBlock: step_note(pos, state); break;
            case Kind::DaylightDetector:
                daylight_seen_.try_emplace(key_of(pos), pos);
                step_daylight(pos, state);
                break;
            case Kind::Torch:
            case Kind::WallTorch: step_torch(pos, state, changed_at); break;
            case Kind::Button: step_button(pos, state); break;
            case Kind::Repeater: step_repeater(pos, state); break;
            case Kind::Comparator: step_comparator(pos, state); break;
            case Kind::Piston: step_piston(pos, state); break;
            case Kind::Observer: step_observer(pos, state); break;
            case Kind::Plate:
            case Kind::WeightedPlate: step_plate(pos, state); break;
            case Kind::Lamp:
            case Kind::Door:
            case Kind::Trapdoor:
            case Kind::Gate: step_consumer(pos, state); break;
            default: break;
            }
        }

        void step_wire(const BlockPos& pos, std::int32_t state) {
            int block = 0;

            // Wire sitting on a strongly powered block takes its full strength.
            const int support = strong_power_at(
                BlockPos{ pos.x, pos.y - 1, pos.z });
            if (support > block) {
                block = support;
            }

            // A wire itself does not count as a block source; other wire feeds it
            // through the horizontal climb below.
            for (int dir = 0; dir < 6; ++dir) {
                const BlockPos side = neighbour(pos, dir);
                const std::int32_t beside = state_at(side);
                if (kind_of(beside) == Kind::Wire) {
                    continue;
                }
                const int signal = source_signal_of(beside, side, opposite_direction(dir));
                if (signal > block) {
                    block = signal;
                }
                if (has_flag(beside, kFlagSolid)) {
                    const int carried = strong_power_at(side);
                    if (carried > block) {
                        block = carried;
                    }
                }
            }

            // Dust only receives from dust beside it, or from dust on top of a solid
            // block beside it, or below a loose block beside it. Vertical dust never
            // feeds across the gap directly.
            int incoming = 0;
            const bool open_above = !has_flag(
                state_at(BlockPos{ pos.x, pos.y + 1, pos.z }), kFlagSolid);
            static constexpr int kHorizontal[4] = {
                kDirNorth, kDirSouth, kDirWest, kDirEast };
            for (const int dir : kHorizontal) {
                const BlockPos side = neighbour(pos, dir);
                const std::int32_t beside = state_at(side);
                const int flat = wire_power_of(beside);
                if (flat > incoming) {
                    incoming = flat;
                }
                if (has_flag(beside, kFlagSolid)) {
                    if (open_above) {
                        const BlockPos up{ side.x, side.y + 1, side.z };
                        const int climbed = wire_power_of(state_at(up));
                        if (climbed > incoming) {
                            incoming = climbed;
                        }
                    }
                }
                else {
                    const BlockPos down{ side.x, side.y - 1, side.z };
                    const int dropped = wire_power_of(state_at(down));
                    if (dropped > incoming) {
                        incoming = dropped;
                    }
                }
            }
            incoming = incoming > 0 ? incoming - 1 : 0;
            int target = block == 15 ? 15 : (block > incoming ? block : incoming);
            if (target > 15) {
                target = 15;
            }

            const int code = wire_connection_code(pos, state);
            std::int32_t next = states_.wire.state_for(code, target);
            if (next < 0) {
                next = states_.wire.with_power(state, target);
            }
            if (next >= 0 && next != state) {
                write_block(pos, next);
            }
        }

        // A block a wire may join sideways because it drives the wire: a torch, a lever, a
        // button, a comparator or a redstone block, each in any direction.
        bool wire_source(std::int32_t state) const {
            switch (kind_of(state)) {
            case Kind::Torch:
            case Kind::WallTorch:
            case Kind::Lever:
            case Kind::Button:
            case Kind::Comparator:
            case Kind::RedstoneBlock:
            case Kind::Plate:
            case Kind::WeightedPlate:
            case Kind::DaylightDetector:
                return true;
            default:
                return false;
            }
        }

        // A wire joins another wire in every direction, a repeater only along its own line
        // and an observer only behind its face, where it gives its pulse out. A plain block
        // carries power but is not a connection: the game draws nothing toward it.
        bool wire_joins(int dir, std::int32_t state) const {
            switch (kind_of(state)) {
            case Kind::Wire:
                return true;
            case Kind::Repeater: {
                const int facing = facing_of(state, true);
                return facing == dir || opposite_direction(facing) == dir;
            }
            case Kind::Observer: {
                const auto it = states_.observer_facing.find(state);
                return it != states_.observer_facing.end() && it->second == dir;
            }
            default:
                return wire_source(state);
            }
        }

        // The four sides of the wire as one number, the same code wire_face_code reads off a
        // shape key: none, a side connection or a climb up the block beside it. A single
        // dust keeps its dot only when it was already a dot; otherwise a shape with no
        // crossing pair fills its missing opposite sides until it has one.
        int wire_connection_code(const BlockPos& pos, std::int32_t state) const {
            const bool can_rise = !has_flag(
                state_at(BlockPos{ pos.x, pos.y + 1, pos.z }), kFlagSolid);
            const auto raw = [&](int dir) -> int {
                const BlockPos side = neighbour(pos, dir);
                const std::int32_t beside = state_at(side);
                if (can_rise && has_flag(beside, kFlagSolid)) {
                    const BlockPos above{ side.x, side.y + 1, side.z };
                    if (kind_of(state_at(above)) == Kind::Wire) {
                        return 2;
                    }
                }
                if (!wire_joins(dir, beside) && (has_flag(beside, kFlagSolid) ||
                    kind_of(state_at(BlockPos{ side.x, side.y - 1, side.z })) != Kind::Wire)) {
                    return 0;
                }
                return 1;
            };

            int east = raw(kDirEast);
            int north = raw(kDirNorth);
            int south = raw(kDirSouth);
            int west = raw(kDirWest);

            const bool was_dot = wire_code_of(state) == 0;
            const bool raw_dot = east == 0 && north == 0 && south == 0 && west == 0;
            if (!(was_dot && raw_dot)) {
                const bool north_south_empty = north == 0 && south == 0;
                const bool east_west_empty = east == 0 && west == 0;
                if (west == 0 && north_south_empty) {
                    west = 1;
                }
                if (east == 0 && north_south_empty) {
                    east = 1;
                }
                if (north == 0 && east_west_empty) {
                    north = 1;
                }
                if (south == 0 && east_west_empty) {
                    south = 1;
                }
            }
            return ((east * 3 + north) * 3 + south) * 3 + west;
        }

        void step_torch(const BlockPos& pos, std::int32_t state, std::int64_t changed_at) {
            const bool floor = kind_of(state) == Kind::Torch;
            const bool lit = state_bit(state, floor ? kBitTorchOn : kBitWallTorchOn);
            const auto attachment = states_.attachment.find(state);
            const int dir = attachment == states_.attachment.end() ? kDirDown
                : attachment->second;
            const bool should = strong_power_at(neighbour(pos, dir)) == 0;
            const auto key = key_of(pos);
            if (should == lit) {
                torch_timer_.erase(key);
                return;
            }

            const auto state_for = [&](bool on) -> std::int32_t {
                if (floor) {
                    return on ? states_.torch.turned_on(state)
                        : states_.torch.turned_off(state);
                }
                return on ? states_.wall_torch.turned_on(state)
                    : states_.wall_torch.turned_off(state);
            };

            // A torch that flipped too often in a minute stays dark for its own longer
            // wait and then lights again as soon as the signal is gone.
            if (!lit && should) {
                const auto burned = torch_burnout_.find(key);
                if (burned != torch_burnout_.end()) {
                    if (now_ < burned->second) {
                        torch_timer_.erase(key);
                        schedule(pos, static_cast<int>(burned->second - now_));
                        return;
                    }
                    torch_burnout_.erase(burned);
                    torch_toggles_.erase(key);
                    torch_timer_.erase(key);
                    const std::int32_t restored = state_for(true);
                    if (restored >= 0) {
                        write_block(pos, restored);
                    }
                    return;
                }
            }

            const auto timer = torch_timer_.find(key);
            if (timer == torch_timer_.end()) {
                const std::int64_t due = changed_at + kTorchDelay;
                torch_timer_[key] = due;
                schedule(pos, static_cast<int>(std::max<std::int64_t>(0, due - now_)));
                return;
            }
            if (now_ < timer->second) {
                schedule(pos, static_cast<int>(timer->second - now_));
                return;
            }

            torch_timer_.erase(timer);
            const std::int32_t next = state_for(should);
            if (next < 0) {
                return;
            }
            if (lit && !should) {
                auto& toggles = torch_toggles_[key];
                while (!toggles.empty() && now_ - toggles.front() > kTorchToggleWindow) {
                    toggles.erase(toggles.begin());
                }
                toggles.push_back(now_);
                if (static_cast<int>(toggles.size()) >= kTorchMaxToggles) {
                    torch_burnout_[key] = now_ + kTorchBurnoutDelay;
                }
            }
            write_block(pos, next);
        }

        void step_button(const BlockPos& pos, std::int32_t state) {
            if (!states_.button.is_on(state)) {
                button_timer_.erase(key_of(pos));
                return;
            }
            const auto timer = button_timer_.find(key_of(pos));
            if (timer == button_timer_.end()) {
                return;
            }
            if (now_ < timer->second) {
                schedule(pos, static_cast<int>(timer->second - now_));
                return;
            }
            button_timer_.erase(timer);
            write_block(pos, states_.button.turned_off(state));
        }

        bool repeater_locked(const BlockPos& pos) const {
            for (int dir = kDirNorth; dir <= kDirEast; ++dir) {
                const BlockPos side = neighbour(pos, dir);
                const std::int32_t state = state_at(side);
                const Kind kind = kind_of(state);
                const int toward = opposite_direction(dir);
                if (kind == Kind::Repeater && state_bit(state, kBitRepeaterPowered) &&
                    opposite_direction(facing_of(state, true)) == toward) {
                    return true;
                }
                if (kind == Kind::Comparator && state_bit(state, kBitComparatorPowered) &&
                    opposite_direction(facing_of(state, false)) == toward) {
                    return true;
                }
            }
            return false;
        }

        void step_repeater(const BlockPos& pos, std::int32_t state) {
            const bool locked = state_bit(state, kBitRepeaterLocked);
            const bool should_lock = repeater_locked(pos);
            if (locked != should_lock) {
                const std::int32_t next = should_lock
                    ? states_.repeater_locked.turned_on(state)
                    : states_.repeater_locked.turned_off(state);
                write_block(pos, next);
                return;
            }

            const auto key = key_of(pos);
            if (should_lock) {
                pending_.erase(key);
                return;
            }

            const int facing = facing_of(state, true);
            const bool want = input_signal(neighbour(pos, facing),
                opposite_direction(facing)) > 0;
            const bool powered = state_bit(state, kBitRepeaterPowered);
            if (want == powered) {
                pending_.erase(key);
                return;
            }

            const int delay = 2 * repeater_delay_of(state);
            auto pending = pending_.find(key);
            if (pending == pending_.end() || pending->second.powered != want) {
                pending_[key] = PendingPower{ want, now_ + delay };
                schedule(pos, delay);
                return;
            }
            if (now_ < pending->second.due) {
                schedule(pos, static_cast<int>(pending->second.due - now_));
                return;
            }

            pending_.erase(pending);
            const std::int32_t next = want
                ? states_.repeater_powered.turned_on(state)
                : states_.repeater_powered.turned_off(state);
            write_block(pos, next);
        }

        void step_comparator(const BlockPos& pos, std::int32_t state) {
            const int output = comparator_output(pos);
            const bool powered = state_bit(state, kBitComparatorPowered);
            if ((output > 0) == powered) {
                return;
            }
            const std::int32_t next = output > 0
                ? states_.comparator_powered.turned_on(state)
                : states_.comparator_powered.turned_off(state);
            write_block(pos, next);
        }

        void step_consumer(const BlockPos& pos, std::int32_t state) {
            const bool powered = weak_power_at(pos) > 0;
            switch (kind_of(state)) {
            case Kind::Lamp: {
                // A lamp lights at once and goes dark four ticks after the power leaves it.
                const bool lit = state_bit(state, kBitLampOn);
                const auto key = key_of(pos);
                if (powered) {
                    lamp_timer_.erase(key);
                    if (!lit) {
                        write_block(pos, states_.lamp.turned_on(state));
                    }
                    return;
                }
                if (!lit) {
                    lamp_timer_.erase(key);
                    return;
                }
                const auto timer = lamp_timer_.find(key);
                if (timer == lamp_timer_.end()) {
                    // The tick that carries the change is the first of the four.
                    lamp_timer_[key] = now_ + kLampDelay - 1;
                    schedule(pos, kLampDelay - 1);
                    return;
                }
                if (now_ < timer->second) {
                    schedule(pos, static_cast<int>(timer->second - now_));
                    return;
                }
                lamp_timer_.erase(timer);
                write_block(pos, states_.lamp.turned_off(state));
                return;
            }
            case Kind::Trapdoor: {
                if (state_bit(state, kBitTrapdoorOpen) == powered) {
                    return;
                }
                std::int32_t next = powered ? states_.trapdoor.turned_on(state)
                    : states_.trapdoor.turned_off(state);
                if (next >= 0) {
                    const std::int32_t flag = powered
                        ? states_.trapdoor_powered.turned_on(next)
                        : states_.trapdoor_powered.turned_off(next);
                    if (flag >= 0) {
                        next = flag;
                    }
                }
                write_block(pos, next);
                return;
            }
            case Kind::Gate: {
                if (state_bit(state, kBitGateOpen) == powered) {
                    return;
                }
                std::int32_t next = powered ? states_.gate.turned_on(state)
                    : states_.gate.turned_off(state);
                if (next >= 0) {
                    const std::int32_t flag = powered
                        ? states_.gate_powered.turned_on(next)
                        : states_.gate_powered.turned_off(next);
                    if (flag >= 0) {
                        next = flag;
                    }
                }
                write_block(pos, next);
                return;
            }
            case Kind::Door: {
                // Either half can be the one a source touches, so the door reads both.
                bool door_power = powered;
                const BlockPos other = other_half(pos, state);
                if (inside(other) && kind_of(state_at(other)) == Kind::Door) {
                    door_power = door_power || weak_power_at(other) > 0;
                }
                apply_door(pos, state, door_power);
                return;
            }
            default:
                return;
            }
        }

        // The other half is the cell above or below, depending on which half this one is.
        BlockPos other_half(const BlockPos& pos, std::int32_t state) const {
            const bool is_upper = state_bit(state, kBitDoorUpper);
            return BlockPos{ pos.x, is_upper ? pos.y - 1 : pos.y + 1, pos.z };
        }

        // Both halves open together and both carry the power state, so neither half reads
        // the other as unpowered and closes the door again.
        void apply_door(const BlockPos& pos, std::int32_t state, bool open) {
            set_door_half(pos, state, open, true);
            const BlockPos other = other_half(pos, state);
            if (inside(other)) {
                const std::int32_t other_state = state_at(other);
                if (kind_of(other_state) == Kind::Door) {
                    set_door_half(other, other_state, open, true);
                }
            }
        }

        void set_door_half(const BlockPos& pos, std::int32_t state, bool open,
            bool update_powered) {
            std::int32_t next = state;
            if (state_bit(next, kBitDoorOpen) != open) {
                next = open ? states_.door.turned_on(next) : states_.door.turned_off(next);
            }
            if (update_powered) {
                const std::int32_t powered = open
                    ? states_.door_powered.turned_on(next)
                    : states_.door_powered.turned_off(next);
                if (powered >= 0) {
                    next = powered;
                }
            }
            write_block(pos, next);
        }

        bool toggle_door(const BlockPos& pos, std::int32_t state) {
            const bool open = state_bit(state, kBitDoorOpen);
            set_door_half(pos, state, !open, false);
            const BlockPos other = other_half(pos, state);
            if (inside(other)) {
                const std::int32_t other_state = state_at(other);
                if (kind_of(other_state) == Kind::Door) {
                    set_door_half(other, other_state, !open, false);
                }
            }
            return true;
        }

        static constexpr std::size_t kBucketCount = 64;
        static constexpr std::size_t kBucketMask = kBucketCount - 1;

        BlockWorld* world_ = nullptr;
        std::int32_t air_state_ = 0;
        std::int32_t min_y_ = -64;
        std::int32_t max_y_ = 319;
        RedstoneStates states_;
        StateAt state_at_;
        ChangeSink sink_;
        SoundSink sound_sink_;
        std::array<std::vector<Job>, kBucketCount> buckets_;
        std::unordered_map<std::int64_t, std::vector<Job>> far_jobs_;
        std::size_t pending_count_ = 0;
        std::unordered_set<std::uint64_t> queued_;
        std::unordered_map<std::uint64_t, std::int64_t> changed_at_;
        std::unordered_map<std::uint64_t, std::int64_t> torch_timer_;
        std::unordered_map<std::uint64_t, std::vector<std::int64_t>> torch_toggles_;
        std::unordered_map<std::uint64_t, std::int64_t> torch_burnout_;
        std::unordered_map<std::uint64_t, std::int64_t> button_timer_;
        std::unordered_map<std::uint64_t, PendingPower> pending_;
        std::unordered_map<std::uint64_t, std::int64_t> lamp_timer_;
        std::unordered_map<std::uint64_t, std::int32_t> observer_seen_;
        std::unordered_map<std::uint64_t, int> watched_facing_;
        std::unordered_map<std::uint64_t, BlockPos> daylight_seen_;
        std::unordered_map<std::uint64_t, BlockPos> plate_held_;
        std::unordered_map<std::uint64_t, int> plate_load_;
        std::unordered_map<std::uint64_t, std::int64_t> plate_until_;
        std::unordered_map<std::uint64_t, std::int64_t> pulse_until_;
        std::int64_t now_ = 0;
        std::int64_t time_of_day_ = 6000;
        bool ticking_ = false;
        mutable int probe_depth_ = 0;
        std::vector<Job> batch_;
        std::vector<Job> keep_;
        // State id tables flattened once per set_states call, so a lookup is one array read.
        std::vector<std::uint8_t> kind_lut_;
        std::vector<std::int8_t> wire_power_lut_;
        std::vector<std::uint8_t> flags_lut_;
        std::vector<std::int8_t> wire_code_lut_;
        std::vector<std::int8_t> repeater_facing_lut_;
        std::vector<std::int8_t> comparator_facing_lut_;
        std::vector<std::int8_t> observer_facing_lut_;
        std::vector<std::int8_t> attachment_lut_;
        std::vector<std::int8_t> delay_lut_;
        std::vector<std::int8_t> weighted_power_lut_;
        std::vector<std::int8_t> daylight_power_lut_;
        std::vector<std::uint32_t> state_bits_;
        mutable std::array<std::uint64_t, kCellCacheSize> cache_keys_{};
        mutable std::array<std::int32_t, kCellCacheSize> cache_states_{};
        mutable std::array<std::uint32_t, kCellCacheSize> cache_epochs_{};
        mutable std::uint32_t cell_epoch_ = 1;
    };

} // namespace terila::world
