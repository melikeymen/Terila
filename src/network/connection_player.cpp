#include "network/connection.hpp"

#include "protocol/play.hpp"
#include "protocol/uuid.hpp"
#include "world/player_data.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <string>
#include <utility>

namespace terila::network {

    namespace {

        // The registry lists items by name, so a save walks that map once per saved slot.
        // A save happens on a disconnect or a /save-all, which is rare enough that an index
        // would be more state than it is worth.
        std::string item_name_of(const std::unordered_map<std::string, std::int32_t>& items,
            std::int32_t id) {
            for (const auto& [name, value] : items) {
                if (value == id) {
                    return name;
                }
            }
            return {};
        }

        std::int32_t item_id_of(const std::unordered_map<std::string, std::int32_t>& items,
            const std::string& name) {
            const auto found = items.find(name);
            return found == items.end() ? 0 : found->second;
        }

        // The bars a respawn hands a player, which is also what his file carries when he
        // leaves while dead.
        constexpr float kRespawnHealth = 20.0f;
        constexpr std::int32_t kRespawnFood = 20;
        constexpr float kRespawnSaturation = 5.0f;

    } // namespace

    std::filesystem::path Connection::player_file() const {
        return players_root_ / (terila::protocol::uuid_to_string(uuid_) + ".dat");
    }

    bool Connection::load_player_data() {
        if (players_root_.empty()) {
            return false;
        }
        const auto profile = terila::world::players::read_profile(player_file());
        if (!profile.has_value()) {
            return false;
        }

        // A file keeps the dimension it was written in, and that dimension's region store
        // has to be open before the join packet names it to the client.
        const int index = profile->dimension;
        if (index >= 0 && index < terila::world::kDimensionCount &&
            static_cast<terila::world::DimensionKind>(index) != dimension_) {
            dimension_ = static_cast<terila::world::DimensionKind>(index);
            store_ = stores_[static_cast<std::size_t>(index)];
            // init_terrain picks the generator of the current dimension and is idempotent
            // per dimension, so clearing the flag is all it takes to open the new one.
            terrain_ready_ = false;
            init_terrain();
            if (terrain_ == nullptr || !terrain_->ready()) {
                // Nothing to stand on there: the player joins the overworld instead of
                // falling through a world that was never built.
                LOG_WARN(Network, "{}: the saved dimension cannot be opened, joining the "
                    "overworld", username_);
                dimension_ = terila::world::DimensionKind::Overworld;
                store_ = stores_[0];
                terrain_ready_ = false;
                init_terrain();
                return false;
            }
        }

        player_x_ = profile->x;
        player_y_ = profile->y;
        player_z_ = profile->z;
        yaw_ = profile->yaw;
        pitch_ = profile->pitch;
        health_ = profile->health;
        food_ = profile->food;
        saturation_ = profile->saturation;
        experience_points_ = profile->experience_points;
        experience_level_ = profile->experience_level;
        if (profile->gamemode >= 0 && profile->gamemode <= 3) {
            gamemode_ = profile->gamemode;
        }
        spawn_x_ = profile->spawn_x;
        spawn_z_ = profile->spawn_z;
        spawn_y_ = static_cast<double>(profile->spawn_y);
        spawn_exact_ = profile->spawn_exact;
        spawn_yaw_ = profile->spawn_yaw;
        spawn_pitch_ = profile->spawn_pitch;
        carried_slot_ = std::clamp<std::int32_t>(profile->carried_slot, 0, 8);

        for (std::size_t index = 0; index < profile->slots.size(); ++index) {
            const auto& saved = profile->slots[index];
            if (saved.item.empty() || saved.count <= 0) {
                continue;
            }
            const std::int32_t id = item_id_of(data_.item_ids, saved.item);
            if (id == 0) {
                // An item this build's registry no longer carries: dropping the stack beats
                // putting an id in the window that nothing can name.
                LOG_DEBUG(Network, "{}: the saved stack '{}' is unknown, dropping it",
                    username_, saved.item);
                continue;
            }
            InvSlot& slot = inventory_[index];
            slot.item_id = id;
            slot.count = std::min(saved.count, kMaxStackSize);
            slot.components = saved.has_components
                ? std::make_shared<const terila::item::Components>(saved.components)
                : nullptr;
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

        terila::world::players::Profile profile;
        profile.valid = true;
        profile.dimension = static_cast<int>(dimension_);
        profile.x = player_x_;
        profile.y = player_y_;
        profile.z = player_z_;
        profile.yaw = yaw_;
        profile.pitch = pitch_;
        profile.health = health_;
        profile.food = food_;
        profile.saturation = saturation_;
        profile.experience_points = experience_points_;
        profile.experience_level = experience_level_;
        profile.gamemode = gamemode_;
        profile.spawn_x = spawn_x_;
        profile.spawn_z = spawn_z_;
        profile.spawn_y = static_cast<std::int32_t>(std::floor(spawn_y_));
        profile.spawn_exact = spawn_exact_;
        profile.spawn_yaw = spawn_yaw_;
        profile.spawn_pitch = spawn_pitch_;
        profile.carried_slot = carried_slot_;

        // A player who leaves while dead starts the next session the way the respawn button
        // would have started it, instead of loading into the death screen.
        if (dead_ || health_ <= 0.0f) {
            profile.x = static_cast<double>(spawn_x_) + 0.5;
            profile.z = static_cast<double>(spawn_z_) + 0.5;
            profile.y = spawn_exact_
                ? spawn_y_
                : static_cast<double>(terrain_ != nullptr && terrain_->ready()
                        ? terrain_->surface_height(spawn_x_, spawn_z_) + 1
                        : profile.y);
            profile.health = kRespawnHealth;
            profile.food = kRespawnFood;
            profile.saturation = kRespawnSaturation;
        }

        for (std::int32_t index = 0; index < kInventorySlots; ++index) {
            const InvSlot& slot = inventory_[static_cast<std::size_t>(index)];
            if (slot.count <= 0 || slot.item_id == 0) {
                continue;
            }
            terila::world::players::Stack& saved =
                profile.slots[static_cast<std::size_t>(index)];
            saved.item = item_name_of(data_.item_ids, slot.item_id);
            if (saved.item.empty()) {
                LOG_DEBUG(Network, "{}: the held stack id {} has no name, dropping it",
                    username_, slot.item_id);
                continue;
            }
            saved.count = slot.count;
            if (slot.components != nullptr && !slot.components->empty()) {
                saved.components = *slot.components;
                saved.has_components = true;
            }
        }

        return terila::world::players::write_profile(player_file(), profile);
    }

} // namespace terila::network
