#pragma once

// The packets that carry a player's own state: health, experience, the world clock, death
// and respawn.
// Field layouts follow ClientboundSetHealthPacket, ClientboundSetTimePacket,
// ClientboundPlayerCombatKillPacket, ClientboundRespawnPacket and ServerboundClientCommandPacket
// of the decompiled server.

#include "log/logger.hpp"
#include "nbt/nbt_text.hpp"
#include "protocol/packet.hpp"
#include "protocol/packet_ids.hpp"
#include "protocol/primitives.hpp"
#include "protocol/string.hpp"
#include "protocol/varint.hpp"
#include "version/features.hpp"

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace terila::protocol {

    // LEB128 for a 64 bit value (ByteBufCodecs.VAR_LONG); the clock state is the only place
    // 26.3 uses one.
    inline void write_var_long(std::vector<std::uint8_t>& output, std::int64_t value) {
        auto bits = static_cast<std::uint64_t>(value);
        while (true) {
            if ((bits & ~0x7Full) == 0) {
                output.push_back(static_cast<std::uint8_t>(bits));
                return;
            }
            output.push_back(static_cast<std::uint8_t>((bits & 0x7Full) | 0x80ull));
            bits >>= 7;
        }
    }

    // health (float), food (varint), saturation (float).
    inline bool write_set_health(std::vector<std::uint8_t>& output, float health, int food,
        float saturation) {
        std::vector<std::uint8_t> payload;
        write_float(payload, health);
        write_varint(payload, food);
        write_float(payload, saturation);
        if (!write_packet(output, packet_ids().play_set_health, payload)) {
            LOG_WARN(Protocol, "write_set_health: failed");
            return false;
        }
        return true;
    }

    // experience bar (float, 0..1), level (varint), total points (varint).
    inline bool write_set_experience(std::vector<std::uint8_t>& output, float progress,
        std::int32_t level, std::int32_t total) {
        std::vector<std::uint8_t> payload;
        write_float(payload, progress);
        write_varint(payload, level);
        write_varint(payload, total);
        if (!write_packet(output, packet_ids().play_set_experience, payload)) {
            LOG_WARN(Protocol, "write_set_experience: failed");
            return false;
        }
        return true;
    }

    // game time (long), then the clock map: one entry for the overworld clock (registry id
    // 0), whose state is var-long total ticks, float partial tick, float rate.
    inline bool write_set_time(std::vector<std::uint8_t>& output, std::int64_t game_time,
        std::int64_t time_of_day) {
        std::vector<std::uint8_t> payload;
        write_int64(payload, game_time);
        write_varint(payload, 1);
        write_varint(payload, 0);            // minecraft:overworld world clock
        write_var_long(payload, time_of_day);
        write_float(payload, 0.0f);          // partial tick
        write_float(payload, 1.0f);          // rate: the clock keeps running
        if (!write_packet(output, packet_ids().play_set_time, payload)) {
            LOG_WARN(Protocol, "write_set_time: failed");
            return false;
        }
        return true;
    }

    // The death screen: the player id and the component that is shown as the cause.
    inline bool write_player_combat_kill(std::vector<std::uint8_t>& output,
        std::int32_t player_id, std::string_view message) {
        std::vector<std::uint8_t> payload;
        write_varint(payload, player_id);
        const auto component = terila::nbt::text_component_nbt(std::string(message));
        payload.insert(payload.end(), component.begin(), component.end());
        if (!write_packet(output, packet_ids().play_player_combat_kill, payload)) {
            LOG_WARN(Protocol, "write_player_combat_kill: failed");
            return false;
        }
        return true;
    }

    // CommonPlayerSpawnInfo (dimension type, dimension, gamemode, previous gamemode, flat,
    // last death, portal cooldown, sea level) followed by dataToKeep. The bytes mirror
    // write_login_play, which the client already accepts for the first spawn.
    inline bool write_respawn(std::vector<std::uint8_t>& output, const std::string& dimension,
        std::int64_t seed, std::uint8_t gamemode, int sea_level,
        std::int32_t dimension_type = 0) {
        std::vector<std::uint8_t> payload;
        write_varint(payload, dimension_type);
        write_string(payload, dimension);
#ifdef TERILA_HAS_SPAWN_INFO_WITHOUT_SEED
        // The release dropped the seed from the spawn info; only the two fields below moved on.
        (void)seed;
#else
        write_int64(payload, seed);
#endif
        payload.push_back(gamemode);
        payload.push_back(0);                // previous gamemode: absent
#ifndef TERILA_HAS_SPAWN_INFO_WITHOUT_SEED
        payload.push_back(0);                // isDebug
#endif
        payload.push_back(0);                // isFlat
        payload.push_back(0);                // last death location: absent
        write_varint(payload, 0);            // portal cooldown
        write_varint(payload, sea_level);
        payload.push_back(0);                // dataToKeep: nothing

        if (!write_packet(output, packet_ids().play_respawn, payload)) {
            LOG_WARN(Protocol, "write_respawn: failed");
            return false;
        }
        return true;
    }

    // ServerboundClientCommandPacket.Action: 0 is "perform respawn", 1 "request stats".
    inline std::optional<std::int32_t> read_client_command(const std::vector<std::uint8_t>& payload) {
        const auto action = read_varint(payload.data(), payload.size());
        if (!action) {
            return std::nullopt;
        }
        return action->value;
    }

    // ServerboundInteractPacket: entity id, hand, the click position (three floats) and the
    // secondary-action flag.
    struct Interact {
        std::int32_t entity_id = 0;
        std::int32_t hand = 0;
        bool secondary = false;
    };

    inline std::optional<Interact> read_interact(const std::vector<std::uint8_t>& payload) {
        std::size_t offset = 0;
        const auto entity = read_varint(payload.data(), payload.size());
        if (!entity) {
            return std::nullopt;
        }
        offset += entity->consumed;

        const auto hand = read_varint(payload.data() + offset, payload.size() - offset);
        if (!hand) {
            return std::nullopt;
        }
        offset += hand->consumed;
        offset += 12;   // the click position: three floats

        Interact out;
        out.entity_id = entity->value;
        out.hand = hand->value;
        out.secondary = offset < payload.size() && payload[offset] != 0;
        return out;
    }

    // ServerboundPlayerInputPacket: one byte of flags, bit 0 forward, 1 backward, 2 left,
    // 3 right, 4 jump, 5 shift, 6 sprint.
    struct PlayerInput {
        bool forward = false;
        bool backward = false;
        bool left = false;
        bool right = false;
        bool jump = false;
        bool sneak = false;
        bool sprint = false;
    };

    inline std::optional<PlayerInput> read_player_input(const std::vector<std::uint8_t>& payload) {
        if (payload.empty()) {
            return std::nullopt;
        }
        const std::uint8_t flags = payload[0];
        PlayerInput input;
        input.forward = (flags & 0x01) != 0;
        input.backward = (flags & 0x02) != 0;
        input.left = (flags & 0x04) != 0;
        input.right = (flags & 0x08) != 0;
        input.jump = (flags & 0x10) != 0;
        input.sneak = (flags & 0x20) != 0;
        input.sprint = (flags & 0x40) != 0;
        return input;
    }

    // ServerboundPlayerCommandPacket: the entity, then the action. 0 is the shift press,
    // which is how a rider asks to be put down.
    inline std::optional<std::int32_t> read_player_command(const std::vector<std::uint8_t>& payload) {
        const auto entity = read_varint(payload.data(), payload.size());
        if (!entity) {
            return std::nullopt;
        }
        const auto action = read_varint(payload.data() + entity->consumed,
            payload.size() - entity->consumed);
        if (!action) {
            return std::nullopt;
        }
        return action->value;
    }

    // ServerboundMoveVehiclePacket: position, yaw, pitch and whether the hull is on ground.
    struct MoveVehicle {
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        float yaw = 0.0f;
        float pitch = 0.0f;
        bool on_ground = false;
    };

    inline std::optional<MoveVehicle> read_move_vehicle(const std::vector<std::uint8_t>& payload) {
        if (payload.size() < 33) {
            return std::nullopt;
        }
        const auto x = read_double(payload.data(), payload.size(), 0);
        const auto y = read_double(payload.data(), payload.size(), 8);
        const auto z = read_double(payload.data(), payload.size(), 16);
        const auto yaw = read_float(payload.data(), payload.size(), 24);
        const auto pitch = read_float(payload.data(), payload.size(), 28);
        if (!x || !y || !z || !yaw || !pitch) {
            return std::nullopt;
        }
        MoveVehicle out;
        out.x = *x;
        out.y = *y;
        out.z = *z;
        out.yaw = *yaw;
        out.pitch = *pitch;
        out.on_ground = payload[32] != 0;
        return out;
    }

} // namespace terila::protocol
