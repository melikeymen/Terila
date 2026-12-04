#pragma once

// What the host reads from the server: the online players, one row each, in an order the
// server fixes. The host never includes the network layer and the network layer never
// includes the host, so a call from a plugin into the server lands here instead of reaching
// across two subsystems.
//
// Both halves must agree on one order (the server sorts by entity id), so an index that count
// returned stays valid for read.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace terila::plugin {

    // One online player as player.read reports it. The record is a fixed size so the guest can
    // size its own buffer, little-endian throughout:
    //
    //   0  i32  entity id
    //   4  name, 32 bytes, NUL padded (a longer name is truncated to 31 bytes)
    //   36 i32  dimension
    //   40 f64  x, 48 f64 y, 56 f64 z
    inline constexpr std::int32_t kPlayerRecordSize = 64;
    inline constexpr std::int32_t kPlayerNameSize = 32;

    struct PlayerRow {
        std::int32_t entity = 0;
        std::string name;
        std::int32_t dimension = 0;
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
    };

    // The server's answer to "who is online". A missing read makes the two player functions
    // answer "unavailable" instead of failing a call.
    struct PlayerSource {
        std::function<std::size_t()> count;
        std::function<bool(std::size_t index, PlayerRow& row)> read;
    };

} // namespace terila::plugin
