#pragma once

#include "protocol/string.hpp"
#include "protocol/varint.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace terila::protocol {

    // The bits of the skin customisation mask the client keeps for its model. A shown part
    // has its bit set in the byte carried by the player's entity data.
    inline constexpr std::uint8_t kModelPartCapeMask = 1u << 0;
    inline constexpr std::uint8_t kModelPartJacketMask = 1u << 1;
    inline constexpr std::uint8_t kModelPartLeftSleeveMask = 1u << 2;
    inline constexpr std::uint8_t kModelPartRightSleeveMask = 1u << 3;
    inline constexpr std::uint8_t kModelPartLeftPantsMask = 1u << 4;
    inline constexpr std::uint8_t kModelPartRightPantsMask = 1u << 5;
    inline constexpr std::uint8_t kModelPartHatMask = 1u << 6;

    inline constexpr std::int32_t kMainHandLeft = 0;
    inline constexpr std::int32_t kMainHandRight = 1;

    inline bool shows_model_part(std::uint8_t customisation, std::uint8_t part_mask) {
        return (customisation & part_mask) == part_mask;
    }

    // ServerboundClientInformationPacket. The client sends it on entering configuration and
    // again from play when an option changes. The skin customisation byte is the one the
    // client shows for its own model; the server has to forward it for other players to see
    // the cape and the outer skin layers. Values match the fields in the order the client
    // writes them.
    struct ClientInformation {
        std::string language = "en_us";
        std::int8_t view_distance = 2;
        std::int32_t chat_visibility = 0;
        bool chat_colors = true;
        std::uint8_t model_customisation = 0;
        std::int32_t main_hand = kMainHandRight;
        bool text_filtering_enabled = false;
        bool allows_listing = false;
        std::int32_t particle_status = 0;
    };

    inline std::optional<ClientInformation> read_client_information(
        const std::uint8_t* data, std::size_t length) {
        if (data == nullptr) {
            return std::nullopt;
        }
        ClientInformation info;
        std::size_t offset = 0;

        const auto language = read_string(data, length);
        if (!language || language->value.size() > 16) {
            return std::nullopt;
        }
        info.language = language->value;
        offset += language->consumed;

        if (offset >= length) {
            return std::nullopt;
        }
        info.view_distance = static_cast<std::int8_t>(data[offset++]);

        const auto chat = read_varint(data + offset, length - offset);
        if (!chat) {
            return std::nullopt;
        }
        // Chat visibility wraps unknown ids, the way the game's id map does.
        info.chat_visibility = ((chat->value % 3) + 3) % 3;
        offset += chat->consumed;

        if (offset >= length) {
            return std::nullopt;
        }
        info.chat_colors = data[offset++] != 0;

        if (offset >= length) {
            return std::nullopt;
        }
        info.model_customisation = data[offset++];

        const auto hand = read_varint(data + offset, length - offset);
        if (!hand) {
            return std::nullopt;
        }
        // HumanoidArm resolves unknown ids to LEFT, the way the game's id map does.
        info.main_hand = hand->value == kMainHandLeft || hand->value == kMainHandRight
            ? hand->value : kMainHandLeft;
        offset += hand->consumed;

        if (offset >= length) {
            return std::nullopt;
        }
        info.text_filtering_enabled = data[offset++] != 0;

        if (offset >= length) {
            return std::nullopt;
        }
        info.allows_listing = data[offset++] != 0;

        const auto particles = read_varint(data + offset, length - offset);
        if (!particles) {
            return std::nullopt;
        }
        info.particle_status = ((particles->value % 3) + 3) % 3;
        return info;
    }

} // namespace terila::protocol
