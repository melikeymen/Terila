#pragma once

// Flat state lookups built once from RedstoneStates. Hot paths ask these tables instead of
// probing hash maps, so one state read is one array index.

#include "world/redstone/tables.hpp"
#include "world/redstone/types.hpp"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace terila::world {

    // The components the simulation knows. Anything else is a plain block: it carries
    // strong power but is never queued on its own.
    enum class Kind : std::uint8_t {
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
        Tripwire,
        TripwireHook,
        Target,
        NoteBlock,
        DaylightDetector,
        CopperBulb
    };

    inline constexpr std::uint8_t kFlagSolid = 1u;
    inline constexpr std::uint8_t kFlagReplaceable = 2u;
    inline constexpr std::uint8_t kFlagImmovable = 4u;
    inline constexpr std::uint8_t kFlagSlime = 8u;
    inline constexpr std::uint8_t kFlagHoney = 16u;
    inline constexpr std::uint8_t kFlagBlockEntity = 32u;
    inline constexpr std::uint8_t kFlagPopped = 64u;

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
        kBitTripwirePowered = 1u << 21,
        kBitTripwireAttached = 1u << 22,
        kBitTripwireDisarmed = 1u << 23,
        kBitHookPowered = 1u << 24,
        kBitHookAttached = 1u << 25,
        kBitBulbLit = 1u << 26,
        kBitBulbPowered = 1u << 27,
    };

    class StateIndex {
    public:
        // The tables are fixed once the states arrive, so every state property the hot
        // paths ask for is flattened into a vector indexed by state id. The insert order
        // is kind_of's own check order, so the first match still wins.
        void build(const RedstoneStates& states) {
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
            for (const auto& [state, level] : states.wire.power) {
                mark(state, Kind::Wire);
            }
            absorb(states.torch, Kind::Torch);
            absorb(states.wall_torch, Kind::WallTorch);
            absorb(states.lever, Kind::Lever);
            absorb(states.button, Kind::Button);
            absorb(states.repeater_powered, Kind::Repeater);
            absorb(states.comparator_powered, Kind::Comparator);
            absorb(states.lamp, Kind::Lamp);
            absorb(states.door, Kind::Door);
            absorb(states.trapdoor, Kind::Trapdoor);
            absorb(states.gate, Kind::Gate);
            for (const auto state : states.pistons.body) {
                mark(state, Kind::Piston);
            }
            absorb(states.observer_powered, Kind::Observer);
            if (states.redstone_block >= 0) {
                mark(states.redstone_block, Kind::RedstoneBlock);
            }
            absorb(states.plate, Kind::Plate);
            for (const auto& [state, level] : states.weighted_plate.power) {
                mark(state, Kind::WeightedPlate);
            }
            absorb(states.notes.powered, Kind::NoteBlock);
            absorb(states.daylight.inverted, Kind::DaylightDetector);
            for (const auto& [state, level] : states.daylight.levels.power) {
                mark(state, Kind::DaylightDetector);
            }
            absorb(states.tripwire.powered, Kind::Tripwire);
            absorb(states.tripwire_hook.powered, Kind::TripwireHook);
            absorb(states.bulb_lit, Kind::CopperBulb);
            absorb(states.bulb_powered, Kind::CopperBulb);
            for (const auto& [state, level] : states.target.power) {
                mark(state, Kind::Target);
            }
            touch_set(states.solid);
            touch_set(states.replaceable);
            touch_set(states.immovable);
            touch_set(states.slime);
            touch_set(states.honey);
            touch_set(states.popped);
            touch_set(states.block_entity);
            for (const auto& [state, signal] : states.analog) {
                if (state > max_id) {
                    max_id = state;
                }
            }

            const std::size_t size = static_cast<std::size_t>(max_id) + 1;
            kind_lut_.assign(size, 0);
            for (const auto& [id, kind] : kinds) {
                auto& slot = kind_lut_[static_cast<std::size_t>(id)];
                if (slot == 0) {
                    slot = kind;
                }
            }

            wire_power_lut_.assign(size, -1);
            for (const auto& [state, level] : states.wire.power) {
                if (state >= 0) {
                    wire_power_lut_[static_cast<std::size_t>(state)] =
                        static_cast<std::int8_t>(level);
                }
            }

            flags_lut_.assign(size, 0);
            const auto flag_set = [&](const std::unordered_set<std::int32_t>& set,
                std::uint8_t bit) {
                for (const auto id : set) {
                    if (id >= 0) {
                        flags_lut_[static_cast<std::size_t>(id)] |= bit;
                    }
                }
            };
            flag_set(states.solid, kFlagSolid);
            flag_set(states.replaceable, kFlagReplaceable);
            flag_set(states.immovable, kFlagImmovable);
            flag_set(states.slime, kFlagSlime);
            flag_set(states.honey, kFlagHoney);
            flag_set(states.block_entity, kFlagBlockEntity);
            flag_set(states.popped, kFlagPopped);

            piston_head_lut_.assign(size, 0);
            for (const auto id : states.pistons.heads) {
                if (id >= 0) {
                    piston_head_lut_[static_cast<std::size_t>(id)] = 1;
                }
            }
            sticky_piston_lut_.assign(size, 0);
            for (const auto id : states.pistons.sticky) {
                if (id >= 0) {
                    sticky_piston_lut_[static_cast<std::size_t>(id)] = 1;
                }
            }

            wire_code_lut_.assign(size, -1);
            for (const auto& [state, code] : states.wire.code_of) {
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
            fill_dirs(repeater_facing_lut_, states.repeater_facing);
            fill_dirs(comparator_facing_lut_, states.comparator_facing);
            fill_dirs(observer_facing_lut_, states.observer_facing);
            fill_dirs(attachment_lut_, states.attachment);

            delay_lut_.assign(size, 1);
            for (const auto& [state, delay] : states.repeater_delays.delay) {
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
            mark_switch(states.torch, kBitTorchOn);
            mark_switch(states.wall_torch, kBitWallTorchOn);
            mark_switch(states.lever, kBitLeverOn);
            mark_switch(states.button, kBitButtonOn);
            mark_switch(states.repeater_powered, kBitRepeaterPowered);
            mark_switch(states.repeater_locked, kBitRepeaterLocked);
            mark_switch(states.comparator_powered, kBitComparatorPowered);
            mark_switch(states.lamp, kBitLampOn);
            mark_switch(states.door, kBitDoorOpen);
            mark_switch(states.door_powered, kBitDoorPowered);
            mark_switch(states.trapdoor, kBitTrapdoorOpen);
            mark_switch(states.trapdoor_powered, kBitTrapdoorPowered);
            mark_switch(states.gate, kBitGateOpen);
            mark_switch(states.gate_powered, kBitGatePowered);
            mark_switch(states.observer_powered, kBitObserverPowered);
            mark_switch(states.plate, kBitPlateOn);
            mark_switch(states.notes.powered, kBitNotePowered);
            mark_switch(states.daylight.inverted, kBitDaylightInverted);
            mark_switch(states.pistons.extended, kBitPistonExtended);
            mark_switch(states.tripwire.powered, kBitTripwirePowered);
            mark_switch(states.tripwire.attached, kBitTripwireAttached);
            mark_switch(states.tripwire.disarmed, kBitTripwireDisarmed);
            mark_switch(states.tripwire_hook.powered, kBitHookPowered);
            mark_switch(states.tripwire_hook.attached, kBitHookAttached);
            mark_switch(states.bulb_lit, kBitBulbLit);
            mark_switch(states.bulb_powered, kBitBulbPowered);
            for (const auto& [subtract, compare] : states.comparator_mode.to_compare) {
                if (subtract >= 0 && subtract <= max_id) {
                    state_bits_[static_cast<std::size_t>(subtract)] |= kBitComparatorSubtract;
                }
            }
            for (const auto& [state, upper] : states.door_upper) {
                if (upper && state >= 0 && state <= max_id) {
                    state_bits_[static_cast<std::size_t>(state)] |= kBitDoorUpper;
                }
            }

            weighted_power_lut_.assign(size, -1);
            for (const auto& [state, level] : states.weighted_plate.power) {
                if (state >= 0 && state <= max_id) {
                    weighted_power_lut_[static_cast<std::size_t>(state)] =
                        static_cast<std::int8_t>(level);
                }
            }
            daylight_power_lut_.assign(size, -1);
            for (const auto& [state, level] : states.daylight.levels.power) {
                if (state >= 0 && state <= max_id) {
                    daylight_power_lut_[static_cast<std::size_t>(state)] =
                        static_cast<std::int8_t>(level);
                }
            }
            target_power_lut_.assign(size, -1);
            for (const auto& [state, level] : states.target.power) {
                if (state >= 0 && state <= max_id) {
                    target_power_lut_[static_cast<std::size_t>(state)] =
                        static_cast<std::int8_t>(level);
                }
            }
            tripwire_sides_lut_.assign(size, 0);
            for (const auto& [state, mask] : states.tripwire.sides) {
                if (state >= 0 && state <= max_id) {
                    tripwire_sides_lut_[static_cast<std::size_t>(state)] =
                        static_cast<std::int8_t>(mask);
                }
            }
            fill_dirs(hook_facing_lut_, states.tripwire_hook.facing);
            analog_lut_.assign(size, -1);
            for (const auto& [state, signal] : states.analog) {
                if (state >= 0 && static_cast<std::size_t>(state) <= max_id) {
                    const int clamped = signal < 0 ? 0 : (signal > 15 ? 15 : signal);
                    analog_lut_[static_cast<std::size_t>(state)] =
                        static_cast<std::int8_t>(clamped);
                }
            }
        }

        int analog_signal_of(std::int32_t state) const {
            if (state < 0 ||
                static_cast<std::size_t>(state) >= analog_lut_.size()) {
                return 0;
            }
            const int level = analog_lut_[static_cast<std::size_t>(state)];
            return level < 0 ? 0 : level;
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

        int target_power_of(std::int32_t state) const {
            if (state < 0 ||
                static_cast<std::size_t>(state) >= target_power_lut_.size()) {
                return 0;
            }
            const int level = target_power_lut_[static_cast<std::size_t>(state)];
            return level < 0 ? 0 : level;
        }

        int hook_facing_of(std::int32_t state) const {
            if (state < 0 ||
                static_cast<std::size_t>(state) >= hook_facing_lut_.size()) {
                return kDirNorth;
            }
            const int dir = hook_facing_lut_[static_cast<std::size_t>(state)];
            return dir < 0 ? kDirNorth : dir;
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

        int facing_of(std::int32_t state, bool repeater) const {
            const auto& lut = repeater ? repeater_facing_lut_ : comparator_facing_lut_;
            if (state < 0 || static_cast<std::size_t>(state) >= lut.size()) {
                return kDirNorth;
            }
            const int dir = lut[static_cast<std::size_t>(state)];
            return dir < 0 ? kDirNorth : dir;
        }

        bool is_piston_head(std::int32_t state) const {
            if (state < 0 || static_cast<std::size_t>(state) >= piston_head_lut_.size()) {
                return false;
            }
            return piston_head_lut_[static_cast<std::size_t>(state)] != 0;
        }

        bool is_sticky_piston(std::int32_t state) const {
            if (state < 0 ||
                static_cast<std::size_t>(state) >= sticky_piston_lut_.size()) {
                return false;
            }
            return sticky_piston_lut_[static_cast<std::size_t>(state)] != 0;
        }

        bool blocked_push(std::int32_t state) const {
            if (is_piston_head(state) || has_flag(state, kFlagImmovable) ||
                has_flag(state, kFlagBlockEntity)) {
                return true;
            }
            // A retracted piston can be moved; one that is out holds its ground.
            return kind_of(state) == Kind::Piston && state_bit(state, kBitPistonExtended);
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

    private:
        std::vector<std::uint8_t> kind_lut_;
        std::vector<std::int8_t> wire_power_lut_;
        std::vector<std::uint8_t> flags_lut_;
        std::vector<std::uint8_t> piston_head_lut_;
        std::vector<std::uint8_t> sticky_piston_lut_;
        std::vector<std::int8_t> wire_code_lut_;
        std::vector<std::int8_t> repeater_facing_lut_;
        std::vector<std::int8_t> comparator_facing_lut_;
        std::vector<std::int8_t> observer_facing_lut_;
        std::vector<std::int8_t> attachment_lut_;
        std::vector<std::int8_t> delay_lut_;
        std::vector<std::int8_t> weighted_power_lut_;
        std::vector<std::int8_t> daylight_power_lut_;
        std::vector<std::int8_t> target_power_lut_;
        std::vector<std::int8_t> tripwire_sides_lut_;
        std::vector<std::int8_t> hook_facing_lut_;
        std::vector<std::int8_t> analog_lut_;
        std::vector<std::uint32_t> state_bits_;
    };

} // namespace terila::world
