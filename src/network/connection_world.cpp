#include "network/connection.hpp"

#include "network/weather_sync.hpp"

#include "protocol/block.hpp"
#include "protocol/item.hpp"
#include "protocol/play.hpp"

#include "world/block_break.hpp"
#include "world/nether_portal.hpp"

#include <algorithm>
#include <cmath>

namespace terila::network {

    std::optional<std::int32_t> Connection::block_state(std::string_view name) const {
        const auto it = data_.block_state_ids.find(name);
        if (it == data_.block_state_ids.end()) return std::nullopt;
        return it->second;
    }

    std::optional<std::int32_t> Connection::biome_state(std::string_view name) const {
        const auto it = data_.biome_ids.find(name);
        if (it == data_.biome_ids.end()) return std::nullopt;
        return it->second;
    }

    std::int32_t Connection::state_at(const terila::world::BlockPos& pos) const {
        return world_.get(pos, terrain_->state_at(pos.x, pos.y, pos.z), dimension_);
    }

    bool Connection::inside_world(std::int32_t y) const {
        return y >= terrain_->min_y() && y < terrain_->min_y() + terrain_->section_count() * 16;
    }

    // The block simulation moved a block in the shared overlay. A client only needs the
    // packet when it already holds the column; a column still waiting in the stream picks
    // the new state up from the overlay anyway.
    void Connection::send_world_block(const terila::world::BlockPos& pos, std::int32_t state) {
        if (sent_chunks_.find(chunk_key(chunk_coordinate(pos.x), chunk_coordinate(pos.z))) ==
            sent_chunks_.end()) {
            return;
        }
        std::vector<std::uint8_t> out;
        if (terila::protocol::write_block_update(out, pos.x, pos.y, pos.z, state)) {
            send(out);
        }
    }

    // A note block sound is a direct holder with the record source, the pack the game puts
    // note block notes on.
    void Connection::send_sound(const std::string& name, double x, double y, double z,
        float volume, float pitch) {
        std::vector<std::uint8_t> out;
        if (terila::protocol::write_named_sound(out, name, 2, x, y, z, volume, pitch, 0)) {
            send(out);
        }
    }

    bool Connection::set_block_state(const terila::world::BlockPos& pos, std::int32_t state) {
        if (state < 0 || !inside_world(pos.y)) {
            return false;
        }
        world_.set(pos, state, dimension_);
        // Sand that lost its support and water that just found a gap are both the same
        // question: the simulations are told about every edit a command makes.
        if (simulates_here()) {
            falling_.block_changed(pos);
            fluids_.block_changed(pos);
            notify_redstone(pos);
        }
        persist_block_change(pos);
        send_world_block(pos, state);
        return true;
    }

    void Connection::send_block_change(const terila::world::BlockPos& pos, std::int32_t state,
        std::int32_t sequence) {
        std::vector<std::uint8_t> out;
        if (terila::protocol::write_block_update(out, pos.x, pos.y, pos.z, state)) {
            send(out);
        }
        out.clear();
        if (terila::protocol::write_block_changed_ack(out, sequence)) {
            send(out);
        }
    }

    void Connection::handle_block_break(const terila::protocol::BlockPosValue& clicked,
        std::int32_t sequence) {
        if (!can_break_blocks()) {
            return;
        }
        if (menu_open_) {
            close_menu();
        }

        // Clamp interaction coordinates to the world border so a scattered-coordinate
        // client cannot force column generation outside the valid range. Reach is checked
        // before acting: survival/mining reach is 6 blocks.
        const terila::world::BlockPos target{
            static_cast<std::int32_t>(std::floor(clamp_world_coord(clicked.x))),
            clicked.y,
            static_cast<std::int32_t>(std::floor(clamp_world_coord(clicked.z))) };
        if (!inside_world(target.y)) {
            return;
        }
        const double dx = target.x + 0.5 - player_x_;
        const double dy = target.y + 0.5 - player_y_;
        const double dz = target.z + 0.5 - player_z_;
        if (dx * dx + dy * dy + dz * dz > 36.0) {
            LOG_DEBUG(Network, "{} break out of reach at ({}, {}, {})",
                username_, target.x, target.y, target.z);
            return;
        }
        if (state_at(target) == air_state_) {
            return;
        }

        break_now(target, sequence);
    }

