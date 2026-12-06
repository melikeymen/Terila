#include "network/connection.hpp"

#include "protocol/menu.hpp"

#include <vector>

namespace terila::network {

    namespace {

        // The client's generic container: nine slots to a row, and the menu registry lists the
        // six heights in order, so the menu type follows from the count of rows.
        constexpr std::int32_t kMenuTypeGeneric9x1 = 0;
        constexpr std::int32_t kMaxGuiRows = 6;
        constexpr std::int32_t kGuiColumns = 9;
    }

    std::int32_t Connection::open_gui(std::int32_t rows, std::string_view title) {
        if (rows < 1 || rows > kMaxGuiRows) {
            return 0;
        }
        if (menu_open_) {
            close_menu();
        }

        menu_kind_ = kMenuPlugin;
        menu_open_ = true;
        gui_rows_ = rows;
        ++menu_id_;
        ++menu_state_id_;

        menu_slots_.assign(
            static_cast<std::size_t>(rows * kGuiColumns + kInventorySlots), MenuSlot{});

        // The player's own slots are the window's copy of the inventory, the way any other
        // container shows them; the plugin writes only what sits above that section.
        const std::int32_t offset = menu_player_offset();
        for (std::int32_t i = 0; i < kInventorySlots; ++i) {
            const auto& entry = inventory_[static_cast<std::size_t>(i)];
            menu_slots_[static_cast<std::size_t>(offset + i)] =
                MenuSlot{ entry.item_id, entry.count, entry.components };
        }
        cursor_ = MenuSlot{};

        std::vector<std::uint8_t> out;
        if (terila::protocol::write_open_screen(out, menu_id_, kMenuTypeGeneric9x1 + rows - 1,
                title)) {
            send(out);
        }
        send_menu_content();
        return menu_id_;
    }

    bool Connection::set_gui_slot(std::int32_t window, std::int32_t slot,
        std::int32_t item_id, std::int32_t count) {
        if (!menu_open_ || menu_kind_ != kMenuPlugin || window != menu_id_) {
            return false;
        }
        if (slot < 0 || slot >= gui_rows_ * kGuiColumns) {
            return false;
        }
        if (item_id < 0 || count < 0 || count > kMaxStackSize) {
            return false;
        }

        auto& target = menu_slots_[static_cast<std::size_t>(slot)];
        target.item_id = count > 0 ? item_id : 0;
        target.count = count > 0 ? count : 0;
        target.components = nullptr;
        send_menu_slot(slot);
        return true;
    }

    bool Connection::close_gui(std::int32_t window) {
        if (!menu_open_ || menu_kind_ != kMenuPlugin || window != menu_id_) {
            return false;
        }
        close_menu();
        return true;
    }

    void Connection::handle_gui_click(std::int32_t slot, std::int32_t button,
        std::int32_t click_type) {
        // A plugin's window never moves an item: the click is news for the plugin, and the
        // contents stay whatever it last wrote. The window is resent because the client has
        // already drawn the click it made.
        const std::int32_t above = gui_rows_ * kGuiColumns;
        if (click_type == 0 && slot >= 0 && slot < above && hub_ != nullptr) {
            hub_->dispatch_gui_click(entity_id_, menu_id_, slot, button);
        }
        send_menu_content();
    }

} // namespace terila::network
