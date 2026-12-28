#pragma once

#include "log/logger.hpp"
#include "protocol/packet.hpp"
#include "protocol/packet_ids.hpp"
#include "protocol/primitives.hpp"
#include "protocol/varint.hpp"

#include <cstdint>
#include <vector>

namespace terila::protocol {

    // The packet flag bits: ambient, particles and the HUD icon. The command's hideParticles
    // turns both the particles and the icon off, the way the game constructs its effect.
    inline std::uint8_t effect_flags(bool show_particles, bool show_icon, bool ambient) {
        std::uint8_t flags = 0;
        if (ambient) {
            flags |= 1;
        }
        if (show_particles) {
            flags |= 2;
        }
        if (show_icon) {
            flags |= 4;
        }
        return flags;
    }

    // entity id (varint), effect registry id (varint), amplifier (varint), duration in ticks
    // (varint, -1 for forever), flags (byte). The client takes the effect id as a registry
    // id of minecraft:mob_effect.
    inline bool write_update_mob_effect(std::vector<std::uint8_t>& output,
        std::int32_t entity_id, std::int32_t effect_id, std::int32_t amplifier,
        std::int32_t duration_ticks, std::uint8_t flags)
    {
        std::vector<std::uint8_t> payload;
        write_varint(payload, entity_id);
        write_varint(payload, effect_id);
        write_varint(payload, amplifier);
        write_varint(payload, duration_ticks);
        payload.push_back(flags);
        if (!write_packet(output, packet_ids().play_update_mob_effect, payload)) {
            LOG_WARN(Protocol, "write_update_mob_effect: failed (entity={}, effect={})",
                entity_id, effect_id);
            return false;
        }
        return true;
    }

    // entity id (varint), effect registry id (varint).
    inline bool write_remove_mob_effect(std::vector<std::uint8_t>& output,
        std::int32_t entity_id, std::int32_t effect_id)
    {
        std::vector<std::uint8_t> payload;
        write_varint(payload, entity_id);
        write_varint(payload, effect_id);
        if (!write_packet(output, packet_ids().play_remove_mob_effect, payload)) {
            LOG_WARN(Protocol, "write_remove_mob_effect: failed (entity={}, effect={})",
                entity_id, effect_id);
            return false;
        }
        return true;
    }

} // namespace terila::protocol