    // How long this state resists what the player is holding. Unknown states fall back to
    // stone's bare-hand pace, so a missing data entry never turns into a free dig.
    int Connection::break_ticks_for(std::int32_t state) const {
        const auto info = data_.block_break_info.find(state);
        if (info == data_.block_break_info.end()) {
            return terila::world::break_ticks(1.5f, false, 1.0f);
        }

        const auto& block = info->second;
        const auto tool = data_.tool_rules.find(held_item_id_);
        if (tool == data_.tool_rules.end()) {
            // Empty hand, or something that is not a tool at all.
            return terila::world::break_ticks(block.hardness, !block.requires_correct_tool, 1.0f);
        }

        const auto tags = data_.block_tags.find(block.block);
        const auto against = terila::world::tool_against(tool->second, block.block,
            tags == data_.block_tags.end() ? nullptr : &tags->second, block.requires_correct_tool);
        return terila::world::break_ticks(block.hardness, against.can_harvest, against.speed);
    }

    void Connection::start_breaking(const terila::world::BlockPos& pos) {
        if (!can_break_blocks() || !inside_world(pos.y)) {
            return;
        }
        if (menu_open_) {
            close_menu();
        }

        const std::int32_t state = state_at(pos);
        if (state == air_state_) {
            abort_breaking();
            return;
        }

        const int ticks = break_ticks_for(state);
        if (ticks < 0) {
            // Bedrock never yields; the client shows the block and the server leaves it.
            abort_breaking();
            return;
        }
        if (ticks == 0) {
            // Plants, torches and anything else with no resistance: gone on contact.
            break_now(pos, 0);
            return;
        }

        breaking_ = true;
        breaking_pos_ = pos;
        breaking_state_ = state;
        break_ticks_ = ticks;
        break_progress_ = 0;
        LOG_DEBUG(Network, "{} is digging ({}, {}, {}): state {} takes {} ticks",
            username_, pos.x, pos.y, pos.z, state, ticks);
    }

    void Connection::abort_breaking() {
        breaking_ = false;
        break_progress_ = 0;
    }

    void Connection::finish_breaking(const terila::world::BlockPos& pos) {
        // The client says the block is gone. The server keeps its own clock: while the dig on
        // that block is still running the tick loop finishes it, so a client-side timer cannot
        // shorten the work. Anything else means there is no dig here to end.
        const bool same_block = breaking_ && pos.x == breaking_pos_.x &&
            pos.y == breaking_pos_.y && pos.z == breaking_pos_.z;
        if (!same_block) {
            abort_breaking();
        }
    }

    void Connection::tick_breaking() {
        if (!breaking_) {
            return;
        }

        if (!inside_world(breaking_pos_.y) || state_at(breaking_pos_) != breaking_state_) {
            // The block is gone or was replaced while it was being dug.
            abort_breaking();
            return;
        }

        // Walking away lets go of the button, the way the game does it.
        const double dx = (breaking_pos_.x + 0.5) - player_x_;
        const double dy = (breaking_pos_.y + 0.5) - player_y_;
        const double dz = (breaking_pos_.z + 0.5) - player_z_;
        if (dx * dx + dy * dy + dz * dz > 36.0) {
            abort_breaking();
            return;
        }

        // What is in hand decides the pace, so switching tools mid-dig re-times the block
        // instead of leaving the old tool's timer in place (a pickaxe swapped for a shovel
        // has to dig at the shovel's speed from then on).
        const int ticks = break_ticks_for(breaking_state_);
        if (ticks < 0) {
            abort_breaking();
            return;
        }
        if (ticks == 0) {
            const auto target = breaking_pos_;
            abort_breaking();
            break_now(target, 0);
            return;
        }
        break_ticks_ = ticks;

        if (++break_progress_ < break_ticks_) {
            return;
        }

        const auto target = breaking_pos_;
        abort_breaking();
        break_now(target, 0);
    }

