#include <gtest/gtest.h>

#include "world/redstone.hpp"

#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace world = terila::world;

namespace {

    constexpr std::int32_t kAir = 0;
    constexpr std::int32_t kStone = 1;
    constexpr std::int32_t kWireBase = 100;      // dot shape (code 0), power 0..15
    constexpr std::int32_t kTorchOn = 200;
    constexpr std::int32_t kTorchOff = 201;
    constexpr std::int32_t kLeverOn = 300;
    constexpr std::int32_t kLeverOff = 301;
    constexpr std::int32_t kButtonOn = 310;
    constexpr std::int32_t kButtonOff = 311;
    constexpr std::int32_t kWoodButtonOn = 312;
    constexpr std::int32_t kWoodButtonOff = 313;
    constexpr std::int32_t kWallLeverOn = 320;
    constexpr std::int32_t kWallLeverOff = 321;
    constexpr std::int32_t kWallLeverEastOn = 322;
    constexpr std::int32_t kWallLeverEastOff = 323;
    constexpr std::int32_t kRepeaterBase = 500;  // delay 1..4, powered and locked
    constexpr std::int32_t kComparatorBase = 600;
    constexpr std::int32_t kLampOn = 700;
    constexpr std::int32_t kLampOff = 701;
    constexpr std::int32_t kDoorBase = 800;
    constexpr std::int32_t kTrapdoorBase = 900;
    constexpr std::int32_t kGateBase = 920;
    constexpr std::int32_t kRedstoneBlock = 950;
    constexpr std::int32_t kPistonBase = 1000;    // six facings, extended then retracted
    constexpr std::int32_t kStickyBase = 1040;
    constexpr std::int32_t kHeadBase = 1080;      // facing, kind, short
    constexpr std::int32_t kObserverBase = 1140;  // six facings, powered then idle
    constexpr std::int32_t kObsidian = 1200;
    constexpr std::int32_t kWater = 1300;
    constexpr std::int32_t kSlime = 1350;
    constexpr std::int32_t kHoney = 1351;
    constexpr std::int32_t kWireShapeBase = 2000; // code 1..80, 16 powers each
    constexpr std::int32_t kPlateOff = 1500;
    constexpr std::int32_t kPlateOn = 1501;
    constexpr std::int32_t kLightPlateBase = 1520; // power 0..15, gold, cap fifteen
    constexpr std::int32_t kHeavyPlateBase = 1560; // power 0..15, iron, cap a hundred and fifty
    constexpr std::int32_t kNoteBase = 1600;       // note and powered
    constexpr std::int32_t kNoteBassBase = 1700;   // note and powered, bass instrument
    constexpr std::int32_t kDaylightBase = 1800;   // inverted and power
    constexpr std::int32_t kChest = 1400;          // plain container block, analog only
    constexpr std::int32_t kTripwireBase = 4000;  // attached, disarmed, powered and sides
    constexpr std::int32_t kTripwireHookBase = 4200; // facing, attached and powered
    constexpr std::int32_t kTargetBase = 4300;     // power 0..15
    constexpr std::int32_t kBulbBase = 4400;       // powered and lit
    constexpr std::int32_t kComposterBase = 4500;  // level 0..8, analog only

    constexpr std::int32_t wire_id(int code, int power) {
        return code == 0 ? kWireBase + power : kWireShapeBase + code * 16 + power;
    }

    constexpr int wire_code(int east, int north, int south, int west) {
        return ((east * 3 + north) * 3 + south) * 3 + west;
    }

    constexpr int kWireDot = 0;
    constexpr int kWireLineEW = 28;
    constexpr int kWireLineNS = 12;
    constexpr int kWireCross = 40;
    constexpr int kWireCornerSW = 4;
    constexpr int kWireClimbEast = 55;

    world::RedstoneVariant variant(std::int32_t id,
        std::initializer_list<std::pair<std::string, std::string>> properties) {
        world::RedstoneVariant out;
        out.id = id;
        for (const auto& [name, value] : properties) {
            out.properties[name] = value;
        }
        return out;
    }

    std::vector<world::RedstoneVariant> wire_variants() {
        static constexpr const char* kSide[3] = { "none", "side", "up" };
        std::vector<world::RedstoneVariant> out;
        for (int code = 0; code < 81; ++code) {
            int rest = code;
            const int west = rest % 3;
            rest /= 3;
            const int south = rest % 3;
            rest /= 3;
            const int north = rest % 3;
            const int east = rest / 3;
            for (int power = 0; power < 16; ++power) {
                out.push_back(variant(wire_id(code, power), {
                    { "power", std::to_string(power) },
                    { "north", kSide[north] }, { "south", kSide[south] },
                    { "east", kSide[east] }, { "west", kSide[west] } }));
            }
        }
        return out;
    }

    std::vector<world::RedstoneVariant> torch_variants() {
        return { variant(kTorchOn, { { "lit", "true" } }),
            variant(kTorchOff, { { "lit", "false" } }) };
    }

    std::vector<world::RedstoneVariant> plate_variants() {
        return { variant(kPlateOff, { { "powered", "false" } }),
            variant(kPlateOn, { { "powered", "true" } }) };
    }

    std::vector<world::RedstoneVariant> lever_variants() {
        return {
            variant(kLeverOn, { { "face", "floor" }, { "facing", "north" },
                { "powered", "true" } }),
            variant(kLeverOff, { { "face", "floor" }, { "facing", "north" },
                { "powered", "false" } }),
            variant(kWallLeverOn, { { "face", "wall" }, { "facing", "south" },
                { "powered", "true" } }),
            variant(kWallLeverOff, { { "face", "wall" }, { "facing", "south" },
                { "powered", "false" } }),
            variant(kWallLeverEastOn, { { "face", "wall" }, { "facing", "east" },
                { "powered", "true" } }),
            variant(kWallLeverEastOff, { { "face", "wall" }, { "facing", "east" },
                { "powered", "false" } }) };
    }

    std::vector<world::RedstoneVariant> button_variants() {
        return {
            variant(kButtonOn, { { "face", "floor" }, { "facing", "north" },
                { "powered", "true" } }),
            variant(kButtonOff, { { "face", "floor" }, { "facing", "north" },
                { "powered", "false" } }),
            variant(kWoodButtonOn, { { "face", "wall" }, { "facing", "south" },
                { "powered", "true" } }),
            variant(kWoodButtonOff, { { "face", "wall" }, { "facing", "south" },
                { "powered", "false" } }) };
    }

    constexpr std::int32_t repeater_id(int delay, bool powered, bool locked) {
        return kRepeaterBase + (delay - 1) * 4 + (powered ? 0 : 2) + (locked ? 1 : 0);
    }

    constexpr std::int32_t kRepeaterNorthBase = 560;

    constexpr std::int32_t repeater_north_id(int delay, bool powered, bool locked) {
        return kRepeaterNorthBase + (delay - 1) * 4 + (powered ? 0 : 2) + (locked ? 1 : 0);
    }

    std::vector<world::RedstoneVariant> repeater_variants() {
        std::vector<world::RedstoneVariant> out;
        for (int delay = 1; delay <= 4; ++delay) {
            for (int powered = 1; powered >= 0; --powered) {
                for (int locked = 1; locked >= 0; --locked) {
                    for (const std::string facing : { "west", "north" }) {
                        const std::int32_t id = facing == "west"
                            ? repeater_id(delay, powered != 0, locked != 0)
                            : repeater_north_id(delay, powered != 0, locked != 0);
                        out.push_back(variant(id, {
                            { "facing", facing },
                            { "delay", std::to_string(delay) },
                            { "locked", locked != 0 ? "true" : "false" },
                            { "powered", powered != 0 ? "true" : "false" } }));
                    }
                }
            }
        }
        return out;
    }

    constexpr std::int32_t comparator_id(bool subtract, bool powered) {
        return kComparatorBase + (subtract ? 2 : 0) + (powered ? 0 : 1);
    }

    std::vector<world::RedstoneVariant> comparator_variants() {
        return {
            variant(comparator_id(false, true), { { "facing", "west" },
                { "mode", "compare" }, { "powered", "true" } }),
            variant(comparator_id(false, false), { { "facing", "west" },
                { "mode", "compare" }, { "powered", "false" } }),
            variant(comparator_id(true, true), { { "facing", "west" },
                { "mode", "subtract" }, { "powered", "true" } }),
            variant(comparator_id(true, false), { { "facing", "west" },
                { "mode", "subtract" }, { "powered", "false" } }) };
    }

    std::vector<world::RedstoneVariant> lamp_variants() {
        return { variant(kLampOn, { { "lit", "true" } }),
            variant(kLampOff, { { "lit", "false" } }) };
    }

    constexpr std::int32_t door_state(bool upper, bool open, bool powered) {
        return kDoorBase + (upper ? 4 : 0) + (open ? 2 : 0) + (powered ? 1 : 0);
    }

    world::RedstoneVariant door_variant(bool upper, bool open, bool powered) {
        return variant(door_state(upper, open, powered), {
            { "facing", "north" }, { "hinge", "left" },
            { "half", upper ? "upper" : "lower" },
            { "open", open ? "true" : "false" },
            { "powered", powered ? "true" : "false" } });
    }

    std::vector<world::RedstoneVariant> door_variants() {
        std::vector<world::RedstoneVariant> out;
        for (int upper = 1; upper >= 0; --upper) {
            for (int open = 1; open >= 0; --open) {
                for (int powered = 1; powered >= 0; --powered) {
                    out.push_back(door_variant(upper != 0, open != 0, powered != 0));
                }
            }
        }
        return out;
    }

    constexpr std::int32_t trapdoor_state(bool open, bool powered) {
        return kTrapdoorBase + (open ? 2 : 0) + (powered ? 1 : 0);
    }

    world::RedstoneVariant trapdoor_variant(bool open, bool powered) {
        return variant(trapdoor_state(open, powered), {
            { "facing", "north" }, { "half", "bottom" },
            { "waterlogged", "false" },
            { "open", open ? "true" : "false" },
            { "powered", powered ? "true" : "false" } });
    }

    std::vector<world::RedstoneVariant> trapdoor_variants() {
        return { trapdoor_variant(true, true), trapdoor_variant(true, false),
            trapdoor_variant(false, true), trapdoor_variant(false, false) };
    }

    constexpr std::int32_t gate_state(bool open, bool powered) {
        return kGateBase + (open ? 2 : 0) + (powered ? 1 : 0);
    }

    world::RedstoneVariant gate_variant(bool open, bool powered) {
        return variant(gate_state(open, powered), {
            { "facing", "north" }, { "in_wall", "false" },
            { "open", open ? "true" : "false" },
            { "powered", powered ? "true" : "false" } });
    }

    std::vector<world::RedstoneVariant> gate_variants() {
        return { gate_variant(true, true), gate_variant(true, false),
            gate_variant(false, true), gate_variant(false, false) };
    }

    std::int32_t piston_id(bool sticky, int dir, bool extended) {
        return (sticky ? kStickyBase : kPistonBase) + dir * 2 + (extended ? 0 : 1);
    }

    std::int32_t head_id(int dir, bool sticky, bool short_form) {
        return kHeadBase + dir * 4 + (sticky ? 2 : 0) + (short_form ? 1 : 0);
    }

    std::int32_t observer_id(int dir, bool powered) {
        return kObserverBase + dir * 2 + (powered ? 0 : 1);
    }

    std::vector<world::RedstoneVariant> piston_variants(bool sticky) {
        std::vector<world::RedstoneVariant> out;
        for (int dir = 0; dir < 6; ++dir) {
            for (int extended = 1; extended >= 0; --extended) {
                out.push_back(variant(piston_id(sticky, dir, extended != 0), {
                    { "extended", extended != 0 ? "true" : "false" },
                    { "facing", world::direction_name(dir) } }));
            }
        }
        return out;
    }

    std::vector<world::RedstoneVariant> head_variants() {
        std::vector<world::RedstoneVariant> out;
        for (int dir = 0; dir < 6; ++dir) {
            for (int sticky = 1; sticky >= 0; --sticky) {
                for (int short_form = 1; short_form >= 0; --short_form) {
                    out.push_back(variant(head_id(dir, sticky != 0, short_form != 0), {
                        { "facing", world::direction_name(dir) },
                        { "short", short_form != 0 ? "true" : "false" },
                        { "type", sticky != 0 ? "sticky" : "normal" } }));
                }
            }
        }
        return out;
    }

    std::vector<world::RedstoneVariant> observer_variants() {
        std::vector<world::RedstoneVariant> out;
        for (int dir = 0; dir < 6; ++dir) {
            for (int powered = 1; powered >= 0; --powered) {
                out.push_back(variant(observer_id(dir, powered != 0), {
                    { "facing", world::direction_name(dir) },
                    { "powered", powered != 0 ? "true" : "false" } }));
            }
        }
        return out;
    }

    std::int32_t note_id(bool powered, int note) {
        return kNoteBase + note * 2 + (powered ? 0 : 1);
    }

    std::int32_t note_bass_id(bool powered, int note) {
        return kNoteBassBase + note * 2 + (powered ? 0 : 1);
    }

    std::vector<world::RedstoneVariant> note_variants() {
        std::vector<world::RedstoneVariant> out;
        for (int note = 0; note < 25; ++note) {
            for (int powered = 1; powered >= 0; --powered) {
                out.push_back(variant(note_id(powered != 0, note), {
                    { "instrument", "harp" },
                    { "note", std::to_string(note) },
                    { "powered", powered != 0 ? "true" : "false" } }));
                out.push_back(variant(note_bass_id(powered != 0, note), {
                    { "instrument", "bass" },
                    { "note", std::to_string(note) },
                    { "powered", powered != 0 ? "true" : "false" } }));
            }
        }
        return out;
    }

    std::int32_t daylight_id(bool inverted, int power) {
        return kDaylightBase + (inverted ? 16 : 0) + power;
    }

