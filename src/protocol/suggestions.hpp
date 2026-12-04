#pragma once

#include "protocol/packet.hpp"
#include "protocol/packet_ids.hpp"
#include "protocol/string.hpp"
#include "protocol/varint.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace terila::protocol {

    // ServerboundCommandSuggestionPacket: the request number the answer repeats, then the
    // line as it stands in the box.
    struct CommandSuggestionRequest {
        std::int32_t request = 0;
        std::string command;
    };

    inline std::optional<CommandSuggestionRequest> read_command_suggestion(
        const std::vector<std::uint8_t>& payload) {
        if (payload.empty()) {
            return std::nullopt;
        }
        const auto request = read_varint(payload.data(), payload.size());
        if (!request.has_value() || request->consumed >= payload.size()) {
            return std::nullopt;
        }
        const auto command = read_string(payload.data() + request->consumed,
            payload.size() - request->consumed);
        if (!command.has_value()) {
            return std::nullopt;
        }
        return CommandSuggestionRequest{ request->value, command->value };
    }

    // ClientboundCommandSuggestionsPacket: the request, the span of the line the words
    // replace, and the words themselves, each of them without a tooltip.
    inline bool write_command_suggestions(std::vector<std::uint8_t>& output,
        std::int32_t request, std::size_t start, std::size_t length,
        const std::vector<std::string>& values) {
        std::vector<std::uint8_t> payload;
        write_varint(payload, request);
        write_varint(payload, static_cast<std::int32_t>(start));
        write_varint(payload, static_cast<std::int32_t>(length));
        write_varint(payload, static_cast<std::int32_t>(values.size()));
        for (const auto& value : values) {
            if (!write_string(payload, value)) {
                return false;
            }
            payload.push_back(0);
        }
        return write_packet(output, packet_ids().play_command_suggestions, payload);
    }

} // namespace terila::protocol