    void Connection::break_now(const terila::world::BlockPos& target, std::int32_t sequence) {
        const std::int32_t broken = state_at(target);
        if (hub_ && hub_->dispatch_block_event(entity_id_, target.x, target.y, target.z, broken,
                      false)) {
            // The plugin refused the break, so the client's prediction is answered with the
            // block that is still there.
            send_block_change(target, broken, sequence);
            return;
        }
        world_.set(target, air_state_, dimension_);
        // Whatever stood on it may now be hanging, so it and the cell above get a tick.
        if (simulates_here()) {
            falling_.block_changed(target);
            fluids_.block_changed(target);
            notify_redstone(target);
        }
        // Creative breaks leave nothing behind: a drop would only be collected into the
        // inventory the player is arranging by hand, landing on whatever stack sits first.
        if (gamemode_ == 0) {
            spawn_block_drop(target, broken);
        }
        persist_block_change(target);
        send_block_change(target, air_state_, sequence);
        LOG_DEBUG(Network, "{} broke a block at ({}, {}, {})",
            username_, target.x, target.y, target.z);
    }

    void Connection::handle_block_place(const terila::protocol::BlockPosValue& clicked,
        std::int32_t face, std::int32_t sequence, double cursor_x, double cursor_y,
        double cursor_z) {
        static constexpr std::int32_t kFaceOffset[6][3] = {
            { 0, -1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 }, { -1, 0, 0 }, { 1, 0, 0 }
        };
        // Clamp interaction coordinates to the world border; reach is enforced below before
        // any block is changed (survival/mining reach is 6 blocks).
        const terila::world::BlockPos clicked_pos{
            static_cast<std::int32_t>(std::floor(clamp_world_coord(clicked.x))),
            clicked.y,
            static_cast<std::int32_t>(std::floor(clamp_world_coord(clicked.z))) };
        if (const int menu = menu_kind_for_state(state_at(clicked_pos)); menu != kMenuNone) {
            open_menu(menu, menu == kMenuCrafting ? "Crafting" : "Furnace");
            return;
        }

        // A lever, button or diode swallows the click. Sneaking is how the game lets a
        // player place a block against one instead, so the interaction is skipped then.
        if (dimension_ == terila::world::DimensionKind::Overworld && gamemode_ != 3 &&
            !sneaking_ && redstone_.use(clicked_pos)) {
            send_block_change(clicked_pos, state_at(clicked_pos), sequence);
            return;
        }

        // A bottle is not a block item: using it on a block throws it at the world.
        if (throw_experience_bottle()) {
            return;
        }

        // Flint and steel and the fire charge are not block items either: they open a
        // portal frame or light a fire.
        if (handle_ignite(clicked, face, sequence)) {
            return;
        }

        // A bucket is not a block item: it pours its fluid instead of placing a block.
        if (fluid_items_.water_bucket != 0 && held_item_id_ == fluid_items_.water_bucket) {
            place_from_bucket(clicked, face, sequence,
                terila::world::FluidFlow::Kind::Water);
            return;
        }
        if (fluid_items_.lava_bucket != 0 && held_item_id_ == fluid_items_.lava_bucket) {
            place_from_bucket(clicked, face, sequence, terila::world::FluidFlow::Kind::Lava);
            return;
        }
        if (fluid_items_.bucket != 0 && held_item_id_ == fluid_items_.bucket) {
            pickup_with_bucket(clicked, sequence);
            return;
        }

        // A boat item does not place a block: it puts a hull where it was used.
        if (place_boat(clicked, face, cursor_x, cursor_y, cursor_z)) {
            return;
        }

        if (!can_place_blocks() || face < 0 || face > 5) {
            return;
        }

        const terila::world::BlockPos target{ clicked_pos.x + kFaceOffset[face][0],
                                              clicked.y + kFaceOffset[face][1],
                                              clicked_pos.z + kFaceOffset[face][2] };
        if (!inside_world(target.y)) {
            return;
        }
        const double dx = target.x + 0.5 - player_x_;
        const double dy = target.y + 0.5 - player_y_;
        const double dz = target.z + 0.5 - player_z_;
        if (dx * dx + dy * dy + dz * dz > 36.0) {
            LOG_DEBUG(Network, "{} place out of reach at ({}, {}, {})",
                username_, target.x, target.y, target.z);
            return;
        }
        const std::int32_t existing = state_at(target);
        if (existing != air_state_) {
            // The client predicted a placement the server does not agree with; send the
            // real state back so the ghost block disappears instead of lingering until
            // the chunk is streamed again.
            LOG_DEBUG(Network, "{}: placement refused, ({}, {}, {}) already holds state {}",
                username_, target.x, target.y, target.z, existing);
            send_block_change(target, existing, sequence);
            return;
        }

        const auto it = item_block_state_.find(held_item_id_);
        if (it == item_block_state_.end()) {
            // A refused placement leaves the client with a predicted block that only goes
            // away when the chunk is streamed again, so say why it was refused.
            LOG_INFO(Network, "{}: placement refused, held item {} has no block form (slot {})",
                username_, held_item_id_, carried_slot_);
            return;
        }

        std::int32_t placed = it->second;
        if (furnace_item_id_ != 0 && held_item_id_ == furnace_item_id_) {
            // A furnace faces whoever placed it: the front points back along their view.
            const int dir = ((static_cast<int>(std::floor(yaw_ / 90.0f + 0.5f)) % 4) + 4) % 4;
            static constexpr int kOppositeFacing[4] = { 0, 3, 1, 2 };
            const std::int32_t variant = furnace_states_[static_cast<std::size_t>(
                kOppositeFacing[dir] * 2)];
            if (variant >= 0) {
                placed = variant;
            }
        }

        // A diode, lever, button or observer is placed facing the way it was clicked and
        // looked at.
        placed = redstone_.placed_state(placed, face, yaw_, pitch_);
        if (hub_ && hub_->dispatch_block_event(entity_id_, target.x, target.y, target.z, placed,
                      true)) {
            // The plugin refused the placement, so the client's predicted block is replaced
            // with the air that is still there.
            send_block_change(target, existing, sequence);
            return;
        }
        world_.set(target, placed, dimension_);
        // A placed sand is scheduled like any other block that might not stay up, and the
        // water around a placement checks whether it can flow into the new gap.
        if (simulates_here()) {
            falling_.block_changed(target);
            fluids_.block_changed(target);
            notify_redstone(target);
        }
        persist_block_change(target);
        send_block_change(target, placed, sequence);
        LOG_DEBUG(Network, "{} placed block state {} at ({}, {}, {})",
            username_, placed, target.x, target.y, target.z);
    }

