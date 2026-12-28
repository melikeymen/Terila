#pragma once

// Builders that turn registry variants into the pairing tables the simulation reads, plus
// the complete RedstoneStates bundle and the direction helpers both tables and engine use.

#include "world/redstone/types.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace terila::world {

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

    inline std::string variant_key(
        const std::map<std::string, std::string, std::less<>>& properties);
    inline const char* direction_name(int dir) noexcept;

    // Tripwire string: shape sides, attachment to a hook, arming and press state. Every
    // state is kept by its full property key so a redraw keeps every other flag.
    struct RedstoneTripwire {
        RedstoneSwitch powered;
        RedstoneSwitch attached;
        RedstoneSwitch disarmed;
        std::unordered_map<std::int32_t, int> sides;
        std::unordered_map<std::string, std::int32_t> by_key;

        std::int32_t state_for(bool attached_now, bool disarmed_now, bool powered_now,
            int mask) const {
            std::string key;
            key += "attached=";
            key += attached_now ? "true" : "false";
            key += ";disarmed=";
            key += disarmed_now ? "true" : "false";
            key += ";east=";
            key += (mask & 2) != 0 ? "true" : "false";
            key += ";north=";
            key += (mask & 1) != 0 ? "true" : "false";
            key += ";powered=";
            key += powered_now ? "true" : "false";
            key += ";south=";
            key += (mask & 4) != 0 ? "true" : "false";
            key += ";west=";
            key += (mask & 8) != 0 ? "true" : "false";
            key += ';';
            const auto it = by_key.find(key);
            return it == by_key.end() ? -1 : it->second;
        }
        std::int32_t with_connections(std::int32_t state, int mask) const {
            if (state < 0) {
                return -1;
            }
            return state_for(attached.is_on(state), disarmed.is_on(state),
                powered.is_on(state), mask);
        }
        std::int32_t with_attached(std::int32_t state, bool attached_now) const {
            if (state < 0) {
                return -1;
            }
            const auto it = sides.find(state);
            const int mask = it == sides.end() ? 0 : it->second;
            return state_for(attached_now, disarmed.is_on(state), powered.is_on(state), mask);
        }
        bool connects(std::int32_t state, int dir) const {
            const auto it = sides.find(state);
            if (it == sides.end()) {
                return false;
            }
            switch (dir) {
            case kDirNorth: return (it->second & 1) != 0;
            case kDirEast: return (it->second & 2) != 0;
            case kDirSouth: return (it->second & 4) != 0;
            case kDirWest: return (it->second & 8) != 0;
            default: return false;
            }
        }
    };

    inline RedstoneTripwire build_tripwire(const std::vector<RedstoneVariant>& variants) {
        RedstoneTripwire out;
        out.powered = build_switch(variants, "powered");
        out.attached = build_switch(variants, "attached");
        out.disarmed = build_switch(variants, "disarmed");
        for (const auto& variant : variants) {
            out.by_key[variant_key(variant.properties)] = variant.id;
            int mask = 0;
            if (const auto it = variant.properties.find("north");
                it != variant.properties.end() && it->second == "true") {
                mask |= 1;
            }
            if (const auto it = variant.properties.find("east");
                it != variant.properties.end() && it->second == "true") {
                mask |= 2;
            }
            if (const auto it = variant.properties.find("south");
                it != variant.properties.end() && it->second == "true") {
                mask |= 4;
            }
            if (const auto it = variant.properties.find("west");
                it != variant.properties.end() && it->second == "true") {
                mask |= 8;
            }
            out.sides[variant.id] = mask;
        }
        return out;
    }

    // Tripwire hook: the facing it points along its line, attachment and power. A state is
    // rebuilt from those three properties so the hook keeps its facing when it flips.
    struct RedstoneTripwireHook {
        RedstoneSwitch powered;
        RedstoneSwitch attached;
        std::unordered_map<std::int32_t, int> facing;
        std::unordered_map<std::string, std::int32_t> by_key;

        std::int32_t state_for(int dir, bool attached_now, bool powered_now) const {
            std::string key;
            key += "attached=";
            key += attached_now ? "true" : "false";
            key += ";facing=";
            key += direction_name(dir);
            key += ";powered=";
            key += powered_now ? "true" : "false";
            key += ';';
            const auto it = by_key.find(key);
            return it == by_key.end() ? -1 : it->second;
        }
    };

    inline RedstoneTripwireHook build_tripwire_hook(
        const std::vector<RedstoneVariant>& variants) {
        RedstoneTripwireHook out;
        out.powered = build_switch(variants, "powered");
        out.attached = build_switch(variants, "attached");
        for (const auto& variant : variants) {
            out.by_key[variant_key(variant.properties)] = variant.id;
            if (const auto it = variant.properties.find("facing");
                it != variant.properties.end()) {
                const int dir = direction_of_facing(it->second);
                if (dir >= 0) {
                    out.facing[variant.id] = dir;
                }
            }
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
        RedstoneTripwire tripwire;
        RedstoneTripwireHook tripwire_hook;
        // Copper bulbs flip their light on a rising signal and keep it after the signal
        // falls, so the lit flag and the powered flag live in their own switches.
        RedstoneSwitch bulb_lit;
        RedstoneSwitch bulb_powered;
        // A target block reads a hit location as a power level 0..15.
        RedstonePlateLevels target;
        // Analog readings a comparator takes from a block state alone: composter and
        // cauldron levels, cake bites and a lit copper bulb.
        std::unordered_map<std::int32_t, int> analog;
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
        // Blocks a piston breaks when it pushes into them, such as torches and dust.
        std::unordered_set<std::int32_t> popped;
        // Blocks with a block entity, which a piston may never move.
        std::unordered_set<std::int32_t> block_entity;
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

} // namespace terila::world