    std::vector<world::RedstoneVariant> daylight_variants() {
        std::vector<world::RedstoneVariant> out;
        for (int inverted = 1; inverted >= 0; --inverted) {
            for (int power = 0; power < 16; ++power) {
                out.push_back(variant(daylight_id(inverted != 0, power), {
                    { "inverted", inverted != 0 ? "true" : "false" },
                    { "power", std::to_string(power) } }));
            }
        }
        return out;
    }

    constexpr std::int32_t tripwire_id(bool attached, bool disarmed, bool powered,
        bool north, bool east, bool south, bool west) {
        return kTripwireBase + (north ? 1 : 0) + (east ? 2 : 0) + (south ? 4 : 0) +
            (west ? 8 : 0) + (attached ? 16 : 0) + (disarmed ? 32 : 0) +
            (powered ? 64 : 0);
    }

    int hook_dir_index(int dir) {
        switch (dir) {
        case world::kDirNorth: return 0;
        case world::kDirSouth: return 1;
        case world::kDirWest: return 2;
        default: return 3;
        }
    }

    constexpr std::int32_t hook_id(int dir, bool attached, bool powered) {
        return kTripwireHookBase + hook_dir_index(dir) * 4 + (attached ? 2 : 0) +
            (powered ? 1 : 0);
    }

    std::vector<world::RedstoneVariant> tripwire_variants() {
        const auto tf = [](int value) { return std::string(value != 0 ? "true" : "false"); };
        std::vector<world::RedstoneVariant> out;
        for (int a = 0; a < 2; ++a) {
            for (int d = 0; d < 2; ++d) {
                for (int p = 0; p < 2; ++p) {
                    for (int n = 0; n < 2; ++n) {
                        for (int e = 0; e < 2; ++e) {
                            for (int s = 0; s < 2; ++s) {
                                for (int w = 0; w < 2; ++w) {
                                    out.push_back(variant(
                                        tripwire_id(a != 0, d != 0, p != 0, n != 0, e != 0,
                                            s != 0, w != 0),
                                        { { "attached", tf(a) }, { "disarmed", tf(d) },
                                            { "powered", tf(p) }, { "north", tf(n) },
                                            { "east", tf(e) }, { "south", tf(s) },
                                            { "west", tf(w) } }));
                                }
                            }
                        }
                    }
                }
            }
        }
        return out;
    }

    std::vector<world::RedstoneVariant> hook_variants() {
        std::vector<world::RedstoneVariant> out;
        for (const int dir : { world::kDirNorth, world::kDirSouth, world::kDirWest,
                 world::kDirEast }) {
            for (int a = 0; a < 2; ++a) {
                for (int p = 0; p < 2; ++p) {
                    out.push_back(variant(hook_id(dir, a != 0, p != 0),
                        { { "attached", a != 0 ? "true" : "false" },
                            { "facing", world::direction_name(dir) },
                            { "powered", p != 0 ? "true" : "false" } }));
                }
            }
        }
        return out;
    }

    std::vector<world::RedstoneVariant> target_variants() {
        std::vector<world::RedstoneVariant> out;
        for (int power = 0; power < 16; ++power) {
            out.push_back(variant(kTargetBase + power,
                { { "power", std::to_string(power) } }));
        }
        return out;
    }

    constexpr std::int32_t bulb_id(bool powered, bool lit) {
        return kBulbBase + (powered ? 2 : 0) + (lit ? 1 : 0);
    }

    std::vector<world::RedstoneVariant> bulb_variants() {
        std::vector<world::RedstoneVariant> out;
        for (int powered = 0; powered < 2; ++powered) {
            for (int lit = 0; lit < 2; ++lit) {
                out.push_back(variant(bulb_id(powered != 0, lit != 0),
                    { { "lit", lit != 0 ? "true" : "false" },
                        { "powered", powered != 0 ? "true" : "false" } }));
            }
        }
        return out;
    }

    world::RedstoneStates build_states() {
        world::RedstoneStates states;
        states.wire = world::build_wire_states(wire_variants());

        const auto torch = torch_variants();
        states.torch = world::build_switch(torch, "lit");

        const auto levers = lever_variants();
        states.lever = world::build_switch(levers, "powered");
        const auto buttons = button_variants();
        states.button = world::build_switch(buttons, "powered");
        states.button_ticks[kWoodButtonOn] = 30;
        states.button_ticks[kWoodButtonOff] = 30;

        const auto repeaters = repeater_variants();
        states.repeater_powered = world::build_switch(repeaters, "powered");
        states.repeater_locked = world::build_switch(repeaters, "locked");
        states.repeater_facing = world::build_facing(repeaters);
        states.repeater_delays = world::build_delays(repeaters);

        const auto comparators = comparator_variants();
        states.comparator_powered = world::build_switch(comparators, "powered");
        states.comparator_mode = world::build_modes(comparators, "compare", "subtract");
        states.comparator_facing = world::build_facing(comparators);

        states.lamp = world::build_switch(lamp_variants(), "lit");
        const auto doors = door_variants();
        states.door = world::build_switch(doors, "open");
        states.door_powered = world::build_switch(doors, "powered");
        states.door_upper = world::build_upper_half(doors);
        const auto trapdoors = trapdoor_variants();
        states.trapdoor = world::build_switch(trapdoors, "open");
        states.trapdoor_powered = world::build_switch(trapdoors, "powered");
        const auto gates = gate_variants();
        states.gate = world::build_switch(gates, "open");
        states.gate_powered = world::build_switch(gates, "powered");
        states.redstone_block = kRedstoneBlock;

        for (const auto& entry : levers) {
            states.attachment[entry.id] = world::kDirDown;
        }
        for (const auto& [id, dir] : world::build_attachment(levers)) {
            states.attachment[id] = dir;
        }
        for (const auto& [id, dir] : world::build_attachment(buttons)) {
            states.attachment[id] = dir;
        }
        for (const auto& [id, dir] : world::build_attachment(torch)) {
            states.attachment[id] = dir;
        }

        const auto fill_placement = [](const std::vector<world::RedstoneVariant>& list,
            std::unordered_map<std::string, std::int32_t>& out) {
            for (const auto& variant : list) {
                out[world::variant_key(variant.properties)] = variant.id;
            }
        };
        const auto observers = observer_variants();
        states.observer_powered = world::build_switch(observers, "powered");
        states.observer_facing = world::build_facing(observers);
        const auto notes = note_variants();
        states.notes = world::build_notes(notes);
        const auto daylight = daylight_variants();
        states.daylight = world::build_daylight(daylight);
        states.tripwire = world::build_tripwire(tripwire_variants());
        states.tripwire_hook = world::build_tripwire_hook(hook_variants());
        states.target = world::build_plate_levels(target_variants());
        const auto bulbs = bulb_variants();
        states.bulb_lit = world::build_switch(bulbs, "lit");
        states.bulb_powered = world::build_switch(bulbs, "powered");
        for (const auto& bulb : bulbs) {
            if (bulb.properties.at("lit") == "true") {
                states.analog[bulb.id] = 15;
            }
        }
        for (int level = 1; level <= 8; ++level) {
            states.analog[kComposterBase + level] = level;
        }

        states.plate = world::build_switch(plate_variants(), "powered");
        std::vector<world::RedstoneVariant> light_plate;
        std::vector<world::RedstoneVariant> heavy_plate;
        for (int power = 0; power < 16; ++power) {
            light_plate.push_back(variant(kLightPlateBase + power,
                { { "power", std::to_string(power) } }));
            heavy_plate.push_back(variant(kHeavyPlateBase + power,
                { { "power", std::to_string(power) } }));
            states.plate_max[kLightPlateBase + power] = 15;
            states.plate_max[kHeavyPlateBase + power] = 150;
        }
        states.weighted_plate.merge(world::build_plate_levels(light_plate));
        states.weighted_plate.merge(world::build_plate_levels(heavy_plate));
        const auto pistons = piston_variants(false);
        const auto sticky_pistons = piston_variants(true);
        states.pistons = world::build_pistons(pistons, sticky_pistons, head_variants());
        states.immovable.insert(kObsidian);
        states.popped.insert(kTorchOn);
        states.popped.insert(kTorchOff);
        states.block_entity.insert(kChest);
        states.solid.insert(kStone);
        states.replaceable.insert(kAir);
        states.replaceable.insert(kWater);
        states.slime.insert(kSlime);
        states.honey.insert(kHoney);

        fill_placement(levers, states.lever_place);
        fill_placement(buttons, states.button_place);
        fill_placement(repeaters, states.repeater_place);
        fill_placement(comparators, states.comparator_place);
        fill_placement(pistons, states.piston_place);
        fill_placement(sticky_pistons, states.piston_place);
        fill_placement(observers, states.observer_place);
        return states;
    }

    struct Sim {
        world::BlockWorld world;
        world::Redstone redstone;
        std::vector<std::pair<world::BlockPos, std::int32_t>> changes;
        std::vector<world::EntityPos> entities;
        struct Note {
            world::BlockPos pos;
            std::string sound;
            float pitch = 0.0f;
        };
        std::vector<Note> notes;
        std::int32_t floor_y = -1;
        struct AnalogCell {
            world::BlockPos pos;
            int signal = 0;
        };
        std::vector<AnalogCell> analog;

        void set_analog(int x, int y, int z, int signal) {
            for (auto& cell : analog) {
                if (cell.pos.x == x && cell.pos.y == y && cell.pos.z == z) {
                    cell.signal = signal;
                    return;
                }
            }
            analog.push_back(AnalogCell{ { x, y, z }, signal });
        }

        Sim() {
            redstone.set_world(&world, kAir, -64, 319);
            redstone.set_states(build_states());
            redstone.set_state_at([this](const world::BlockPos& pos) {
                return generated(pos);
                });
            redstone.set_change_sink([this](const world::BlockPos& pos, std::int32_t state) {
                changes.push_back({ pos, state });
                });
            redstone.set_sound_sink([this](const world::BlockPos& pos,
                const std::string& sound, float pitch) {
                notes.push_back(Note{ pos, sound, pitch });
                });
            redstone.set_analog_source([this](const world::BlockPos& pos, std::int32_t) {
                for (const auto& cell : analog) {
                    if (cell.pos.x == pos.x && cell.pos.y == pos.y &&
                        cell.pos.z == pos.z) {
                        return cell.signal;
                    }
                }
                return 0;
                });
        }

        std::int32_t generated(const world::BlockPos& pos) const {
            return pos.y <= floor_y ? kStone : kAir;
        }

        void set(int x, int y, int z, std::int32_t state) {
            world.set(world::BlockPos{ x, y, z }, state);
        }

        std::int32_t at(int x, int y, int z) const {
            return world.get(world::BlockPos{ x, y, z }, generated({ x, y, z }));
        }

        bool use(int x, int y, int z) {
            return redstone.use(world::BlockPos{ x, y, z });
        }

        void changed(int x, int y, int z) {
            redstone.block_changed(world::BlockPos{ x, y, z });
        }

        void ticks(int count) {
            for (int i = 0; i < count; ++i) {
                redstone.tick(entities);
            }
        }

        void settle(int limit = 400) {
            for (int i = 0; i < limit && redstone.pending() != 0; ++i) {
                redstone.tick(entities);
            }
        }

        static std::int32_t wire(int power) { return kWireBase + power; }
    };

} // namespace

TEST(RedstoneTest, WireCarriesFifteenAndLosesOnePerBlock) {
    Sim sim;
    sim.set(0, 0, 0, kLeverOn);
    for (int x = 1; x <= 5; ++x) {
        sim.set(x, 0, 0, Sim::wire(0));
    }
    sim.changed(0, 0, 0);

    sim.settle();

    EXPECT_EQ(sim.at(1, 0, 0), wire_id(kWireLineEW, 15));
    EXPECT_EQ(sim.at(2, 0, 0), wire_id(kWireLineEW, 14));
    EXPECT_EQ(sim.at(3, 0, 0), wire_id(kWireLineEW, 13));
    EXPECT_EQ(sim.at(5, 0, 0), wire_id(kWireLineEW, 11));
    EXPECT_EQ(sim.redstone.pending(), 0u);
}

TEST(RedstoneTest, TurningTheLeverOffDrainsTheWire) {
    Sim sim;
    sim.set(0, 0, 0, kLeverOff);
    for (int x = 1; x <= 4; ++x) {
        sim.set(x, 0, 0, Sim::wire(0));
    }
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(4, 0, 0), wire_id(kWireLineEW, 0));

    EXPECT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    ASSERT_EQ(sim.at(4, 0, 0), wire_id(kWireLineEW, 12));

    EXPECT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), wire_id(kWireLineEW, 0));
    EXPECT_EQ(sim.at(4, 0, 0), wire_id(kWireLineEW, 0));
    EXPECT_EQ(sim.redstone.pending(), 0u);
}

TEST(RedstoneTest, ABlockOfRedstonePowersTheWireAroundIt) {
    Sim sim;
    sim.set(0, 0, 0, kRedstoneBlock);
    sim.set(1, 0, 0, Sim::wire(0));
    sim.set(2, 0, 0, Sim::wire(0));
    sim.changed(0, 0, 0);

    sim.settle();

    EXPECT_EQ(sim.at(1, 0, 0), wire_id(kWireLineEW, 15));
    EXPECT_EQ(sim.at(2, 0, 0), wire_id(kWireLineEW, 14));
}