    void Connection::place_from_bucket(const terila::protocol::BlockPosValue& clicked,
        std::int32_t face, std::int32_t sequence, terila::world::FluidFlow::Kind kind) {
        if (!can_place_blocks() || face < 0 || face > 5) {
            return;
        }

        static constexpr std::int32_t kFaceOffset[6][3] = {
            { 0, -1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 }, { -1, 0, 0 }, { 1, 0, 0 }
        };
        const terila::world::BlockPos clicked_pos{ clicked.x, clicked.y, clicked.z };
        const terila::world::BlockPos faced{ clicked.x + kFaceOffset[face][0],
                                             clicked.y + kFaceOffset[face][1],
                                             clicked.z + kFaceOffset[face][2] };
        // The fluid model holds the overworld's cells, so a bucket used anywhere else would
        // pour into a world the player is not standing in; the prediction is answered with
        // the real state instead.
        if (!simulates_here()) {
            send_block_change(faced, state_at(faced), sequence);
            return;
        }

        // A bucket fills the cell it was clicked on when that cell can take fluid (air,
        // plants, snow layers) and the cell the face points at otherwise.
        const auto target = fluids_.can_hold(clicked_pos) ? clicked_pos : faced;
        if (!inside_world(target.y)) {
            return;
        }

        if (!fluids_.place_source(target, kind)) {
            // Pouring was refused, so the client's predicted fluid has to go away again.
            send_block_change(target, state_at(target), sequence);
            return;
        }
        set_held_bucket(fluid_items_.bucket);
        send_block_change(target, state_at(target), sequence);
        LOG_DEBUG(Network, "{} poured {} at ({}, {}, {})", username_,
            kind == terila::world::FluidFlow::Kind::Water ? "water" : "lava",
            target.x, target.y, target.z);
    }

