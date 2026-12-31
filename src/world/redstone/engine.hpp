#pragma once

// The redstone engine: evaluates components on the block overlay and keeps their timers,
// with the state index, scheduler and piston resolver split into their own headers.

#include "world/block_world.hpp"
#include "world/redstone/piston.hpp"
#include "world/redstone/scheduler.hpp"
#include "world/redstone/state_index.hpp"
#include "world/redstone/tables.hpp"
#include "world/redstone/types.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace terila::world {

    // Open-addressing map for the engine's cell-keyed tables. The hot paths probe these
    // tables for every neighbour of every scheduled cell, and an unordered_map node hop
    // per probe is the loop's biggest constant cost; a flat power-of-two table with linear
    // probing keeps the same API at a fraction of it. Iteration is not provided: the engine
    // only ever looks cells up, never walks a table.
    template <typename V>
    class CellMap {
    public:
        struct Slot {
            std::pair<std::uint64_t, V> entry{};
            std::uint8_t state = 0; // 0 empty, 1 full, 2 tombstone
        };

        class iterator {
        public:
            iterator() = default;
            iterator(const CellMap* map, std::size_t index) : map_(map), index_(index) {}
            bool operator!=(const iterator& other) const {
                return index_ != other.index_ || map_ != other.map_;
            }
            bool operator==(const iterator& other) const { return !(*this != other); }
            std::pair<std::uint64_t, V>& operator*() const {
                return map_->slots_[index_].entry;
            }
            std::pair<std::uint64_t, V>* operator->() const {
                return &map_->slots_[index_].entry;
            }
            iterator& operator++() {
                do {
                    ++index_;
                } while (index_ < map_->slots_.size() && map_->slots_[index_].state != 1);
                return *this;
            }
            std::size_t index() const { return index_; }
            const CellMap* map() const { return map_; }
            std::size_t& index_ref() { return index_; }
        private:
            const CellMap* map_ = nullptr;
            std::size_t index_ = 0;
        };

        iterator find(std::uint64_t key) const {
            if (slots_.empty()) {
                return end();
            }
            const std::size_t mask = slots_.size() - 1;
            std::size_t i = mix(key) & mask;
            for (;;) {
                const Slot& slot = slots_[i];
                if (slot.state == 0) {
                    return end();
                }
                if (slot.state == 1 && slot.entry.first == key) {
                    return iterator(this, i);
                }
                i = (i + 1) & mask;
            }
        }

        iterator begin() const {
            iterator it(this, 0);
            while (it.index() < slots_.size() && slots_[it.index()].state != 1) {
                ++it;
            }
            return it;
        }

        iterator end() const { return iterator(this, slots_.size()); }

        V& operator[](std::uint64_t key) {
            return slot_for(key).entry.second;
        }

        template <typename... Args>
        std::pair<iterator, bool> try_emplace(std::uint64_t key, Args&&... args) {
            Slot& slot = probe(key);
            if (slot.state == 1) {
                return { iterator(this, index_of(slot)), false };
            }
            slot.entry.first = key;
            slot.entry.second = V(std::forward<Args>(args)...);
            slot.state = 1;
            ++size_;
            return { iterator(this, index_of(slot)), true };
        }

        iterator erase(iterator it) {
            Slot& slot = slots_[it.index()];
            slot.state = 2;
            slot.entry.second = V{};
            --size_;
            // The caller only ever compares against end() afterwards.
            return end();
        }

        std::size_t erase(std::uint64_t key) {
            const iterator it = find(key);
            if (it == end()) {
                return 0;
            }
            Slot& slot = slots_[it.index()];
            slot.state = 2;
            slot.entry.second = V{};
            --size_;
            return 1;
        }

        bool empty() const { return size_ == 0; }
        std::size_t size() const { return size_; }

        void clear() {
            // Keep the capacity: the per-tick tables are cleared constantly and a fresh
            // allocation each time would cost more than the probes it saves.
            for (Slot& slot : slots_) {
                slot = Slot{};
            }
            size_ = 0;
            used_ = 0;
        }

    private:
        std::size_t index_of(const Slot& slot) const {
            return static_cast<std::size_t>(&slot - slots_.data());
        }

        static std::size_t mix(std::uint64_t key) noexcept {
            key ^= key >> 33;
            key *= 0xff51afd7ed558ccdULL;
            key ^= key >> 33;
            return static_cast<std::size_t>(key);
        }

        // Returns the slot holding key, or the first insertable slot for it.
        Slot& slot_for(std::uint64_t key) {
            Slot& slot = probe(key);
            if (slot.state != 1) {
                slot.entry.first = key;
                slot.entry.second = V{};
                slot.state = 1;
                ++size_;
            }
            return slot;
        }

        // Finds key's slot, or the first empty/tombstone slot on its probe path.
        Slot& probe(std::uint64_t key) {
            if (slots_.empty()) {
                slots_.resize(16);
            }
            if ((used_ + 1) * 10 >= slots_.size() * 7) {
                rehash(slots_.size() * 2);
            }
            const std::size_t mask = slots_.size() - 1;
            std::size_t i = mix(key) & mask;
            std::size_t first_tomb = slots_.size();
            for (;;) {
                Slot& slot = slots_[i];
                if (slot.state == 0) {
                    const std::size_t at = first_tomb != slots_.size() ? first_tomb : i;
                    Slot& target = slots_[at];
                    if (target.state == 0) {
                        ++used_;
                    }
                    return target;
                }
                if (slot.state == 2) {
                    if (first_tomb == slots_.size()) {
                        first_tomb = i;
                    }
                }
                else if (slot.entry.first == key) {
                    return slot;
                }
                i = (i + 1) & mask;
            }
        }

        void rehash(std::size_t capacity) {
            std::vector<Slot> old = std::move(slots_);
            slots_.assign(capacity, Slot{});
            size_ = 0;
            used_ = 0;
            for (Slot& slot : old) {
                if (slot.state == 1) {
                    Slot& target = probe(slot.entry.first);
                    target.entry = std::move(slot.entry);
                    target.state = 1;
                    ++size_;
                }
            }
        }

        // Mutable so a const find() can still hand out the slot references the engine's
        // read-only lookups need; writes still go through the non-const mutators.
        mutable std::vector<Slot> slots_;
        std::size_t size_ = 0;
        std::size_t used_ = 0; // full + tombstones
    };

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
        static constexpr int kTripwireRecheck = 10;
        static constexpr int kTargetTicks = 8;
        static constexpr int kTargetArrowTicks = 20;
        static constexpr int kCellCacheBits = 10;
        static constexpr std::size_t kCellCacheSize = std::size_t{ 1 } << kCellCacheBits;
        static constexpr std::int32_t kNotInOverlay = -1;

        using StateAt = std::function<std::int32_t(const BlockPos&)>;
        using ChangeSink = std::function<void(const BlockPos&, std::int32_t)>;
        using SoundSink = std::function<void(const BlockPos&, const std::string&, float)>;
        // A container (chest, furnace) answers a comparator with its analog signal instead
        // of a redstone source strength. The server owns the storage, so it hands the
        // engine this lookup.
        using AnalogSource = std::function<int(const BlockPos&, std::int32_t)>;
        // Whether a chunk column is resident, meaning some player holds it and the world
        // may tick its redstone. Vanilla only ticks loaded chunks; without this gate a
        // queued cell in an unloaded column falls back to generated terrain and writes
        // overlay entries nobody will ever read.
        using ResidentFn = std::function<bool(std::int32_t, std::int32_t)>;

        struct Stats {
            std::uint64_t ticks = 0;
            std::uint64_t evaluations = 0;
            std::uint64_t scheduled = 0;
            std::uint64_t writes = 0;
        };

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
        void set_analog_source(AnalogSource source) { analog_source_ = std::move(source); }
        void set_resident(ResidentFn resident) { resident_ = std::move(resident); }
        // The time of day a daylight detector reads, in the clock's own 0..23999 frame.
        void set_time_of_day(std::int64_t ticks) {
            time_of_day_ = ((ticks % 24000) + 24000) % 24000;
        }
        std::int64_t time_of_day() const noexcept { return time_of_day_; }

        std::size_t pending() const noexcept { return scheduler_.pending(); }
        const Stats& stats() const noexcept { return stats_; }
        void reset_stats() noexcept { stats_ = {}; }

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
            case Kind::TripwireHook:
                properties = { { "attached", "false" },
                    { "facing", direction_name(opposite_direction(player)) },
                    { "powered", "false" } };
                return lookup_placement(states_.tripwire_hook.by_key, properties, state);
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
        // external=true means the change came from outside the engine (a world edit the
        // redstone layer did not write itself), so every cached read may be stale. Engine
        // writes go through write_raw, which refreshes the one cell it touched, and call
        // this with external=false to keep the cache alive for the rest of the tick.
        void block_changed(const BlockPos& pos, bool external = true) {
            if (!inside(pos)) {
                return;
            }
            if (external) {
                invalidate_cells();
            }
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
            touch_tripwire_lines(pos);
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

        // A projectile hit on a target block. The hit face and the local hit point decide
        // the level, an arrow holds it twenty ticks and anything else eight. A second hit
        // while the first is still counting down leaves the level and the timer alone.
        int hit_target(const BlockPos& pos, int face, double local_x, double local_y,
            double local_z, bool arrow = false) {
            if (!inside(pos)) {
                return 0;
            }
            invalidate_cells();
            const std::int32_t state = state_at(pos);
            if (kind_of(state) != Kind::Target) {
                return 0;
            }
            const int strength = target_hit_power(face, local_x, local_y, local_z);
            const auto key = key_of(pos);
            const auto timer = target_timer_.find(key);
            if (timer != target_timer_.end() && now_ < timer->second) {
                return strength;
            }
            const std::int32_t next = states_.target.with_power(state, strength);
            if (next >= 0) {
                write_block(pos, next);
            }
            const int hold = arrow ? kTargetArrowTicks : kTargetTicks;
            target_timer_[key] = now_ + hold;
            schedule(pos, hold);
            return strength;
        }

        static int target_hit_power(int face, double x, double y, double z) noexcept {
            const double fx = std::abs(x - std::floor(x) - 0.5);
            const double fy = std::abs(y - std::floor(y) - 0.5);
            const double fz = std::abs(z - std::floor(z) - 0.5);
            double distance = 0.0;
            const int axis = axis_of(face);
            if (axis == 0) {
                distance = fx > fz ? fx : fz;
            }
            else if (axis == 1) {
                distance = fx > fy ? fx : fy;
            }
            else {
                distance = fy > fz ? fy : fz;
            }
            double closeness = (0.5 - distance) / 0.5;
            if (closeness < 0.0) {
                closeness = 0.0;
            }
            if (closeness > 1.0) {
                closeness = 1.0;
            }
            const int scaled = static_cast<int>(std::ceil(15.0 * closeness));
            return scaled < 1 ? 1 : scaled;
        }

        // Every component the queue still holds is given its turn, and anything a change
        // wakes up with no delay is handled in the same tick; that is what makes wire look
        // instant while a repeater and a torch keep their own tick counts. The queue is a
        // ring of buckets by due tick, so a tick only looks at the bucket it owns instead of
        // walking every pending job in the world.
        void tick(const std::vector<EntityPos>& entities = {}) {
            ++now_;
            ++stats_.ticks;
            ticking_ = true;
            invalidate_cells();
            current_entities_ = &entities;
            press_plates(entities);
            press_tripwires(entities);
            scheduler_.drain_far(now_);
            if (now_ % kDaylightPeriod == 0) {
                update_daylights();
            }
            std::size_t steps = 0;
            while (steps++ < kMaxStepsPerTick) {
                const bool ran = scheduler_.run_due(now_, [this](const BlockPos& pos) {
                    ++stats_.evaluations;
                    evaluate(pos);
                });
                if (!ran) {
                    break;
                }
            }
            ticking_ = false;
            current_entities_ = nullptr;
        }

    private:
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

        // With no residency callback wired (tests, standalone use) every column counts as
        // live, so the gate only engages where the server provides one.
        bool resident_at(const BlockPos& pos) const {
            return !resident_ || resident_(pos.x >> 4, pos.z >> 4);
        }

        // Drops every per-cell timer a position can hold. Used when a queued cell turns
        // out to sit in a column nobody ticks any more.
        void forget_cell(std::uint64_t key) {
            changed_at_.erase(key);
            torch_timer_.erase(key);
            torch_toggles_.erase(key);
            torch_burnout_.erase(key);
            button_timer_.erase(key);
            pending_.erase(key);
            lamp_timer_.erase(key);
            observer_seen_.erase(key);
            watched_facing_.erase(key);
            daylight_seen_.erase(key);
            plate_held_.erase(key);
            plate_load_.erase(key);
            plate_until_.erase(key);
            pulse_until_.erase(key);
            target_timer_.erase(key);
            comparator_strength_.erase(key);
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

        // The flat lookup tables live in StateIndex; these wrappers keep engine calls short.
        void rebuild_kind_lookup() {
            index_.build(states_);
        }

        int weighted_power_of(std::int32_t state) const {
            return index_.weighted_power_of(state);
        }

        int daylight_power_of(std::int32_t state) const {
            return index_.daylight_power_of(state);
        }

        int target_power_of(std::int32_t state) const {
            return index_.target_power_of(state);
        }

        int hook_facing_of(std::int32_t state) const {
            return index_.hook_facing_of(state);
        }

        bool state_bit(std::int32_t state, std::uint32_t bit) const {
            return index_.state_bit(state, bit);
        }

        int wire_code_of(std::int32_t state) const {
            return index_.wire_code_of(state);
        }

        int repeater_delay_of(std::int32_t state) const {
            return index_.repeater_delay_of(state);
        }

        int attachment_of(std::int32_t state) const {
            return index_.attachment_of(state);
        }

        int observer_facing_of(std::int32_t state) const {
            return index_.observer_facing_of(state);
        }

        Kind kind_of(std::int32_t state) const {
            return index_.kind_of(state);
        }

        std::uint8_t flags_of(std::int32_t state) const {
            return index_.flags_of(state);
        }

        bool has_flag(std::int32_t state, std::uint8_t bit) const {
            return index_.has_flag(state, bit);
        }

        int wire_power_of(std::int32_t state) const {
            return index_.wire_power_of(state);
        }

        int button_hold(std::int32_t state) const {
            const auto it = states_.button_ticks.find(state);
            return it == states_.button_ticks.end() ? kButtonTicks : it->second;
        }

        int facing_of(std::int32_t state, bool repeater) const {
            return index_.facing_of(state, repeater);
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
            case Kind::TripwireHook:
                return neighbour(pos, hook_facing_of(state));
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
            return index_.wire_side_connected(state, dir);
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
            case Kind::TripwireHook:
                return state_bit(state, kBitHookPowered) ? 15 : 0;
            case Kind::Target:
                return target_power_of(state);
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
                else if (kind == Kind::TripwireHook) {
                    // A powered hook strongly powers the block along its facing, the same
                    // cell its wire runs into.
                    if (state_bit(state, kBitHookPowered) &&
                        hook_facing_of(state) == toward) {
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
            case Kind::TripwireHook:
            case Kind::Target:
                return source_signal_of(state, pos, toward);
            default: {
                int best = strong_power_at(pos);
                const int from_state = index_.analog_signal_of(state);
                if (from_state > best) {
                    best = from_state;
                }
                if (analog_source_) {
                    const int analog = analog_at(pos, state);
                    if (analog > best) {
                        best = analog > 15 ? 15 : analog;
                    }
                }
                return best;
            }
            }
        }

        // Container analog reads go through a callback that can touch inventory state;
        // comparators probing the same chest in one tick would pay that lookup repeatedly.
        // The answer cannot change mid-tick, so a small direct-mapped memo serves it.
        int analog_at(const BlockPos& pos, std::int32_t state) const {
            const std::uint64_t key = key_of(pos);
            constexpr std::size_t kMemoSize = 4096;
            auto& slot = analog_memo_[static_cast<std::size_t>(key) & (kMemoSize - 1)];
            if (slot.valid && slot.key == key && slot.state == state &&
                slot.tick == now_) {
                return slot.value;
            }
            const int value = analog_source_(pos, state);
            slot = AnalogMemo{ key, state, now_, value, true };
            return value;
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
            if (!inside(pos) || !resident_at(pos)) {
                return;
            }
            if (scheduler_.schedule(key_of(pos), pos, now_, ticking_, delay)) {
                ++stats_.scheduled;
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
            ++stats_.writes;
            // Refresh just this cell's cached read instead of bumping the epoch: every
            // other cached cell still describes the world correctly.
            const std::uint64_t key = key_of(pos);
            const std::size_t slot = static_cast<std::size_t>(
                (key * 0x9E3779B97F4A7C15ull) >> (64 - kCellCacheBits));
            cache_keys_[slot] = key;
            cache_states_[slot] = state;
            cache_epochs_[slot] = cell_epoch_;
            note_sky_write(pos, state);
            if (sink_) {
                sink_(pos, state);
            }
            return true;
        }

        bool write_block(const BlockPos& pos, std::int32_t state) {
            if (!write_raw(pos, state)) {
                return false;
            }
            block_changed(pos, false);
            return true;
        }

        bool is_replaceable(std::int32_t state) const {
            return state == air_state_ || has_flag(state, kFlagReplaceable);
        }

        bool blocked_push(std::int32_t state) const {
            return index_.blocked_push(state);
        }

        bool sticky_block(std::int32_t state) const {
            return index_.sticky_block(state);
        }

        bool sticks(std::int32_t held, std::int32_t other) const {
            return index_.sticks(held, other);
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
            const PistonResolver resolver(index_, air_state_, min_y_, max_y_,
                [this](const BlockPos& cell) { return state_at(cell); });
            if (!resolver.resolve_push(pos, dir, move)) {
                return;
            }

            for (const auto& cell : move.destroyed) {
                write_raw(cell, air_state_);
            }
            move_group(move, dir);
            write_raw(neighbour(pos, dir), head->second);
            write_raw(pos, extended);
            block_changed(pos, false);
            for (const auto& cell : move.destroyed) {
                block_changed(cell);
            }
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
                const PistonResolver resolver(index_, air_state_, min_y_, max_y_,
                    [this](const BlockPos& cell) { return state_at(cell); });
                if (resolver.resolve_pull(head_cell, dir, move)) {
                    for (const auto& cell : move.destroyed) {
                        write_raw(cell, air_state_);
                    }
                    move_group(move, back);
                }
            }

            const std::int32_t retracted = states_.pistons.extended.turned_off(state);
            write_raw(pos, retracted < 0 ? state : retracted);
            block_changed(pos);
            block_changed(head_cell);
            for (const auto& cell : move.destroyed) {
                block_changed(cell);
            }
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

        // A tripwire line runs horizontally between its hooks. A change on the line or next
        // to it wakes every hook along the line, so a broken or extended line is checked
        // again at once.
        void touch_tripwire_lines(const BlockPos& pos) {
            if (kind_of(state_at(pos)) == Kind::TripwireHook) {
                schedule(pos);
            }
            for (int dir = kDirNorth; dir <= kDirEast; ++dir) {
                for (int step = 1; step <= 42; ++step) {
                    const BlockPos cell{ pos.x + kDirDx[dir] * step, pos.y,
                        pos.z + kDirDz[dir] * step };
                    const Kind kind = kind_of(state_at(cell));
                    if (kind == Kind::TripwireHook) {
                        schedule(cell);
                        break;
                    }
                    if (kind != Kind::Tripwire) {
                        break;
                    }
                }
            }
        }

        static int tripwire_bit(int dir) noexcept {
            switch (dir) {
            case kDirNorth: return 1;
            case kDirEast: return 2;
            case kDirSouth: return 4;
            case kDirWest: return 8;
            default: return 0;
            }
        }

        // A string joins its own kind and the hook that faces back into it.
        int tripwire_connections(const BlockPos& pos) const {
            int mask = 0;
            for (int dir = kDirNorth; dir <= kDirEast; ++dir) {
                const std::int32_t beside = state_at(neighbour(pos, dir));
                const Kind kind = kind_of(beside);
                const bool joins = kind == Kind::Tripwire ||
                    (kind == Kind::TripwireHook &&
                        hook_facing_of(beside) == opposite_direction(dir));
                if (joins) {
                    mask |= tripwire_bit(dir);
                }
            }
            return mask;
        }

        bool tripwire_occupied(const BlockPos& pos, std::int32_t state) const {
            if (current_entities_ == nullptr) {
                return false;
            }
            const bool attached = state_bit(state, kBitTripwireAttached);
            const double bottom = pos.y + (attached ? 0.0625 : 0.0);
            const double top = pos.y + (attached ? 0.15625 : 0.5);
            for (const auto& entity : *current_entities_) {
                if (static_cast<int>(std::floor(entity.x)) != pos.x ||
                    static_cast<int>(std::floor(entity.z)) != pos.z) {
                    continue;
                }
                if (entity.y <= top && entity.y + 1.8 >= bottom) {
                    return true;
                }
            }
            return false;
        }

        // An entity that steps into a string wakes its cell; the cell then turns its power
        // on and checks again every ten ticks while a body still touches it.
        void press_tripwires(const std::vector<EntityPos>& entities) {
            for (const auto& entity : entities) {
                const BlockPos cell{ static_cast<int>(std::floor(entity.x)),
                    static_cast<int>(std::floor(entity.y)),
                    static_cast<int>(std::floor(entity.z)) };
                const std::int32_t state = state_at(cell);
                if (kind_of(state) != Kind::Tripwire) {
                    continue;
                }
                if (!state_bit(state, kBitTripwirePowered)) {
                    schedule(cell);
                }
            }
        }

        void step_tripwire(const BlockPos& pos, std::int32_t state) {
            const int mask = tripwire_connections(pos);
            std::int32_t next = states_.tripwire.with_connections(state, mask);
            if (next >= 0 && next != state) {
                write_block(pos, next);
                state = next;
            }
            const bool occupied = tripwire_occupied(pos, state);
            const bool powered = state_bit(state, kBitTripwirePowered);
            if (occupied != powered) {
                const std::int32_t flipped = occupied
                    ? states_.tripwire.powered.turned_on(state)
                    : states_.tripwire.powered.turned_off(state);
                if (flipped >= 0) {
                    write_block(pos, flipped);
                }
                schedule(pos, occupied ? kTripwireRecheck : 1);
                return;
            }
            if (occupied) {
                schedule(pos, kTripwireRecheck);
            }
        }

        void emit_tripwire_sound(const BlockPos& pos, bool attached, bool powered,
            bool was_attached, bool was_powered) {
            if (!sound_sink_) {
                return;
            }
            if (powered && !was_powered) {
                sound_sink_(pos, "minecraft:block.tripwire.click_on", 0.6f);
            }
            else if (!powered && was_powered) {
                sound_sink_(pos, "minecraft:block.tripwire.click_off", 0.5f);
            }
            else if (attached && !was_attached) {
                sound_sink_(pos, "minecraft:block.tripwire.attach", 0.7f);
            }
            else if (!attached && was_attached) {
                sound_sink_(pos, "minecraft:block.tripwire.detach", 1.2f);
            }
        }

        // A hook looks along its facing for the other hook of the line. The two are
        // attached when less than forty two cells apart and every cell between holds a
        // string, and either is powered when an armed string on the line is pressed.
        void step_tripwire_hook(const BlockPos& pos, std::int32_t state) {
            const int dir = hook_facing_of(state);
            const bool was_attached = state_bit(state, kBitHookAttached);
            const bool was_powered = state_bit(state, kBitHookPowered);
            bool attached = true;
            bool powered = false;
            int receiver = 0;
            std::vector<std::pair<BlockPos, std::int32_t>> wires;
            for (int i = 1; i < 42; ++i) {
                const BlockPos cell{ pos.x + kDirDx[dir] * i, pos.y,
                    pos.z + kDirDz[dir] * i };
                if (!inside(cell)) {
                    attached = false;
                    break;
                }
                const std::int32_t at = state_at(cell);
                const Kind kind = kind_of(at);
                if (kind == Kind::TripwireHook) {
                    if (hook_facing_of(at) == opposite_direction(dir)) {
                        receiver = i;
                    }
                    break;
                }
                if (kind != Kind::Tripwire) {
                    attached = false;
                }
                else {
                    const bool armed = !state_bit(at, kBitTripwireDisarmed);
                    if (armed && state_bit(at, kBitTripwirePowered)) {
                        powered = true;
                    }
                    wires.emplace_back(cell, at);
                }
            }
            if (receiver <= 1) {
                attached = false;
            }
            if (!attached) {
                powered = false;
            }

            if (receiver > 0) {
                const BlockPos other{ pos.x + kDirDx[dir] * receiver, pos.y,
                    pos.z + kDirDz[dir] * receiver };
                const std::int32_t other_state = state_at(other);
                const std::int32_t next = states_.tripwire_hook.state_for(
                    opposite_direction(dir), attached, powered);
                if (next >= 0 && next != other_state) {
                    write_block(other, next);
                }
                emit_tripwire_sound(other, attached, powered,
                    state_bit(other_state, kBitHookAttached),
                    state_bit(other_state, kBitHookPowered));
            }
            emit_tripwire_sound(pos, attached, powered, was_attached, was_powered);
            const std::int32_t next = states_.tripwire_hook.state_for(dir, attached, powered);
            if (next >= 0 && next != state) {
                write_block(pos, next);
            }
            if (was_attached != attached) {
                for (const auto& [cell, seen] : wires) {
                    const std::int32_t live = state_at(cell);
                    if (kind_of(live) != Kind::Tripwire) {
                        continue;
                    }
                    const std::int32_t updated = states_.tripwire.with_attached(live, attached);
                    if (updated >= 0 && updated != live) {
                        write_block(cell, updated);
                    }
                }
            }
        }

        // A target keeps its level until its timer runs out, then drops to zero. A target
        // that arrives with power but no timer clears at once, like a freshly placed one.
        void step_target(const BlockPos& pos, std::int32_t state) {
            const int power = target_power_of(state);
            const auto key = key_of(pos);
            const auto timer = target_timer_.find(key);
            if (power == 0) {
                if (timer != target_timer_.end()) {
                    target_timer_.erase(timer);
                }
                return;
            }
            if (timer == target_timer_.end()) {
                const std::int32_t zero = states_.target.with_power(state, 0);
                if (zero >= 0) {
                    write_block(pos, zero);
                }
                return;
            }
            if (now_ < timer->second) {
                schedule(pos, static_cast<int>(timer->second - now_));
                return;
            }
            target_timer_.erase(timer);
            const std::int32_t zero = states_.target.with_power(state, 0);
            if (zero >= 0) {
                write_block(pos, zero);
            }
        }

        // Every cell an entity stands in that holds a plate is looked at, and a plate that
        // lost its last body is looked at once more so it can start its hold. A plate keeps
        // its signal for its own hold after the load leaves, as the game's plates do.
        void press_plates(const std::vector<EntityPos>& entities) {
            CellMap<BlockPos> occupied;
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
                occupied[key] = cell;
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
        // A daylight detector only cares whether any solid cell sits above it in the
        // column, so the highest solid Y is cached per column for the current epoch.
        // Entries carry the epoch: external changes bump it and stale tops recompute
        // lazily, while engine writes keep it correct through note_sky_write.
        struct SkyColumn {
            // Highest solid Y in the column, or min_y_ - 1 when the sky is open.
            std::int32_t top = -1;
            std::uint32_t epoch = 0;
        };

        static std::uint64_t column_key(const BlockPos& pos) noexcept {
            const auto x = static_cast<std::uint64_t>(
                static_cast<std::uint32_t>(pos.x) & 0x3FFFFFFu);
            const auto z = static_cast<std::uint64_t>(
                static_cast<std::uint32_t>(pos.z) & 0x3FFFFFFu);
            return (x << 26) | z;
        }

        std::int32_t sky_top_y(const BlockPos& pos) const {
            const std::uint64_t col = column_key(pos);
            const auto it = sky_top_.find(col);
            if (it != sky_top_.end() && it->second.epoch == cell_epoch_) {
                return it->second.top;
            }
            std::int32_t top = min_y_ - 1;
            for (std::int32_t y = max_y_; y >= min_y_; --y) {
                if (has_flag(state_at(BlockPos{ pos.x, y, pos.z }), kFlagSolid)) {
                    top = y;
                    break;
                }
            }
            if (sky_top_.size() >= 8192) {
                // Stale entries accumulate across epochs; drop them rather than grow
                // the map without bound in long-running worlds.
                sky_top_.clear();
            }
            sky_top_[col] = SkyColumn{ top, cell_epoch_ };
            return top;
        }

        void note_sky_write(const BlockPos& pos, std::int32_t state) const {
            const std::uint64_t col = column_key(pos);
            const auto it = sky_top_.find(col);
            if (it == sky_top_.end() || it->second.epoch != cell_epoch_) {
                return;
            }
            if (has_flag(state, kFlagSolid)) {
                if (pos.y > it->second.top) {
                    it->second.top = pos.y;
                }
            }
            else if (it->second.top == pos.y) {
                // The column's highest solid cell is gone; drop the entry so the next
                // query rescans and finds the new top.
                sky_top_.erase(it);
            }
        }

        bool sky_visible(const BlockPos& pos) const {
            return pos.y >= sky_top_y(pos);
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

        // A copper bulb flips its light when its signal rises and keeps that light when the
        // signal falls, so the next rise flips it again. It plays its turn sound only when
        // the light itself changes.
        void step_copper_bulb(const BlockPos& pos, std::int32_t state) {
            const bool signal = weak_power_at(pos) > 0;
            const bool powered = state_bit(state, kBitBulbPowered);
            if (signal == powered) {
                return;
            }
            std::int32_t next = state;
            bool toggled = false;
            bool lit = state_bit(state, kBitBulbLit);
            if (!powered) {
                lit = !lit;
                toggled = true;
                next = lit ? states_.bulb_lit.turned_on(next)
                    : states_.bulb_lit.turned_off(next);
            }
            if (next >= 0) {
                next = signal ? states_.bulb_powered.turned_on(next)
                    : states_.bulb_powered.turned_off(next);
            }
            if (next >= 0 && write_block(pos, next) && toggled && sound_sink_) {
                sound_sink_(pos, lit ? "minecraft:block.copper_bulb.turn_on"
                    : "minecraft:block.copper_bulb.turn_off", 1.0f);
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
            if (!resident_at(pos)) {
                // The column unloaded while the job waited: drop the evaluation and the
                // per-cell timers with it, like vanilla dropping scheduled ticks for
                // chunks nobody ticks. A later block change rebuilds the state.
                forget_cell(key_of(pos));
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
            case Kind::CopperBulb: step_copper_bulb(pos, state); break;
            case Kind::Torch:
            case Kind::WallTorch: step_torch(pos, state, changed_at); break;
            case Kind::Button: step_button(pos, state); break;
            case Kind::Repeater: step_repeater(pos, state); break;
            case Kind::Comparator: step_comparator(pos, state); break;
            case Kind::Piston: step_piston(pos, state); break;
            case Kind::Observer: step_observer(pos, state); break;
            case Kind::Tripwire: step_tripwire(pos, state); break;
            case Kind::TripwireHook: step_tripwire_hook(pos, state); break;
            case Kind::Target: step_target(pos, state); break;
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
            case Kind::TripwireHook:
            case Kind::Target:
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
            const auto key = key_of(pos);
            const auto known = comparator_strength_.find(key);
            const int last = known == comparator_strength_.end() ? 0 : known->second;
            if ((output > 0) == powered) {
                // The state only stores whether the comparator is on, so a change between
                // two nonzero levels has to wake the neighbours itself.
                if (output != last) {
                    comparator_strength_[key] = output;
                    block_changed(pos);
                }
                return;
            }
            comparator_strength_[key] = output;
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

        BlockWorld* world_ = nullptr;
        std::int32_t air_state_ = 0;
        std::int32_t min_y_ = -64;
        std::int32_t max_y_ = 319;
        RedstoneStates states_;
        StateAt state_at_;
        ChangeSink sink_;
        SoundSink sound_sink_;
        AnalogSource analog_source_;
        ResidentFn resident_;
        struct AnalogMemo {
            std::uint64_t key = 0;
            std::int32_t state = 0;
            std::int64_t tick = -1;
            int value = 0;
            bool valid = false;
        };
        mutable std::array<AnalogMemo, 4096> analog_memo_{};
        StateIndex index_;
        RedstoneScheduler scheduler_;
        Stats stats_;
        // Every delayed behaviour the engine tracks, keyed by cell. All of it is
        // memory-only: a server restart mid-pulse loses the pending jobs and these
        // timers, while the block states themselves persist through the world overlay.
        // Steady-state circuits rebuild on the next block change; only a component
        // caught mid-delay (a repeater's pending power, a torch's two tick wait, an
        // observer pulse, a lamp's four tick hold, a button's press) resets to its
        // last written state. Chunk unload is treated the same way: queued cells in a
        // column nobody ticks are dropped by the residency gate instead of reading
        // generated terrain and writing overlay nobody will read.
        CellMap<std::int64_t> changed_at_;
        CellMap<std::int64_t> torch_timer_;
        CellMap<std::vector<std::int64_t>> torch_toggles_;
        CellMap<std::int64_t> torch_burnout_;
        CellMap<std::int64_t> button_timer_;
        CellMap<PendingPower> pending_;
        CellMap<std::int64_t> lamp_timer_;
        CellMap<std::int32_t> observer_seen_;
        CellMap<int> watched_facing_;
        CellMap<BlockPos> daylight_seen_;
        CellMap<BlockPos> plate_held_;
        CellMap<int> plate_load_;
        CellMap<std::int64_t> plate_until_;
        CellMap<std::int64_t> pulse_until_;
        CellMap<std::int64_t> target_timer_;
        CellMap<int> comparator_strength_;
        const std::vector<EntityPos>* current_entities_ = nullptr;
        std::int64_t now_ = 0;
        std::int64_t time_of_day_ = 6000;
        bool ticking_ = false;
        mutable int probe_depth_ = 0;
        mutable CellMap<SkyColumn> sky_top_;
        mutable std::array<std::uint64_t, kCellCacheSize> cache_keys_{};
        mutable std::array<std::int32_t, kCellCacheSize> cache_states_{};
        mutable std::array<std::uint32_t, kCellCacheSize> cache_epochs_{};
        mutable std::uint32_t cell_epoch_ = 1;
    };


} // namespace terila::world
