#include "network/connection.hpp"

#include "commands/registry.hpp"
#include "entity/difficulty.hpp"
#include "entity/mob_data.hpp"
#include "protocol/chat.hpp"
#include "protocol/effect.hpp"
#include "protocol/play.hpp"
#include "protocol/player_state.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace terila::network {

    // The game side of the command module. Every effect a command asks for lands here: the
    // player itself is served locally, anybody else through the hub, and the world through
    // the mob manager the connection already holds.
    class CommandBridge final : public terila::commands::GameApi {
    public:
        explicit CommandBridge(Connection& connection) : connection_(connection) {}

        std::vector<terila::commands::Target> players() const override {
            std::vector<terila::commands::Target> out;
            if (connection_.hub_) {
                for (const auto& member : connection_.hub_->member_info()) {
                    out.push_back(terila::commands::Target{ member.entity, member.name,
                        member.x, member.y, member.z, member.yaw, member.pitch });
                }
            }
            if (out.empty()) {
                out.push_back(self());
            }
            return out;
        }

        bool give(std::int32_t entity, std::int32_t item_id, std::int32_t count,
            const terila::item::ComponentsPtr& components) override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.give_item(item_id, count, components);
            }
            return connection_.hub_->give_to(entity, item_id, count, components);
        }

        bool teleport(std::int32_t entity, double x, double y, double z, float yaw,
            float pitch) override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.teleport_player(x, y, z, yaw, pitch);
            }
            return connection_.hub_->teleport_to(entity, x, y, z, yaw, pitch);
        }

        // `execute in <dimension> run tp` lands here. The local player is moved by this
        // connection; anybody else through the hub, which asks the connection that owns
        // him. False when the name is not a dimension this build has, or when the player
        // already stands there and only needs the plain teleport.
        bool teleport_in(std::int32_t entity, std::string_view dimension, double x, double y,
            double z, float yaw, float pitch) override {
            terila::world::DimensionKind kind{};
            if (!terila::world::worldgen::dimension_kind_of(dimension, kind)) {
                return false;
            }
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.enter_dimension(kind, x, y, z, yaw, pitch);
            }
            return connection_.hub_->travel_to(entity, kind, x, y, z, yaw, pitch);
        }

        bool set_gamemode(std::int32_t entity, int mode) override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.apply_gamemode(mode);
            }
            return connection_.hub_->set_gamemode_to(entity, mode);
        }

        const terila::world::advancements::Tree* advancement_tree() const override {
            return connection_.data_.advancements.get();
        }

        bool advancement_known(std::string_view advancement) const override {
            return connection_.data_.advancements != nullptr &&
                connection_.data_.advancements->find(advancement) != nullptr;
        }

        bool set_advancement(std::int32_t entity, std::string_view advancement,
            std::string_view criterion, bool grant) override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.apply_advancement(advancement, criterion, grant);
            }
            return connection_.hub_->set_advancement_to(entity, advancement, criterion, grant);
        }

        int gamemode(std::int32_t entity) const override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.gamemode_;
            }
            for (const auto& member : connection_.hub_->member_info()) {
                if (member.entity == entity) {
                    return member.gamemode;
                }
            }
            return -1;
        }

        // Which world a player stands in, so `execute if dimension` can compare it with the
        // name the line wrote.
        std::string_view dimension_of(std::int32_t entity) const override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return terila::world::worldgen::dimension_name(connection_.dimension_);
            }
            for (const auto& member : connection_.hub_->member_info()) {
                if (member.entity == entity) {
                    return terila::world::worldgen::dimension_name(member.dimension);
                }
            }
            return {};
        }

        bool summon(std::string_view type, double x, double y, double z) override {
            return connection_.summon_entity(type, x, y, z);
        }

        bool summonable(std::string_view type) const override {
            return terila::entity::data::find_mob_by_name(std::string(type)) != nullptr;
        }

        bool tell(std::int32_t entity, std::string_view text) override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.tell_player(text);
            }
            return connection_.hub_->message_to(entity, text);
        }

        // The player list plus the mobs this connection already owns, so a selector written
        // as @e can name a zombie as readily as a player.
        std::vector<terila::commands::Target> entities() const override {
            std::vector<terila::commands::Target> out = players();
            for (const auto& mob : connection_.mobs_.mobs()) {
                if (mob.dead) {
                    continue;
                }
                out.push_back(terila::commands::Target{ mob.id, mob.type_name, mob.x, mob.y,
                    mob.z, mob.yaw, mob.pitch });
            }
            return out;
        }

        std::size_t broadcast(std::string_view text) override {
            std::size_t reached = 0;
            if (connection_.tell_player(text)) {
                ++reached;
            }
            if (connection_.hub_) {
                for (const auto id : connection_.hub_->members()) {
                    if (id == connection_.entity_id_) {
                        continue;
                    }
                    if (connection_.hub_->message_to(id, text)) {
                        ++reached;
                    }
                }
            }
            return reached;
        }

        bool kill(std::int32_t entity, std::string_view cause) override {
            if (connection_.mobs_.find(entity) != nullptr) {
                return connection_.mobs_.damage(entity, 100000, 0.0f);
            }
            const std::string reason(cause);
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.kill_player(reason);
            }
            return connection_.hub_->kill(entity, reason);
        }

        std::int64_t seed() const override { return connection_.world_seed_; }
        int max_players() const override { return connection_.max_players_; }

        bool damage(std::int32_t entity, float amount, std::string_view cause) override {
            if (connection_.mobs_.find(entity) != nullptr) {
                return connection_.mobs_.damage(entity,
                    static_cast<std::int32_t>(std::max(1.0f, amount)), 0.0f);
            }
            const std::string reason(cause);
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.damage_player(amount, reason);
            }
            return connection_.hub_->damage_player(entity, amount, reason);
        }

        int difficulty() const override {
            return static_cast<int>(*connection_.world_difficulty_);
        }

        bool set_difficulty(int level) override {
            if (level < 0 || level > 3 || connection_.world_difficulty_ == nullptr) {
                return false;
            }
            *connection_.world_difficulty_ = static_cast<terila::entity::Difficulty>(level);
            std::vector<std::uint8_t> out;
            if (!terila::protocol::write_change_difficulty(out,
                    static_cast<std::uint8_t>(level), false)) {
                return false;
            }
            if (connection_.hub_) {
                connection_.hub_->broadcast(out);
            }
            else {
                connection_.send(out);
            }
            return true;
        }

        int default_gamemode() const override {
            return connection_.default_gamemode_ ? *connection_.default_gamemode_ : 0;
        }

        bool set_default_gamemode(int mode) override {
            if (mode < 0 || mode > 3 || connection_.default_gamemode_ == nullptr) {
                return false;
            }
            *connection_.default_gamemode_ = mode;
            return true;
        }

        std::int32_t block_state_at(std::int32_t x, std::int32_t y,
            std::int32_t z) const override {
            const terila::world::BlockPos pos{ x, y, z };
            if (!connection_.inside_world(y)) {
                return -1;
            }
            return connection_.state_at(pos);
        }

        bool set_block_state(std::int32_t x, std::int32_t y, std::int32_t z,
            std::int32_t state) override {
            return connection_.set_block_state(terila::world::BlockPos{ x, y, z }, state);
        }

        void drop_block(std::int32_t x, std::int32_t y, std::int32_t z,
            std::int32_t state) override {
            connection_.spawn_block_drop(terila::world::BlockPos{ x, y, z }, state);
        }

        std::optional<terila::commands::GameApi::HeldStack> main_hand(
            std::int32_t entity) const override {
            terila::commands::GameApi::HeldStack held;
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.main_hand(held.id, held.components)
                    ? std::optional<terila::commands::GameApi::HeldStack>(std::move(held))
                    : std::nullopt;
            }
            const auto hand = connection_.hub_->hand_of(entity);
            if (!hand.held) {
                return std::nullopt;
            }
            held.id = hand.id;
            held.components = hand.components;
            return held;
        }

        bool set_main_hand(std::int32_t entity, std::string_view id,
            const terila::item::ComponentsPtr& components) override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.set_main_hand(id, components);
            }
            return connection_.hub_->set_hand(entity, id, components);
        }

        std::int32_t clear_items(std::int32_t entity, std::int32_t item_id,
            int max_count) override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.clear_inventory(item_id, max_count);
            }
            return connection_.hub_->clear_items(entity, item_id, max_count);
        }

        std::int32_t experience_points(std::int32_t entity) const override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.experience_points();
            }
            const auto found = connection_.hub_->experience_of(entity);
            return found ? found->points : 0;
        }

        std::int32_t experience_level(std::int32_t entity) const override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.experience_level();
            }
            const auto found = connection_.hub_->experience_of(entity);
            return found ? found->level : 0;
        }

        bool set_experience(std::int32_t entity, std::int32_t points,
            std::int32_t level) override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.set_experience(points, level);
            }
            return connection_.hub_->set_experience(entity, points, level);
        }

        bool apply_effect(std::int32_t entity, std::int32_t effect_id,
            std::int32_t duration_ticks, std::int32_t amplifier,
            bool show_particles) override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.apply_effect(effect_id, duration_ticks, amplifier,
                    show_particles);
            }
            return connection_.hub_->apply_effect_to(entity, effect_id, duration_ticks,
                amplifier, show_particles);
        }

        bool remove_effects(std::int32_t entity, std::int32_t effect_id) override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.remove_effects(effect_id);
            }
            return connection_.hub_->remove_effects_from(entity, effect_id);
        }

        bool save_all() override {
            const bool saved = connection_.hub_ != nullptr ? connection_.hub_->save_all()
                                                           : connection_.save_world();
            // The stores are shared by every connection in this process, so their metadata
            // is flushed once, after the members wrote their columns.
            return connection_.flush_stores() && saved;
        }

        bool stop_server() override {
            return connection_.hub_ != nullptr && connection_.hub_->request_stop();
        }

        bool set_idle_timeout(int minutes) override {
            if (connection_.hub_ == nullptr) {
                return false;
            }
            connection_.hub_->set_idle_timeout(minutes);
            return true;
        }

        int weather() const override {
            return connection_.weather_ == nullptr
                ? 0
                : static_cast<int>(connection_.weather_->kind());
        }

        bool set_weather(int kind, std::int64_t ticks) override {
            if (kind < 0 || kind > 2) {
                return false;
            }
            return connection_.set_weather(
                static_cast<terila::world::Weather::Kind>(kind), ticks);
        }

        bool kick(std::int32_t entity, std::string_view reason) override {
            if (entity == connection_.entity_id_) {
                connection_.kick(reason);
                return true;
            }
            return connection_.hub_ != nullptr &&
                connection_.hub_->kick_player(entity, std::string(reason));
        }

        bool set_spawn_point(std::int32_t entity, double x, double y, double z, float yaw,
            float pitch) override {
            if (entity == connection_.entity_id_ || connection_.hub_ == nullptr) {
                return connection_.apply_spawn_point(x, y, z, yaw, pitch);
            }
            return connection_.hub_->set_spawn_location(entity, x, y, z, yaw, pitch);
        }

        bool set_world_spawn(double x, double y, double z, float yaw, float pitch) override {
            if (connection_.world_spawn_ == nullptr) {
                return false;
            }
            connection_.world_spawn_->x = x;
            connection_.world_spawn_->y = y;
            connection_.world_spawn_->z = z;
            connection_.world_spawn_->yaw = yaw;
            connection_.world_spawn_->pitch = pitch;
            connection_.world_spawn_->exact = true;
            return true;
        }

        std::int64_t game_time() const override {
            return connection_.clock_ ? connection_.clock_->game_time : 0;
        }

        std::int64_t time_of_day() const override {
            return connection_.clock_ ? connection_.clock_->time_of_day : 0;
        }

        bool night() const override {
            return connection_.clock_ != nullptr && connection_.clock_->night();
        }

        void set_time(std::int64_t ticks) override {
            if (connection_.clock_) {
                connection_.clock_->set_time_of_day(ticks);
            }
        }

        void add_time(std::int64_t ticks) override {
            if (connection_.clock_) {
                connection_.clock_->tick(ticks);
            }
        }

        void sync_time() override {
            connection_.send_time();
        }

    private:
        terila::commands::Target self() const {
            return terila::commands::Target{ connection_.entity_id_, connection_.username_,
                connection_.player_x_, connection_.player_y_, connection_.player_z_,
                connection_.yaw_, connection_.pitch_ };
        }

        Connection& connection_;
    };

    void Connection::send_system_message(std::string_view text) {
        std::vector<std::uint8_t> out;
        if (terila::protocol::write_system_chat(out, text)) {
            send(out);
        }
    }

    bool Connection::give_item(std::int32_t item_id, std::int32_t count,
        const terila::item::ComponentsPtr& components) {
        return add_to_inventory(item_id, count, components);
    }

    // The hotbar slot the player selected is the main hand. The name is looked up the same
    // way the held item refresh does it, so a command and the mob goals agree on the item.
    bool Connection::main_hand(std::string& id,
        terila::item::ComponentsPtr& components) const {
        const std::int32_t index = kMainInventorySlots + carried_slot_;
        if (index < 0 || index >= kInventorySlots) {
            return false;
        }
        const auto& slot = inventory_[static_cast<std::size_t>(index)];
        if (slot.count <= 0 || slot.item_id == 0) {
            return false;
        }
        id.clear();
        for (const auto& [name, item] : data_.item_ids) {
            if (item == slot.item_id) {
                id = name;
                break;
            }
        }
        if (id.empty()) {
            return false;
        }
        components = slot.components;
        return true;
    }

    bool Connection::set_main_hand(std::string_view id,
        const terila::item::ComponentsPtr& components) {
        std::string held;
        terila::item::ComponentsPtr current;
        if (!main_hand(held, current) || held != id) {
            return false;
        }
        const std::int32_t index = kMainInventorySlots + carried_slot_;
        inventory_[static_cast<std::size_t>(index)].components = components;
        send_inventory_slot(kFirstInventorySlot + index);
        return true;
    }

    bool Connection::teleport_player(double x, double y, double z, float yaw, float pitch) {
        if (state_ != State::Play || closed_ ||
            !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            return false;
        }
        x = clamp_world_coord(x);
        z = clamp_world_coord(z);

        player_x_ = x;
        player_y_ = y;
        player_z_ = z;
        yaw_ = yaw;
        pitch_ = pitch;

        std::vector<std::uint8_t> out;
        if (!terila::protocol::write_player_position(out, next_teleport_id_++, x, y, z, 0.0,
                0.0, 0.0, yaw, pitch)) {
            return false;
        }
        send(out);

        update_player_chunk(x, z);
        if (hub_) {
            hub_->move(entity_id_,
                PlayerHub::Position{ x, y, z, yaw, pitch, dimension_ });
        }
        return true;
    }

    bool Connection::apply_gamemode(int mode) {
        if (mode < 0 || mode > 3 || mode == gamemode_) {
            return false;
        }

        gamemode_ = mode;
        // A dig in progress belongs to the mode it started in.
        abort_breaking();
        LOG_INFO(Network, "{} switched to gamemode {}", username_, gamemode_);
        send_gamemode_state();
        if (hub_) {
            hub_->move(entity_id_,
                PlayerHub::Position{ player_x_, player_y_, player_z_, yaw_, pitch_, dimension_ });
        }
        return true;
    }

    bool Connection::apply_spawn_point(double x, double y, double z, float yaw, float pitch) {
        spawn_x_ = static_cast<std::int32_t>(std::floor(x));
        spawn_z_ = static_cast<std::int32_t>(std::floor(z));
        spawn_y_ = y;
        spawn_exact_ = true;
        spawn_yaw_ = yaw;
        spawn_pitch_ = pitch;
        yaw_ = yaw;
        pitch_ = pitch;
        return true;
    }

    bool Connection::tell_player(std::string_view text) {
        if (state_ != State::Play || closed_) {
            return false;
        }
        send_system_message(text);
        return true;
    }

    bool Connection::summon_entity(std::string_view type, double x, double y, double z) {
        // Cap summons per player to prevent entity spam via /summon.
        static constexpr std::int32_t kMaxSummonsPerPlayer = 100;
        if (summon_count_ >= kMaxSummonsPerPlayer) {
            LOG_DEBUG(Network, "{} summon cap reached", username_);
            return false;
        }
        ++summon_count_;
        return mobs_.spawn_at(std::string(type), x, y, z);
    }

    namespace {

        constexpr float kEffectMaxHealth = 20.0f;
        constexpr std::int32_t kEffectMaxFood = 20;
        constexpr float kEffectMaxSaturation = 5.0f;

        std::string_view effect_short_name(std::string_view name) {
            const auto colon = name.find(':');
            return colon == std::string_view::npos ? name : name.substr(colon + 1);
        }

    } // namespace

    // Applies one tracked effect and tells the players about it. The three instant effects
    // resolve straight into health or food and leave nothing to tick down.
    bool Connection::apply_effect(std::int32_t effect_id, std::int32_t duration_ticks,
        std::int32_t amplifier, bool show_particles) {
        if (!joined_ || dead_ || state_ != State::Play) {
            return false;
        }
        std::string_view name;
        for (const auto& [candidate, id] : data_.mob_effect_ids) {
            if (id == effect_id) {
                name = candidate;
                break;
            }
        }
        if (name.empty()) {
            return false;
        }

        const std::int32_t clamped = std::clamp<std::int32_t>(amplifier, 0, 255);
        if (terila::world::is_instant_effect(name)) {
            const std::string_view short_name = effect_short_name(name);
            const std::int32_t exponent = std::min<std::int32_t>(clamped, 20);
            if (short_name == "instant_health") {
                const double amount = 4.0 * static_cast<double>(1LL << exponent);
                health_ = std::min(kEffectMaxHealth,
                    health_ + static_cast<float>(std::min(amount, 1.0e6)));
                send_health();
                return true;
            }
            if (short_name == "instant_damage") {
                const double amount = 6.0 * static_cast<double>(1LL << exponent);
                return damage_player(static_cast<float>(std::min(amount, 1.0e6)), "magic");
            }
            if (short_name == "saturation") {
                const std::int32_t gain = clamped + 1;
                food_ = std::min(kEffectMaxFood, food_ + gain);
                saturation_ = std::min({ kEffectMaxSaturation, static_cast<float>(food_),
                    saturation_ + 2.0f * static_cast<float>(gain) });
                send_health();
                return true;
            }
        }

        if (duration_ticks != terila::world::kInfiniteEffectTicks && duration_ticks <= 0) {
            return false;
        }
        const terila::world::ActiveEffect effect{ effect_id, duration_ticks, clamped,
            show_particles, show_particles, false };
        if (!effects_.apply(effect)) {
            return false;
        }

        std::vector<std::uint8_t> out;
        const auto flags = terila::protocol::effect_flags(
            effect.show_particles, effect.show_icon, effect.ambient);
        if (terila::protocol::write_update_mob_effect(out, entity_id_, effect.effect_id,
                effect.amplifier, effect.duration_ticks, flags)) {
            send(out);
            if (hub_) {
                hub_->broadcast_except(entity_id_, out);
            }
        }
        return true;
    }

    bool Connection::remove_effects(std::int32_t effect_id) {
        if (!joined_ || state_ != State::Play) {
            return false;
        }
        std::vector<terila::world::ActiveEffect> removed;
        if (effect_id < 0) {
            removed = effects_.clear();
        }
        else if (const auto* found = effects_.find(effect_id)) {
            const terila::world::ActiveEffect copy = *found;
            effects_.remove(effect_id);
            removed.push_back(copy);
        }
        for (const auto& effect : removed) {
            std::vector<std::uint8_t> out;
            if (terila::protocol::write_remove_mob_effect(out, entity_id_, effect.effect_id)) {
                send(out);
                if (hub_) {
                    hub_->broadcast_except(entity_id_, out);
                }
            }
        }
        return !removed.empty();
    }

    // The effects a saved session brought back are sent once the client is in play; the
    // live path also tells the other clients, which already know this player entity.
    void Connection::send_effects() {
        if (!joined_) {
            return;
        }
        for (const auto& effect : effects_.snapshot()) {
            std::vector<std::uint8_t> out;
            const auto flags = terila::protocol::effect_flags(
                effect.show_particles, effect.show_icon, effect.ambient);
            if (terila::protocol::write_update_mob_effect(out, entity_id_, effect.effect_id,
                    effect.amplifier, effect.duration_ticks, flags)) {
                send(out);
            }
        }
    }

    void Connection::tick_effects() {
        if (!joined_ || effects_.empty()) {
            return;
        }
        for (const auto effect_id : effects_.advance_tick()) {
            std::vector<std::uint8_t> out;
            if (terila::protocol::write_remove_mob_effect(out, entity_id_, effect_id)) {
                send(out);
                if (hub_) {
                    hub_->broadcast_except(entity_id_, out);
                }
            }
        }
    }

    void Connection::handle_command(const std::string& command) {
        // A plugin sees the line as the player typed it, slash included, and may take it; a
        // line no plugin took is the server's own command.
        if (hub_ && hub_->dispatch_chat(entity_id_, "/" + command)) {
            return;
        }

        if (!registry_) {
            send_system_message("Commands are not available");
            return;
        }

        CommandBridge bridge(*this);
        terila::commands::Origin origin;
        origin.entity = entity_id_;
        origin.name = username_;
        origin.x = player_x_;
        origin.y = player_y_;
        origin.z = player_z_;
        origin.yaw = yaw_;
        origin.pitch = pitch_;
        // The capability comes from the world's permission store, keyed by the uuid the
        // login resolved; a uuid the client claimed never buys rights. A connection with
        // no store grants nobody.
        if (ops_ != nullptr) {
            ops_->reload_if_changed();
            origin.capability = ops_->level_for(uuid_);
        }
        origin.reply = [this](std::string_view text) { send_system_message(text); };
        origin.game = &bridge;

        terila::commands::RunScope scope;
        registry_->run(origin, command, scope);
    }

} // namespace terila::network
