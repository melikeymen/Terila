#include "network/connection.hpp"

#include "protocol/item.hpp"

#include <algorithm>

namespace terila::network {

    void Connection::send_inventory_slot(std::int32_t slot) {
        const std::int32_t index = slot - kFirstInventorySlot;
        if (index < 0 || index >= kInventorySlots) {
            return;
        }

        const auto& entry = inventory_[static_cast<std::size_t>(index)];
        std::vector<std::uint8_t> out;
        if (terila::protocol::write_container_set_slot(out, 0, 0,
                static_cast<std::int16_t>(slot), entry.item_id, entry.count,
                entry.components.get(), &component_ids_)) {
            send(out);
        }

        if (entry.count > 0) {
            creative_slots_[slot] = entry.item_id;
        }
        else {
            creative_slots_.erase(slot);
        }

        if (slot == 36 + carried_slot_) {
            refresh_held_item();
        }
    }

    std::int32_t Connection::clear_inventory(std::int32_t item_id, int max_count) {
        std::int32_t removed = 0;
        for (std::int32_t index = 0; index < kInventorySlots; ++index) {
            if (max_count > 0 && removed >= max_count) {
                break;
            }
            auto& entry = inventory_[static_cast<std::size_t>(index)];
            if (entry.count <= 0 || (item_id != 0 && entry.item_id != item_id)) {
                continue;
            }

            const std::int32_t taking = max_count > 0
                ? std::min(entry.count, max_count - removed)
                : entry.count;
            removed += taking;
            entry.count -= taking;
            if (entry.count <= 0) {
                entry.item_id = 0;
                entry.count = 0;
                entry.components.reset();
            }
            send_inventory_slot(kFirstInventorySlot + index);
        }
        return removed;
    }

    void Connection::set_inventory_slot(std::int32_t slot, std::int32_t item_id,
        std::int32_t count) {
        const std::int32_t index = slot - kFirstInventorySlot;
        if (index < 0 || index >= kInventorySlots) {
            return;
        }
        inventory_[static_cast<std::size_t>(index)] = InvSlot{ item_id, count };
    }

    bool Connection::plugin_read_item(std::int32_t index, std::int32_t& item_id,
        std::int32_t& count) const {
        if (index < 0 || index >= kInventorySlots) {
            return false;
        }
        const auto& entry = inventory_[static_cast<std::size_t>(index)];
        item_id = entry.item_id;
        count = entry.count;
        return true;
    }

    bool Connection::plugin_write_item(std::int32_t index, std::int32_t item_id,
        std::int32_t count) {
        if (index < 0 || index >= kInventorySlots || item_id < 0 || count < 0 ||
            count > kMaxStackSize) {
            return false;
        }
        if (item_id == 0 || count == 0) {
            item_id = 0;
            count = 0;
        }
        inventory_[static_cast<std::size_t>(index)] = InvSlot{ item_id, count };
        send_inventory_slot(kFirstInventorySlot + index);
        return true;
    }

    // Collected drops merge into a matching stack first, then take the first free slot.
    // The held item is refreshed when the touched slot is the selected hotbar one.
    bool Connection::add_to_inventory(std::int32_t item_id, std::int32_t count,
        const terila::item::ComponentsPtr& components) {
        if (item_id <= 0 || count <= 0) {
            return false;
        }

        std::int32_t remaining = count;

        // Vanilla fills the hotbar before the main inventory, and existing stacks
        // before opening a new slot.
        for (int pass = 0; pass < 2 && remaining > 0; ++pass) {
            for (int region = 0; region < 2 && remaining > 0; ++region) {
                const std::int32_t first = region == 0 ? kMainInventorySlots : 0;
                const std::int32_t last = region == 0 ? kInventorySlots : kMainInventorySlots;

                for (std::int32_t i = first; i < last && remaining > 0; ++i) {
                    auto& slot = inventory_[static_cast<std::size_t>(i)];

                    if (pass == 0) {
                        if (slot.item_id != item_id || slot.count >= kMaxStackSize ||
                            !terila::item::same_components(slot.components, components)) {
                            continue;
                        }
                        const std::int32_t added = std::min(kMaxStackSize - slot.count, remaining);
                        slot.count += added;
                        remaining -= added;
                    }
                    else {
                        if (slot.count > 0) {
                            continue;
                        }
                        const std::int32_t added = std::min(kMaxStackSize, remaining);
                        slot.item_id = item_id;
                        slot.count = added;
                        slot.components = components;
                        remaining -= added;
                    }

                    send_inventory_slot(kFirstInventorySlot + i);
                }
            }
        }

        if (remaining > 0) {
            LOG_DEBUG(Network, "{} has no room for {} x{}", username_, item_id, remaining);
            return false;
        }

        // An item that reached the inventory is what most of the early advancements ask
        // for, so the tree is checked here instead of on a timer.
        check_inventory_advancements();

        LOG_DEBUG(Network, "{} picked up {} x{}", username_, item_id, count);
        return true;
    }

} // namespace terila::network