TEST(RedstoneTest, ABlockOfRedstoneDrivesALampAndARepeater) {
    Sim lamp;
    lamp.set(0, 0, 0, kRedstoneBlock);
    lamp.set(1, 0, 0, kLampOff);
    lamp.changed(0, 0, 0);
    lamp.settle();
    EXPECT_EQ(lamp.at(1, 0, 0), kLampOn);

    Sim diode;
    // The repeater faces west, so its back input is west and its output is east.
    diode.set(1, 0, 0, kRedstoneBlock);
    diode.set(2, 0, 0, repeater_id(1, false, false));
    diode.set(3, 0, 0, Sim::wire(0));
    diode.set(4, 0, 0, kLampOff);
    diode.changed(2, 0, 0);
    diode.settle();
    EXPECT_EQ(diode.at(2, 0, 0), repeater_id(1, true, false));
    EXPECT_EQ(diode.at(3, 0, 0), wire_id(kWireLineEW, 15));
    EXPECT_EQ(diode.at(4, 0, 0), kLampOn);
}

TEST(RedstoneTest, ABlockOfRedstoneStronglyPowersTheBlockItTouches) {
    Sim sim;
    sim.set(0, 0, 0, kRedstoneBlock);
    // The solid block beside the redstone block carries the signal onward: dust on
    // top of it and a lamp touching it both read full power, like the game does.
    sim.set(1, 0, 0, kStone);
    sim.set(1, 1, 0, Sim::wire(0));
    sim.set(2, 0, 0, kLampOff);
    sim.changed(0, 0, 0);

    sim.settle();

    EXPECT_EQ(sim.at(1, 1, 0), Sim::wire(15));
    EXPECT_EQ(sim.at(2, 0, 0), kLampOn);
}

TEST(RedstoneTest, ALeverLightsALampAndReleasesIt) {
    Sim sim;
    sim.set(0, 0, 0, kLeverOff);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), kLampOff);

    EXPECT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);

    EXPECT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), kLampOff);
}

TEST(RedstoneTest, ATorchInvertsTheBlockItRestsOn) {
    Sim sim;
    // A stone block with a wall lever on its side and a torch on top.
    sim.set(0, 0, 0, kStone);
    sim.set(0, 0, 1, kWallLeverOff);
    sim.set(0, 1, 0, kTorchOn);
    sim.set(1, 1, 0, kLampOff);
    sim.changed(0, 0, 1);
    sim.changed(0, 1, 0);
    sim.settle();
    EXPECT_EQ(sim.at(0, 1, 0), kTorchOn);
    EXPECT_EQ(sim.at(1, 1, 0), kLampOn);

    EXPECT_TRUE(sim.use(0, 0, 1));
    // The torch answers the powered block two ticks later, never after one.
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 1, 0), kTorchOn);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 1, 0), kTorchOff);
    sim.settle();
    EXPECT_EQ(sim.at(1, 1, 0), kLampOff);

    EXPECT_TRUE(sim.use(0, 0, 1));
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 1, 0), kTorchOff);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 1, 0), kTorchOn);
    sim.settle();
    EXPECT_EQ(sim.at(1, 1, 0), kLampOn);
}

TEST(RedstoneTest, ATorchBurnsOutAfterEightFastTogglesAndRelightsLater) {
    Sim sim;
    sim.set(0, 0, 0, kStone);
    sim.set(0, 1, 0, kTorchOn);
    sim.set(1, 0, 0, kWallLeverEastOff);
    sim.changed(1, 0, 0);
    sim.settle();
    ASSERT_EQ(sim.at(0, 1, 0), kTorchOn);

    for (int cycle = 0; cycle < 8; ++cycle) {
        EXPECT_TRUE(sim.use(1, 0, 0));
        sim.ticks(2);
        EXPECT_EQ(sim.at(0, 1, 0), kTorchOff);
        if (cycle < 7) {
            EXPECT_TRUE(sim.use(1, 0, 0));
            sim.ticks(2);
            EXPECT_EQ(sim.at(0, 1, 0), kTorchOn);
        }
    }

    // The eighth flip burns the torch out: releasing the lever no longer relights it
    // until the longer burnout wait passes.
    EXPECT_TRUE(sim.use(1, 0, 0));
    sim.ticks(2);
    EXPECT_EQ(sim.at(0, 1, 0), kTorchOff);
    sim.ticks(157);
    EXPECT_EQ(sim.at(0, 1, 0), kTorchOff);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 1, 0), kTorchOn);
    EXPECT_EQ(sim.redstone.pending(), 0u);
}

TEST(RedstoneTest, ATorchBehindARepeaterKeepsTheGamesTwoTicks) {
    Sim sim;
    // A repeater drives the block the torch rests on, so the torch hears the change in
    // the same tick the repeater writes. It still waits two ticks from that write.
    // The lever sits behind the repeater (west), the stone in front of it (east).
    sim.set(1, 0, 0, kLeverOff);
    sim.set(2, 0, 0, repeater_id(1, false, false));
    sim.set(3, 0, 0, kStone);
    sim.set(3, 1, 0, kTorchOn);
    sim.changed(2, 0, 0);
    sim.settle();
    ASSERT_EQ(sim.at(3, 1, 0), kTorchOn);

    EXPECT_TRUE(sim.use(1, 0, 0));
    sim.ticks(3);
    EXPECT_EQ(sim.at(2, 0, 0), repeater_id(1, true, false));
    EXPECT_EQ(sim.at(3, 1, 0), kTorchOn);
    sim.ticks(1);
    EXPECT_EQ(sim.at(3, 1, 0), kTorchOn);
    sim.ticks(1);
    EXPECT_EQ(sim.at(3, 1, 0), kTorchOff);
}

TEST(RedstoneTest, ARepeaterDelaysTheSignalByTwoTicksPerStep) {
    Sim sim;
    // Repeater faces west, so the lever sits behind it (west) and the lamp in front
    // (east).
    sim.set(1, 0, 0, kLeverOff);
    sim.set(2, 0, 0, repeater_id(1, false, false));
    sim.set(3, 0, 0, Sim::wire(0));
    sim.set(4, 0, 0, kLampOff);
    sim.changed(2, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(4, 0, 0), kLampOff);

    EXPECT_TRUE(sim.use(1, 0, 0));
    sim.ticks(1);
    EXPECT_EQ(sim.at(2, 0, 0), repeater_id(1, false, false));
    sim.ticks(2);
    EXPECT_EQ(sim.at(2, 0, 0), repeater_id(1, true, false));
    sim.settle();
    EXPECT_EQ(sim.at(3, 0, 0), wire_id(kWireLineEW, 15));
    EXPECT_EQ(sim.at(4, 0, 0), kLampOn);
}

TEST(RedstoneTest, APlacedComponentFacesThePlayer) {
    Sim sim;
    // Looking south, a repeater points north and a lever on the floor faces north too.
    EXPECT_EQ(sim.redstone.placed_state(repeater_id(1, false, false), world::kDirUp, 0.0f),
        repeater_north_id(1, false, false));
    EXPECT_EQ(sim.redstone.placed_state(kLeverOff, world::kDirUp, 0.0f), kLeverOff);
    // A lever clicked on the east face hangs on that wall and points east.
    EXPECT_EQ(sim.redstone.placed_state(kLeverOff, world::kDirEast, 0.0f),
        kWallLeverEastOff);
    // A fresh dust starts as a cross with four sides.
    EXPECT_EQ(sim.redstone.placed_state(wire_id(kWireDot, 0), world::kDirUp, 0.0f),
        wire_id(kWireCross, 0));
}

TEST(RedstoneTest, ClickingARepeaterWalksItsDelay) {
    Sim sim;
    sim.set(2, 0, 0, repeater_id(4, false, false));
    EXPECT_TRUE(sim.use(2, 0, 0));
    EXPECT_EQ(sim.at(2, 0, 0), repeater_id(1, false, false));
}

TEST(RedstoneTest, AComparatorComparesAndSubtractsItsSides) {
    Sim sim;
    // The comparator faces west: back input is the lever to the west, output is the wire
    // to the east, and the side input is a short wire run from the south that arrives one
    // level weaker.
    sim.set(1, 0, 0, kLeverOn);
    sim.set(2, 0, 0, comparator_id(false, false));
    sim.set(3, 0, 0, Sim::wire(0));
    sim.set(2, 0, 3, kLeverOn);
    sim.set(2, 0, 2, Sim::wire(0));
    sim.set(2, 0, 1, Sim::wire(0));
    sim.changed(2, 0, 0);
    sim.changed(2, 0, 3);

    sim.settle();
    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(false, true));
    EXPECT_EQ(sim.at(3, 0, 0), wire_id(kWireLineEW, 15));

    EXPECT_TRUE(sim.use(2, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(true, true));
    // Fifteen minus the fourteen the side carries leaves one.
    EXPECT_EQ(sim.at(3, 0, 0), wire_id(kWireLineEW, 1));
}

TEST(RedstoneTest, AButtonReleasesAfterTwentyTicks) {
    Sim sim;
    sim.set(0, 0, 0, kButtonOff);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), kLampOff);

    EXPECT_EQ(sim.redstone.states().button.turned_on(kButtonOff), kButtonOn);
    EXPECT_TRUE(sim.use(0, 0, 0));
    EXPECT_EQ(sim.at(0, 0, 0), kButtonOn);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), kButtonOn);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);

    sim.ticks(18);
    EXPECT_EQ(sim.at(0, 0, 0), kButtonOn);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), kButtonOff);
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), kLampOff);
}

TEST(RedstoneTest, AWoodenButtonHoldsItsSignalThirtyTicks) {
    Sim sim;
    sim.set(0, 0, 0, kWoodButtonOff);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), kLampOff);

    EXPECT_EQ(sim.redstone.states().button.turned_on(kWoodButtonOff), kWoodButtonOn);
    EXPECT_TRUE(sim.use(0, 0, 0));
    EXPECT_EQ(sim.at(0, 0, 0), kWoodButtonOn);

    // A stone button would have let go by now, a wooden one holds nine ticks more.
    sim.ticks(20);
    EXPECT_EQ(sim.at(0, 0, 0), kWoodButtonOn);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);
    sim.ticks(9);
    EXPECT_EQ(sim.at(0, 0, 0), kWoodButtonOn);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), kWoodButtonOff);
}

TEST(RedstoneTest, APoweredRepeaterLocksItsNeighbour) {
    Sim sim;
    // The locked repeater faces west, so its sides are north and south. The locking
    // repeater sits to its north, faces north and outputs south into that side.
    sim.set(2, 0, -2, kLeverOn);
    sim.set(2, 0, -1, repeater_north_id(1, true, false));
    sim.set(2, 0, 0, repeater_id(1, false, false));
    sim.changed(2, 0, 0);
    sim.settle();

    const auto locked = sim.redstone.states().repeater_locked;
    EXPECT_TRUE(locked.is_on(sim.at(2, 0, 0)));
}

TEST(RedstoneTest, PowerOpensBothHalvesOfADoor) {
    Sim sim;
    sim.set(0, 0, 0, door_state(false, false, false));
    sim.set(0, 1, 0, door_state(true, false, false));
    sim.set(1, 0, 0, kLeverOff);
    sim.changed(0, 0, 0);
    sim.changed(1, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), door_state(false, false, false));

    EXPECT_TRUE(sim.use(1, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), door_state(false, true, true));
    EXPECT_EQ(sim.at(0, 1, 0), door_state(true, true, true));
}

TEST(RedstoneTest, PowerOpensTrapdoorsAndFenceGates) {
    Sim sim;
    sim.set(0, 0, 0, trapdoor_state(false, false));
    sim.set(0, 0, 2, gate_state(false, false));
    sim.set(1, 0, 0, kLeverOff);
    sim.set(0, 0, 3, kLeverOff);
    sim.changed(0, 0, 0);
    sim.changed(0, 0, 2);
    sim.settle();

    EXPECT_TRUE(sim.use(1, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), trapdoor_state(true, true));

    EXPECT_TRUE(sim.use(0, 0, 3));
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 2), gate_state(true, true));
}

namespace {

    // A piston lying on its side, pointing east, with a lever on the block above it.
    void place_piston(Sim& sim, bool sticky, const char* face = "east") {
        const int dir = world::direction_of_facing(face);
        sim.set(0, 0, 0, piston_id(sticky, dir, false));
        sim.set(0, 1, 0, kLeverOff);
        sim.changed(0, 1, 0);
    }

} // namespace

TEST(RedstoneTest, APistonPushesItsRunAndPutsItsHeadInFront) {
    Sim sim;
    place_piston(sim, false);
    sim.set(1, 0, 0, kStone);
    sim.set(2, 0, 0, kStone);
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), piston_id(false, world::kDirEast, false));

    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();

    EXPECT_EQ(sim.at(0, 0, 0), piston_id(false, world::kDirEast, true));
    EXPECT_EQ(sim.at(1, 0, 0), head_id(world::kDirEast, false, false));
    EXPECT_EQ(sim.at(2, 0, 0), kStone);
    EXPECT_EQ(sim.at(3, 0, 0), kStone);
    EXPECT_EQ(sim.at(4, 0, 0), kAir);
}

TEST(RedstoneTest, AStickyPistonPullsOneBlockBack) {
    Sim sim;
    sim.set(0, 0, 0, piston_id(true, world::kDirEast, true));
    sim.set(1, 0, 0, head_id(world::kDirEast, true, false));
    sim.set(2, 0, 0, kStone);
    sim.set(0, 1, 0, kLeverOn);
    sim.changed(0, 1, 0);
    sim.settle();
    EXPECT_EQ(sim.at(2, 0, 0), kStone);

    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();

    EXPECT_EQ(sim.at(0, 0, 0), piston_id(true, world::kDirEast, false));
    EXPECT_EQ(sim.at(1, 0, 0), kStone);
    EXPECT_EQ(sim.at(2, 0, 0), kAir);
}

