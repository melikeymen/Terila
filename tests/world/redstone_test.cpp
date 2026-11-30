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
    constexpr std::int32_t kWireBase = 100;      // power 0..15
    constexpr std::int32_t kTorchOn = 200;
    constexpr std::int32_t kTorchOff = 201;
    constexpr std::int32_t kLeverOn = 300;
    constexpr std::int32_t kLeverOff = 301;
    constexpr std::int32_t kButtonOn = 310;
    constexpr std::int32_t kButtonOff = 311;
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
        std::vector<world::RedstoneVariant> out;
        for (int power = 0; power < 16; ++power) {
            out.push_back(variant(kWireBase + power, {
                { "power", std::to_string(power) },
                { "north", "none" }, { "south", "none" },
                { "east", "none" }, { "west", "none" } }));
        }
        return out;
    }

    std::vector<world::RedstoneVariant> torch_variants() {
        return { variant(kTorchOn, { { "lit", "true" } }),
            variant(kTorchOff, { { "lit", "false" } }) };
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

    world::RedstoneStates build_states() {
        world::RedstoneStates states;
        states.wire = world::build_wire_states(wire_variants());

        const auto torch = torch_variants();
        states.torch = world::build_switch(torch, "lit");

        const auto levers = lever_variants();
        states.lever = world::build_switch(levers, "powered");
        const auto buttons = button_variants();
        states.button = world::build_switch(buttons, "powered");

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
        fill_placement(levers, states.lever_place);
        fill_placement(buttons, states.button_place);
        fill_placement(repeaters, states.repeater_place);
        fill_placement(comparators, states.comparator_place);
        return states;
    }

    struct Sim {
        world::BlockWorld world;
        world::Redstone redstone;
        std::vector<std::pair<world::BlockPos, std::int32_t>> changes;
        std::int32_t floor_y = -1;

        Sim() {
            redstone.set_world(&world, kAir, -64, 319);
            redstone.set_states(build_states());
            redstone.set_state_at([this](const world::BlockPos& pos) {
                return generated(pos);
                });
            redstone.set_change_sink([this](const world::BlockPos& pos, std::int32_t state) {
                changes.push_back({ pos, state });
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
                redstone.tick();
            }
        }

        void settle(int limit = 400) {
            for (int i = 0; i < limit && redstone.pending() != 0; ++i) {
                redstone.tick();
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

    EXPECT_EQ(sim.at(1, 0, 0), Sim::wire(15));
    EXPECT_EQ(sim.at(2, 0, 0), Sim::wire(14));
    EXPECT_EQ(sim.at(3, 0, 0), Sim::wire(13));
    EXPECT_EQ(sim.at(5, 0, 0), Sim::wire(11));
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
    EXPECT_EQ(sim.at(4, 0, 0), Sim::wire(0));

    EXPECT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    ASSERT_EQ(sim.at(4, 0, 0), Sim::wire(12));

    EXPECT_TRUE(sim.use(0, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), Sim::wire(0));
    EXPECT_EQ(sim.at(4, 0, 0), Sim::wire(0));
    EXPECT_EQ(sim.redstone.pending(), 0u);
}

TEST(RedstoneTest, ABlockOfRedstonePowersTheWireAroundIt) {
    Sim sim;
    sim.set(0, 0, 0, kRedstoneBlock);
    sim.set(1, 0, 0, Sim::wire(0));
    sim.set(2, 0, 0, Sim::wire(0));
    sim.changed(0, 0, 0);

    sim.settle();

    EXPECT_EQ(sim.at(1, 0, 0), Sim::wire(15));
    EXPECT_EQ(sim.at(2, 0, 0), Sim::wire(14));
}

TEST(RedstoneTest, ABlockOfRedstoneDrivesALampAndARepeater) {
    Sim lamp;
    lamp.set(0, 0, 0, kRedstoneBlock);
    lamp.set(1, 0, 0, kLampOff);
    lamp.changed(0, 0, 0);
    lamp.settle();
    EXPECT_EQ(lamp.at(1, 0, 0), kLampOn);

    Sim diode;
    diode.set(4, 0, 0, kRedstoneBlock);
    diode.set(3, 0, 0, repeater_id(1, false, false));
    diode.set(2, 0, 0, Sim::wire(0));
    diode.set(1, 0, 0, kLampOff);
    diode.changed(3, 0, 0);
    diode.settle();
    EXPECT_EQ(diode.at(3, 0, 0), repeater_id(1, true, false));
    EXPECT_EQ(diode.at(1, 0, 0), kLampOn);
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
    // The torch notices the powered block one tick later.
    sim.ticks(2);
    EXPECT_EQ(sim.at(0, 1, 0), kTorchOff);
    sim.settle();
    EXPECT_EQ(sim.at(1, 1, 0), kLampOff);

    EXPECT_TRUE(sim.use(0, 0, 1));
    sim.ticks(2);
    EXPECT_EQ(sim.at(0, 1, 0), kTorchOn);
    sim.settle();
    EXPECT_EQ(sim.at(1, 1, 0), kLampOn);
}

TEST(RedstoneTest, ARepeaterDelaysTheSignalByTwoTicksPerStep) {
    Sim sim;
    // Repeater faces west, so the lever sits behind it and the lamp in front.
    sim.set(3, 0, 0, kLeverOff);
    sim.set(2, 0, 0, repeater_id(1, false, false));
    sim.set(1, 0, 0, Sim::wire(0));
    sim.set(0, 0, 0, kLampOff);
    sim.changed(2, 0, 0);
    sim.settle();
    EXPECT_EQ(sim.at(0, 0, 0), kLampOff);

    EXPECT_TRUE(sim.use(3, 0, 0));
    sim.ticks(1);
    EXPECT_EQ(sim.at(2, 0, 0), repeater_id(1, false, false));
    sim.ticks(2);
    EXPECT_EQ(sim.at(2, 0, 0), repeater_id(1, true, false));
    sim.settle();
    EXPECT_EQ(sim.at(1, 0, 0), Sim::wire(15));
    EXPECT_EQ(sim.at(0, 0, 0), kLampOn);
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
}

TEST(RedstoneTest, ClickingARepeaterWalksItsDelay) {
    Sim sim;
    sim.set(2, 0, 0, repeater_id(4, false, false));
    EXPECT_TRUE(sim.use(2, 0, 0));
    EXPECT_EQ(sim.at(2, 0, 0), repeater_id(1, false, false));
}

TEST(RedstoneTest, AComparatorComparesAndSubtractsItsSides) {
    Sim sim;
    // Back input is a lever next to the comparator's east side, the side input is a short
    // wire run from the south that arrives one level weaker.
    sim.set(3, 0, 0, kLeverOn);
    sim.set(2, 0, 0, comparator_id(false, false));
    sim.set(2, 0, 3, kLeverOn);
    sim.set(2, 0, 2, Sim::wire(0));
    sim.set(2, 0, 1, Sim::wire(0));
    sim.set(1, 0, 0, Sim::wire(0));
    sim.changed(2, 0, 0);
    sim.changed(2, 0, 3);

    sim.settle();
    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(false, true));
    EXPECT_EQ(sim.at(1, 0, 0), Sim::wire(15));

    EXPECT_TRUE(sim.use(2, 0, 0));
    sim.settle();
    EXPECT_EQ(sim.at(2, 0, 0), comparator_id(true, true));
    // Fifteen minus the fourteen the side carries leaves one.
    EXPECT_EQ(sim.at(1, 0, 0), Sim::wire(1));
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

TEST(RedstoneTest, APoweredRepeaterLocksItsNeighbour) {
    Sim sim;
    // The locking repeater points north into the side of the other one.
    sim.set(2, 0, 2, kLeverOn);
    sim.set(2, 0, 0, repeater_id(1, false, false));
    sim.set(2, 0, 1, repeater_north_id(1, true, false));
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
