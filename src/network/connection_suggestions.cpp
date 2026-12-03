#include "network/connection.hpp"

#include "commands/suggestions.hpp"
#include "protocol/suggestions.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace terila::network {

    // The client asks as it types whenever an argument carries the ask_server provider, and
    // an answer with no words is what clears the list it is showing.
    void Connection::handle_command_suggestion(const std::vector<std::uint8_t>& payload) {
        const auto request = terila::protocol::read_command_suggestion(payload);
        if (!request.has_value()) {
            LOG_WARN(Network, "invalid command_suggestion ({} bytes)", payload.size());
            return;
        }
        if (data_.advancements == nullptr) {
            return;
        }

        const auto done = terila::commands::suggest_advancement(*data_.advancements,
            request->command);

        std::vector<std::uint8_t> out;
        if (!terila::protocol::write_command_suggestions(out, request->request, done.start,
                done.length, done.values)) {
            LOG_WARN(Network, "{}: suggestion answer for '{}' failed", username_,
                request->command);
            return;
        }
        send(std::move(out));
        LOG_TRACE(Network, "{} typed '{}', {} words offered", username_, request->command,
            done.values.size());
    }

} // namespace terila::network