TEST(RedstoneTest, AStickyPistonPullsASlimeBlockAndWhatItHolds) {
    Sim sim;
    sim.set(0, 5, 0, piston_id(true, world::kDirEast, true));
    sim.set(1, 5, 0, head_id(world::kDirEast, true, false));
    sim.set(2, 5, 0, kSlime);
    sim.set(3, 5, 0, kSlime);
    sim.set(3, 6, 0, kStone);
    sim.set(0, 6, 0, kLeverOn);
    sim.changed(0, 6, 0);
    sim.settle();

    EXPECT_TRUE(sim.use(0, 6, 0));
    sim.settle();

    EXPECT_EQ(sim.at(0, 5, 0), piston_id(true, world::kDirEast, false));
    EXPECT_EQ(sim.at(1, 5, 0), kSlime);
    EXPECT_EQ(sim.at(2, 5, 0), kSlime);
    EXPECT_EQ(sim.at(2, 6, 0), kStone);
    EXPECT_EQ(sim.at(3, 5, 0), kAir);
    EXPECT_EQ(sim.at(3, 6, 0), kAir);
}

TEST(RedstoneTest, APistonPushesASlimeBlockAndWhatItHolds) {
    Sim sim;
    sim.set(0, 5, 0, piston_id(false, world::kDirEast, false));
    sim.set(1, 5, 0, kSlime);
    sim.set(1, 5, 1, kStone);
    sim.set(0, 6, 0, kLeverOff);
    sim.changed(0, 6, 0);
    sim.settle();

    EXPECT_TRUE(sim.use(0, 6, 0));
    sim.settle();

    EXPECT_EQ(sim.at(1, 5, 0), head_id(world::kDirEast, false, false));
    EXPECT_EQ(sim.at(2, 5, 0), kSlime);
    EXPECT_EQ(sim.at(2, 5, 1), kStone);
    EXPECT_EQ(sim.at(1, 5, 1), kAir);
}

TEST(RedstoneTest, AHoneyBlockDoesNotHoldASlimeBlock) {
    Sim sim;
    sim.set(0, 5, 0, piston_id(false, world::kDirEast, false));
    sim.set(1, 5, 0, kSlime);
    sim.set(1, 5, 1, kHoney);
    sim.set(0, 6, 0, kLeverOff);
    sim.changed(0, 6, 0);
    sim.settle();

    EXPECT_TRUE(sim.use(0, 6, 0));
    sim.settle();

    EXPECT_EQ(sim.at(2, 5, 0), kSlime);
    EXPECT_EQ(sim.at(1, 5, 1), kHoney);
}

TEST(RedstoneTest, AStickyPistonWillNotPullASlimeBlockOffTheGround) {
    Sim sim;
    sim.set(0, 0, 0, piston_id(true, world::kDirEast, true));
    sim.set(1, 0, 0, head_id(world::kDirEast, true, false));
    sim.set(2, 0, 0, kSlime);
    sim.set(0, 1, 0, kLeverOn);
    sim.changed(0, 1, 0);
    sim.settle();

    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();

    EXPECT_EQ(sim.at(0, 0, 0), piston_id(true, world::kDirEast, false));
    EXPECT_EQ(sim.at(1, 0, 0), kAir);
    EXPECT_EQ(sim.at(2, 0, 0), kSlime);
}

TEST(RedstoneTest, APistonRefusesThirteenBlocks) {
    Sim sim;
    place_piston(sim, false);
    for (int x = 1; x <= 13; ++x) {
        sim.set(x, 0, 0, kStone);
    }
    sim.settle();

    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();

    EXPECT_EQ(sim.at(0, 0, 0), piston_id(false, world::kDirEast, false));
    EXPECT_EQ(sim.at(1, 0, 0), kStone);
    EXPECT_EQ(sim.at(13, 0, 0), kStone);
    EXPECT_EQ(sim.at(14, 0, 0), kAir);
}

TEST(RedstoneTest, APistonWillNotMoveAnObsidianBlock) {
    Sim sim;
    place_piston(sim, false);
    sim.set(1, 0, 0, kObsidian);
    sim.set(2, 0, 0, kStone);
    sim.settle();

    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();

    EXPECT_EQ(sim.at(0, 0, 0), piston_id(false, world::kDirEast, false));
    EXPECT_EQ(sim.at(1, 0, 0), kObsidian);
    EXPECT_EQ(sim.at(2, 0, 0), kStone);
}

TEST(RedstoneTest, APistonPushesItsRunIntoWater) {
    Sim sim;
    place_piston(sim, false);
    sim.set(1, 0, 0, kStone);
    sim.set(2, 0, 0, kWater);
    sim.settle();

    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();

    EXPECT_EQ(sim.at(1, 0, 0), head_id(world::kDirEast, false, false));
    EXPECT_EQ(sim.at(2, 0, 0), kStone);
}

TEST(RedstoneTest, AnObserverPulsesOnAChangeAndPowersItsBack) {
    Sim sim;
    // It faces east, so the cell it watches is (1,0,0) and the wire sits behind it.
    sim.set(0, 0, 0, observer_id(world::kDirEast, false));
    sim.set(-1, 0, 0, Sim::wire(0));
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(-1, 0, 0), wire_id(kWireLineEW, 0));

    sim.set(1, 0, 0, kStone);
    sim.changed(1, 0, 0);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), observer_id(world::kDirEast, true));
    EXPECT_EQ(sim.at(-1, 0, 0), wire_id(kWireLineEW, 15));

    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), observer_id(world::kDirEast, true));
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), observer_id(world::kDirEast, false));
    sim.settle();
    EXPECT_EQ(sim.at(-1, 0, 0), wire_id(kWireLineEW, 0));
}

TEST(RedstoneTest, AnObserverPulsesOnAChangeInTheSameTickItArrived) {
    Sim sim;
    // A block placed in the same tick as the observer is still a change: the observer looks
    // at the cell it faces when it arrives, not when it is first evaluated.
    sim.set(0, 0, 0, observer_id(world::kDirEast, false));
    sim.set(-1, 0, 0, Sim::wire(0));
    sim.changed(0, 0, 0);
    sim.set(1, 0, 0, kStone);
    sim.changed(1, 0, 0);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), observer_id(world::kDirEast, true));
    EXPECT_EQ(sim.at(-1, 0, 0), wire_id(kWireLineEW, 15));
}

TEST(RedstoneTest, AnObserverStronglyPowersTheBlockBehindIt) {
    Sim sim;
    // It faces east, so it watches (1,0,0) and answers out of its back. The stone behind it
    // carries the pulse to the lamp touching it and to the dust standing on it.
    sim.set(0, 0, 0, observer_id(world::kDirEast, false));
    sim.set(-1, 0, 0, kStone);
    sim.set(-1, 1, 0, Sim::wire(0));
    sim.set(-2, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(-2, 0, 0), kLampOff);
    EXPECT_EQ(sim.at(-1, 1, 0), Sim::wire(0));

    sim.set(1, 0, 0, kStone);
    sim.changed(1, 0, 0);
    sim.ticks(1);
    ASSERT_EQ(sim.at(0, 0, 0), observer_id(world::kDirEast, true));
    EXPECT_EQ(sim.at(-2, 0, 0), kLampOn);
    EXPECT_EQ(sim.at(-1, 1, 0), Sim::wire(15));

    // The pulse ends two ticks later and the lamp keeps its four tick hold.
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), observer_id(world::kDirEast, false));
    EXPECT_EQ(sim.at(-2, 0, 0), kLampOff);
    EXPECT_EQ(sim.at(-1, 1, 0), Sim::wire(0));
    EXPECT_EQ(sim.redstone.pending(), 0u);
}

TEST(RedstoneTest, AnObserverFacesTheWayThePlayerLooks) {
    Sim sim;
    // Looking south it watches the cell south of it, and a steep look picks a vertical face.
    EXPECT_EQ(sim.redstone.placed_state(observer_id(world::kDirNorth, false),
                  world::kDirUp, 0.0f, 0.0f),
        observer_id(world::kDirSouth, false));
    EXPECT_EQ(sim.redstone.placed_state(observer_id(world::kDirNorth, false),
                  world::kDirUp, 90.0f, 0.0f),
        observer_id(world::kDirWest, false));
    EXPECT_EQ(sim.redstone.placed_state(observer_id(world::kDirNorth, false),
                  world::kDirUp, 0.0f, 90.0f),
        observer_id(world::kDirDown, false));
    EXPECT_EQ(sim.redstone.placed_state(observer_id(world::kDirNorth, false),
                  world::kDirUp, 0.0f, -90.0f),
        observer_id(world::kDirUp, false));
}

TEST(RedstoneTest, APressurePlateLightsALampWhileSomethingStandsOnIt) {
    Sim sim;
    sim.set(0, 0, 0, kPlateOff);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), kLampOff);

    sim.entities.push_back({ 0.5, 0.0, 0.5 });
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), kPlateOn);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);

    // The plate holds its signal for its twenty ticks after the load leaves.
    sim.entities.clear();
    sim.ticks(19);
    EXPECT_EQ(sim.at(0, 0, 0), kPlateOn);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), kPlateOff);
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), kLampOff);
}

TEST(RedstoneTest, AWeightedPlateCountsItsLoad) {
    Sim sim;
    sim.set(0, 0, 0, kLightPlateBase + 0);
    sim.set(0, 2, 0, kHeavyPlateBase + 0);
    sim.changed(0, 0, 0);
    sim.changed(0, 2, 0);
    sim.settle();

    // Three bodies read three on gold and one on iron, which holds ten to a step.
    for (int i = 0; i < 3; ++i) {
        sim.entities.push_back({ 0.5 + 0.1 * i, 0.0, 0.5 });
        sim.entities.push_back({ 0.5 + 0.1 * i, 2.0, 0.5 });
    }
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), kLightPlateBase + 3);
    EXPECT_EQ(sim.at(0, 2, 0), kHeavyPlateBase + 1);
}

TEST(RedstoneTest, APressurePlatePowersTheBlockUnderIt) {
    Sim sim;
    sim.set(0, 1, 0, kPlateOff);
    sim.set(0, 0, 0, kStone);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 1, 0);
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), kLampOff);

    sim.entities.push_back({ 0.5, 1.0, 0.5 });
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 1, 0), kPlateOn);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);
}

TEST(RedstoneTest, ALampGoesDarkFourTicksAfterThePowerLeaves) {
    Sim sim;
    sim.set(0, 0, 0, kLeverOff);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();

    EXPECT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);

    EXPECT_TRUE(sim.use(0, 0, 0));
    sim.ticks(3);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);
    sim.ticks(1);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOff);
}

TEST(RedstoneTest, ALampRestartsItsFourTickHoldWhenPowerReturns) {
    // Vanilla schedules a tick four game ticks out and re-checks the signal when it
    // fires, so a lamp that is powered again inside the window stays lit and a later
    // power loss starts a fresh four tick hold.
    Sim sim;
    sim.set(0, 0, 0, kLeverOff);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();

    ASSERT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    ASSERT_EQ(sim.at(1, 0, 0), kLampOn);

    // Power leaves, returns two ticks later and leaves again: the lamp stays lit
    // through the first window and the second loss gets its own four ticks.
    ASSERT_TRUE(sim.use(0, 0, 0));
    sim.ticks(2);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);
    ASSERT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);

    ASSERT_TRUE(sim.use(0, 0, 0));
    sim.ticks(3);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);
    sim.ticks(1);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOff);
}

TEST(RedstoneTest, DustDoesNotJoinAPlainBlock) {
    Sim sim;
    sim.set(0, 5, 0, kWireBase + 0);
    sim.set(1, 5, 0, kStone);
    sim.changed(1, 5, 0);
    sim.settle();

    EXPECT_EQ(sim.at(0, 5, 0), kWireBase + 0);
}

TEST(RedstoneTest, DustJoinsALeverBesideIt) {
    Sim sim;
    sim.set(0, 5, 0, kWireBase + 0);
    sim.set(1, 5, 0, kLeverOn);
    sim.changed(1, 5, 0);
    sim.settle();

    EXPECT_EQ(sim.at(0, 5, 0), wire_id(kWireLineEW, 15));
}

TEST(RedstoneTest, DustClimbsTheSideOfABlockWithAWireOnTop) {
    Sim sim;
    sim.set(0, 5, 0, kWireBase + 0);
    sim.set(1, 5, 0, kStone);
    sim.set(1, 6, 0, kWireBase + 0);
    sim.changed(1, 6, 0);
    sim.changed(1, 5, 0);
    sim.settle();

    EXPECT_EQ(sim.at(0, 5, 0), wire_id(kWireClimbEast, 0));
}

TEST(RedstoneTest, APoweredBlockLightsTheLampBesideIt) {
    Sim sim;
    // The torch under the stone block strongly powers it, and the lamp touching the
    // block reads that power even though no source touches the lamp.
    sim.set(0, -1, 0, kTorchOn);
    sim.set(0, 0, 0, kStone);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();

    EXPECT_EQ(sim.at(0, 0, 0), kStone);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);
    EXPECT_EQ(sim.redstone.pending(), 0u);
}

TEST(RedstoneTest, APoweredBlockTopsTheDustBesideIt) {
    Sim sim;
    sim.set(0, -1, 0, kTorchOn);
    sim.set(0, 0, 0, kStone);
    sim.set(1, 0, 0, Sim::wire(0));
    sim.set(2, 0, 0, Sim::wire(0));
    sim.changed(1, 0, 0);
    sim.settle();

    EXPECT_EQ(sim.at(1, 0, 0), wire_id(kWireLineEW, 15));
    EXPECT_EQ(sim.at(2, 0, 0), wire_id(kWireLineEW, 14));
}