    void Connection::pickup_with_bucket(const terila::protocol::BlockPosValue& clicked,
        std::int32_t sequence) {
        const terila::world::BlockPos target{ clicked.x, clicked.y, clicked.z };
        if (!inside_world(target.y)) {
            return;
        }

        // The fluid model is the overworld's, so another dimension has no source to take.
        if (!simulates_here()) {
            send_block_change(target, state_at(target), sequence);
            return;
        }

        terila::world::FluidFlow::Kind kind{};
        if (!fluids_.remove_source(target, kind)) {
            return;
        }
        set_held_bucket(kind == terila::world::FluidFlow::Kind::Water
            ? fluid_items_.water_bucket : fluid_items_.lava_bucket);
        send_block_change(target, state_at(target), sequence);
        LOG_DEBUG(Network, "{} filled a bucket at ({}, {}, {})",
            username_, target.x, target.y, target.z);
    }

    // Vanilla keeps the bucket in creative and hands back the other one otherwise.
    void Connection::set_held_bucket(std::int32_t item_id) {
        if (gamemode_ == 1 || item_id == 0) {
            return;
        }
        const std::int32_t slot = 36 + carried_slot_;
        set_inventory_slot(slot, item_id, 1);
        send_inventory_slot(slot);
    }

    // Drops fall onto the surface under the block that produced them, not onto the height
    // of the spawn column.
    double Connection::drop_ground_y(std::int32_t x, std::int32_t z) const {
        return static_cast<double>(terrain_->surface_height(x, z) + 2);
    }

    // Every broken block turns into a drop so the world feels physical; blocks without
    // an item form (like fire) simply vanish.
    void Connection::spawn_block_drop(const terila::world::BlockPos& pos, std::int32_t state) {
        if (drops_ == nullptr) {
            return;
        }
        const auto it = block_state_item_.find(state);
        if (it == block_state_item_.end()) {
            LOG_DEBUG(Network, "block state {} has no item form", state);
            return;
        }
        drops_->spawn(it->second, 1, pos.x + 0.5, pos.y + 0.6, pos.z + 0.5,
            drop_ground_y(pos.x, pos.z));
    }

    void Connection::give_hotbar_item(std::int32_t item_id) {
        const std::int32_t slot = 36 + carried_slot_;
        set_inventory_slot(slot, item_id, 1);
        send_inventory_slot(slot);

        std::vector<std::uint8_t> out;
        if (terila::protocol::write_set_held_slot(out, carried_slot_)) {
            send(out);
        }
        LOG_DEBUG(Network, "{} picked item {} into hotbar slot {}",
            username_, item_id, carried_slot_);
    }

