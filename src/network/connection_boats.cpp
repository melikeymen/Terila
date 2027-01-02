#include "network/connection.hpp"

#include "protocol/entity.hpp"
#include "protocol/play.hpp"

#include <algorithm>
#include <cmath>

namespace terila::network {

    namespace {

        // A seat is taken from arm's length away, the same three blocks of reach the game
        // gives a boat.
        constexpr double kReachSquared = 9.0;
        // A creative hand does not chip at a hull, it discards it.
        constexpr float kCreativeBlow = 100.0f;
        // How far beside the hull a player is put down, half the beam plus his own width.
        constexpr double kDismountStep = 0.9;
        constexpr double kDegreesToRadians = 3.14159265358979323846 / 180.0;

        constexpr std::int32_t kFaceOffset[6][3] = {
            { 0, -1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 }, { -1, 0, 0 }, { 1, 0, 0 }
        };

    } // namespace

    // A boat starts at the point the player aimed at, which is the clicked cell plus the
    // point inside it, and it keeps the yaw he was facing.
    bool Connection::place_boat(const terila::protocol::BlockPosValue& clicked,
        std::int32_t face, double cursor_x, double cursor_y, double cursor_z) {
        if (boats_ == nullptr || !can_place_blocks() || face < 0 || face > 5) {
            return false;
        }
        const auto boat_type = boat_items_.find(held_item_id_);
        if (boat_type == boat_items_.end()) {
            return false;
        }

        const double x = static_cast<double>(clicked.x) + std::clamp(cursor_x, 0.0, 1.0);
        double y = static_cast<double>(clicked.y) + std::clamp(cursor_y, 0.0, 1.0);
        const double z = static_cast<double>(clicked.z) + std::clamp(cursor_z, 0.0, 1.0);
        // A ray that is allowed to stop on a fluid stops on its surface rather than inside the
        // cell it fills, so a hull aimed at water starts on the top of that water. A hull that
        // starts with its deck under the surface counts as submerged and sinks to the bottom.
        if (fluids_.is_fluid(state_at(terila::world::BlockPos{ clicked.x, clicked.y, clicked.z }))) {
            std::int32_t top = clicked.y;
            while (inside_world(top + 1) &&
                fluids_.is_fluid(state_at(terila::world::BlockPos{ clicked.x, top + 1, clicked.z }))) {
                ++top;
            }
            y = static_cast<double>(top) + 1.0;
        }
        if (!inside_world(static_cast<std::int32_t>(std::floor(y)))) {
            return false;
        }
        // The game refuses a hull that would start inside something.
        if (!boat_room(x, y, z)) {
            LOG_DEBUG(Network, "{}: boat placement refused, no room at ({:.2f}, {:.2f}, {:.2f})",
                username_, x, y, z);
            return false;
        }

        // Cap boat placements per player to prevent entity spam.
        static constexpr std::int32_t kMaxBoatsPerPlayer = 100;
        if (boat_placement_count_ >= kMaxBoatsPerPlayer) {
            LOG_DEBUG(Network, "{} boat placement cap reached", username_);
            return false;
        }

        const bool on_water = boats_->water_at(x, y + 0.05, z);
        const std::int32_t boat_id = boats_->spawn(boat_type->second, held_item_id_, x, y, z,
            yaw_, !on_water);
        LOG_DEBUG(Network, "{} put boat {} (type {}) at ({:.2f}, {:.2f}, {:.2f})", username_,
            boat_id, boat_type->second, x, y, z);

        ++boat_placement_count_;
        consume_held_item();
        return true;
    }