TEST(RedstoneTest, DustIntoABlockDoesNotPowerTheDustBesideIt) {
    Sim sim;
    // A wire that runs into a block only powers that block weakly, which is not enough
    // to feed another wire on the far side - the game's own distinction.
    sim.set(0, 0, 0, kLeverOn);
    sim.set(1, 0, 0, Sim::wire(0));
    sim.set(2, 0, 0, kStone);
    sim.set(3, 0, 0, Sim::wire(0));
    sim.changed(0, 0, 0);
    sim.settle();
    ASSERT_EQ(sim.at(1, 0, 0), wire_id(kWireLineEW, 15));

    EXPECT_EQ(sim.at(3, 0, 0), Sim::wire(0));

    EXPECT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), wire_id(kWireLineEW, 0));
    EXPECT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), wire_id(kWireLineEW, 15));
    EXPECT_EQ(sim.at(3, 0, 0), Sim::wire(0));
}

TEST(RedstoneTest, ANoteBlockPlaysWhenPoweredAndCyclesOnAClick) {
    Sim sim;
    sim.set(0, 0, 0, note_id(false, 0));
    sim.set(1, 0, 0, kLeverOff);
    sim.changed(1, 0, 0);
    sim.settle();
    EXPECT_TRUE(sim.notes.empty());

    EXPECT_TRUE(sim.use(1, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), note_id(true, 0));
    ASSERT_EQ(sim.notes.size(), 1u);
    EXPECT_EQ(sim.notes[0].sound, "minecraft:block.note_block.harp");
    EXPECT_NEAR(sim.notes[0].pitch, 0.5f, 0.0001f);

    EXPECT_TRUE(sim.use(0, 0, 0));
    ASSERT_EQ(sim.notes.size(), 2u);
    EXPECT_EQ(sim.at(0, 0, 0), note_id(true, 1));
    EXPECT_NEAR(sim.notes[1].pitch, 0.529732f, 0.0001f);

    EXPECT_TRUE(sim.use(1, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), note_id(false, 1));
    EXPECT_EQ(sim.notes.size(), 2u);
}

TEST(RedstoneTest, ANoteBlockKeepsItsInstrument) {
    Sim sim;
    sim.set(0, 0, 0, note_bass_id(false, 12));
    sim.set(1, 0, 0, kLeverOff);
    sim.changed(1, 0, 0);
    sim.settle();

    EXPECT_TRUE(sim.use(1, 0, 0));
    sim.settle();
    ASSERT_EQ(sim.notes.size(), 1u);
    EXPECT_EQ(sim.notes[0].sound, "minecraft:block.note_block.bass");
    EXPECT_NEAR(sim.notes[0].pitch, 1.0f, 0.0001f);
    EXPECT_EQ(sim.at(0, 0, 0), note_bass_id(true, 12));
}

TEST(RedstoneTest, ADaylightDetectorFollowsTheSun) {
    Sim sim;
    sim.set(0, 0, 0, daylight_id(false, 0));
    sim.changed(0, 0, 0);
    sim.redstone.set_time_of_day(6000);
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), daylight_id(false, 15));

    sim.redstone.set_time_of_day(18000);
    sim.ticks(20);
    EXPECT_EQ(sim.at(0, 0, 0), daylight_id(false, 0));

    sim.redstone.set_time_of_day(12000);
    sim.ticks(20);
    EXPECT_EQ(sim.at(0, 0, 0), daylight_id(false, 0));
}

TEST(RedstoneTest, ADaylightDetectorInvertsAndPowersItsNeighbours) {
    Sim sim;
    sim.set(0, 0, 0, daylight_id(false, 0));
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.redstone.set_time_of_day(18000);
    sim.ticks(20);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOff);

    EXPECT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    sim.ticks(20);
    EXPECT_EQ(sim.at(0, 0, 0), daylight_id(true, 15));
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);

    // At noon the inverted detector reads zero, until a solid block overhead hides
    // the sky and the night mode gives its full signal instead.
    sim.redstone.set_time_of_day(6000);
    sim.ticks(20);
    EXPECT_EQ(sim.at(0, 0, 0), daylight_id(true, 0));
    sim.settle();

    sim.set(0, 3, 0, kStone);
    sim.changed(0, 3, 0);
    sim.ticks(20);
    EXPECT_EQ(sim.at(0, 0, 0), daylight_id(true, 15));
}

TEST(RedstoneTest, ADaylightDetectorDrivesDustAndARepeater) {
    Sim dust;
    // The detector sits east of the dust, so the dust draws its east side.
    dust.set(1, 0, 0, daylight_id(false, 0));
    dust.set(0, 0, 0, Sim::wire(0));
    dust.changed(1, 0, 0);
    dust.redstone.set_time_of_day(6000);
    dust.settle();
    EXPECT_EQ(dust.at(1, 0, 0), daylight_id(false, 15));
    EXPECT_EQ(dust.at(0, 0, 0), wire_id(kWireLineEW, 15));

    Sim diode;
    // A repeater facing west reads the cell behind it to the west, where the detector
    // stands, and sends its signal out to the east.
    diode.set(-1, 0, 0, daylight_id(false, 0));
    diode.set(0, 0, 0, repeater_id(1, false, false));
    diode.changed(-1, 0, 0);
    diode.changed(0, 0, 0);
    diode.redstone.set_time_of_day(6000);
    diode.settle();
    EXPECT_EQ(diode.at(0, 0, 0), repeater_id(1, true, false));
}

TEST(RedstoneTest, AComponentPlacedBeforeTheFirstTickIsSeenOnThatTick) {
    Sim sim;
    sim.set(0, 0, 0, kLeverOff);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    EXPECT_TRUE(sim.use(0, 0, 0));
    sim.ticks(1);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);
}

TEST(RedstoneTest, DustTurnsCornersAndLinesFromItsNeighbours) {
    Sim sim;
    // Three dusts in an L: (0,0,0) - (1,0,0) - (1,0,1).
    sim.set(0, 0, 0, Sim::wire(0));
    sim.set(1, 0, 0, Sim::wire(0));
    sim.set(1, 0, 1, Sim::wire(0));
    sim.changed(1, 0, 0);
    sim.settle();

    // The corner joins west and south; the two ends become straight lines.
    EXPECT_EQ(sim.at(1, 0, 0), wire_id(kWireCornerSW, 0));
    EXPECT_EQ(sim.at(0, 0, 0), wire_id(kWireLineEW, 0));
    EXPECT_EQ(sim.at(1, 0, 1), wire_id(kWireLineNS, 0));
}

TEST(RedstoneTest, RemovingTheNeighbourTurnsADustIntoACross) {
    Sim sim;
    sim.set(1, 0, 0, Sim::wire(0));
    sim.set(2, 0, 0, Sim::wire(0));
    sim.changed(1, 0, 0);
    sim.settle();
    ASSERT_EQ(sim.at(1, 0, 0), wire_id(kWireLineEW, 0));

    sim.set(2, 0, 0, kAir);
    sim.changed(2, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), wire_id(kWireCross, 0));
}

TEST(RedstoneTest, DustOnlyConnectsAtTheObserversBack) {
    Sim sim;
    // The observer faces east and watches (1,0,0). Its back is west, where it emits.
    sim.set(0, 0, 0, observer_id(world::kDirEast, false));
    sim.set(-1, 0, 0, Sim::wire(0));
    sim.set(1, 0, 0, Sim::wire(0));
    sim.changed(0, 0, 0);
    sim.settle();

    // The dust behind it joins the observer and becomes a line; the dust in front of
    // it joins nothing and stays a dot.
    EXPECT_EQ(sim.at(-1, 0, 0), wire_id(kWireLineEW, 0));
    EXPECT_EQ(sim.at(1, 0, 0), wire_id(kWireDot, 0));

    // A change in the watched cell pulses the observer out of its back.
    sim.set(1, 0, 0, kStone);
    sim.changed(1, 0, 0);
    sim.ticks(1);
    EXPECT_EQ(sim.at(-1, 0, 0), wire_id(kWireLineEW, 15));
}

TEST(RedstoneTest, DustDoesNotFeedDustDirectlyAboveOrBelow) {
    Sim sim;
    sim.set(-1, 0, 0, kLeverOn);
    sim.set(0, 0, 0, Sim::wire(0));
    sim.set(0, 1, 0, Sim::wire(0));
    sim.changed(-1, 0, 0);
    sim.settle();

    EXPECT_EQ(sim.at(0, 0, 0), wire_id(kWireLineEW, 15));
    // The dust above has no side neighbour and no strongly powered support.
    EXPECT_EQ(sim.at(0, 1, 0), Sim::wire(0));
}

TEST(RedstoneTest, DustTakesPowerFromTheWireOnTheBlockAbove) {
    Sim sim;
    sim.set(2, 6, 0, kRedstoneBlock);
    sim.set(1, 6, 0, Sim::wire(0));
    sim.set(1, 5, 0, kStone);
    sim.set(0, 5, 0, Sim::wire(0));
    sim.changed(2, 6, 0);
    sim.settle();

    // The top dust feeds the dust beside the stone below through the climb.
    EXPECT_EQ(sim.at(1, 6, 0), wire_id(kWireLineEW, 15));
    EXPECT_EQ(sim.at(0, 5, 0), wire_id(kWireClimbEast, 14));
}

TEST(RedstoneTest, ARepeaterOnlyEmitsFromItsFront) {
    Sim sim;
    // Repeater faces west: input is the redstone block west of it, output is east.
    sim.set(1, 0, 0, kRedstoneBlock);
    sim.set(2, 0, 0, repeater_id(1, true, false));
    sim.set(3, 0, 0, Sim::wire(0));
    sim.set(2, 0, 1, Sim::wire(0));
    sim.set(2, 0, -1, Sim::wire(0));
    sim.changed(2, 0, 0);
    sim.settle();

    EXPECT_EQ(sim.at(3, 0, 0), wire_id(kWireLineEW, 15));
    EXPECT_EQ(sim.at(2, 0, 1), wire_id(kWireDot, 0));
    EXPECT_EQ(sim.at(2, 0, -1), wire_id(kWireDot, 0));
}

TEST(RedstoneTest, AComparatorReadsAContainerSignalFromItsBack) {
    Sim sim;
    sim.set(1, 0, 0, kChest);
    sim.set(2, 0, 0, comparator_id(false, false));
    sim.set(3, 0, 0, Sim::wire(0));
    sim.set_analog(1, 0, 0, 9);
    sim.changed(2, 0, 0);
    sim.settle();

    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(false, true));
    EXPECT_EQ(sim.at(3, 0, 0), wire_id(kWireLineEW, 9));
}

TEST(RedstoneTest, AComparatorCompareModeKeepsTheBackSignalWhenTheSideIsHigher) {
    Sim sim;
    sim.set(1, 0, 0, kChest);
    sim.set(2, 0, 0, comparator_id(false, false));
    sim.set(2, 0, 1, kChest);
    sim.set_analog(1, 0, 0, 5);
    sim.set_analog(2, 0, 1, 6);
    sim.changed(2, 0, 0);
    sim.settle();

    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(false, false));

    sim.set_analog(2, 0, 1, 4);
    sim.changed(2, 0, 1);
    sim.settle();
    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(false, true));
}

TEST(RedstoneTest, ASubtractingComparatorTakesAwayTheSideSignal) {
    Sim sim;
    sim.set(1, 0, 0, kChest);
    sim.set(2, 0, 0, comparator_id(true, false));
    sim.set(2, 0, 1, kChest);
    sim.set(3, 0, 0, Sim::wire(0));
    sim.set_analog(1, 0, 0, 12);
    sim.set_analog(2, 0, 1, 5);
    sim.changed(2, 0, 0);
    sim.settle();

    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(true, true));
    EXPECT_EQ(sim.at(3, 0, 0), wire_id(kWireLineEW, 7));
}

TEST(RedstoneTest, StatsCountTicksEvaluationsSchedulesAndWrites) {
    Sim sim;
    sim.set(0, 0, 0, kLeverOn);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();

    const auto stats = sim.redstone.stats();
    EXPECT_GE(stats.ticks, 1u);
    EXPECT_GE(stats.evaluations, 2u);
    EXPECT_GE(stats.scheduled, stats.evaluations);
    EXPECT_GE(stats.writes, 1u);

    sim.redstone.reset_stats();
    EXPECT_EQ(sim.redstone.stats().ticks, 0u);
    EXPECT_EQ(sim.redstone.stats().evaluations, 0u);
    EXPECT_EQ(sim.redstone.stats().writes, 0u);
}

TEST(RedstoneSchedulerTest, QueuesEachCellOnceAndRunsOnlyWhenDue) {
    world::RedstoneScheduler scheduler;
    const world::BlockPos pos{ 1, 2, 3 };
    EXPECT_TRUE(scheduler.schedule(7, pos, 10, true, 3));
    EXPECT_FALSE(scheduler.schedule(7, pos, 10, true, 0));
    EXPECT_EQ(scheduler.pending(), 1u);

    int calls = 0;
    world::BlockPos seen{};
    const auto run = [&](std::int64_t now) {
        return scheduler.run_due(now, [&](const world::BlockPos& at) {
            ++calls;
            seen = at;
            });
        };

    EXPECT_FALSE(run(12));
    EXPECT_EQ(calls, 0);
    EXPECT_TRUE(run(13));
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(seen.x, 1);
    EXPECT_EQ(seen.y, 2);
    EXPECT_EQ(seen.z, 3);
    EXPECT_EQ(scheduler.pending(), 0u);
    EXPECT_FALSE(run(13));
    EXPECT_TRUE(scheduler.schedule(7, pos, 13, true, 0));
    EXPECT_TRUE(run(13));
    EXPECT_EQ(calls, 2);
}

TEST(RedstoneSchedulerTest, ANoDelayJobBetweenTicksWaitsForTheNextTick) {
    world::RedstoneScheduler scheduler;
    const world::BlockPos pos{ 0, 0, 0 };
    EXPECT_TRUE(scheduler.schedule(1, pos, 10, false, 0));
    int calls = 0;
    const auto run = [&](std::int64_t now) {
        return scheduler.run_due(now, [&](const world::BlockPos&) { ++calls; });
        };
    EXPECT_FALSE(run(10));
    EXPECT_TRUE(run(11));
    EXPECT_EQ(calls, 1);
}

