#pragma once

#include "commands/arguments/selector.hpp"
#include "item/components.hpp"
#include "world/advancements.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace terila::commands {

    // What a node asks of the source. Levels are ordered, so a node that needs Operator is
    // also runnable by Owner without a second flag.
    enum class Capability : std::uint8_t {
        Everyone = 0,
        Helper = 1,
        Operator = 2,
        Owner = 3
    };

    // What a command may do to the game. The network layer implements it; a command module
    // knows nothing about sockets, inventories or the mob container.
    struct GameApi {
        virtual ~GameApi() = default;

        virtual std::vector<Target> players() const = 0;
        // Everything the source can see, players included. A selector written as @e reads
        // this; @a, @p, @r and a plain name stay on players().
        virtual std::vector<Target> entities() const { return players(); }
        // The dimension a player stands in, spelled as the registry spells it. Empty when
        // this source cannot tell.
        virtual std::string_view dimension_of(std::int32_t entity) const {
            (void)entity;
            return {};
        }
        virtual bool give(std::int32_t entity, std::int32_t item_id, std::int32_t count,
            const item::ComponentsPtr& components) = 0;
        // The stack a target holds in the main hand: the item's name and whatever is on it.
        // Unset when the hand is empty or the source cannot see it.
        struct HeldStack {
            std::string id;
            item::ComponentsPtr components;
        };
        virtual std::optional<HeldStack> main_hand(std::int32_t entity) const {
            (void)entity;
            return std::nullopt;
        }
        // Replaces the components of the main-hand stack, provided the hand still holds the
        // item that was read; false when it does not, so a command never rewrites a stack it
        // never saw.
        virtual bool set_main_hand(std::int32_t entity, std::string_view id,
            const item::ComponentsPtr& components) {
            (void)entity;
            (void)id;
            (void)components;
            return false;
        }
        virtual bool teleport(std::int32_t entity, double x, double y, double z,
            float yaw, float pitch) = 0;
        // Moves an entity into another dimension. False when the build has no such
        // dimension, or when the entity is already in it: the caller then falls back to a
        // plain teleport, which is the same move inside one world.
        virtual bool teleport_in(std::int32_t entity, std::string_view dimension, double x,
            double y, double z, float yaw, float pitch) {
            (void)entity;
            (void)dimension;
            (void)x;
            (void)y;
            (void)z;
            (void)yaw;
            (void)pitch;
            return false;
        }
        virtual bool set_gamemode(std::int32_t entity, int mode) = 0;
        virtual int gamemode(std::int32_t entity) const = 0;
        // The tree this world runs, so a command can name the chain around one advancement.
        // Null when the source has no pack loaded.
        virtual const world::advancements::Tree* advancement_tree() const { return nullptr; }
        // True when the advancement exists in the pack this server runs, so a line can tell
        // a typo from an advancement that simply changed nothing.
        virtual bool advancement_known(std::string_view advancement) const {
            (void)advancement;
            return false;
        }
        // Changes one criterion, or every criterion when the name is empty. False when
        // nothing moved: the criterion was already there, or already gone.
        virtual bool set_advancement(std::int32_t entity, std::string_view advancement,
            std::string_view criterion, bool grant) {
            (void)entity;
            (void)advancement;
            (void)criterion;
            (void)grant;
            return false;
        }
        // False when the type has no entity behind it in this build.
        virtual bool summon(std::string_view type, double x, double y, double z) = 0;
        virtual bool summonable(std::string_view type) const = 0;
        // One line to one player, wherever that player is connected.
        virtual bool tell(std::int32_t entity, std::string_view text) = 0;
        // One line to everyone, the caller included. Returns how many received it.
        virtual std::size_t broadcast(std::string_view text) {
            (void)text;
            return 0;
        }
        // A hit that ignores invulnerability, which is what /kill asks for: a creative
        // player dies to it the same way a survival one does. False when the target is
        // already gone.
        virtual bool kill(std::int32_t entity, std::string_view cause) {
            (void)entity;
            (void)cause;
            return false;
        }
        // The world seed and the player limit /list reports.
        virtual std::int64_t seed() const { return 0; }
        virtual int max_players() const { return 0; }

        // A hit that follows the damage rules, which is what /damage asks for: armour, the
        // game mode and invulnerability all still apply.
        virtual bool damage(std::int32_t entity, float amount, std::string_view cause) {
            (void)entity;
            (void)amount;
            (void)cause;
            return false;
        }

        // The world difficulty as the protocol numbers it (0 peaceful .. 3 hard).
        virtual int difficulty() const { return 2; }
        virtual bool set_difficulty(int level) {
            (void)level;
            return false;
        }

        // The game mode a player joining the world starts in.
        virtual int default_gamemode() const { return 0; }
        virtual bool set_default_gamemode(int mode) {
            (void)mode;
            return false;
        }

        // One block, for the commands that edit the world. A negative state reads as
        // "outside the world".
        virtual std::int32_t block_state_at(std::int32_t x, std::int32_t y,
            std::int32_t z) const {
            (void)x;
            (void)y;
            (void)z;
            return -1;
        }
        virtual bool set_block_state(std::int32_t x, std::int32_t y, std::int32_t z,
            std::int32_t state) {
            (void)x;
            (void)y;
            (void)z;
            (void)state;
            return false;
        }
        // The block an edit replaces breaks first in a destroy mode, so it drops the item
        // a player's pick would have dropped.
        virtual void drop_block(std::int32_t x, std::int32_t y, std::int32_t z,
            std::int32_t state) {
            (void)x;
            (void)y;
            (void)z;
            (void)state;
        }
        // Where a player respawns after dying, and where a joining player starts.
        virtual bool set_spawn_point(std::int32_t entity, double x, double y, double z,
            float yaw, float pitch) {
            (void)entity;
            (void)x;
            (void)y;
            (void)z;
            (void)yaw;
            (void)pitch;
            return false;
        }
        virtual bool set_world_spawn(double x, double y, double z, float yaw, float pitch) {
            (void)x;
            (void)y;
            (void)z;
            (void)yaw;
            (void)pitch;
            return false;
        }

        // Empties matching stacks in a player's inventory and reports how many items went.
        // An item of 0 matches every stack; a max_count of 0 means no limit.
        virtual std::int32_t clear_items(std::int32_t entity, std::int32_t item_id,
            int max_count) {
            (void)entity;
            (void)item_id;
            (void)max_count;
            return 0;
        }
        // A player's experience: the points gathered and the level they add up to. The two
        // travel together, because a level is a reading of the points and not a second
        // pile a command can set on its own.
        virtual std::int32_t experience_points(std::int32_t entity) const {
            (void)entity;
            return 0;
        }
        virtual std::int32_t experience_level(std::int32_t entity) const {
            (void)entity;
            return 0;
        }
        virtual bool set_experience(std::int32_t entity, std::int32_t points,
            std::int32_t level) {
            (void)entity;
            (void)points;
            (void)level;
            return false;
        }

        // Gives one player an effect that lasts duration_ticks (or -1 for forever). Instant
        // effects are resolved by the game layer and leave nothing behind; false means the
        // target refused the effect or already had a stronger one.
        virtual bool apply_effect(std::int32_t entity, std::int32_t effect_id,
            std::int32_t duration_ticks, std::int32_t amplifier, bool show_particles) {
            (void)entity;
            (void)effect_id;
            (void)duration_ticks;
            (void)amplifier;
            (void)show_particles;
            return false;
        }
        // Removes one effect, or every effect when effect_id is negative. True when at
        // least one effect came off.
        virtual bool remove_effects(std::int32_t entity, std::int32_t effect_id) {
            (void)entity;
            (void)effect_id;
            return false;
        }

        // Writes what every joined player holds and flushes the region metadata. False when
        // nobody could write.
        virtual bool save_all() { return false; }
        // Minutes without a packet from a player end that session; zero keeps everyone.
        virtual bool set_idle_timeout(int minutes) {
            (void)minutes;
            return false;
        }
        // Ends the process after the current tick. False when the build has nobody who
        // can end it.
        virtual bool stop_server() { return false; }

        // 0 clear, 1 rain, 2 thunder, held for the given number of ticks.
        virtual int weather() const { return 0; }
        virtual bool set_weather(int kind, std::int64_t ticks) {
            (void)kind;
            (void)ticks;
            return false;
        }

        // Closes a player's connection with a reason.
        virtual bool kick(std::int32_t entity, std::string_view reason) {
            (void)entity;
            (void)reason;
            return false;
        }

        virtual std::int64_t game_time() const = 0;
        virtual std::int64_t time_of_day() const = 0;
        virtual bool night() const = 0;
        virtual void set_time(std::int64_t ticks) = 0;
        virtual void add_time(std::int64_t ticks) = 0;
        virtual void sync_time() = 0;
    };

    // Who runs a command and from where. A console origin has no entity and no position it
    // can act from; commands that need one say so instead of guessing. The capability
    // defaults to Everyone, so a site that forgets the wiring fails closed: an origin that
    // was never told its level can run nothing but the commands every player may run.
    struct Origin {
        std::int32_t entity = 0;
        std::string name;
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        float yaw = 0.0f;
        float pitch = 0.0f;
        // Set by `execute in <dimension>`: empty means the dimension the source stands in.
        std::string dimension;
        Capability capability = Capability::Everyone;
        bool console = false;
        bool silent = false;
        std::function<void(std::string_view)> reply;
        GameApi* game = nullptr;

        void say(std::string_view text) const {
            if (!silent && reply) {
                reply(text);
            }
        }
    };

} // namespace terila::commands
