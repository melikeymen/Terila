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

    // One command a player typed, when the host called the plugin that registered that name.
    // The name lives at abi::kCommandAddress and the argument text in the event window, both
    // for the call that delivers them only. The arguments are everything after the name, so a
    // bare command carries none.
    struct CommandCall {
        std::int32_t sender = 0;
        std::string_view name;
        std::string_view args;
    };

    [[nodiscard]] inline CommandCall command_call(std::int32_t sender, std::uint32_t name,
        std::uint32_t name_length, std::uint32_t args, std::uint32_t args_length) noexcept {
        if (name_length > abi::kMaxCommandName) name_length = abi::kMaxCommandName;
        if (args_length > abi::kMaxEventText) args_length = abi::kMaxEventText;
        return CommandCall{ sender,
            std::string_view(reinterpret_cast<const char*>(static_cast<std::uintptr_t>(name)),
                name_length),
            std::string_view(reinterpret_cast<const char*>(static_cast<std::uintptr_t>(args)),
                args_length) };
    }

    // The export a plugin declares to answer the command it registered, granted with the same
    // command.register the name came from. Only the plugin that registered the word is called,
    // so a chat listener cannot answer for a command it does not own; answering 1 keeps the
    // server from reading the line as one of its own.
    //
    //   extern "C" std::int32_t terila_command(std::int32_t sender, std::uint32_t name,
    //       std::uint32_t name_length, std::uint32_t args, std::uint32_t args_length);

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

    // A block a player is about to break or place, granted as block.events. The arguments are
    // the player's entity id, the block coordinates and the state that would be removed or
    // placed; answering non-zero cancels the edit before the world changes.
    //
    //   extern "C" std::int32_t terila_block_break(std::int32_t entity, std::int32_t x,
    //       std::int32_t y, std::int32_t z, std::int32_t state);
    //   extern "C" std::int32_t terila_block_place(std::int32_t entity, std::int32_t x,
    //       std::int32_t y, std::int32_t z, std::int32_t state);

} // namespace terila::sdk