    void Connection::handle_pick_block(const terila::protocol::BlockPosValue& clicked) {
        // Clamp interaction coordinates to the world border; reach is enforced below
        // (survival/mining reach is 6 blocks).
        const terila::world::BlockPos target{
            static_cast<std::int32_t>(std::floor(clamp_world_coord(clicked.x))),
            clicked.y,
            static_cast<std::int32_t>(std::floor(clamp_world_coord(clicked.z))) };
        LOG_DEBUG(Network, "pick_block at ({}, {}, {})", target.x, target.y, target.z);

        if (!inside_world(target.y)) {
            LOG_DEBUG(Network, "pick_block: y={} outside world", target.y);
            return;
        }
        const double dx = target.x + 0.5 - player_x_;
        const double dy = target.y + 0.5 - player_y_;
        const double dz = target.z + 0.5 - player_z_;
        if (dx * dx + dy * dy + dz * dz > 36.0) {
            LOG_DEBUG(Network, "{} pick_block out of reach at ({}, {}, {})",
                username_, target.x, target.y, target.z);
            return;
        }

        const std::int32_t state = state_at(target);
        LOG_DEBUG(Network, "pick_block: state={} held={}", state, held_item_id_);

        const auto it = block_state_item_.find(state);
        if (it == block_state_item_.end()) {
            LOG_DEBUG(Network, "pick_block: no item for state {} (map size={})",
                state, block_state_item_.size());
            return;
        }

        if (gamemode_ != 1) {
            // Survival and adventure only select a stack the player already owns;
            // creating the item would be free blocks.
            for (std::int32_t i = kMainInventorySlots; i < kInventorySlots; ++i) {
                const auto& slot = inventory_[static_cast<std::size_t>(i)];
                if (slot.item_id != it->second || slot.count <= 0) {
                    continue;
                }
                carried_slot_ = i - kMainInventorySlots;
                std::vector<std::uint8_t> out;
                if (terila::protocol::write_set_held_slot(out, carried_slot_)) {
                    send(out);
                }
                refresh_held_item();
                return;
            }
            return;
        }

        give_hotbar_item(it->second);
    }
    // The held item is whatever the selected hotbar slot holds. The inventory is the
    // authority in both game modes — creative only mirrors it — so a stack a player picked
    // up, crafted or was given is seen exactly like one taken from the creative menu.
    void Connection::refresh_held_item() {
        const std::int32_t hotbar_slot = 36 + carried_slot_;
        const std::int32_t index = hotbar_slot - kFirstInventorySlot;

        held_item_id_ = 0;
        if (index >= 0 && index < kInventorySlots) {
            const auto& slot = inventory_[static_cast<std::size_t>(index)];
            if (slot.count > 0) {
                held_item_id_ = slot.item_id;
            }
        }
        if (held_item_id_ == 0) {
            const auto it = creative_slots_.find(hotbar_slot);
            held_item_id_ = (it == creative_slots_.end()) ? 0 : it->second;
        }
        // The name is what the mob goals compare against their food table; an empty name
        // means the hand is empty.
        held_item_name_.clear();
        if (held_item_id_ != 0) {
            for (const auto& [name, id] : data_.item_ids) {
                if (id == held_item_id_) {
                    held_item_name_ = name;
                    break;
                }
            }
        }
        LOG_DEBUG(Network, "held item is now {} {} (hotbar slot {})", held_item_id_,
            held_item_name_, carried_slot_);
    }

    void Connection::resolve_portal_ids() {
        if (portal_ids_ready_) {
            return;
        }
        portal_ids_ready_ = true;

        const auto item = [this](std::string_view name) {
            const auto it = data_.item_ids.find(name);
            return it == data_.item_ids.end() ? 0 : it->second;
        };
        flint_and_steel_item_ = item("minecraft:flint_and_steel");
        fire_charge_item_ = item("minecraft:fire_charge");
        obsidian_state_ = block_state("minecraft:obsidian").value_or(-1);
        fire_state_ = block_state("minecraft:fire").value_or(-1);

        // The plane orientation is a property of the portal block itself, so both states
        // come from the block's own variant table instead of from a guessed offset.
        const auto portal = data_.block_states.find("minecraft:nether_portal");
        if (portal == data_.block_states.end()) {
            LOG_CRITICAL(Network, "minecraft:nether_portal is missing from the registry — "
                "a lit frame cannot be opened");
            return;
        }
        for (const auto& variant : portal->second) {
            const auto axis = variant.properties.find("axis");
            if (axis == variant.properties.end()) {
                continue;
            }
            if (axis->second == "x") {
                portal_state_x_ = variant.id;
            }
            else if (axis->second == "z") {
                portal_state_z_ = variant.id;
            }
        }
    }

