#pragma once

#include "protocol/advancements.hpp"
#include "protocol/block.hpp"
#include "protocol/chat.hpp"
#include "protocol/handshake.hpp"
#include "protocol/login.hpp"
#include "protocol/menu.hpp"
#include "protocol/packet.hpp"
#include "protocol/play.hpp"
#include "protocol/player_state.hpp"
#include "protocol/primitives.hpp"
#include "protocol/status.hpp"
#include "protocol/string.hpp"
#include "protocol/suggestions.hpp"
#include "protocol/uuid.hpp"
#include "protocol/varint.hpp"
#include "tests/fuzz/text_probe.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace terila::test {

    // Feeds arbitrary bytes to every serverbound reader the handlers call. They may reject
    // anything, but they must never read outside the buffer or crash. Every reader of
    // `protocol/` is named here, so a new packet parser is one line away from coverage.
    inline void probe_protocol(const std::uint8_t* data, std::size_t size) {
        namespace protocol = terila::protocol;

        (void)protocol::read_varint(data, size);
        (void)protocol::read_string(data, size);
        (void)protocol::read_uint16(data, size);
        (void)protocol::read_int64(data, size);
        (void)protocol::read_float(data, size);
        (void)protocol::read_float(data, size, 4);
        (void)protocol::read_double(data, size);
        (void)protocol::read_double(data, size, 8);
        (void)protocol::unpack_block_pos(data, size);
        if (data != nullptr) {
            const std::string_view text{ reinterpret_cast<const char*>(data), size };
            (void)protocol::uuid_from_hex(text);
            (void)protocol::offline_uuid(std::string(text));
        }

        (void)protocol::read_packet(data, size);
        (void)protocol::read_handshake(data, size);
        (void)protocol::read_login_start(data, size);
        (void)protocol::read_status_request(data, size);
        (void)protocol::read_ping(data, size);
        (void)protocol::read_pong(data, size);
        (void)protocol::read_status_response(data, size);
        (void)protocol::read_container_click(data, size);
        (void)protocol::read_creative_slot(data, size);
        (void)protocol::read_use_item_on(data, size);
        (void)protocol::read_use_item(data, size);

        const std::vector<std::uint8_t> payload(data, data + size);
        (void)protocol::read_chat_command(payload);
        (void)protocol::read_player_abilities(payload);
        (void)protocol::read_client_command(payload);
        (void)protocol::read_interact(payload);
        (void)protocol::read_player_input(payload);
        (void)protocol::read_player_command(payload);
        (void)protocol::read_move_vehicle(payload);
        (void)protocol::read_command_suggestion(payload);
        (void)protocol::read_seen_advancements(payload);

        // Item stacks and component patches travel through the same string and NBT
        // readers, so the text side is part of this surface too.
        probe_text(data, size);
    }

} // namespace terila::test
