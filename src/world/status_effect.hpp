#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace terila::world {

    // Infinite effects keep this duration in the packet and never count down.
    inline constexpr std::int32_t kInfiniteEffectTicks = -1;

    // One effect a living player carries: what it is, how long it still lasts, how strong
    // it is, and how the client draws it.
    struct ActiveEffect {
        std::int32_t effect_id = 0;
        std::int32_t duration_ticks = 0;
        std::int32_t amplifier = 0;
        bool show_particles = true;
        bool show_icon = true;
        bool ambient = false;
    };

    // The three effects the game finishes at once instead of keeping on the entity, named
    // without the namespace so both "saturation" and "minecraft:saturation" answer.
    inline bool is_instant_effect(std::string_view id) {
        if (const auto colon = id.find(':'); colon != std::string_view::npos) {
            id.remove_prefix(colon + 1);
        }
        return id == "instant_health" || id == "instant_damage" || id == "saturation";
    }

    // The active effects of one player. The command side decides the values, the network
    // side turns each change into a packet, and this holds only the rule that decides which
    // application wins and when a duration runs out.
    class EffectSet {
    public:
        // A stronger amplifier takes the slot, and at equal strength only a longer or equal
        // duration does; a weaker or shorter one changes nothing.
        bool apply(const ActiveEffect& incoming) {
            const auto found = effects_.find(incoming.effect_id);
            if (found == effects_.end()) {
                effects_.emplace(incoming.effect_id, incoming);
                return true;
            }
            const ActiveEffect& current = found->second;
            if (incoming.amplifier < current.amplifier) {
                return false;
            }
            if (incoming.amplifier == current.amplifier &&
                remaining_length(incoming.duration_ticks) <
                    remaining_length(current.duration_ticks)) {
                return false;
            }
            found->second = incoming;
            return true;
        }

        bool remove(std::int32_t effect_id) { return effects_.erase(effect_id) > 0; }

        std::vector<ActiveEffect> clear() {
            std::vector<ActiveEffect> removed = snapshot();
            effects_.clear();
            return removed;
        }

        // One server tick: finite effects lose a tick and the ones that reach zero leave.
        // The returned ids are sorted so the remove packets have one order.
        std::vector<std::int32_t> advance_tick() {
            std::vector<std::int32_t> expired;
            for (auto it = effects_.begin(); it != effects_.end();) {
                if (it->second.duration_ticks == kInfiniteEffectTicks) {
                    ++it;
                    continue;
                }
                if (it->second.duration_ticks <= 1) {
                    expired.push_back(it->first);
                    it = effects_.erase(it);
                    continue;
                }
                --it->second.duration_ticks;
                ++it;
            }
            std::sort(expired.begin(), expired.end());
            return expired;
        }

        const ActiveEffect* find(std::int32_t effect_id) const {
            const auto found = effects_.find(effect_id);
            return found == effects_.end() ? nullptr : &found->second;
        }

        std::vector<ActiveEffect> snapshot() const {
            std::vector<ActiveEffect> out;
            out.reserve(effects_.size());
            for (const auto& [id, effect] : effects_) {
                out.push_back(effect);
            }
            std::sort(out.begin(), out.end(), [](const ActiveEffect& a, const ActiveEffect& b) {
                return a.effect_id < b.effect_id;
            });
            return out;
        }

        bool empty() const noexcept { return effects_.empty(); }
        std::size_t size() const noexcept { return effects_.size(); }

    private:
        static std::int64_t remaining_length(std::int32_t duration_ticks) {
            return duration_ticks == kInfiniteEffectTicks
                ? std::numeric_limits<std::int64_t>::max()
                : static_cast<std::int64_t>(duration_ticks);
        }

        std::unordered_map<std::int32_t, ActiveEffect> effects_;
    };

} // namespace terila::world
