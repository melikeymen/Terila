#include "network/connection.hpp"

#include "entity/experience.hpp"
#include "protocol/chat.hpp"
#include "protocol/play.hpp"
#include "protocol/player_state.hpp"

#include <algorithm>
#include <chrono>
#include <format>
#include <string>

namespace terila::network {

    namespace {

        // Vanilla's ServerPlayer.doTick: health is clamped to [0, max] before it is sent,
        // because a client given 20.0001 draws a full heart row at 10.5.
        constexpr float kMaxHealth = 20.0f;
        constexpr float kMaxSaturation = 5.0f;
        constexpr std::int32_t kMaxFood = 20;

    } // namespace

    void Connection::send_health() {
        health_ = std::clamp(health_, 0.0f, kMaxHealth);
        food_ = std::clamp(food_, static_cast<std::int32_t>(0), kMaxFood);
        saturation_ = std::clamp(saturation_, 0.0f, kMaxSaturation);

        std::vector<std::uint8_t> out;
        if (terila::protocol::write_set_health(out, health_, food_, saturation_)) {
            send(out);
        }
    }

    void Connection::send_experience() {
        std::vector<std::uint8_t> out;
        const float progress = terila::entity::experience_progress(experience_points_,
            experience_level_);
        if (terila::protocol::write_set_experience(out, progress, experience_level_,
                experience_points_)) {
            send(out);
        }
    }

    bool Connection::set_experience(std::int32_t points, std::int32_t level) {
        experience_points_ = std::max<std::int32_t>(0, points);
        experience_level_ = std::clamp(level, 0, terila::entity::kMaxExperienceLevel);
        send_experience();
        return true;
    }

    // Damage types are not modelled yet, so the cause is only used for the death screen; the
    // armour calculation lives with the mobs, which own the attack that produced the number.
    bool Connection::damage_player(float amount, const std::string& cause) {
        if (!joined_ || dead_ || gamemode_ == 1 || gamemode_ == 3) {
            // Creative and spectator players are invulnerable, exactly like vanilla.
            return false;
        }
        if (amount <= 0.0f) {
            return false;
        }

        health_ -= amount;
        LOG_DEBUG(Network, "{} took {:.1f} damage from {} (hp {:.1f})", username_, amount,
            cause.empty() ? "a mob" : cause, std::max(health_, 0.0f));
        send_health();

        if (health_ > 0.0f) {
            return true;
        }
        die(cause);
        return true;
    }

    // /kill is not a hit the world can refuse: the game mode and the size of the blow are
    // not consulted, only whether the player is still standing in the world.
    bool Connection::kill_player(const std::string& cause) {
        if (!joined_ || dead_) {
            return false;
        }
        health_ = 0.0f;
        send_health();
        die(cause);
        return true;
    }

    void Connection::die(const std::string& cause) {
        // Dead: the client shows the death screen until it asks to respawn.
        dead_ = true;
        health_ = 0.0f;
        // Death takes every active effect with it, like the game does.
        remove_effects(-1);
        const std::string message = std::format("{} was slain by {}",
            username_.empty() ? "Player" : username_,
            cause.empty() ? "a mob" : cause);
        std::vector<std::uint8_t> out;
        if (terila::protocol::write_player_combat_kill(out, entity_id_, message)) {
            send(out);
        }
        LOG_INFO(Network, "{} died to {}", username_, cause.empty() ? "a mob" : cause);
    }

    // The respawn button sends client_command with action 0. The client throws its world away
    // when it sees the respawn packet, so the chunks have to be streamed again from scratch.
    void Connection::respawn_player() {
        if (!dead_) {
            return;
        }

        health_ = kMaxHealth;
        food_ = kMaxFood;
        saturation_ = kMaxSaturation;
        dead_ = false;

        std::vector<std::uint8_t> out;
        // A death only sends the player back to this dimension's own spawn: dying in the
        // nether must not move him to the overworld.
        if (terila::protocol::write_respawn(out,
                terila::world::worldgen::dimension_name(dimension_),
                static_cast<std::int64_t>(world_seed_), static_cast<std::uint8_t>(gamemode_),
                sea_level_, terila::world::worldgen::dimension_type_id(dimension_))) {
            send(out);
        }

        // A respawn starts a fresh world on the client, so the chunk loading has to be
        // announced the same way the first login does; without the event the client shows
        // "Loading terrain" for its full thirty second timeout.
        out.clear();
        if (terila::protocol::write_game_event(out, 13, 0.0f)) {
            send(out);
        }
        send_health();
        // Dying does not take the experience away, so the bar is restored with the health.
        send_experience();
        send_effects();

        player_x_ = spawn_x_ + 0.5;
        player_z_ = spawn_z_ + 0.5;
        player_y_ = spawn_exact_
            ? spawn_y_
            : static_cast<double>(terrain_->surface_height(spawn_x_, spawn_z_) + 1);

        out.clear();
        if (terila::protocol::write_player_position(out, next_teleport_id_++, player_x_, player_y_,
                player_z_, 0.0, 0.0, 0.0, yaw_, pitch_)) {
            send(out);
        }

        if (hub_) {
            hub_->move(entity_id_,
                PlayerHub::Position{ player_x_, player_y_, player_z_, yaw_, pitch_, dimension_ });
        }

        // The client dropped the whole world with the respawn packet, so every chunk has to
        // be streamed again; update_player_chunk would stay quiet because the column it is
        // asked about is the one it already believes it is centred on.
        center_cx_ = chunk_coordinate(spawn_x_);
        center_cz_ = chunk_coordinate(spawn_z_);
        sent_chunks_.clear();
        out.clear();
        if (terila::protocol::write_set_center_chunk(out, center_cx_, center_cz_)) {
            send(out);
        }
        queue_chunk_area(center_cx_, center_cz_);

        LOG_INFO(Network, "{} respawned at ({:.1f}, {:.1f}, {:.1f})", username_, player_x_,
            player_y_, player_z_);
    }

