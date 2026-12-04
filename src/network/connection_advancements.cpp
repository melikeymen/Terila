#include "network/connection.hpp"

#include "protocol/advancements.hpp"
#include "world/advancements.hpp"

#include <chrono>
#include <utility>

namespace terila::network {

    namespace {

        std::int64_t now_millis() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
        }

        terila::protocol::AdvancementDisplayWire wire_of(
            const terila::world::advancements::Display& display) {
            terila::protocol::AdvancementDisplayWire wire;
            wire.title = display.title;
            wire.description = display.description;
            wire.icon_item = display.icon_item;
            wire.icon_count = display.icon_count;
            wire.frame = display.frame;
            wire.toast = display.toast;
            wire.hidden = display.hidden;
            wire.background = display.background;
            return wire;
        }

    } // namespace

    bool Connection::send_advancements(bool reset) {
        if (data_.advancements == nullptr) {
            LOG_DEBUG(Network, "{}: no advancement tree to send", username_);
            return false;
        }

        const auto& tree = *data_.advancements;
        std::vector<protocol::AdvancementWire> added;
        for (const auto* advancement : tree.visible()) {
            protocol::AdvancementWire wire;
            wire.id = advancement->id;
            wire.parent = advancement->parent;
            if (advancement->display.has_value()) {
                wire.display = wire_of(*advancement->display);
            }
            wire.requirements = advancement->requirements;
            wire.telemetry = advancement->telemetry;
            wire.x = advancement->x;
            wire.y = advancement->y;
            added.push_back(std::move(wire));
        }

        // Only the criteria of an advancement the client was told about can be sent back: a
        // file from another data pack may name one this build does not have, and one without
        // a display is never in the tree at all.
        std::vector<protocol::AdvancementProgressWire> progress;
        for (const auto& [id, criteria] : advancement_progress_.criteria) {
            const auto* known = tree.find(id);
            if (criteria.empty() || known == nullptr || !known->display.has_value()) {
                continue;
            }
            protocol::AdvancementProgressWire entry;
            entry.id = id;
            entry.criteria.reserve(criteria.size());
            for (const auto& [name, millis] : criteria) {
                entry.criteria.emplace_back(name, millis);
            }
            progress.push_back(std::move(entry));
        }

        std::vector<std::uint8_t> out;
        if (!protocol::write_update_advancements(out, reset, added, {}, progress, true)) {
            return false;
        }
        const auto bytes = out.size();
        send(std::move(out));
        LOG_DEBUG(Network, "{}: {} advancements and {} finished ones sent ({} bytes)", username_,
            added.size(), progress.size(), bytes);
        return true;
    }

    void Connection::check_inventory_advancements() {
        if (data_.advancements == nullptr) {
            return;
        }

        std::vector<terila::world::advancements::InventoryItem> items;
        // An open window keeps the player's own stacks in its own copy, so a crafted or
        // smelted item sits there and nowhere else until the window closes. Reading that
        // copy is what lets such an item finish a criterion at once.
        const auto collect = [&items, this](std::int32_t item_id, std::int32_t count) {
            if (item_id == 0 || count <= 0) {
                return;
            }
            items.push_back({ data_.advancements->item_name(item_id), count });
        };
        if (menu_open_) {
            const std::int32_t offset = menu_player_offset();
            for (std::int32_t index = offset; index < offset + kInventorySlots; ++index) {
                const auto& slot = menu_slots_[static_cast<std::size_t>(index)];
                collect(slot.item_id, slot.count);
            }
        }
        else {
            for (const auto& slot : inventory_) {
                collect(slot.item_id, slot.count);
            }
        }
        if (items.empty()) {
            return;
        }

        const auto granted = data_.advancements->observe_inventory(items, advancement_progress_,
            now_millis());
        if (granted.empty()) {
            return;
        }

        // The change is sent on its own, so the client updates one branch instead of being
        // handed the tree again.
        std::vector<protocol::AdvancementProgressWire> progress;
        for (const auto& [advancement, criterion] : granted) {
            const auto* known = data_.advancements->find(advancement);
            if (known == nullptr || !known->display.has_value()) {
                // An advancement the client is never shown keeps its progress on the server
                // only; there is no node on the client to attach it to.
                LOG_DEBUG(Network, "{} finished the hidden {}/{}", username_, advancement,
                    criterion);
                continue;
            }
            protocol::AdvancementProgressWire entry;
            entry.id = advancement;
            const auto done = advancement_progress_.of(advancement);
            for (const auto& [name, millis] : done) {
                entry.criteria.emplace_back(name, millis);
            }
            progress.push_back(std::move(entry));
            LOG_DEBUG(Network, "{} finished {}/{}", username_, advancement, criterion);
        }

        std::vector<std::uint8_t> out;
        if (protocol::write_update_advancements(out, false, {}, {}, progress, true)) {
            send(std::move(out));
        }
    }

    void Connection::send_advancement_state(std::string_view advancement) {
        if (data_.advancements == nullptr) {
            return;
        }
        const auto* known = data_.advancements->find(advancement);
        if (known == nullptr || !known->display.has_value()) {
            return;
        }

        // The client replaces the whole progress of the advancement, so every criterion
        // that is still done is written, in the order the tree lists them.
        const auto done = advancement_progress_.of(advancement);
        protocol::AdvancementProgressWire entry;
        entry.id = known->id;
        for (const auto& criterion : known->criteria) {
            const auto found = done.find(criterion.name);
            if (found != done.end()) {
                entry.criteria.emplace_back(found->first, found->second);
            }
        }

        std::vector<std::uint8_t> out;
        if (protocol::write_update_advancements(out, false, {}, {}, { entry }, true)) {
            send(std::move(out));
        }
    }

    bool Connection::apply_advancement(std::string_view advancement, std::string_view criterion,
        bool grant) {
        if (data_.advancements == nullptr) {
            return false;
        }
        const auto* known = data_.advancements->find(advancement);
        if (known == nullptr) {
            return false;
        }

        const auto now = now_millis();
        bool changed = false;
        if (criterion.empty()) {
            for (const auto& step : known->criteria) {
                const bool moved = grant
                    ? advancement_progress_.grant(known->id, step.name, now)
                    : advancement_progress_.revoke(known->id, step.name);
                changed = changed || moved;
            }
        }
        else {
            bool exists = false;
            for (const auto& step : known->criteria) {
                if (step.name == criterion) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                return false;
            }
            changed = grant ? advancement_progress_.grant(known->id, criterion, now)
                            : advancement_progress_.revoke(known->id, criterion);
        }

        if (!changed) {
            return false;
        }
        send_advancement_state(known->id);
        LOG_DEBUG(Network, "{}: {} {} for {}", username_, grant ? "granted" : "revoked",
            advancement, criterion.empty() ? "every criterion" : criterion);
        return true;
    }

    void Connection::handle_seen_advancements(const std::vector<std::uint8_t>& payload) {
        const auto seen = protocol::read_seen_advancements(payload);
        if (!seen.has_value()) {
            return;
        }
        // The client tells the server that the tree has been looked at, which is what the
        // guide behind the toast counts as "seen". A closed screen carries no tab.
        if (seen->action == 0) {
            advancement_screen_seen_ = true;
            LOG_DEBUG(Network, "{} opened the advancement tab {}", username_, seen->tab);
        }
    }

} // namespace terila::network
