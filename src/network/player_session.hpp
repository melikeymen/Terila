#pragma once

// The state a session owns in memory, in the shape the player file keeps it. A connection
// fills one of these from its own fields to write a file, and fills its fields back from one
// to read it, so a save and a relog are the same mapping instead of two that can drift.

#include "item/components.hpp"
#include "world/player_data.hpp"
#include "world/status_effect.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>

namespace terila::network {

    // Slots 0..26 are the main inventory and 27..35 the hotbar, the same order the window and
    // the other inventory paths use.
    inline constexpr std::int32_t kSessionSlots = terila::world::players::kProfileSlots;
    inline constexpr std::int32_t kSessionMaxStack = 64;
    // The hotbar is nine slots wide, so a file cannot point the held item outside it.
    inline constexpr std::int32_t kSessionHotbarSlots = 9;

    struct PlayerSession {
        struct Slot {
            std::int32_t item_id = 0;
            std::int32_t count = 0;
            bool has_components = false;
            terila::item::Components components;
        };

        int dimension = 0;
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        float yaw = 0.0f;
        float pitch = 0.0f;
        float health = 20.0f;
        std::int32_t food = 20;
        float saturation = 5.0f;
        std::int32_t experience_points = 0;
        std::int32_t experience_level = 0;
        int gamemode = 0;
        std::int32_t spawn_x = 0;
        std::int32_t spawn_y = 0;
        std::int32_t spawn_z = 0;
        bool spawn_exact = false;
        float spawn_yaw = 0.0f;
        float spawn_pitch = 0.0f;
        std::int32_t carried_slot = 0;
        std::array<Slot, kSessionSlots> slots{};
        std::vector<terila::world::ActiveEffect> effects;
    };

    // The file a session writes. Items are kept by name, so a re-extracted registry still
    // reads the stacks back; an id this registry cannot name has no name to keep and is left
    // out instead of written under an empty one.
    inline terila::world::players::Profile profile_of(const PlayerSession& session,
        const terila::data::RegistryData::ItemIds& items,
        const terila::data::RegistryData::ComponentIds* effect_ids = nullptr) {
        terila::world::players::Profile profile;
        profile.valid = true;
        profile.dimension = session.dimension;
        profile.x = session.x;
        profile.y = session.y;
        profile.z = session.z;
        profile.yaw = session.yaw;
        profile.pitch = session.pitch;
        profile.health = session.health;
        profile.food = session.food;
        profile.saturation = session.saturation;
        profile.experience_points = session.experience_points;
        profile.experience_level = session.experience_level;
        profile.gamemode = session.gamemode;
        profile.spawn_x = session.spawn_x;
        profile.spawn_y = session.spawn_y;
        profile.spawn_z = session.spawn_z;
        profile.spawn_exact = session.spawn_exact;
        profile.spawn_yaw = session.spawn_yaw;
        profile.spawn_pitch = session.spawn_pitch;
        profile.carried_slot = session.carried_slot;

        for (std::int32_t index = 0; index < kSessionSlots; ++index) {
            const PlayerSession::Slot& slot = session.slots[static_cast<std::size_t>(index)];
            if (slot.item_id == 0 || slot.count <= 0) {
                continue;
            }
            std::string name;
            for (const auto& [candidate, id] : items) {
                if (id == slot.item_id) {
                    name = candidate;
                    break;
                }
            }
            if (name.empty()) {
                LOG_DEBUG(Network, "the held stack id {} has no name, dropping it", slot.item_id);
                continue;
            }
            terila::world::players::Stack& saved =
                profile.slots[static_cast<std::size_t>(index)];
            saved.item = std::move(name);
            saved.count = slot.count;
            if (slot.has_components && !slot.components.empty()) {
                saved.components = slot.components;
                saved.has_components = true;
            }
        }

        // Effects are saved by name, like items; an id this build cannot name is left out.
        if (effect_ids != nullptr) {
            for (const auto& effect : session.effects) {
                std::string name;
                for (const auto& [candidate, id] : *effect_ids) {
                    if (id == effect.effect_id) {
                        name = candidate;
                        break;
                    }
                }
                if (name.empty()) {
                    continue;
                }
                terila::world::players::SavedEffect saved;
                saved.effect = std::move(name);
                saved.duration_ticks = effect.duration_ticks;
                saved.amplifier = effect.amplifier;
                saved.ambient = effect.ambient;
                saved.particles = effect.show_particles;
                saved.icon = effect.show_icon;
                profile.effects.push_back(std::move(saved));
            }
        }
        return profile;
    }

    // The session a file restores, with the names turned back into this build's ids. A name
    // the registry does not carry leaves its slot empty, which beats an id nothing can name.
    inline PlayerSession session_of(const terila::world::players::Profile& profile,
        const terila::data::RegistryData::ItemIds& items,
        const terila::data::RegistryData::ComponentIds* effect_ids = nullptr) {
        PlayerSession session;
        session.dimension = profile.dimension;
        session.x = profile.x;
        session.y = profile.y;
        session.z = profile.z;
        session.yaw = profile.yaw;
        session.pitch = profile.pitch;
        session.health = profile.health;
        session.food = profile.food;
        session.saturation = profile.saturation;
        session.experience_points = profile.experience_points;
        session.experience_level = profile.experience_level;
        // A file written by hand or by another build gets the same guards a packet would.
        session.gamemode = std::clamp(profile.gamemode, 0, 3);
        session.spawn_x = profile.spawn_x;
        session.spawn_y = profile.spawn_y;
        session.spawn_z = profile.spawn_z;
        session.spawn_exact = profile.spawn_exact;
        session.spawn_yaw = profile.spawn_yaw;
        session.spawn_pitch = profile.spawn_pitch;
        session.carried_slot =
            std::clamp<std::int32_t>(profile.carried_slot, 0, kSessionHotbarSlots - 1);

        for (std::size_t index = 0; index < profile.slots.size(); ++index) {
            const terila::world::players::Stack& saved = profile.slots[index];
            if (saved.item.empty() || saved.count <= 0) {
                continue;
            }
            const auto found = items.find(saved.item);
            if (found == items.end() || found->second == 0) {
                LOG_DEBUG(Network, "the saved stack '{}' is unknown, dropping it", saved.item);
                continue;
            }
            PlayerSession::Slot& slot = session.slots[index];
            slot.item_id = found->second;
            slot.count = std::min(saved.count, kSessionMaxStack);
            if (saved.has_components) {
                slot.components = saved.components;
                slot.has_components = !slot.components.empty();
            }
        }

        // A name the effect registry does not carry has no id to restore; a duration that
        // is neither forever nor positive cannot run, so both are dropped.
        if (effect_ids != nullptr) {
            for (const auto& saved : profile.effects) {
                const auto found = effect_ids->find(saved.effect);
                if (found == effect_ids->end()) {
                    continue;
                }
                if (saved.duration_ticks != terila::world::kInfiniteEffectTicks &&
                    saved.duration_ticks <= 0) {
                    continue;
                }
                terila::world::ActiveEffect effect;
                effect.effect_id = found->second;
                effect.duration_ticks = saved.duration_ticks;
                effect.amplifier = std::clamp<std::int32_t>(saved.amplifier, 0, 255);
                effect.ambient = saved.ambient;
                effect.show_particles = saved.particles;
                effect.show_icon = saved.icon;
                session.effects.push_back(effect);
            }
        }
        return session;
    }

} // namespace terila::network
