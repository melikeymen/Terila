#pragma once

// What the host reads from the server: the online players, one row each, in an order the
// server fixes. The host never includes the network layer and the network layer never
// includes the host, so a call from a plugin into the server lands here instead of reaching
// across two subsystems.
//
// Both halves must agree on one order (the server sorts by entity id), so an index that count
// returned stays valid for read.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "terila/abi.hpp"

namespace terila::plugin {

    // The record that crosses the boundary is the SDK's PlayerView, declared once in the header
    // both halves compile against, so a field the host writes is the field a plugin reads.
    using PlayerView = terila::sdk::abi::PlayerView;

    inline constexpr std::int32_t kPlayerRecordSize =
        static_cast<std::int32_t>(sizeof(PlayerView));
    inline constexpr std::int32_t kPlayerNameSize =
        static_cast<std::int32_t>(sizeof(PlayerView::name));

    // One online player, in the host's own terms: the place and the mode come from the hub,
    // and the identity is what plugin state can key on.
    struct PlayerRow {
        std::int32_t entity = 0;
        std::int64_t player_id = 0;
        std::array<std::uint8_t, 16> uuid{};
        std::string name;
        std::int32_t dimension = 0;
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        std::int32_t game_mode = 0;
    };

    // The stable half of a uuid: its first eight bytes as written. A plugin keys its state on
    // this because the entity id a player holds today is not the one they hold after a relog.
    inline std::int64_t player_id_of(const std::array<std::uint8_t, 16>& uuid) noexcept {
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < 8; ++i) value = (value << 8) | uuid[i];
        return static_cast<std::int64_t>(value);
    }

    // The server's answer to "who is online". A missing read makes the two player functions
    // answer "unavailable" instead of failing a call.
    struct PlayerSource {
        std::function<std::size_t()> count;
        std::function<bool(std::size_t index, PlayerRow& row)> read;
    };

    // The window a plugin draws for one player. The three calls belong together: the open
    // answers the window id the plugin then writes slots on, and the same id closes it.
    using GuiOpen = std::function<std::int32_t(std::int32_t entity, std::int32_t rows,
        std::string_view title)>;
    using GuiSet = std::function<bool(std::int32_t entity, std::int32_t window,
        std::int32_t slot, std::int32_t item_id, std::int32_t count)>;
    using GuiClose = std::function<bool(std::int32_t entity, std::int32_t window)>;

    // The server's answer to "remove this player": the owning connection closes with the text
    // as the reason. A missing sink makes the kick function answer "unavailable".
    using PlayerKick = std::function<bool(std::int32_t entity, std::string_view reason)>;

    // The server's answer to "put this player here": the owning connection applies it. A
    // missing sink makes the teleport function answer "unavailable" instead of moving anyone.
    using PlayerTeleport = std::function<bool(std::int32_t entity, double x, double y, double z,
        double yaw, double pitch)>;

    // The server's answer to "what is at this cell": the edits on top of the generated world,
    // which is what a player standing there sees. A position no dimension holds answers
    // nothing, so a read outside the world is a refusal rather than a zero.
    struct WorldSource {
        std::function<bool(std::int32_t dimension, std::int32_t x, std::int32_t y,
            std::int32_t z, std::uint32_t& state)> state;
        std::function<bool(std::int32_t dimension, std::int32_t x, std::int32_t z,
            std::uint32_t& biome)> biome;
    };

    // The server's answer to "put this state there": the connection that holds the world
    // applies it the way a command does, so the overlay, the physics and the column that is
    // saved all follow. A dimension nobody is standing in has nothing to apply it with.
    using WorldWrite = std::function<bool(std::int32_t dimension, std::int32_t x,
        std::int32_t y, std::int32_t z, std::uint32_t state)>;

    // The server's answer about a player inventory: the connection that owns the slots
    // reads one, writes one and hands out a stack. A missing callback answers "unavailable".
    struct ItemAccess {
        std::function<bool(std::int32_t entity, std::int32_t index, std::int32_t& item_id,
            std::int32_t& count)> read;
        std::function<bool(std::int32_t entity, std::int32_t index, std::int32_t item_id,
            std::int32_t count)> write;
        std::function<bool(std::int32_t entity, std::int32_t item_id, std::int32_t count)> give;
    };

} // namespace terila::plugin
