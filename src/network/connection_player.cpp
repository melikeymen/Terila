#include "network/connection.hpp"

#include "network/player_session.hpp"
#include "protocol/play.hpp"
#include "protocol/uuid.hpp"
#include "world/player_data.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <utility>

namespace terila::network {

    namespace {

        // The bars a respawn hands a player, which is also what his file carries when he
        // leaves while dead.
        constexpr float kRespawnHealth = 20.0f;
        constexpr std::int32_t kRespawnFood = 20;
        constexpr float kRespawnSaturation = 5.0f;

    } // namespace

    std::filesystem::path Connection::player_file() const {
        return players_root_ / (terila::protocol::uuid_to_string(uuid_) + ".dat");
    }

    PlayerSession Connection::capture_session() const {
        PlayerSession session;
        session.dimension = static_cast<int>(dimension_);
        session.x = player_x_;
        session.y = player_y_;
        session.z = player_z_;
        session.yaw = yaw_;
        session.pitch = pitch_;
        session.health = health_;
        session.food = food_;
        session.saturation = saturation_;
        session.experience_points = experience_points_;
        session.experience_level = experience_level_;
        session.gamemode = gamemode_;
        session.spawn_x = spawn_x_;
        session.spawn_y = static_cast<std::int32_t>(std::floor(spawn_y_));
        session.spawn_z = spawn_z_;
        session.spawn_exact = spawn_exact_;
        session.spawn_yaw = spawn_yaw_;
        session.spawn_pitch = spawn_pitch_;
        session.carried_slot = carried_slot_;

        // A player who leaves while dead starts the next session the way the respawn button
        // would have started it, instead of loading into the death screen.
        if (dead_ || health_ <= 0.0f) {
            session.x = static_cast<double>(spawn_x_) + 0.5;
            session.z = static_cast<double>(spawn_z_) + 0.5;
            session.y = spawn_exact_
                ? spawn_y_
                : static_cast<double>(terrain_ != nullptr && terrain_->ready()
                        ? terrain_->surface_height(spawn_x_, spawn_z_) + 1
                        : session.y);
            session.health = kRespawnHealth;
            session.food = kRespawnFood;
            session.saturation = kRespawnSaturation;
        }

        for (std::int32_t index = 0; index < kInventorySlots; ++index) {
            const InvSlot& slot = inventory_[static_cast<std::size_t>(index)];
            if (slot.item_id == 0 || slot.count <= 0) {
                continue;
            }
            PlayerSession::Slot& saved = session.slots[static_cast<std::size_t>(index)];
            saved.item_id = slot.item_id;
            saved.count = slot.count;
            if (slot.components != nullptr && !slot.components->empty()) {
                saved.components = *slot.components;
                saved.has_components = true;
            }
        }
        if (!dead_ && health_ > 0.0f) {
            session.effects = effects_.snapshot();
        }
        return session;
    }

    bool Connection::apply_session(const PlayerSession& session) {
        // A file keeps the dimension it was written in, and that dimension's region store has
        // to be open before the join packet names it to the client.
        const int index = session.dimension;
        if (index < 0 || index >= terila::world::kDimensionCount) {
            LOG_WARN(Network, "{}: saved dimension {} does not exist", username_, index);
            return false;
        }
        if (static_cast<terila::world::DimensionKind>(index) != dimension_) {
            dimension_ = static_cast<terila::world::DimensionKind>(index);
            store_ = stores_[static_cast<std::size_t>(index)];
            // init_terrain picks the generator of the current dimension and is idempotent per
            // dimension, so clearing the flag is all it takes to open the new one.
            terrain_ready_ = false;
            init_terrain();
            if (terrain_ == nullptr || !terrain_->ready()) {
                // Nothing to stand on there: the player joins the overworld instead of falling
                // through a world that was never built.
                LOG_WARN(Network, "{}: the saved dimension cannot be opened, joining the "
                    "overworld", username_);
                dimension_ = terila::world::DimensionKind::Overworld;
                store_ = stores_[0];
                terrain_ready_ = false;
                init_terrain();
                return false;
            }
        }

        player_x_ = session.x;
        player_y_ = session.y;
        player_z_ = session.z;
        yaw_ = session.yaw;
        pitch_ = session.pitch;
        health_ = session.health;
        food_ = session.food;
        saturation_ = session.saturation;
        experience_points_ = session.experience_points;
        experience_level_ = session.experience_level;
        gamemode_ = session.gamemode;
        spawn_x_ = session.spawn_x;
        spawn_z_ = session.spawn_z;
        spawn_y_ = static_cast<double>(session.spawn_y);
        spawn_exact_ = session.spawn_exact;
        spawn_yaw_ = session.spawn_yaw;
        spawn_pitch_ = session.spawn_pitch;
        carried_slot_ = session.carried_slot;
        effects_.clear();
        for (const auto& effect : session.effects) {
            effects_.apply(effect);
        }

        for (std::int32_t index = 0; index < kInventorySlots; ++index) {
            const PlayerSession::Slot& saved = session.slots[static_cast<std::size_t>(index)];
            InvSlot& slot = inventory_[static_cast<std::size_t>(index)];
            slot = InvSlot{};
            if (saved.item_id == 0 || saved.count <= 0) {
                continue;
            }
            slot.item_id = saved.item_id;
            slot.count = std::min(saved.count, kMaxStackSize);
            slot.components = saved.has_components
                ? std::make_shared<const terila::item::Components>(saved.components)
                : nullptr;
        }
        return true;
    }

    bool Connection::load_player_data() {
        if (players_root_.empty()) {
            return false;
        }
        const auto profile = terila::world::players::read_profile(player_file());
        if (!profile.has_value()) {
            return false;
        }
        if (!apply_session(session_of(*profile, data_.item_ids, &data_.mob_effect_ids))) {
            return false;
        }

        // The progress is part of the session: the client is sent the criteria it names and
        // the tests that run later start from the same set.
        advancement_progress_.criteria.clear();
        for (const auto& record : profile->advancement_criteria) {
            advancement_progress_.grant(record.advancement, record.criterion, record.millis);
        }

        resumed_ = true;
        LOG_INFO(Network, "{} resumed at ({:.1f}, {:.1f}, {:.1f}) in {}", username_, player_x_,
            player_y_, player_z_, terila::world::worldgen::dimension_name(dimension_));
        return true;
    }

    bool Connection::save_player() const {
        if (!joined_ || players_root_.empty()) {
            return false;
        }
        auto profile = profile_of(capture_session(), data_.item_ids, &data_.mob_effect_ids);
        for (const auto& [advancement, criteria] : advancement_progress_.criteria) {
            for (const auto& [criterion, millis] : criteria) {
                profile.advancement_criteria.push_back({ advancement, criterion, millis });
            }
        }
        return terila::world::players::write_profile(player_file(), profile);
    }

} // namespace terila::network