    // A hull is 1.375 blocks wide and 0.5625 tall, so its footprint covers four columns; a
    // placement is refused when any of them is solid at the keel or at the deck.
    bool Connection::boat_room(double x, double y, double z) const {
        const double half = terila::entity::BoatManager::kWidth / 2.0;
        const double heights[2] = { y + 0.01, y + terila::entity::BoatManager::kHeight - 0.01 };
        for (const double probe_y : heights) {
            for (int corner_x = 0; corner_x < 2; ++corner_x) {
                for (int corner_z = 0; corner_z < 2; ++corner_z) {
                    const double px = x + (corner_x == 0 ? -half : half);
                    const double pz = z + (corner_z == 0 ? -half : half);
                    const terila::world::BlockPos pos{
                        static_cast<std::int32_t>(std::floor(px)),
                        static_cast<std::int32_t>(std::floor(probe_y)),
                        static_cast<std::int32_t>(std::floor(pz)) };
                    if (!inside_world(pos.y)) {
                        return false;
                    }
                    const std::int32_t state = state_at(pos);
                    if (state != air_state_ && !fluids_.is_fluid(state)) {
                        return false;
                    }
                }
            }
        }
        return true;
    }

    void Connection::consume_held_item() {
        // Creative keeps the stack; anywhere else one of it leaves the hand for good.
        if (gamemode_ == 1) {
            return;
        }
        const std::int32_t slot = 36 + carried_slot_;
        const std::int32_t index = slot - kFirstInventorySlot;
        if (index < 0 || index >= kInventorySlots) {
            return;
        }
        auto& entry = inventory_[static_cast<std::size_t>(index)];
        if (entry.count > 1) {
            entry.count -= 1;
        }
        else {
            entry = InvSlot{};
        }
        refresh_held_item();
        send_inventory_slot(slot);
    }

    // The game lets a player sit in a hull he is not sneaking at, from three blocks away,
    // and only while the seat is free.
    bool Connection::mount_boat(std::int32_t boat_id) {
        if (boats_ == nullptr || dead_ || gamemode_ == 3 || sneaking_) {
            return false;
        }
        const auto* boat = boats_->find(boat_id);
        if (boat == nullptr || boat->broken || boat->rider != 0) {
            return false;
        }

        const double dx = boat->x - player_x_;
        const double dy = boat->y - player_y_;
        const double dz = boat->z - player_z_;
        if (dx * dx + dy * dy + dz * dz > kReachSquared) {
            return false;
        }

        if (!boats_->mount(boat_id, entity_id_)) {
            return false;
        }
        riding_boat_ = boat_id;

        const auto seat = known_boats_.find(boat_id);
        if (seat != known_boats_.end()) {
            seat->second.rider = entity_id_;
        }

        std::vector<std::uint8_t> out;
        if (terila::protocol::write_set_passengers(out, boat_id, { entity_id_ })) {
            send(std::move(out));
        }
        out.clear();

        // The client moves itself onto the seat, so the server follows the hull from here.
        player_x_ = boat->x;
        player_y_ = boat->y;
        player_z_ = boat->z;
        if (hub_) {
            hub_->move(entity_id_,
                PlayerHub::Position{ player_x_, player_y_, player_z_, yaw_, pitch_, dimension_ });
        }
        LOG_DEBUG(Network, "{} boarded boat {}", username_, boat_id);
        return true;
    }

    void Connection::leave_boat(bool place_player) {
        const std::int32_t boat_id = riding_boat_;
        riding_boat_ = 0;
        if (boats_ == nullptr || boat_id == 0) {
            return;
        }

        const auto* boat = boats_->find(boat_id);
        const double bx = boat != nullptr ? boat->x : player_x_;
        const double by = boat != nullptr ? boat->y : player_y_;
        const double bz = boat != nullptr ? boat->z : player_z_;
        const float boat_yaw = boat != nullptr ? boat->yaw : yaw_;
        boats_->dismount(boat_id);

        std::vector<std::uint8_t> out;
        if (terila::protocol::write_set_passengers(out, boat_id, {})) {
            send(std::move(out));
        }
        out.clear();

        if (!place_player) {
            return;
        }

        // The game steps the player out to the side of the hull instead of on top of it.
        const double yaw_radians = static_cast<double>(boat_yaw) * kDegreesToRadians;
        player_x_ = bx + std::cos(yaw_radians) * kDismountStep;
        player_z_ = bz + std::sin(yaw_radians) * kDismountStep;
        player_y_ = by;
        if (terila::protocol::write_player_position(out, next_teleport_id_++, player_x_,
                player_y_, player_z_, 0.0, 0.0, 0.0, yaw_, pitch_)) {
            send(std::move(out));
        }
        if (hub_) {
            hub_->move(entity_id_,
                PlayerHub::Position{ player_x_, player_y_, player_z_, yaw_, pitch_, dimension_ });
        }
        LOG_DEBUG(Network, "{} left boat {}", username_, boat_id);
    }

