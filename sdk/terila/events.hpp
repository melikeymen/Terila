#pragma once

#include <cstdint>
#include <string_view>

#include "terila/abi.hpp"

// What the host hands a plugin when something happens. The text of an event lives in the
// host's window in guest memory (abi::kEventAddress) and only for the call that delivers it,
// so a handler reads it, copies what it wants to keep, and returns.

namespace terila::sdk {

    // One chat line, slash included, and the entity id of the player who typed it.
    struct ChatLine {
        std::int32_t sender = 0;
        std::string_view text;
    };

    // The handler's view of the arguments the host passed. A length the host would not write
    // is clamped, so a wrong number cannot reach past the window.
    [[nodiscard]] inline ChatLine chat_line(std::int32_t sender, std::uint32_t address,
        std::uint32_t length) noexcept {
        if (length > abi::kMaxEventText) length = abi::kMaxEventText;
        const auto* text = reinterpret_cast<const char*>(static_cast<std::uintptr_t>(address));
        return ChatLine{ sender, std::string_view(text, length) };
    }

    // The export a plugin declares to receive chat lines; it exists only when the plugin was
    // granted chat.receive. Answering 1 means the plugin took the line.
    //
    //   extern "C" std::int32_t terila_chat(std::int32_t sender, std::uint32_t text,
    //       std::uint32_t length);

    // One client packet the plugin asked to see. The payload lives in the host's packet window
    // for the call that delivers it, and a packet longer than the window arrives cut to
    // abi::kMaxPacketBytes bytes; length is what the host actually copied.
    struct PacketView {
        std::int32_t id = 0;
        std::uint32_t length = 0;
        const std::uint8_t* payload = nullptr;
    };

    [[nodiscard]] inline PacketView packet_view(std::int32_t id, std::uint32_t address,
        std::uint32_t length) noexcept {
        if (length > abi::kMaxPacketBytes) length = abi::kMaxPacketBytes;
        return PacketView{ id, length, reinterpret_cast<const std::uint8_t*>(
            static_cast<std::uintptr_t>(address)) };
    }

    // The export a plugin declares to see the ids it watched, granted as packet.read. It is
    // called before the server acts on the packet, and an answer other than zero drops the
    // packet when that id was named with Packets::cancel and packet.cancel was granted; for a
    // watched id the answer means nothing.
    //
    //   extern "C" std::int32_t terila_packet(std::int32_t id, std::uint32_t payload,
    //       std::uint32_t length);

    // The exports a plugin declares to hear about players arriving and leaving, granted as
    // player.events. The argument is the entity id the players service reports: on a join the
    // record can still be read, on a leave it is already gone. Neither answers anything, so
    // the return value is ignored.
    //
    //   extern "C" std::int32_t terila_join(std::int32_t entity);
    //   extern "C" std::int32_t terila_leave(std::int32_t entity);
    //
    // A timer that came due, granted as scheduler.timer. The argument is the id the scheduler
    // service gave out, so one export serves every timer the plugin holds. It is called on the
    // server's tick thread, after the clock moved, and its return value is ignored.
    //
    //   extern "C" std::int32_t terila_tick(std::int32_t timer);
    //
    // A click on a window the plugin opened, for gui.open:
    //   extern "C" std::int32_t terila_gui_click(std::int32_t gui, std::int32_t slot,
    //       std::int32_t button);

} // namespace terila::sdk
