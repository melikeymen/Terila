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

} // namespace terila::sdk