    // A blow only breaks a hull once the blows add up: ten times the damage of each one,
    // against the forty a hull takes. A creative hand skips the sum entirely.
    void Connection::break_boat(std::int32_t boat_id) {
        if (boats_ == nullptr) {
            return;
        }
        const auto* boat = boats_->find(boat_id);
        if (boat == nullptr || boat->broken) {
            return;
        }

        const double bx = boat->x;
        const double by = boat->y;
        const double bz = boat->z;
        if (riding_boat_ == boat_id) {
            leave_boat(true);
        }

        // Reach check on boat break: 4.5 blocks squared, vanilla survival attack reach.
        const double dx = bx - player_x_;
        const double dz = bz - player_z_;
        if (dx * dx + dz * dz > 20.25) {
            LOG_DEBUG(Network, "{} boat break out of reach on boat {}",
                username_, boat_id);
            return;
        }

        const float blow = gamemode_ == 1 ? kCreativeBlow
                                          : static_cast<float>(kPlayerAttackDamage);
        const std::int32_t item = boats_->hit(boat_id, blow);
        if (item == 0) {
            LOG_DEBUG(Network, "{} hit boat {} without breaking it", username_, boat_id);
            return;
        }

        // A creative hand discards the hull instead of leaving it behind.
        if (gamemode_ != 1 && drops_ != nullptr) {
            const auto drop = drops_->spawn(item, 1, bx, by + 0.2, bz,
                drop_ground_y(static_cast<std::int32_t>(std::floor(bx)),
                    static_cast<std::int32_t>(std::floor(bz))));
            LOG_DEBUG(Network, "{} broke boat {}, dropped item {}", username_, boat_id, drop);
        }
    }

    // The client's input carries the shift key: it is what climbs a rider out, the same way
    // the game empties a seat the moment its player sneaks.
    void Connection::handle_player_input(const std::vector<std::uint8_t>& payload) {
        const auto input = terila::protocol::read_player_input(payload);
        if (!input.has_value()) {
            LOG_WARN(Network, "invalid player_input ({} bytes)", payload.size());
            return;
        }

        sneaking_ = input->sneak;
        if (riding_boat_ != 0 && sneaking_) {
            leave_boat(true);
        }
    }

    // While riding, the client simulates the hull and reports where it got to. The report is
    // taken only when it is a step one tick can explain; otherwise the hull is sent back.
    void Connection::handle_move_vehicle(const std::vector<std::uint8_t>& payload) {
        if (riding_boat_ == 0 || boats_ == nullptr) {
            return;
        }
        const auto move = terila::protocol::read_move_vehicle(payload);
        if (!move.has_value()) {
            LOG_WARN(Network, "invalid move_vehicle ({} bytes)", payload.size());
            return;
        }
        if (!std::isfinite(move->x) || !std::isfinite(move->y) || !std::isfinite(move->z) ||
            !std::isfinite(move->yaw) || !std::isfinite(move->pitch)) {
            return;
        }

        if (!boats_->move_to(riding_boat_, move->x, move->y, move->z, move->yaw)) {
            if (const auto* boat = boats_->find(riding_boat_); boat != nullptr) {
                std::vector<std::uint8_t> out;
                if (terila::protocol::write_move_vehicle(out, boat->x, boat->y, boat->z,
                        boat->yaw, 0.0f)) {
                    send(std::move(out));
                }
                LOG_DEBUG(Network, "{} reported a step the hull cannot take, sent it back",
                    username_);
            }
            return;
        }

        player_x_ = clamp_world_coord(move->x);
        player_y_ = move->y;
        player_z_ = clamp_world_coord(move->z);
        update_player_chunk(player_x_, player_z_);
        if (hub_) {
            hub_->move(entity_id_,
                PlayerHub::Position{ player_x_, player_y_, player_z_, yaw_, pitch_, dimension_ });
        }
    }

} // namespace terila::network