TEST(RedstoneSchedulerTest, FarJobsWaitUntilTheirTickArrives) {
    world::RedstoneScheduler scheduler;
    const world::BlockPos pos{ 4, 5, 6 };
    EXPECT_TRUE(scheduler.schedule(9, pos, 0, true, 100));
    EXPECT_EQ(scheduler.pending(), 1u);
    int calls = 0;
    const auto run = [&](std::int64_t now) {
        return scheduler.run_due(now, [&](const world::BlockPos&) { ++calls; });
        };
    scheduler.drain_far(50);
    EXPECT_FALSE(run(50));
    scheduler.drain_far(100);
    EXPECT_TRUE(run(100));
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(scheduler.pending(), 0u);

    EXPECT_TRUE(scheduler.schedule(10, pos, 0, true, 5));
    scheduler.clear();
    EXPECT_EQ(scheduler.pending(), 0u);
}

TEST(RedstoneStateIndexTest, FlattensStatePropertiesIntoArrays) {
    const auto states = build_states();
    world::StateIndex index;
    index.build(states);

    EXPECT_EQ(index.kind_of(kLeverOn), world::Kind::Lever);
    EXPECT_EQ(index.kind_of(kLampOff), world::Kind::Lamp);
    EXPECT_EQ(index.kind_of(kStone), world::Kind::None);
    EXPECT_TRUE(index.has_flag(kStone, world::kFlagSolid));
    EXPECT_TRUE(index.has_flag(kAir, world::kFlagReplaceable));
    EXPECT_TRUE(index.has_flag(kObsidian, world::kFlagImmovable));
    EXPECT_FALSE(index.has_flag(kStone, world::kFlagSlime));

    EXPECT_TRUE(index.is_piston_head(head_id(world::kDirEast, true, false)));
    EXPECT_FALSE(index.is_piston_head(kStone));
    EXPECT_TRUE(index.is_sticky_piston(piston_id(true, world::kDirNorth, false)));
    EXPECT_FALSE(index.is_sticky_piston(piston_id(false, world::kDirNorth, false)));
    EXPECT_TRUE(index.blocked_push(kObsidian));
    EXPECT_TRUE(index.blocked_push(head_id(world::kDirNorth, false, false)));
    EXPECT_FALSE(index.blocked_push(kStone));

    EXPECT_TRUE(index.sticks(kSlime, kStone));
    EXPECT_TRUE(index.sticks(kHoney, kStone));
    EXPECT_FALSE(index.sticks(kSlime, kHoney));
    EXPECT_TRUE(index.sticks(kStone, kSlime));

    EXPECT_EQ(index.repeater_delay_of(repeater_id(3, false, false)), 3);
    EXPECT_EQ(index.facing_of(repeater_id(1, false, false), true), world::kDirWest);
    EXPECT_EQ(index.facing_of(comparator_id(false, false), false), world::kDirWest);
    EXPECT_EQ(index.wire_code_of(wire_id(kWireLineNS, 4)), kWireLineNS);
    EXPECT_EQ(index.wire_power_of(wire_id(kWireLineNS, 4)), 4);
    EXPECT_TRUE(index.state_bit(comparator_id(true, true), world::kBitComparatorSubtract));
    EXPECT_TRUE(index.state_bit(repeater_id(2, true, true), world::kBitRepeaterLocked));
    EXPECT_FALSE(index.state_bit(repeater_id(2, true, false), world::kBitRepeaterLocked));
    EXPECT_EQ(index.attachment_of(kWallLeverEastOn), world::kDirWest);
    EXPECT_EQ(index.weighted_power_of(kLightPlateBase + 9), 9);
    EXPECT_EQ(index.daylight_power_of(daylight_id(true, 5)), 5);
    EXPECT_TRUE(index.state_bit(daylight_id(true, 5), world::kBitDaylightInverted));
    EXPECT_TRUE(index.wire_side_connected(wire_id(kWireLineEW, 3), world::kDirEast));
    EXPECT_FALSE(index.wire_side_connected(wire_id(kWireLineEW, 3), world::kDirNorth));
}

TEST(RedstonePistonResolverTest, ResolvesPushRunsWithStickyAttachments) {
    const auto states = build_states();
    world::StateIndex index;
    index.build(states);
    const std::vector<std::pair<world::BlockPos, std::int32_t>> cells = {
        { { 1, 0, 0 }, kStone },
        { { 2, 0, 0 }, kSlime },
        { { 2, 1, 0 }, kStone },
    };
    const auto at = [&cells](const world::BlockPos& pos) -> std::int32_t {
        for (const auto& [cell, state] : cells) {
            if (cell.x == pos.x && cell.y == pos.y && cell.z == pos.z) {
                return state;
            }
        }
        return kAir;
    };
    world::PistonResolver resolver(index, kAir, -64, 319, at);
    world::PistonMove move;
    EXPECT_TRUE(resolver.resolve_push({ 0, 0, 0 }, world::kDirEast, move));
    ASSERT_EQ(move.cells.size(), 3u);
    EXPECT_EQ(move.blocks[0], kStone);
    EXPECT_EQ(move.blocks[1], kSlime);
    EXPECT_EQ(move.blocks[2], kStone);
}

TEST(RedstonePistonResolverTest, RefusesARunOfThirteenBlocks) {
    const auto states = build_states();
    world::StateIndex index;
    index.build(states);
    const auto at = [](const world::BlockPos& pos) -> std::int32_t {
        return pos.x >= 1 && pos.x <= 13 && pos.y == 0 && pos.z == 0 ? kStone : kAir;
    };
    world::PistonResolver resolver(index, kAir, -64, 319, at);
    world::PistonMove move;
    EXPECT_FALSE(resolver.resolve_push({ 0, 0, 0 }, world::kDirEast, move));

    const auto twelve = [](const world::BlockPos& pos) -> std::int32_t {
        return pos.x >= 1 && pos.x <= 12 && pos.y == 0 && pos.z == 0 ? kStone : kAir;
    };
    world::PistonResolver fits(index, kAir, -64, 319, twelve);
    EXPECT_TRUE(fits.resolve_push({ 0, 0, 0 }, world::kDirEast, move));
    EXPECT_EQ(move.cells.size(), 12u);
}

TEST(RedstonePistonResolverTest, PullsTheFrontBlockWhenTheHeadLetsGo) {
    const auto states = build_states();
    world::StateIndex index;
    index.build(states);
    const auto at = [](const world::BlockPos& pos) -> std::int32_t {
        return pos.x == 2 && pos.y == 0 && pos.z == 0 ? kStone : kAir;
    };
    world::PistonResolver resolver(index, kAir, -64, 319, at);
    world::PistonMove move;
    EXPECT_TRUE(resolver.resolve_pull({ 1, 0, 0 }, world::kDirEast, move));
    ASSERT_EQ(move.cells.size(), 1u);
    EXPECT_EQ(move.cells[0].x, 2);
    EXPECT_EQ(move.blocks[0], kStone);
}



TEST(RedstoneTest, AStringBetweenTwoHooksAttachesToBoth) {
    Sim sim;
    sim.set(0, 0, 0, hook_id(world::kDirEast, false, false));
    sim.set(1, 0, 0, tripwire_id(false, false, false, false, false, false, false));
    sim.set(2, 0, 0, tripwire_id(false, false, false, false, false, false, false));
    sim.set(3, 0, 0, hook_id(world::kDirWest, false, false));
    sim.changed(0, 0, 0);
    sim.changed(3, 0, 0);
    sim.settle();

    EXPECT_EQ(sim.at(0, 0, 0), hook_id(world::kDirEast, true, false));
    EXPECT_EQ(sim.at(3, 0, 0), hook_id(world::kDirWest, true, false));
    // Each string joins the hooks at its ends and its neighbouring string.
    EXPECT_EQ(sim.at(1, 0, 0), tripwire_id(true, false, false, false, true, false, true));
    EXPECT_EQ(sim.at(2, 0, 0), tripwire_id(true, false, false, false, true, false, true));
}

TEST(RedstoneTest, AnEntityOnAStringPowersBothHooksAndTheirOutputs) {
    Sim sim;
    sim.set(0, 0, 0, hook_id(world::kDirEast, false, false));
    sim.set(1, 0, 0, tripwire_id(false, false, false, false, false, false, false));
    sim.set(2, 0, 0, hook_id(world::kDirWest, false, false));
    sim.set(0, 1, 0, kLampOff);
    sim.set(2, 1, 0, Sim::wire(0));
    sim.changed(0, 0, 0);
    sim.changed(2, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(0, 1, 0), kLampOff);
    EXPECT_EQ(sim.at(2, 1, 0), Sim::wire(0));

    sim.entities.push_back({ 1.5, 0.0, 0.5 });
    sim.ticks(1);
    EXPECT_EQ(sim.at(1, 0, 0), tripwire_id(true, false, true, false, true, false, true));
    EXPECT_EQ(sim.at(0, 0, 0), hook_id(world::kDirEast, true, true));
    EXPECT_EQ(sim.at(2, 0, 0), hook_id(world::kDirWest, true, true));
    EXPECT_EQ(sim.at(0, 1, 0), kLampOn);
    EXPECT_EQ(sim.at(2, 1, 0), Sim::wire(15));

    // The string checks again every ten ticks while a body is on it.
    sim.entities.clear();
    sim.ticks(9);
    EXPECT_EQ(sim.at(1, 0, 0), tripwire_id(true, false, true, false, true, false, true));
    EXPECT_EQ(sim.at(0, 0, 0), hook_id(world::kDirEast, true, true));
    sim.ticks(1);
    EXPECT_EQ(sim.at(1, 0, 0), tripwire_id(true, false, false, false, true, false, true));
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), hook_id(world::kDirEast, true, false));
    EXPECT_EQ(sim.at(2, 0, 0), hook_id(world::kDirWest, true, false));
    EXPECT_EQ(sim.at(0, 1, 0), kLampOff);
    EXPECT_EQ(sim.at(2, 1, 0), Sim::wire(0));
    EXPECT_EQ(sim.redstone.pending(), 0u);
}

TEST(RedstoneTest, ADisarmedStringLightsItselfButNotTheHook) {
    Sim sim;
    sim.set(0, 0, 0, hook_id(world::kDirEast, false, false));
    sim.set(1, 0, 0, tripwire_id(false, true, false, false, false, false, false));
    sim.set(2, 0, 0, hook_id(world::kDirWest, false, false));
    sim.set(0, 1, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.changed(2, 0, 0);
    sim.settle();

    sim.entities.push_back({ 1.5, 0.0, 0.5 });
    sim.ticks(1);
    EXPECT_EQ(sim.at(1, 0, 0), tripwire_id(true, true, true, false, true, false, true));
    EXPECT_EQ(sim.at(0, 0, 0), hook_id(world::kDirEast, true, false));
    EXPECT_EQ(sim.at(2, 0, 0), hook_id(world::kDirWest, true, false));
    EXPECT_EQ(sim.at(0, 1, 0), kLampOff);
}

TEST(RedstoneTest, BreakingAStringDetachesBothHooks) {
    Sim sim;
    sim.set(0, 0, 0, hook_id(world::kDirEast, false, false));
    sim.set(1, 0, 0, tripwire_id(false, false, false, false, false, false, false));
    sim.set(2, 0, 0, tripwire_id(false, false, false, false, false, false, false));
    sim.set(3, 0, 0, hook_id(world::kDirWest, false, false));
    sim.changed(0, 0, 0);
    sim.changed(3, 0, 0);
    sim.settle();
    ASSERT_EQ(sim.at(0, 0, 0), hook_id(world::kDirEast, true, false));

    sim.set(2, 0, 0, kAir);
    sim.changed(2, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), hook_id(world::kDirEast, false, false));
    EXPECT_EQ(sim.at(3, 0, 0), hook_id(world::kDirWest, false, false));
    EXPECT_EQ(sim.at(1, 0, 0), tripwire_id(false, false, false, false, false, false, true));
}

TEST(RedstoneTest, ATripwireHookDoesNotReachPastFortyOneBlocks) {
    Sim sim;
    sim.set(0, 0, 0, hook_id(world::kDirEast, false, false));
    for (int x = 1; x <= 45; ++x) {
        sim.set(x, 0, 0, tripwire_id(false, false, false, false, false, false, false));
    }
    sim.set(46, 0, 0, hook_id(world::kDirWest, false, false));
    sim.changed(0, 0, 0);
    sim.changed(46, 0, 0);
    sim.settle();

    EXPECT_EQ(sim.at(0, 0, 0), hook_id(world::kDirEast, false, false));
    EXPECT_EQ(sim.at(46, 0, 0), hook_id(world::kDirWest, false, false));
}

TEST(RedstoneTest, ATripwireHookFacesThePlayer) {
    Sim sim;
    // Looking south, the hook points north; looking east, it points west.
    EXPECT_EQ(sim.redstone.placed_state(hook_id(world::kDirWest, false, false),
                  world::kDirUp, 0.0f),
        hook_id(world::kDirNorth, false, false));
    EXPECT_EQ(sim.redstone.placed_state(hook_id(world::kDirNorth, false, false),
                  world::kDirUp, -90.0f),
        hook_id(world::kDirWest, false, false));
}

