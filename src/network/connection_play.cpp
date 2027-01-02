#include "network/connection.hpp"

#include "protocol/block.hpp"
#include "protocol/entity.hpp"
#include "protocol/packet_ids.hpp"
#include "protocol/chat.hpp"
#include "protocol/play.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace terila::network {

    namespace {

        // The bottle leaves from the eye a tenth of a block below it, and the aim
        // leans twenty degrees up from where the player looks.
        constexpr double kEyeHeight = 1.62;
        constexpr double kThrowDrop = 0.1;
        constexpr double kThrowPitch = -20.0;
        constexpr double kThrowPower = 0.7;
        constexpr double kThrowSpread = 0.0172275;
        constexpr std::int32_t kNeutralSource = 6;
        constexpr double kDegreesToRadians = 3.14159265358979323846 / 180.0;
        constexpr double kRadiansToDegrees = 180.0 / 3.14159265358979323846;

        // The angle fields of a movement packet are big endian float32s, which the protocol
        // reader has no variant for.
        float angle_at(const std::uint8_t* payload, std::size_t offset) {
            const std::uint32_t bits =
                (static_cast<std::uint32_t>(payload[offset + 0]) << 24) |
                (static_cast<std::uint32_t>(payload[offset + 1]) << 16) |
                (static_cast<std::uint32_t>(payload[offset + 2]) << 8) |
                static_cast<std::uint32_t>(payload[offset + 3]);
            float value = 0.0f;
            std::memcpy(&value, &bits, sizeof(value));
            return value;
        }

    } // namespace

    // Game mode is server authority: the client must never set its own. Changes come from
    // /gamemode or respawn logic, never from a client packet. The client can only ask; the
    // answer (game event 3) is sent by send_gamemode_state from the authoritative path.
    void Connection::handle_change_gamemode(std::int32_t requested) {
        if (requested < 0 || requested > 3) {
            LOG_WARN(Network, "{} asked for invalid gamemode {}", username_, requested);
            return;
        }
        LOG_WARN(Network, "{} attempted client gamemode change to {}; ignored",
            username_, requested);
        return;
    }

    void Connection::send_gamemode_state() {
        std::vector<std::uint8_t> out;

        // Entity event 28 raises this player's permission level on the client, which is
        // what makes the F3+F4 switcher usable outside singleplayer.
        if (terila::protocol::write_entity_event(out, entity_id_, 28)) {
            send(out);
        }
        out.clear();

        if (terila::protocol::write_game_event(out, 3, static_cast<float>(gamemode_))) {
            send(out);
        }
        out.clear();

        // A fresh mode starts grounded, except spectator, which is always flying.
        flying_ = gamemode_ == 3;
        send_abilities();
    }

    // The abilities packet is the only place the client learns what the server believes
    // about flight. It also overwrites the flying speed the player scrolled to, so it is
    // sent when that belief changes and not on a timer.
    void Connection::send_abilities() {
        std::vector<std::uint8_t> out;
        const std::uint8_t flags = terila::protocol::player_ability_flags(gamemode_, flying_);
        if (terila::protocol::write_player_abilities(out, flags, flying_speed_)) {
            send(out);
        }
    }

    void Connection::apply_client_abilities(bool flying) {
        // A mode tells the client what it may do, so a claim the mode does not carry is
        // answered with the truth instead of stored.
        if (gamemode_ == 3) {
            flying = true;
        }
        else if (gamemode_ != 1) {
            flying = false;
        }

        if (flying_ == flying) {
            return;
        }
        flying_ = flying;
        send_abilities();
    }

    void Connection::handle_play(std::int32_t id, const std::vector<std::uint8_t>& payload) {
        const auto& ids = terila::protocol::packet_ids();

        // An empty play packet is the client's tick marker, which keeps arriving while the
        // player does nothing, and a keep-alive reply only proves the socket is alive.
        // Neither is play, so the idle clock waits for something real.
        if (!payload.empty() && id != ids.play_keep_alive_serverbound) {
            last_action_ = std::chrono::steady_clock::now();
        }

        if (id == ids.play_client_information_serverbound) {
            if (const auto information =
                    terila::protocol::read_client_information(payload.data(), payload.size())) {
                apply_client_information(*information);
            }
            else {
                LOG_WARN(Network, "invalid client information ({} bytes)", payload.size());
            }
            return;
        }
        if (id == ids.play_keep_alive_serverbound) {
            auto value = terila::protocol::read_int64(payload.data(), payload.size());
            if (!value.has_value()) {
                LOG_WARN(Network, "invalid keep_alive reply ({} bytes)", payload.size());
                return;
            }
            if (*value != pending_keep_alive_id_) {
                LOG_DEBUG(Network, "keep_alive reply id={} does not match sent id={}",
                    *value, pending_keep_alive_id_);
            }
            else {
                keep_alive_answered_ = true;
                LOG_DEBUG(Network, "keep_alive reply: id={}", *value);
            }
            return;
        }
        if (id == ids.play_command_suggestion) {
            handle_command_suggestion(payload);
            return;
        }
        if (id == ids.play_chat_command) {
            const auto command = terila::protocol::read_chat_command(payload);
            if (command.has_value()) {
                LOG_DEBUG(Network, "{} ran command: {}", username_, *command);
                handle_command(*command);
            }
            return;
        }
        if (id == ids.play_container_click) {
            handle_container_click(payload);
            return;
        }
        if (id == ids.play_seen_advancements) {
            handle_seen_advancements(payload);
            return;
        }
        if (id == ids.play_container_close_serverbound) {
            const auto window = terila::protocol::read_varint(payload.data(), payload.size());
            if (window.has_value()) {
                handle_container_close(window->value);
            }
            return;
        }
        if (id == ids.play_player_abilities_serverbound) {
            if (const auto flying = terila::protocol::read_player_abilities(payload)) {
                apply_client_abilities(*flying);
            }
            return;
        }
        if (id == ids.play_change_game_mode) {
            const auto requested = terila::protocol::read_varint(payload.data(), payload.size());
            if (!requested.has_value()) {
                LOG_WARN(Network, "invalid change_game_mode ({} bytes)", payload.size());
                return;
            }
            handle_change_gamemode(requested->value);
            return;
        }
        if (id == ids.play_pick_item_from_block) {
            LOG_DEBUG(Network, "pick_block packet received ({} bytes)", payload.size());
            const auto pos = terila::protocol::unpack_block_pos(payload.data(), payload.size());
            handle_pick_block(pos);
            return;
        }
        if (id == ids.play_set_carried_item) {
            if (payload.size() < 2) return;
            // The slot is a signed short on the wire, so a client can name one the hotbar
            // does not have; keeping it would leave the held item pointing at nothing.
            const std::int32_t requested =
                static_cast<std::int32_t>((payload[0] << 8) | payload[1]);
            carried_slot_ = std::clamp(requested, 0,
                kInventorySlots - kMainInventorySlots - 1);
            refresh_held_item();
            return;
        }
        if (id == ids.play_set_creative_mode_slot) {
            const auto update = terila::protocol::read_creative_slot(payload.data(), payload.size());
            if (!update) {
                LOG_WARN(Network, "invalid set_creative_mode_slot ({} bytes)", payload.size());
                return;
            }

            // The packet writes the creative inventory directly, so outside creative it is
            // an item spawn primitive: a survival client must not reach it at all.
            if (gamemode_ != 1) {
                LOG_WARN(Network, "{} sent set_creative_mode_slot in gamemode {}",
                    username_, gamemode_);
                return;
            }

            // The slot numbering is the protocol's: only the player inventory range maps
            // onto this server's 36 slots, and a stack never exceeds the item cap.
            const std::int32_t index = update->slot - kFirstInventorySlot;
            if (index < 0 || index >= kInventorySlots || update->count < 0 ||
                update->count > kMaxStackSize ||
                (update->count == 0) != (update->item_id == 0)) {
                LOG_WARN(Network, "{} sent out-of-range set_creative_mode_slot (slot {}, "
                    "item {}, count {})", username_, update->slot, update->item_id,
                    update->count);
                return;
            }

            if (update->item_id > 0) {
                // Validate item_id against the registry so a client cannot spawn items that
                // don't exist through the creative slot primitive.
                bool known_item = false;
                for (const auto& [name, id] : data_.item_ids) {
                    if (id == update->item_id) {
                        known_item = true;
                        break;
                    }
                }
                if (!known_item) {
                    LOG_WARN(Network, "{} sent set_creative_mode_slot with unknown item_id {}",
                        username_, update->item_id);
                    return;
                }
                creative_slots_[update->slot] = update->item_id;
            }
            else {
                creative_slots_.erase(update->slot);
            }
            set_inventory_slot(update->slot, update->item_id, update->count);
            refresh_held_item();
            return;
        }
        if (id == ids.play_player_action) {
            const auto action = terila::protocol::read_varint(payload.data(), payload.size());
            // The position is eight bytes, then one face byte and at least one sequence
            // byte: a payload that stops earlier leaves the sequence offset past its end.
            if (!action.has_value() || payload.size() < action->consumed + 9) {
                LOG_WARN(Network, "invalid player_action ({} bytes)", payload.size());
                return;
            }

            const auto pos = terila::protocol::unpack_block_pos(
                payload.data() + action->consumed, payload.size() - action->consumed);

            // Face is one byte, then the sequence varint.
            const std::size_t sequence_offset = action->consumed + 8 + 1;
            const auto sequence = terila::protocol::read_varint(
                payload.data() + sequence_offset, payload.size() - sequence_offset);

            const std::int32_t sequence_value = sequence.has_value() ? sequence->value : 0;
            const terila::world::BlockPos target{ pos.x, pos.y, pos.z };

            // Creative removes the block the moment the dig starts and never waits.
            if (instant_break()) {
                if (action->value == 0 || action->value == 2) {
                    handle_block_break(pos, sequence_value);
                }
                return;
            }

            // Survival holds the block down: 0 starts the dig, 1 lets go, 2 is the client
            // claiming it is done. The server times the dig with the block's hardness, so
            // the claim only counts once the clock agrees.
            switch (action->value) {
            case 0: start_breaking(target); break;
            case 1: abort_breaking(); break;
            case 2: finish_breaking(target); break;
            default: break;
            }
            return;
        }
        if (id == ids.play_use_item) {
            handle_use_item(payload);
            return;
        }
        if (id == ids.play_use_item_on) {
            const auto use = terila::protocol::read_use_item_on(payload.data(), payload.size());
            if (!use) {
                LOG_WARN(Network, "invalid use_item_on ({} bytes)", payload.size());
                return;
            }

            handle_block_place(use->pos, use->face, use->sequence, use->cursor_x,
                use->cursor_y, use->cursor_z);
            return;
        }
        if (id == ids.play_client_command) {
            const auto action = terila::protocol::read_client_command(payload);
            if (!action.has_value()) {
                LOG_WARN(Network, "invalid client_command ({} bytes)", payload.size());
                return;
            }
            handle_client_command(*action);
            return;
        }
        if (id == ids.play_interact) {
            handle_interact(payload);
            return;
        }
        if (id == ids.play_select_trade) {
            handle_select_trade(payload);
            return;
        }
        if (id == ids.play_player_input) {
            handle_player_input(payload);
            return;
        }
        if (id == ids.play_paddle_boat) {
            // The oars the rider is pulling are visual only: the client that sits in the
            // hull animates them itself, and the server never steers.
            return;
        }
        if (id == ids.play_move_vehicle) {
            handle_move_vehicle(payload);
            return;
        }
        if (id == ids.play_attack) {
            const auto target = terila::protocol::read_varint(payload.data(), payload.size());
            if (!target.has_value()) {
                LOG_WARN(Network, "invalid attack packet ({} bytes)", payload.size());
                return;
            }

            // A hull breaks under any hit and leaves its item behind.
            if (boats_ != nullptr && boats_->find(target->value) != nullptr) {
                break_boat(target->value);
                return;
            }

            const auto* mob = mobs_.find(target->value);
            if (mob == nullptr) {
                LOG_DEBUG(Network, "attack on unknown entity id={}", target->value);
                return;
            }

            const float away = terila::entity::yaw_between(
                player_x_, player_z_, mob->x, mob->z);
            mobs_.damage(target->value, kPlayerAttackDamage, away);
            return;
        }
        // A client that only turns sends no position; the rotation is what the other players
        // are shown and what a relog puts back, so it is kept like the one that arrives with
        // a move.
        if (id == ids.play_move_player_rot) {
            if (payload.size() >= 8) {
                yaw_ = angle_at(payload.data(), 0);
                pitch_ = angle_at(payload.data(), 4);
                if (hub_) {
                    hub_->move(entity_id_,
                        PlayerHub::Position{ player_x_, player_y_, player_z_, yaw_, pitch_, dimension_ });
                }
            }
            return;
        }
        if (id == ids.play_move_player_pos || id == ids.play_move_player_pos_rot) {
            const auto x = terila::protocol::read_double(payload.data(), payload.size(), 0);
            const auto y = terila::protocol::read_double(payload.data(), payload.size(), 8);
            const auto z = terila::protocol::read_double(payload.data(), payload.size(), 16);
            if (x.has_value() && y.has_value() && z.has_value()) {
                if (!std::isfinite(*x) || !std::isfinite(*y) || !std::isfinite(*z)) {
                    LOG_WARN(Network, "non-finite move position ignored");
                    return;
                }
                player_x_ = clamp_world_coord(*x);
                player_y_ = *y;
                player_z_ = clamp_world_coord(*z);
                LOG_TRACE(Network, "player moved to ({:.2f}, {:.2f}, {:.2f})", *x, *y, *z);
                update_player_chunk(*x, *z);
                if (id == ids.play_move_player_pos_rot && payload.size() >= 32) {
                    yaw_ = angle_at(payload.data(), 24);
                    pitch_ = angle_at(payload.data(), 28);
                }
                if (hub_) {
                    hub_->move(entity_id_,
                        PlayerHub::Position{ player_x_, player_y_, player_z_, yaw_, pitch_, dimension_ });
                }
            }
            return;
        }
        // client_tick_end arrives with no payload twenty times a second and means nothing to
        // the server, so it is kept out of the debug log where it would bury every other
        // packet.
        if (payload.empty()) {
            LOG_TRACE(Network, "ignored empty play packet id=0x{:02X}", id);
            return;
        }
        LOG_DEBUG(Network, "unhandled play packet id=0x{:02X} ({} bytes)", id, payload.size());
    }

    // Using an item in the air reaches here; a use against a block arrives through
    // handle_block_place, which offers the bottle before any placement.
    void Connection::handle_use_item(const std::vector<std::uint8_t>& payload) {
        const auto use = terila::protocol::read_use_item(payload.data(), payload.size());
        if (!use) {
            LOG_WARN(Network, "invalid use_item ({} bytes)", payload.size());
            return;
        }
        // The off hand is not modelled, so only the main hand can use something.
        if (use->hand != 0) {
            return;
        }
        throw_experience_bottle();
    }

    std::uint32_t Connection::next_effect_random() {
        effect_rng_ ^= effect_rng_ << 13;
        effect_rng_ ^= effect_rng_ >> 17;
        effect_rng_ ^= effect_rng_ << 5;
        return effect_rng_;
    }

    void Connection::resolve_experience_ids() {
        if (experience_ids_ready_) {
            return;
        }
        experience_ids_ready_ = true;

        const auto item = data_.item_ids.find("minecraft:experience_bottle");
        experience_bottle_item_ = item == data_.item_ids.end() ? 0 : item->second;
        const auto bottle = data_.entity_type_ids.find("minecraft:experience_bottle");
        bottle_entity_type_ = bottle == data_.entity_type_ids.end() ? 0 : bottle->second;
        const auto orb = data_.entity_type_ids.find("minecraft:experience_orb");
        orb_entity_type_ = orb == data_.entity_type_ids.end() ? 0 : orb->second;
    }

    bool Connection::throw_experience_bottle() {
        resolve_experience_ids();
        if (bottles_ == nullptr || experience_bottle_item_ == 0 || bottle_entity_type_ == 0 ||
            gamemode_ == 3 || held_item_id_ != experience_bottle_item_) {
            return false;
        }

        const double yaw_radians = static_cast<double>(yaw_) * kDegreesToRadians;
        const double pitch_radians =
            static_cast<double>(pitch_ + kThrowPitch) * kDegreesToRadians;
        const double cos_pitch = std::cos(pitch_radians);

        double vx = -std::sin(yaw_radians) * cos_pitch;
        double vy = -std::sin(pitch_radians);
        double vz = std::cos(yaw_radians) * cos_pitch;

        const double aimed = std::sqrt(vx * vx + vy * vy + vz * vz);
        if (aimed > 1e-6) {
            vx /= aimed;
            vy /= aimed;
            vz /= aimed;
        }

        // The same triangle the client's own shot uses, so a throw is never a perfect line.
        const auto spread = [this]() {
            const double first = static_cast<double>(next_effect_random() % 10000u) / 10000.0;
            const double second = static_cast<double>(next_effect_random() % 10000u) / 10000.0;
            return (first - second) * kThrowSpread;
        };
        vx = (vx + spread()) * kThrowPower;
        vy = (vy + spread()) * kThrowPower;
        vz = (vz + spread()) * kThrowPower;

        const double speed = std::sqrt(vx * vx + vy * vy + vz * vz);
        const float bottle_yaw = static_cast<float>(std::atan2(vx, vz) * kRadiansToDegrees);
        const float bottle_pitch = speed > 1e-6
            ? static_cast<float>(-std::asin(vy / speed) * kRadiansToDegrees)
            : 0.0f;

        const double eye = player_y_ + kEyeHeight - kThrowDrop;
        bottles_->throw_bottle(entity_id_, player_x_, eye, player_z_, vx, vy, vz,
            bottle_yaw, bottle_pitch);

        // Creative keeps the stack; anywhere else one bottle leaves the hand for good.
        if (gamemode_ != 1) {
            const std::int32_t slot = 36 + carried_slot_;
            const std::int32_t index = slot - kFirstInventorySlot;
            if (index >= 0 && index < kInventorySlots) {
                auto& entry = inventory_[static_cast<std::size_t>(index)];
                if (entry.count > 1) {
                    entry.count -= 1;
                }
                else {
                    entry = InvSlot{};
                }
                send_inventory_slot(slot);
            }
        }

        std::vector<std::uint8_t> out;
        const double pitch_roll =
            static_cast<double>(next_effect_random() % 10000u) / 10000.0;
        const float sound_pitch = static_cast<float>(0.4 / (pitch_roll * 0.4 + 0.8));
        if (terila::protocol::write_named_sound(out, "minecraft:entity.experience_bottle.throw",
                kNeutralSource, player_x_, player_y_ + kEyeHeight, player_z_, 0.5f,
                sound_pitch, 0)) {
            send(out);
        }

        LOG_DEBUG(Network, "{} threw a bottle of enchanting", username_);
        return true;
    }

} // namespace terila::network