    // A frame of obsidian around an empty opening becomes a portal; anything else gets a
    // fire on the block that was used, which is what the item does in the open. The opening
    // is found by the frame search, so the player only has to light one cell inside it.
    bool Connection::handle_ignite(const terila::protocol::BlockPosValue& clicked,
        std::int32_t face, std::int32_t sequence) {
        resolve_portal_ids();
        if (held_item_id_ == 0 ||
            (held_item_id_ != flint_and_steel_item_ && held_item_id_ != fire_charge_item_)) {
            return false;
        }
        if (!can_place_blocks() || face < 0 || face > 5) {
            return true;
        }

        static constexpr std::int32_t kFaceOffset[6][3] = {
            { 0, -1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 }, { -1, 0, 0 }, { 1, 0, 0 }
        };
        const terila::world::BlockPos target{ clicked.x + kFaceOffset[face][0],
            clicked.y + kFaceOffset[face][1], clicked.z + kFaceOffset[face][2] };
        if (!inside_world(target.y) || state_at(target) != air_state_) {
            return true;
        }

        const auto state_of = [this](const terila::world::BlockPos& pos) {
            return state_at(pos);
        };
        const auto is_frame = [this](std::int32_t state) {
            return obsidian_state_ >= 0 && state == obsidian_state_;
        };
        const auto is_interior = [this](std::int32_t state) {
            return state == air_state_ || (fire_state_ >= 0 && state == fire_state_);
        };

        const int min_y = terrain_->min_y();
        const int world_top = min_y + terrain_->section_count() * 16 - 1;
        const auto frame = terila::world::find_portal_frame(target, min_y, world_top,
            state_of, is_frame, is_interior);
        const std::int32_t portal = frame == std::nullopt ? -1
            : (frame->along_x ? portal_state_x_ : portal_state_z_);

        if (frame && portal >= 0) {
            const auto cells = frame->interior();
            std::vector<std::uint64_t> touched;
            for (const auto& cell : cells) {
                world_.set(cell, portal, dimension_);
                const auto key = terila::world::BlockWorld::chunk_key(
                    chunk_coordinate(cell.x), chunk_coordinate(cell.z));
                if (std::find(touched.begin(), touched.end(), key) == touched.end()) {
                    touched.push_back(key);
                }
            }

            // Every cell the client predicted wrong is corrected, and the last one carries
            // the sequence so the client stops waiting for its own placement.
            for (std::size_t i = 0; i + 1 < cells.size(); ++i) {
                send_world_block(cells[i], portal);
            }
            send_block_change(cells.back(), portal, sequence);

            for (const auto key : touched) {
                persist_chunk_edits_soon(static_cast<std::int32_t>(key >> 32),
                    static_cast<std::int32_t>(key & 0xFFFFFFFFu));
            }
            LOG_INFO(Network, "{} lit a {}x{} portal at ({}, {}, {})", username_,
                frame->width, frame->height, frame->bottom_left.x, frame->bottom_left.y,
                frame->bottom_left.z);
            return true;
        }

        // No frame: a fire on the block the item was used on, which is what makes a failed
        // attempt visible instead of silently doing nothing.
        const terila::world::BlockPos below{ target.x, target.y - 1, target.z };
        if (fire_state_ >= 0 && state_at(below) != air_state_) {
            world_.set(target, fire_state_, dimension_);
            persist_block_change(target);
            send_block_change(target, fire_state_, sequence);
        }
        return true;
    }

    void Connection::send_weather() {
        if (weather_ == nullptr) {
            return;
        }
        for (const auto& packet : weather_packets(*weather_)) {
            send(packet);
        }
    }

    bool Connection::set_weather(terila::world::Weather::Kind kind, std::int64_t ticks) {
        if (weather_ == nullptr) {
            return false;
        }
        weather_->set(kind, ticks);
        // The caller is a connection too, so the broadcast reaches it.
        for (const auto& packet : weather_packets(*weather_)) {
            if (hub_ != nullptr) {
                hub_->broadcast(packet);
            }
            else {
                send(packet);
            }
        }
        return true;
    }

} // namespace terila::network