TEST(RedstoneTest, ATripwireHookPlaysAttachAndClickSounds) {
    Sim sim;
    sim.set(0, 0, 0, hook_id(world::kDirEast, false, false));
    sim.set(1, 0, 0, tripwire_id(false, false, false, false, false, false, false));
    sim.set(2, 0, 0, hook_id(world::kDirWest, false, false));
    sim.changed(0, 0, 0);
    sim.changed(2, 0, 0);
    sim.settle();
    ASSERT_FALSE(sim.notes.empty());
    EXPECT_EQ(sim.notes[0].sound, "minecraft:block.tripwire.attach");
    EXPECT_NEAR(sim.notes[0].pitch, 0.7f, 0.0001f);

    sim.notes.clear();
    sim.entities.push_back({ 1.5, 0.0, 0.5 });
    sim.ticks(1);
    ASSERT_FALSE(sim.notes.empty());
    bool clicked = false;
    for (const auto& note : sim.notes) {
        if (note.sound == "minecraft:block.tripwire.click_on") {
            clicked = true;
            EXPECT_NEAR(note.pitch, 0.6f, 0.0001f);
        }
    }
    EXPECT_TRUE(clicked);
}

TEST(RedstoneTest, ATargetBlockSignalsWhereItIsHit) {
    Sim sim;
    sim.set(0, 0, 0, kTargetBase + 0);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();

    // A hit in the middle pays fifteen, a quarter off the middle pays eight.
    EXPECT_EQ(sim.redstone.hit_target({ 0, 0, 0 }, world::kDirNorth, 0.5, 0.5, 0.5, false), 15);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), kTargetBase + 15);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), kTargetBase + 0);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOff);

    EXPECT_EQ(sim.redstone.hit_target({ 0, 0, 0 }, world::kDirNorth, 0.25, 0.5, 0.5, false), 8);
    EXPECT_EQ(sim.at(0, 0, 0), kTargetBase + 8);
    sim.settle();

    // A hit on the rim always pays at least one.
    EXPECT_EQ(sim.redstone.hit_target({ 0, 0, 0 }, world::kDirUp, 0.01, 0.5, 0.01, false), 1);
    EXPECT_EQ(sim.at(0, 0, 0), kTargetBase + 1);
}

TEST(RedstoneTest, ATargetBlockClearsAfterItsHitWindow) {
    Sim sim;
    sim.set(0, 0, 0, kTargetBase + 0);
    sim.changed(0, 0, 0);
    sim.settle();

    sim.redstone.hit_target({ 0, 0, 0 }, world::kDirNorth, 0.5, 0.5, 0.5, false);
    sim.ticks(7);
    EXPECT_EQ(sim.at(0, 0, 0), kTargetBase + 15);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), kTargetBase + 0);

    // An arrow holds the target twenty ticks instead of eight.
    sim.redstone.hit_target({ 0, 0, 0 }, world::kDirNorth, 0.5, 0.5, 0.5, true);
    sim.ticks(19);
    EXPECT_EQ(sim.at(0, 0, 0), kTargetBase + 15);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), kTargetBase + 0);
    EXPECT_EQ(sim.redstone.pending(), 0u);
}

TEST(RedstoneTest, ATargetBlockKeepsItsActiveHit) {
    Sim sim;
    sim.set(0, 0, 0, kTargetBase + 0);
    sim.changed(0, 0, 0);
    sim.settle();

    EXPECT_EQ(sim.redstone.hit_target({ 0, 0, 0 }, world::kDirNorth, 0.5, 0.5, 0.5, false), 15);
    // A second hit while the first is active reports its level but leaves power and time.
    EXPECT_EQ(sim.redstone.hit_target({ 0, 0, 0 }, world::kDirNorth, 0.01, 0.5, 0.5, false), 1);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), kTargetBase + 15);
    sim.ticks(7);
    EXPECT_EQ(sim.at(0, 0, 0), kTargetBase + 0);
}

TEST(RedstoneTest, ATargetBlockDrivesDustBesideIt) {
    Sim sim;
    sim.set(0, 0, 0, kTargetBase + 0);
    sim.set(1, 0, 0, Sim::wire(0));
    sim.changed(0, 0, 0);
    sim.settle();
    // Dust beside the target joins it as a line, drained while the target rests.
    ASSERT_EQ(sim.at(1, 0, 0), wire_id(kWireLineEW, 0));

    // Hitting the target at 0.28 puts nine on its neighbour, dust included.
    EXPECT_EQ(sim.redstone.hit_target({ 0, 0, 0 }, world::kDirNorth, 0.28, 0.5, 0.5, false), 9);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), kTargetBase + 9);
    EXPECT_EQ(sim.at(1, 0, 0), wire_id(kWireLineEW, 9));
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), kTargetBase + 0);
    EXPECT_EQ(sim.at(1, 0, 0), wire_id(kWireLineEW, 0));
}

TEST(RedstoneStateIndexTest, KnowsTripwireHooksStringsAndTargets) {
    const auto states = build_states();
    world::StateIndex index;
    index.build(states);

    const auto wire = tripwire_id(true, false, true, true, false, false, true);
    EXPECT_EQ(index.kind_of(wire), world::Kind::Tripwire);
    EXPECT_TRUE(index.state_bit(wire, world::kBitTripwireAttached));
    EXPECT_TRUE(index.state_bit(wire, world::kBitTripwirePowered));
    EXPECT_FALSE(index.state_bit(wire, world::kBitTripwireDisarmed));
    EXPECT_TRUE(index.state_bit(tripwire_id(true, true, false, false, false, false, false),
        world::kBitTripwireDisarmed));

    const auto hook = hook_id(world::kDirEast, true, true);
    EXPECT_EQ(index.kind_of(hook), world::Kind::TripwireHook);
    EXPECT_EQ(index.hook_facing_of(hook), world::kDirEast);
    EXPECT_TRUE(index.state_bit(hook, world::kBitHookAttached));
    EXPECT_TRUE(index.state_bit(hook, world::kBitHookPowered));

    EXPECT_EQ(index.kind_of(kTargetBase + 7), world::Kind::Target);
    EXPECT_EQ(index.target_power_of(kTargetBase + 7), 7);
    EXPECT_EQ(index.target_power_of(kTargetBase + 0), 0);
}

TEST(RedstonePistonResolverTest, StopsPullAtABlockedCell) {
    const auto states = build_states();
    world::StateIndex index;
    index.build(states);
    const auto at = [](const world::BlockPos& pos) -> std::int32_t {
        if (pos.x == 2 && pos.y == 0 && pos.z == 0) {
            return kStone;
        }
        if (pos.x == 1 && pos.y == 0 && pos.z == 0) {
            return kObsidian;
        }
        return kAir;
    };
    world::PistonResolver resolver(index, kAir, -64, 319, at);
    world::PistonMove move;
    EXPECT_FALSE(resolver.resolve_pull({ 1, 0, 0 }, world::kDirEast, move));
}

TEST(RedstoneTest, ClickingAComparatorTogglesItsMode) {
    Sim sim;
    sim.set(2, 0, 0, comparator_id(false, false));
    EXPECT_TRUE(sim.use(2, 0, 0));
    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(true, false));
    EXPECT_TRUE(sim.use(2, 0, 0));
    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(false, false));
}

TEST(RedstoneTest, ANoteBlockDoesNotReplayWhilePowered) {
    Sim sim;
    sim.set(0, 0, 0, note_id(false, 4));
    sim.set(1, 0, 0, kLeverOff);
    sim.changed(0, 0, 0);
    sim.changed(1, 0, 0);
    sim.settle();
    EXPECT_TRUE(sim.use(1, 0, 0));
    sim.settle();
    ASSERT_EQ(sim.notes.size(), 1u);
    EXPECT_EQ(sim.at(0, 0, 0), note_id(true, 4));

    // Another neighbour update while the power stays on is silent.
    sim.changed(1, 0, 0);
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.notes.size(), 1u);
}

TEST(RedstoneTest, ClickingTheLastNoteWrapsToTheFirst) {
    Sim sim;
    sim.set(0, 0, 0, note_id(false, 24));
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_TRUE(sim.use(0, 0, 0));
    EXPECT_EQ(sim.at(0, 0, 0), note_id(false, 0));
    ASSERT_EQ(sim.notes.size(), 1u);
    EXPECT_NEAR(sim.notes[0].pitch, 0.5f, 0.0001f);
}

TEST(RedstoneTest, AWeightedPlateCapsItsLoadAtFifteenAndOneHundredAndFifty) {
    Sim sim;
    sim.set(0, 0, 0, kLightPlateBase + 0);
    sim.set(0, 2, 0, kHeavyPlateBase + 0);
    sim.changed(0, 0, 0);
    sim.changed(0, 2, 0);
    sim.settle();
    for (int i = 0; i < 20; ++i) {
        sim.entities.push_back({ 0.5 + (i % 10) * 0.03, 0.0, 0.5 });
        sim.entities.push_back({ 0.5 + (i % 10) * 0.03, 2.0, 0.5 });
    }
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), kLightPlateBase + 15);
    EXPECT_EQ(sim.at(0, 2, 0), kHeavyPlateBase + 2);
}

TEST(RedstoneTest, ATargetPlacedWithPowerClearsOnItsFirstTick) {
    Sim sim;
    sim.set(0, 0, 0, kTargetBase + 9);
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), kTargetBase + 0);
}

TEST(RedstoneTest, HittingANonTargetDoesNothing) {
    Sim sim;
    sim.set(0, 0, 0, kStone);
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.redstone.hit_target({ 0, 0, 0 }, world::kDirNorth, 0.5, 0.5, 0.5, false), 0);
    EXPECT_EQ(sim.at(0, 0, 0), kStone);
    EXPECT_EQ(sim.redstone.hit_target({ 0, -100, 0 }, world::kDirNorth, 0.5, 0.5, 0.5, false), 0);
}

TEST(RedstoneTest, APistonAndComparatorFaceAwayFromThePlayer) {
    Sim sim;
    // Looking south, the piston faces north; looking east, the comparator faces west and
    // starts in compare mode, unpowered.
    const auto placed = sim.redstone.placed_state(
        piston_id(false, world::kDirWest, false), world::kDirUp, 0.0f);
    EXPECT_EQ(sim.redstone.states().pistons.facing_of(placed), world::kDirNorth);
    EXPECT_EQ(sim.redstone.placed_state(comparator_id(true, true), world::kDirUp, -90.0f),
        comparator_id(false, false));
}

TEST(RedstoneTest, ClickingAWallLeverTogglesIt) {
    Sim sim;
    sim.set(0, 0, 0, kWallLeverEastOff);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_TRUE(sim.use(0, 0, 0));
    EXPECT_EQ(sim.at(0, 0, 0), kWallLeverEastOn);
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);
    EXPECT_TRUE(sim.use(0, 0, 0));
    EXPECT_EQ(sim.at(0, 0, 0), kWallLeverEastOff);
}

TEST(RedstoneTest, APistonRetractsWhenThePowerLeaves) {
    Sim sim;
    place_piston(sim, false);
    sim.set(1, 0, 0, kStone);
    sim.settle();
    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();
    ASSERT_EQ(sim.at(0, 0, 0), piston_id(false, world::kDirEast, true));
    ASSERT_EQ(sim.at(1, 0, 0), head_id(world::kDirEast, false, false));
    ASSERT_EQ(sim.at(2, 0, 0), kStone);

    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), piston_id(false, world::kDirEast, false));
    EXPECT_EQ(sim.at(1, 0, 0), kAir);
    EXPECT_EQ(sim.at(2, 0, 0), kStone);
}

TEST(RedstoneTest, AStickyPistonWillNotPullAnObsidianBlock) {
    Sim sim;
    sim.set(0, 0, 0, piston_id(true, world::kDirEast, true));
    sim.set(1, 0, 0, head_id(world::kDirEast, true, false));
    sim.set(2, 0, 0, kObsidian);
    sim.set(0, 1, 0, kLeverOn);
    sim.changed(0, 1, 0);
    sim.settle();
    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), piston_id(true, world::kDirEast, false));
    EXPECT_EQ(sim.at(1, 0, 0), kAir);
    EXPECT_EQ(sim.at(2, 0, 0), kObsidian);
}

TEST(RedstoneTest, AnObserverIgnoresARewrittenWatchedBlock) {
    Sim sim;
    sim.set(0, 0, 0, observer_id(world::kDirEast, false));
    sim.set(1, 0, 0, kStone);
    sim.changed(1, 0, 0);
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), observer_id(world::kDirEast, false));

    // A block update that leaves the watched state alone is not a change.
    sim.set(1, 0, 0, kStone);
    sim.changed(1, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), observer_id(world::kDirEast, false));
}

TEST(RedstoneTest, ASecondChangeDuringThePulseExtendsIt) {
    Sim sim;
    sim.set(0, 0, 0, observer_id(world::kDirEast, false));
    sim.set(1, 0, 0, kAir);
    sim.set(-1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(-1, 0, 0), kLampOff);

    sim.set(1, 0, 0, kStone);
    sim.changed(1, 0, 0);
    sim.ticks(1);
    ASSERT_EQ(sim.at(0, 0, 0), observer_id(world::kDirEast, true));

    sim.set(1, 0, 0, kAir);
    sim.changed(1, 0, 0);
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), observer_id(world::kDirEast, true));
    sim.ticks(1);
    EXPECT_EQ(sim.at(0, 0, 0), observer_id(world::kDirEast, true));
    sim.ticks(2);
    EXPECT_EQ(sim.at(0, 0, 0), observer_id(world::kDirEast, false));
}

TEST(RedstoneStateIndexTest, KnowsWireShapesAndAttachments) {
    const auto states = build_states();
    world::StateIndex index;
    index.build(states);
    EXPECT_TRUE(index.wire_side_connected(wire_id(kWireLineEW, 5), world::kDirEast));
    EXPECT_TRUE(index.wire_side_connected(wire_id(kWireLineEW, 5), world::kDirWest));
    EXPECT_FALSE(index.wire_side_connected(wire_id(kWireLineEW, 5), world::kDirNorth));
    EXPECT_FALSE(index.wire_side_connected(wire_id(kWireLineEW, 5), world::kDirSouth));
    EXPECT_TRUE(index.wire_side_connected(wire_id(kWireCornerSW, 0), world::kDirSouth));
    EXPECT_TRUE(index.wire_side_connected(wire_id(kWireCornerSW, 0), world::kDirWest));
    EXPECT_FALSE(index.wire_side_connected(wire_id(kWireCornerSW, 0), world::kDirEast));
    EXPECT_EQ(index.attachment_of(kTorchOn), world::kDirDown);
    EXPECT_EQ(index.attachment_of(kWallLeverEastOn), world::kDirWest);
}

