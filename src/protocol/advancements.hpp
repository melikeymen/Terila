#pragma once

// The advancement packets: the tree with its progress on the way out, and the tab a client
// says it opened on the way in. Both are read against the game's stream codecs, which is why
// the field order here is the one the packet carries rather than the one the data pack uses.

#include "log/logger.hpp"
#include "protocol/packet.hpp"
#include "protocol/packet_ids.hpp"
#include "protocol/primitives.hpp"
#include "protocol/string.hpp"
#include "protocol/varint.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace terila::protocol {

    struct AdvancementDisplayWire {
        // Two chat components, already in the network tag form the client decodes.
        std::vector<std::uint8_t> title;
        std::vector<std::uint8_t> description;
        std::int32_t icon_item = 0;
        std::int32_t icon_count = 1;
        // 0 task, 1 challenge, 2 goal.
        std::int32_t frame = 0;
        bool toast = true;
        bool hidden = false;
        std::string background;
    };

    struct AdvancementWire {
        std::string id;
        std::string parent;
        std::optional<AdvancementDisplayWire> display;
        std::vector<std::vector<std::string>> requirements;
        bool telemetry = false;
        float x = 0.0f;
        float y = 0.0f;
    };

    struct AdvancementProgressWire {
        std::string id;
        // One entry per finished criterion, with the moment it was finished.
        std::vector<std::pair<std::string, std::int64_t>> criteria;
    };

    namespace detail {

        inline void write_advancement_component(std::vector<std::uint8_t>& payload,
            const std::vector<std::uint8_t>& component) {
            payload.insert(payload.end(), component.begin(), component.end());
        }

        inline void write_advancement_display(std::vector<std::uint8_t>& payload,
            const AdvancementDisplayWire& display) {
            write_advancement_component(payload, display.title);
            write_advancement_component(payload, display.description);

            // An item template, not a stack: the item comes before the count.
            write_varint(payload, display.icon_item);
            write_varint(payload, display.icon_count);
            // An empty component patch, so the icon keeps the components its item defines.
            // A patch is two lists, the components added and the ones removed, and each one
            // carries its own count: writing a single zero leaves the reader a byte short and
            // every field after the icon lands on the wrong boundary.
            write_varint(payload, 0);
            write_varint(payload, 0);

            write_varint(payload, display.frame);

            std::int32_t flags = 0;
            const bool has_background = !display.background.empty();
            if (has_background) {
                flags |= 1;
            }
            if (display.toast) {
                flags |= 2;
            }
            if (display.hidden) {
                flags |= 4;
            }
            write_int32(payload, flags);
            if (has_background) {
                write_string(payload, display.background);
            }
        }

    } // namespace detail

    // A tree update: `reset` asks the client to drop what it holds first, which is how a
    // login sends the whole tree in one packet.
    inline bool write_update_advancements(std::vector<std::uint8_t>& output, bool reset,
        const std::vector<AdvancementWire>& added, const std::vector<std::string>& removed,
        const std::vector<AdvancementProgressWire>& progress, bool show_advancements) {
        std::vector<std::uint8_t> payload;
        payload.push_back(static_cast<std::uint8_t>(reset ? 1 : 0));

        write_varint(payload, static_cast<std::int32_t>(added.size()));
        for (const auto& advancement : added) {
            write_string(payload, advancement.id);

            payload.push_back(static_cast<std::uint8_t>(advancement.parent.empty() ? 0 : 1));
            if (!advancement.parent.empty()) {
                write_string(payload, advancement.parent);
            }

            payload.push_back(static_cast<std::uint8_t>(advancement.display.has_value() ? 1 : 0));
            if (advancement.display.has_value()) {
                detail::write_advancement_display(payload, *advancement.display);
            }

            write_varint(payload, static_cast<std::int32_t>(advancement.requirements.size()));
            for (const auto& group : advancement.requirements) {
                write_varint(payload, static_cast<std::int32_t>(group.size()));
                for (const auto& name : group) {
                    write_string(payload, name);
                }
            }

            payload.push_back(static_cast<std::uint8_t>(advancement.telemetry ? 1 : 0));
            write_float(payload, advancement.x);
            write_float(payload, advancement.y);
        }

        write_varint(payload, static_cast<std::int32_t>(removed.size()));
        for (const auto& id : removed) {
            write_string(payload, id);
        }

        write_varint(payload, static_cast<std::int32_t>(progress.size()));
        for (const auto& entry : progress) {
            write_string(payload, entry.id);
            write_varint(payload, static_cast<std::int32_t>(entry.criteria.size()));
            for (const auto& [name, millis] : entry.criteria) {
                write_string(payload, name);
                payload.push_back(1);
                write_int64(payload, millis);
            }
        }

        payload.push_back(static_cast<std::uint8_t>(show_advancements ? 1 : 0));

        if (!write_packet(output, packet_ids().play_update_advancements, payload)) {
            LOG_WARN(Protocol, "write_update_advancements: failed ({} advancements, {} bytes)",
                added.size(), payload.size());
            return false;
        }
        return true;
    }

    // The tab a client opened or the screen it closed. The server only needs to know that
    // the player has looked at the tree at least once.
    struct SeenAdvancements {
        std::int32_t action = 0;
        std::string tab;
    };

    inline std::optional<SeenAdvancements> read_seen_advancements(
        const std::vector<std::uint8_t>& payload) {
        const auto action = read_varint(payload.data(), payload.size());
        if (!action.has_value()) {
            LOG_WARN(Protocol, "read_seen_advancements: no action");
            return std::nullopt;
        }
        SeenAdvancements seen;
        seen.action = action->value;
        // Only an opened tab names one; a closed screen carries nothing behind the action.
        if (seen.action == 0) {
            const auto tab = read_string(payload.data() + action->consumed,
                payload.size() - action->consumed);
            if (!tab.has_value()) {
                LOG_WARN(Protocol, "read_seen_advancements: opened tab without an id");
                return std::nullopt;
            }
            seen.tab = tab->value;
        }
        return seen;
    }

} // namespace terila::protocol