    void Connection::send_time() {
        if (clock_ == nullptr) {
            return;
        }
        std::vector<std::uint8_t> out;
        if (terila::protocol::write_set_time(out, clock_->game_time, clock_->time_of_day)) {
            send(out);
        }
    }

    // Twenty ticks between packets keeps the client's clock within a second of the server's;
    // a packet per tick would be twenty times the traffic for the same sky.
    void Connection::tick_time() {
        if (!joined_) {
            return;
        }

        // A quiet player is dropped, but a quiet socket is not the same thing: keep-alive
        // replies and the client's tick marker keep arriving without any play behind them.
        // The clock only moves on real packets, which is what vanilla times out on too.
        if (hub_ != nullptr && !closing_) {
            const int idle_minutes = hub_->idle_timeout();
            if (idle_minutes > 0 && std::chrono::steady_clock::now() - last_action_ >=
                    std::chrono::minutes(idle_minutes)) {
                kick("You have been idle for too long!");
                return;
            }
        }

        // Effects count down on the server tick and drop off one remove packet at a time.
        tick_effects();

        // Vanilla's peaceful regeneration: a full food bar heals a heart every four seconds.
        if (!dead_ && health_ < kMaxHealth && food_ >= 18) {
            if (++regen_ticks_ >= 80) {
                regen_ticks_ = 0;
                health_ = std::min(kMaxHealth, health_ + 1.0f);
                send_health();
            }
        }
        else {
            regen_ticks_ = 0;
        }
        if (--time_sync_ticks_ > 0) {
            return;
        }
        time_sync_ticks_ = static_cast<int>(terila::world::WorldClock::kTicksPerSecond);
        send_time();
    }

    void Connection::handle_client_command(std::int32_t action) {
        // 0 is "perform respawn", 1 is "request stats", which this server has no answer for.
        if (action == 0) {
            respawn_player();
        }
    }

    // Right-clicking a mob feeds it when the held item is one of its foods.
    void Connection::handle_interact(const std::vector<std::uint8_t>& payload) {
        const auto interact = terila::protocol::read_interact(payload);
        if (!interact) {
            LOG_WARN(Network, "invalid interact packet ({} bytes)", payload.size());
            return;
        }

        sneaking_ = interact->secondary;

        // A boat is a seat: a hand click on the hull takes it when nobody is in it.
        if (boats_ != nullptr && !interact->secondary) {
            if (const auto* boat = boats_->find(interact->entity_id); boat != nullptr) {
                mount_boat(boat->id);
                return;
            }
        }

        // Reach check for all entity interactions: 4.5 blocks squared, vanilla survival
        // attack reach.
        const auto reach_check = [this](std::int32_t entity_id) -> bool {
            if (const auto* mob = mobs_.find(entity_id); mob != nullptr) {
                const double dx = mob->x - player_x_;
                const double dz = mob->z - player_z_;
                return dx * dx + dz * dz <= 20.25;
            }
            return false;
        };

        // A villager with something to sell opens its trade window on a main-hand click;
        // sneaking or the off hand keeps the click for feeding instead.
        if (!interact->secondary) {
            if (auto* mob = mobs_.find_mutable(interact->entity_id);
                mob != nullptr && mob->is_villager && !mob->dead) {
                if (!reach_check(interact->entity_id)) {
                    LOG_DEBUG(Network, "{} interact out of reach on entity {}",
                        username_, interact->entity_id);
                    return;
                }
                open_merchant(*mob);
                return;
            }
        }

        if (reach_check(interact->entity_id) &&
            mobs_.feed(interact->entity_id, held_item_name_)) {
            LOG_DEBUG(Network, "{} fed entity {} with {}", username_, interact->entity_id,
                held_item_name_);
        }
    }

} // namespace terila::network