TEST(RedstonePistonResolverTest, PullsNothingWhenTheFrontCellIsEmpty) {
    const auto states = build_states();
    world::StateIndex index;
    index.build(states);
    const auto at = [](const world::BlockPos&) -> std::int32_t { return kAir; };
    world::PistonResolver resolver(index, kAir, -64, 319, at);
    world::PistonMove move;
    EXPECT_TRUE(resolver.resolve_pull({ 1, 0, 0 }, world::kDirEast, move));
    EXPECT_TRUE(move.cells.empty());
    EXPECT_FALSE(resolver.resolve_pull({ 0, 319, 0 }, world::kDirUp, move));
}

TEST(RedstonePistonResolverTest, RefusesAPushIntoAnImmovableBlock) {
    const auto states = build_states();
    world::StateIndex index;
    index.build(states);
    const auto at = [](const world::BlockPos& pos) -> std::int32_t {
        if (pos.x == 1 && pos.y == 0 && pos.z == 0) {
            return kStone;
        }
        if (pos.x == 2 && pos.y == 0 && pos.z == 0) {
            return kObsidian;
        }
        return kAir;
    };
    world::PistonResolver resolver(index, kAir, -64, 319, at);
    world::PistonMove move;
    EXPECT_FALSE(resolver.resolve_push({ 0, 0, 0 }, world::kDirEast, move));
}

TEST(RedstonePistonResolverTest, PushStopsAtAReplaceableCell) {
    const auto states = build_states();
    world::StateIndex index;
    index.build(states);
    const auto at = [](const world::BlockPos& pos) -> std::int32_t {
        if (pos.x == 1 && pos.y == 0 && pos.z == 0) {
            return kStone;
        }
        if (pos.x == 2 && pos.y == 0 && pos.z == 0) {
            return kWater;
        }
        return kAir;
    };
    world::PistonResolver resolver(index, kAir, -64, 319, at);
    world::PistonMove move;
    EXPECT_TRUE(resolver.resolve_push({ 0, 0, 0 }, world::kDirEast, move));
    ASSERT_EQ(move.cells.size(), 1u);
    EXPECT_EQ(move.blocks[0], kStone);
}

TEST(RedstoneTest, ACopperBulbTogglesOnRisingPowerAndStaysLit) {
    Sim sim;
    sim.set(1, 0, 0, bulb_id(false, false));
    // The lever sits beside the bulb, so it powers the bulb without strongly powering
    // the bulb's own block and spoiling the comparator reading.
    sim.set(1, 0, 1, kLeverOff);
    sim.set(2, 0, 0, comparator_id(false, false));
    sim.set(3, 0, 0, Sim::wire(0));
    sim.changed(1, 0, 0);
    sim.changed(1, 0, 1);
    sim.changed(2, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), bulb_id(false, false));
    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(false, false));
    EXPECT_EQ(sim.at(3, 0, 0), wire_id(kWireLineEW, 0));

    EXPECT_TRUE(sim.use(1, 0, 1));
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), bulb_id(true, true));
    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(false, true));
    EXPECT_EQ(sim.at(3, 0, 0), wire_id(kWireLineEW, 15));

    // Removing the signal leaves the bulb lit; the next rise turns it off.
    EXPECT_TRUE(sim.use(1, 0, 1));
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), bulb_id(false, true));
    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(false, true));
    EXPECT_EQ(sim.at(3, 0, 0), wire_id(kWireLineEW, 15));

    EXPECT_TRUE(sim.use(1, 0, 1));
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), bulb_id(true, false));
    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(false, false));
    EXPECT_EQ(sim.at(3, 0, 0), wire_id(kWireLineEW, 0));

    int turn_on = 0;
    int turn_off = 0;
    for (const auto& note : sim.notes) {
        if (note.sound == "minecraft:block.copper_bulb.turn_on") ++turn_on;
        if (note.sound == "minecraft:block.copper_bulb.turn_off") ++turn_off;
    }
    EXPECT_EQ(turn_on, 1);
    EXPECT_EQ(turn_off, 1);
}

TEST(RedstoneTest, AComparatorReadsStateDrivenAnalogValues) {
    Sim sim;
    sim.set(1, 0, 0, kComposterBase + 5);
    sim.set(2, 0, 0, comparator_id(false, false));
    sim.set(3, 0, 0, Sim::wire(0));
    sim.changed(2, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(false, true));
    EXPECT_EQ(sim.at(3, 0, 0), wire_id(kWireLineEW, 5));

    sim.set(1, 0, 0, kComposterBase + 8);
    sim.changed(1, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(3, 0, 0), wire_id(kWireLineEW, 8));
}

TEST(RedstoneTest, APistonBreaksAPoppedBlockInFront) {
    Sim sim;
    place_piston(sim, false);
    sim.set(1, 0, 0, kTorchOn);
    sim.set(2, 0, 0, kStone);
    sim.settle();

    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();

    EXPECT_EQ(sim.at(0, 0, 0), piston_id(false, world::kDirEast, true));
    EXPECT_EQ(sim.at(1, 0, 0), head_id(world::kDirEast, false, false));
    EXPECT_EQ(sim.at(2, 0, 0), kStone);
}

TEST(RedstoneTest, APistonBreaksAPoppedBlockAheadAndPushesIntoItsCell) {
    Sim sim;
    place_piston(sim, false);
    sim.set(1, 0, 0, kStone);
    sim.set(2, 0, 0, kTorchOn);
    sim.set(3, 0, 0, kStone);
    sim.settle();

    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();

    EXPECT_EQ(sim.at(0, 0, 0), piston_id(false, world::kDirEast, true));
    EXPECT_EQ(sim.at(1, 0, 0), head_id(world::kDirEast, false, false));
    EXPECT_EQ(sim.at(2, 0, 0), kStone);
    EXPECT_EQ(sim.at(3, 0, 0), kStone);
}

TEST(RedstoneTest, AStickyPistonLeavesAPoppedBlockBehind) {
    Sim sim;
    sim.set(0, 0, 0, piston_id(true, world::kDirEast, true));
    sim.set(1, 0, 0, head_id(world::kDirEast, true, false));
    sim.set(2, 0, 0, kTorchOn);
    sim.set(0, 1, 0, kLeverOn);
    sim.changed(0, 1, 0);
    sim.settle();

    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();

    EXPECT_EQ(sim.at(0, 0, 0), piston_id(true, world::kDirEast, false));
    EXPECT_EQ(sim.at(1, 0, 0), kAir);
    EXPECT_EQ(sim.at(2, 0, 0), kTorchOn);
}

TEST(RedstoneTest, APistonWillNotMoveABlockWithABlockEntity) {
    Sim sim;
    place_piston(sim, false);
    sim.set(1, 0, 0, kChest);
    sim.set(2, 0, 0, kStone);
    sim.settle();

    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();

    EXPECT_EQ(sim.at(0, 0, 0), piston_id(false, world::kDirEast, false));
    EXPECT_EQ(sim.at(1, 0, 0), kChest);
    EXPECT_EQ(sim.at(2, 0, 0), kStone);
}

TEST(RedstoneTest, APistonPushesARetractedPistonInFrontOfIt) {
    Sim sim;
    place_piston(sim, false);
    sim.set(1, 0, 0, piston_id(false, world::kDirEast, false));
    sim.settle();

    EXPECT_TRUE(sim.use(0, 1, 0));
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), piston_id(false, world::kDirEast, true));
    EXPECT_EQ(sim.at(1, 0, 0), head_id(world::kDirEast, false, false));
    EXPECT_EQ(sim.at(2, 0, 0), piston_id(false, world::kDirEast, false));
}

TEST(RedstoneTest, ASlimeBlockSlidesPastAnImmovableNeighbour) {
    Sim sim;
    sim.set(0, 5, 0, piston_id(false, world::kDirEast, false));
    sim.set(1, 5, 0, kSlime);
    sim.set(1, 5, 1, kObsidian);
    sim.set(0, 6, 0, kLeverOff);
    sim.changed(0, 6, 0);
    sim.settle();

    EXPECT_TRUE(sim.use(0, 6, 0));
    sim.settle();
    EXPECT_EQ(sim.at(1, 5, 0), head_id(world::kDirEast, false, false));
    EXPECT_EQ(sim.at(2, 5, 0), kSlime);
    EXPECT_EQ(sim.at(1, 5, 1), kObsidian);
}

TEST(RedstoneStateIndexTest, KnowsCopperBulbsPoppedBlocksAndAnalogValues) {
    const auto states = build_states();
    world::StateIndex index;
    index.build(states);

    EXPECT_EQ(index.kind_of(bulb_id(false, false)), world::Kind::CopperBulb);
    EXPECT_TRUE(index.state_bit(bulb_id(true, true), world::kBitBulbLit));
    EXPECT_TRUE(index.state_bit(bulb_id(true, true), world::kBitBulbPowered));
    EXPECT_FALSE(index.state_bit(bulb_id(false, false), world::kBitBulbPowered));
    EXPECT_TRUE(index.has_flag(kTorchOn, world::kFlagPopped));
    EXPECT_TRUE(index.has_flag(kChest, world::kFlagBlockEntity));
    EXPECT_EQ(index.analog_signal_of(bulb_id(false, true)), 15);
    EXPECT_EQ(index.analog_signal_of(bulb_id(true, false)), 0);
    EXPECT_EQ(index.analog_signal_of(kComposterBase + 6), 6);
}

TEST(RedstonePistonResolverTest, DestroysPoppedBlocksInsteadOfMovingThem) {
    const auto states = build_states();
    world::StateIndex index;
    index.build(states);
    const auto at = [](const world::BlockPos& pos) -> std::int32_t {
        if (pos.x == 1 && pos.y == 0 && pos.z == 0) return kStone;
        if (pos.x == 2 && pos.y == 0 && pos.z == 0) return kTorchOn;
        if (pos.x == 3 && pos.y == 0 && pos.z == 0) return kStone;
        return kAir;
    };
    world::PistonResolver resolver(index, kAir, -64, 319, at);
    world::PistonMove move;
    EXPECT_TRUE(resolver.resolve_push({ 0, 0, 0 }, world::kDirEast, move));
    ASSERT_EQ(move.cells.size(), 1u);
    EXPECT_EQ(move.cells[0].x, 1);
    ASSERT_EQ(move.destroyed.size(), 1u);
    EXPECT_EQ(move.destroyed[0].x, 2);

    const auto chest = [](const world::BlockPos& pos) -> std::int32_t {
        return pos.x == 1 && pos.y == 0 && pos.z == 0 ? kChest : kAir;
    };
    world::PistonResolver heavy(index, kAir, -64, 319, chest);
    EXPECT_FALSE(heavy.resolve_push({ 0, 0, 0 }, world::kDirEast, move));

    const auto retracted = [](const world::BlockPos& pos) -> std::int32_t {
        return pos.x == 1 && pos.y == 0 && pos.z == 0
            ? piston_id(false, world::kDirEast, false) : kAir;
    };
    world::PistonResolver loose(index, kAir, -64, 319, retracted);
    EXPECT_TRUE(loose.resolve_push({ 0, 0, 0 }, world::kDirEast, move));
    ASSERT_EQ(move.cells.size(), 1u);
    ASSERT_EQ(move.destroyed.size(), 0u);

    const auto extended = [](const world::BlockPos& pos) -> std::int32_t {
        return pos.x == 1 && pos.y == 0 && pos.z == 0
            ? piston_id(false, world::kDirEast, true) : kAir;
    };
    world::PistonResolver stiff(index, kAir, -64, 319, extended);
    EXPECT_FALSE(stiff.resolve_push({ 0, 0, 0 }, world::kDirEast, move));
}

TEST(RedstoneTest, ACellInAnUnloadedColumnIsNotTicked) {
    // Vanilla only ticks loaded chunks: a queued cell in a column nobody holds must
    // not read generated terrain or write overlay entries, and its timers drop with it.
    Sim sim;
    sim.redstone.set_resident([](std::int32_t cx, std::int32_t cz) {
        return cx == 0 && cz == 0;
        });

    // x = 64..65 sits in chunk (4, 0), which the callback reports as not resident.
    sim.set(64, 0, 0, kLeverOff);
    sim.set(65, 0, 0, kLampOff);
    sim.changed(64, 0, 0);
    sim.settle();
    ASSERT_TRUE(sim.use(64, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(65, 0, 0), kLampOff);
    EXPECT_EQ(sim.redstone.pending(), 0u);

    // The same circuit inside a resident column ticks normally.
    sim.set(0, 0, 0, kLeverOff);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();
    ASSERT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);
}

TEST(RedstoneTest, AJobWhoseColumnUnloadsMidDelayIsDropped) {
    // A lamp armed for its four tick hold keeps the state it had when the column
    // left; the queued turn-off is dropped instead of writing into unloaded space.
    Sim sim;
    bool live = true;
    sim.redstone.set_resident([&live](std::int32_t, std::int32_t) { return live; });
    sim.set(0, 0, 0, kLeverOff);
    sim.set(1, 0, 0, kLampOff);
    sim.changed(0, 0, 0);
    sim.settle();

    ASSERT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    ASSERT_EQ(sim.at(1, 0, 0), kLampOn);

    ASSERT_TRUE(sim.use(0, 0, 0));
    sim.ticks(1);
    live = false;
    sim.ticks(10);
    EXPECT_EQ(sim.at(1, 0, 0), kLampOn);
    EXPECT_EQ(sim.redstone.pending(), 0u);
}
