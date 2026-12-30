#include <gtest/gtest.h>

#include "commands/registry.hpp"
#include "commands/suggestions.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace commands = terila::commands;

namespace {

    struct FakeGame final : commands::GameApi {
        std::vector<commands::Target> members;
        std::vector<commands::Target> mobs;
        std::vector<std::string> replies;
        std::vector<std::int32_t> kills;
        std::vector<std::string> broadcasts;
        std::int64_t world_seed = 12345;
        int player_limit = 20;
        std::map<std::tuple<std::int32_t, std::int32_t, std::int32_t>, std::int32_t> blocks;
        std::vector<std::pair<std::int32_t, float>> damages;
        std::vector<std::tuple<std::int32_t, std::int32_t, std::int32_t, std::int32_t>> drops;
        std::vector<std::tuple<double, double, double>> spawn_points;
        std::vector<std::pair<std::int32_t, int>> clears;
        std::map<std::int32_t, std::pair<std::int32_t, std::int32_t>> experience;
        std::vector<std::string> kicked;
        int weather_kind = 0;
        std::int64_t weather_ticks = 0;
        bool stop_requested = false;
        int idle_timeout = 0;
        bool save_requested = false;
        bool save_ok = true;
        bool world_spawn_set = false;
        double world_spawn_x = 0.0;
        double world_spawn_y = 0.0;
        double world_spawn_z = 0.0;
        int world_difficulty = 2;
        int default_mode = 0;
        std::vector<std::pair<std::int32_t, std::int32_t>> gifts;
        // What each player holds, as /enchant reads it.
        std::map<std::int32_t, commands::GameApi::HeldStack> hands;
        std::vector<std::string> teleports;
        std::vector<std::pair<std::int32_t, int>> modes;
        std::vector<std::string> summons;
        std::vector<std::string> messages;
        std::vector<std::tuple<std::int32_t, std::string, std::string, bool>> advancements;
        struct EffectCall {
            std::int32_t entity = 0;
            std::int32_t effect = 0;
            std::int32_t duration = 0;
            std::int32_t amplifier = 0;
            bool particles = true;
        };
        std::vector<EffectCall> applied_effects;
        std::vector<std::pair<std::int32_t, std::int32_t>> removed_effects;
        std::int64_t clock = 0;
        std::int64_t day = 0;
        bool is_night = false;
        int syncs = 0;
        std::string dimension = "minecraft:overworld";

        FakeGame() {
            members = {
                commands::Target{ 1, "Alex", 0.0, 64.0, 0.0, 90.0f, 0.0f },
                commands::Target{ 2, "Steve", 10.0, 64.0, 0.0, 180.0f, 0.0f },
            };
        }

        std::vector<commands::Target> players() const override { return members; }

        std::string_view dimension_of(std::int32_t) const override { return dimension; }

        bool give(std::int32_t entity, std::int32_t item_id, std::int32_t count,
            const terila::item::ComponentsPtr&) override {
            gifts.emplace_back(entity, item_id * 1000 + count);
            return true;
        }

        std::optional<commands::GameApi::HeldStack> main_hand(
            std::int32_t entity) const override {
            const auto found = hands.find(entity);
            if (found == hands.end()) {
                return std::nullopt;
            }
            return found->second;
        }

        bool set_main_hand(std::int32_t entity, std::string_view id,
            const terila::item::ComponentsPtr& components) override {
            const auto found = hands.find(entity);
            if (found == hands.end() || found->second.id != id) {
                return false;
            }
            found->second.components = components;
            return true;
        }

        bool teleport(std::int32_t entity, double x, double y, double z, float yaw,
            float pitch) override {
            teleports.push_back(std::to_string(entity) + ":" + std::to_string(x) + "," +
                std::to_string(y) + "," + std::to_string(z) + ":" + std::to_string(yaw) +
                "," + std::to_string(pitch));
            return true;
        }

        bool set_gamemode(std::int32_t entity, int mode) override {
            modes.emplace_back(entity, mode);
            return true;
        }

        int gamemode(std::int32_t) const override { return 0; }

        bool summon(std::string_view type, double x, double y, double z) override {
            summons.push_back(std::string(type) + "@" + std::to_string(x) + "," +
                std::to_string(y) + "," + std::to_string(z));
            return true;
        }

        bool summonable(std::string_view type) const override {
            return type == "minecraft:pig";
        }

        bool tell(std::int32_t entity, std::string_view text) override {
            messages.push_back(std::to_string(entity) + ":" + std::string(text));
            return true;
        }

        std::vector<commands::Target> entities() const override {
            std::vector<commands::Target> out = members;
            out.insert(out.end(), mobs.begin(), mobs.end());
            return out;
        }

        bool kill(std::int32_t entity, std::string_view) override {
            kills.push_back(entity);
            return true;
        }

        std::size_t broadcast(std::string_view text) override {
            broadcasts.emplace_back(text);
            return members.size();
        }

        std::int64_t seed() const override { return world_seed; }
        int max_players() const override { return player_limit; }

        bool damage(std::int32_t entity, float amount, std::string_view) override {
            damages.emplace_back(entity, amount);
            return true;
        }

        int difficulty() const override { return world_difficulty; }
        bool set_difficulty(int level) override {
            world_difficulty = level;
            return true;
        }
        int default_gamemode() const override { return default_mode; }
        bool set_default_gamemode(int mode) override {
            default_mode = mode;
            return true;
        }

        std::int32_t block_state_at(std::int32_t x, std::int32_t y,
            std::int32_t z) const override {
            const auto it = blocks.find(std::make_tuple(x, y, z));
            return it == blocks.end() ? 0 : it->second;
        }

        bool set_block_state(std::int32_t x, std::int32_t y, std::int32_t z,
            std::int32_t state) override {
            blocks[std::make_tuple(x, y, z)] = state;
            return true;
        }

        void drop_block(std::int32_t x, std::int32_t y, std::int32_t z,
            std::int32_t state) override {
            drops.emplace_back(x, y, z, state);
        }

        std::int32_t clear_items(std::int32_t, std::int32_t item_id, int max_count) override {
            clears.emplace_back(item_id, max_count);
            return 2;
        }

        std::int32_t experience_points(std::int32_t entity) const override {
            const auto it = experience.find(entity);
            return it == experience.end() ? 0 : it->second.first;
        }

        std::int32_t experience_level(std::int32_t entity) const override {
            const auto it = experience.find(entity);
            return it == experience.end() ? 0 : it->second.second;
        }

        bool set_experience(std::int32_t entity, std::int32_t points,
            std::int32_t level) override {
            experience[entity] = { points, level };
            return true;
        }

        bool save_all() override {
            save_requested = true;
            return save_ok;
        }

        bool stop_server() override {
            stop_requested = true;
            return true;
        }

        bool set_idle_timeout(int minutes) override {
            idle_timeout = minutes;
            return true;
        }

        int weather() const override { return weather_kind; }

        bool set_weather(int kind, std::int64_t ticks) override {
            weather_kind = kind;
            weather_ticks = ticks;
            return true;
        }

        bool kick(std::int32_t, std::string_view reason) override {
            kicked.emplace_back(reason);
            return true;
        }

        bool set_spawn_point(std::int32_t, double x, double y, double z, float,
            float) override {
            spawn_points.emplace_back(x, y, z);
            return true;
        }

        bool set_world_spawn(double x, double y, double z, float, float) override {
            world_spawn_set = true;
            world_spawn_x = x;
            world_spawn_y = y;
            world_spawn_z = z;
            return true;
        }

        std::int64_t game_time() const override { return clock; }
        std::int64_t time_of_day() const override { return day; }
        bool night() const override { return is_night; }
        void set_time(std::int64_t ticks) override { day = ticks; }
        void add_time(std::int64_t ticks) override { day += ticks; }
        void sync_time() override { ++syncs; }

        bool advancement_known(std::string_view advancement) const override {
            return advancement == "minecraft:story/root" ||
                advancement == "minecraft:story/mine_stone";
        }

        bool set_advancement(std::int32_t entity, std::string_view advancement,
            std::string_view criterion, bool grant) override {
            advancements.emplace_back(entity, std::string(advancement),
                std::string(criterion), grant);
            return true;
        }

        bool apply_effect(std::int32_t entity, std::int32_t effect_id,
            std::int32_t duration_ticks, std::int32_t amplifier,
            bool show_particles) override {
            applied_effects.push_back(
                EffectCall{ entity, effect_id, duration_ticks, amplifier, show_particles });
            return true;
        }

        bool remove_effects(std::int32_t entity, std::int32_t effect_id) override {
            removed_effects.emplace_back(entity, effect_id);
            return true;
        }
    };

    struct Harness {
        terila::data::RegistryData data;
        terila::item::ComponentIds components;
        commands::Registry registry;
        FakeGame game;
        std::vector<std::string> replies;

        Harness() : registry(data, components) {
            data.command_argument_types = {
                { "brigadier:integer", 3 },
                { "brigadier:string", 5 },
                { "minecraft:entity", 6 },
                { "minecraft:item_stack", 14 },
                { "minecraft:vec3", 15 },
                { "minecraft:rotation", 16 },
                { "minecraft:gamemode", 17 },
                { "minecraft:message", 20 },
                { "minecraft:resource_location", 21 },
                { "minecraft:block_state", 22 },
                { "brigadier:double", 4 },
            };
            terila::data::BlockStateInfo stone;
            stone.id = 1;
            terila::data::BlockStateInfo stairs_north;
            stairs_north.id = 2;
            stairs_north.properties = { { "facing", "north" }, { "half", "bottom" } };
            terila::data::BlockStateInfo stairs_south;
            stairs_south.id = 3;
            stairs_south.properties = { { "facing", "south" }, { "half", "bottom" } };
            data.block_states = {
                { "minecraft:stone", { stone } },
                { "minecraft:oak_stairs", { stairs_north, stairs_south } },
            };
            data.block_state_ids = {
                { "minecraft:stone", 1 },
                { "minecraft:oak_stairs", 2 },
            };
            data.item_ids = { { "minecraft:stone", 1 }, { "minecraft:diamond", 2 } };
            data.mob_effect_ids = {
                { "minecraft:speed", 0 },
                { "minecraft:strength", 4 },
                { "minecraft:instant_health", 5 },
                { "minecraft:poison", 18 },
                { "minecraft:saturation", 22 },
            };
            registry.install_all();
        }

        commands::Origin origin() {
            commands::Origin origin;
            origin.entity = 1;
            origin.name = "Alex";
            origin.x = 0.0;
            origin.y = 64.0;
            origin.z = 0.0;
            origin.yaw = 90.0f;
            origin.capability = commands::Capability::Owner;
            origin.reply = [this](std::string_view text) {
                replies.emplace_back(text);
            };
            origin.game = &game;
            game.replies = replies;
            return origin;
        }
    };

} // namespace

TEST(EffectSuggestions, OfferTheEffectNamesForGiveAndClear) {
    Harness harness;
    const auto all = commands::suggest_command("effect give _melikeymen_ ", nullptr,
        harness.data.mob_effect_ids);
    EXPECT_EQ(all.start, 25u);
    EXPECT_EQ(all.length, 0u);
    EXPECT_EQ(all.values,
        (std::vector<std::string>{ "minecraft:instant_health", "minecraft:poison",
            "minecraft:saturation", "minecraft:speed", "minecraft:strength" }));

    const auto short_name = commands::suggest_command("effect give Alex haste", nullptr,
        harness.data.mob_effect_ids);
    EXPECT_EQ(short_name.start, 17u);
    EXPECT_EQ(short_name.length, 5u);
    EXPECT_TRUE(short_name.values.empty());

    const auto typed = commands::suggest_command("/effect give Alex stre", nullptr,
        harness.data.mob_effect_ids);
    EXPECT_EQ(typed.start, 18u);
    EXPECT_EQ(typed.length, 4u);
    EXPECT_EQ(typed.values, (std::vector<std::string>{ "minecraft:strength" }));

    const auto cleared = commands::suggest_command("effect clear Alex sat", nullptr,
        harness.data.mob_effect_ids);
    EXPECT_EQ(cleared.values, (std::vector<std::string>{ "minecraft:saturation" }));

    const auto targets = commands::suggest_command("effect clear ", nullptr,
        harness.data.mob_effect_ids);
    EXPECT_TRUE(targets.values.empty());
}

TEST(CommandDispatchTest, GivesAnItemToTheCaller) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "give minecraft:stone 3", scope);

    EXPECT_TRUE(result.ok);
    ASSERT_EQ(harness.game.gifts.size(), 1u);
    EXPECT_EQ(harness.game.gifts[0].first, 1);
    EXPECT_EQ(harness.game.gifts[0].second, 1003);   // item 1, count 3
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("Gave minecraft:stone x3"),
        std::string::npos);
}

TEST(CommandDispatchTest, ReproGiveDiamondNoTarget) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "give diamond", scope);

    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.count, 1);
    ASSERT_EQ(harness.game.gifts.size(), 1u);
    EXPECT_EQ(harness.game.gifts[0].second, 2001);   // item 2, count 1
}

TEST(CommandDispatchTest, GivesToASelector) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "give @a minecraft:diamond", scope);

    EXPECT_TRUE(result.ok);
    EXPECT_EQ(harness.game.gifts.size(), 2u);
    EXPECT_EQ(result.count, 2);
}

TEST(CommandDispatchTest, SetTimeMovesTheClock) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "time set day", scope);

    EXPECT_TRUE(result.ok);
    EXPECT_EQ(harness.game.day, 1000);
    EXPECT_EQ(harness.game.syncs, 1);
}

TEST(CommandDispatchTest, GamemodeChangesTheCaller) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "gamemode creative", scope);

    EXPECT_TRUE(result.ok);
    ASSERT_EQ(harness.game.modes.size(), 1u);
    EXPECT_EQ(harness.game.modes[0].first, 1);
    EXPECT_EQ(harness.game.modes[0].second, 1);
}

TEST(CommandDispatchTest, TeleportResolvesAbsoluteAndRelativeCoordinates) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    ASSERT_TRUE(harness.registry.run(origin, "tp 1 2 3", scope).ok);
    ASSERT_EQ(harness.game.teleports.size(), 1u);
    EXPECT_EQ(harness.game.teleports[0], "1:1.000000,2.000000,3.000000:90.000000,0.000000");

    ASSERT_TRUE(harness.registry.run(origin, "tp ~ ~1 ~", scope).ok);
    ASSERT_EQ(harness.game.teleports.size(), 2u);
    // Relative to the victim, which is the caller standing at y=64.
    EXPECT_EQ(harness.game.teleports[1],
        "1:0.000000,65.000000,0.000000:90.000000,0.000000");
}

TEST(CommandDispatchTest, TeleportToAPlayerUsesItsFacing) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    ASSERT_TRUE(harness.registry.run(origin, "tp Steve", scope).ok);
    ASSERT_EQ(harness.game.teleports.size(), 1u);
    EXPECT_EQ(harness.game.teleports[0],
        "1:10.000000,64.000000,0.000000:180.000000,0.000000");
}

TEST(CommandDispatchTest, SummonRefusesAnUnknownEntity) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_FALSE(harness.registry.run(origin, "summon minecraft:dragon 1 2 3", scope).ok);

    const auto result = harness.registry.run(origin, "summon pig 1 2 3", scope);
    EXPECT_TRUE(result.ok);
    ASSERT_EQ(harness.game.summons.size(), 1u);
    EXPECT_EQ(harness.game.summons[0], "minecraft:pig@1.000000,2.000000,3.000000");
}

TEST(CommandDispatchTest, MessageReachesEachTarget) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "msg Steve hello there", scope);

    EXPECT_TRUE(result.ok);
    ASSERT_EQ(harness.game.messages.size(), 1u);
    EXPECT_EQ(harness.game.messages[0], "2:Alex whispers to you: hello there");
}

TEST(CommandDispatchTest, ExecuteRunsTheTailAsAnotherPlayer) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result =
        harness.registry.run(origin, "execute as Steve run give minecraft:stone", scope);

    EXPECT_TRUE(result.ok);
    ASSERT_EQ(harness.game.gifts.size(), 1u);
    EXPECT_EQ(harness.game.gifts[0].first, 2);
}

TEST(CommandDispatchTest, UnknownCommandIsReported) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "nope", scope);

    EXPECT_FALSE(result.ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("unknown"), std::string::npos);
}

TEST(CommandDispatchTest, IncompleteCommandIsReported) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_FALSE(harness.registry.run(origin, "time set", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("incomplete"), std::string::npos);
}

TEST(CommandDispatchTest, KillWithoutATargetKillsTheCaller) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "kill", scope);

    EXPECT_TRUE(result.ok);
    ASSERT_EQ(harness.game.kills.size(), 1u);
    EXPECT_EQ(harness.game.kills[0], 1);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("Killed Alex"), std::string::npos);
}

TEST(CommandDispatchTest, KillWithASelectorKillsEveryMatch) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "kill @a", scope);

    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.count, 2);
    EXPECT_EQ(harness.game.kills, (std::vector<std::int32_t>{ 1, 2 }));
}

TEST(CommandDispatchTest, KillReachesAMobThroughTheWideSelector) {
    Harness harness;
    harness.game.mobs.push_back(
        commands::Target{ 77, "minecraft:zombie", 3.0, 64.0, 0.0, 0.0f, 0.0f });
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "kill @e[limit=3]", scope);

    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.count, 3);
    ASSERT_EQ(harness.game.kills.size(), 3u);
    EXPECT_EQ(harness.game.kills[2], 77);
}

TEST(CommandDispatchTest, SeedReportsTheWorldSeed) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "seed", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("12345"), std::string::npos);
}

TEST(CommandDispatchTest, ListReportsTheOnlinePlayers) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "list", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("2 of a max of 20"), std::string::npos);
    EXPECT_NE(harness.replies.front().find("Alex"), std::string::npos);
}

TEST(CommandDispatchTest, SayReachesEveryPlayer) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "say hello there", scope).ok);
    ASSERT_EQ(harness.game.broadcasts.size(), 1u);
    EXPECT_EQ(harness.game.broadcasts[0], "[Alex] hello there");
}

TEST(CommandDispatchTest, MeAnnouncesAnAction) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "me waves", scope).ok);
    ASSERT_EQ(harness.game.broadcasts.size(), 1u);
    EXPECT_EQ(harness.game.broadcasts[0], "* Alex waves");
}

TEST(CommandDispatchTest, HelpWithoutAnArgumentListsTheCommands) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "help", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("give"), std::string::npos);
    EXPECT_NE(harness.replies.front().find("kill"), std::string::npos);
}

TEST(CommandDispatchTest, HelpWithACommandShowsItsForms) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "help give", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("/give <item>"), std::string::npos);
}

TEST(CommandDispatchTest, HelpExecuteShowsTheModifiersItWasGivenToTheClient) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "help execute", scope).ok);
    ASSERT_FALSE(harness.replies.empty());

    std::string printed;
    for (const auto& reply : harness.replies) {
        printed += reply;
        printed += '\n';
    }
    EXPECT_NE(printed.find("/execute run"), std::string::npos);
    EXPECT_NE(printed.find("/execute as <targets>"), std::string::npos);
    EXPECT_NE(printed.find("/execute align <axes>"), std::string::npos);
    EXPECT_EQ(printed.find("/execute <arguments>"), std::string::npos);
}

TEST(CommandDispatchTest, HelpRefusesAnUnknownCommand) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_FALSE(harness.registry.run(origin, "help nope", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("No such command"), std::string::npos);
}

TEST(CommandDispatchTest, VersionNamesTheServer) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "version", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("Terila"), std::string::npos);
}

TEST(CommandDispatchTest, SetBlockWritesTheChosenState) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "setblock 3 64 3 minecraft:stone", scope).ok);
    ASSERT_EQ(harness.game.blocks.size(), 1u);
    EXPECT_EQ(harness.game.blocks[std::make_tuple(3, 64, 3)], 1);
}

TEST(CommandDispatchTest, SetBlockResolvesTheStateProperties) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin,
        "setblock 0 64 0 oak_stairs[facing=south]", scope).ok);
    ASSERT_EQ(harness.game.blocks.size(), 1u);
    EXPECT_EQ(harness.game.blocks[std::make_tuple(0, 64, 0)], 3);
}

TEST(CommandDispatchTest, SetBlockKeepWillNotOverwriteABlock) {
    Harness harness;
    harness.game.blocks[std::make_tuple(0, 64, 0)] = 1;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_FALSE(harness.registry.run(origin, "setblock 0 64 0 minecraft:stone keep", scope).ok);
    EXPECT_EQ(harness.game.blocks[std::make_tuple(0, 64, 0)], 1);
}

TEST(CommandDispatchTest, FillWritesEveryCellOfTheRegion) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result =
        harness.registry.run(origin, "fill 0 64 0 1 64 1 minecraft:stone", scope);

    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.count, 4);
    EXPECT_EQ(harness.game.blocks.size(), 4u);
}

TEST(CommandDispatchTest, FillRefusesARegionPastTheLimit) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_FALSE(harness.registry.run(origin, "fill 0 0 0 40 40 40 minecraft:stone", scope).ok);
    EXPECT_TRUE(harness.game.blocks.empty());
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("too large"), std::string::npos);
}

TEST(CommandDispatchTest, DifficultySetsTheWorldLevel) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "difficulty hard", scope).ok);
    EXPECT_EQ(harness.game.world_difficulty, 3);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("set to hard"), std::string::npos);
}

TEST(CommandDispatchTest, DifficultyWithoutAnArgumentReportsIt) {
    Harness harness;
    harness.game.world_difficulty = 1;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "difficulty", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("The difficulty is easy"), std::string::npos);
}

TEST(CommandDispatchTest, DefaultGamemodeChangesTheJoiningMode) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "defaultgamemode creative", scope).ok);
    EXPECT_EQ(harness.game.default_mode, 1);
}

TEST(CommandDispatchTest, DamageAppliesToEveryTarget) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "damage @a 5", scope);

    EXPECT_TRUE(result.ok);
    ASSERT_EQ(harness.game.damages.size(), 2u);
    EXPECT_FLOAT_EQ(harness.game.damages[0].second, 5.0f);
    EXPECT_EQ(harness.game.damages[1].first, 2);
}

TEST(CommandDispatchTest, SetBlockDestroyDropsTheBlockItReplaces) {
    Harness harness;
    harness.game.blocks[std::make_tuple(0, 64, 0)] = 1;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "setblock 0 64 0 oak_stairs destroy", scope).ok);
    ASSERT_EQ(harness.game.drops.size(), 1u);
    EXPECT_EQ(std::get<3>(harness.game.drops[0]), 1);
    EXPECT_EQ(harness.game.blocks[std::make_tuple(0, 64, 0)], 2);
}

TEST(CommandDispatchTest, FillDestroyDropsEveryBlockItReplaces) {
    Harness harness;
    harness.game.blocks[std::make_tuple(0, 64, 0)] = 1;
    harness.game.blocks[std::make_tuple(1, 64, 0)] = 1;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "fill 0 64 0 1 64 0 minecraft:stone destroy",
        scope).ok);
    EXPECT_EQ(harness.game.drops.size(), 2u);
    EXPECT_EQ(harness.game.blocks[std::make_tuple(0, 64, 0)], 1);
}

TEST(CommandDispatchTest, CloneCopiesTheRegion) {
    Harness harness;
    harness.game.blocks[std::make_tuple(0, 64, 0)] = 1;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "clone 0 64 0 0 64 0 5 64 5", scope);

    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.count, 1);
    EXPECT_EQ(harness.game.blocks[std::make_tuple(5, 64, 5)], 1);
}

TEST(CommandDispatchTest, CloneMaskedSkipsAir) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_FALSE(harness.registry.run(origin, "clone 0 64 0 1 64 1 5 64 5 masked", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("No blocks"), std::string::npos);
}

TEST(CommandDispatchTest, CloneMoveEmptiesItsSource) {
    Harness harness;
    harness.game.blocks[std::make_tuple(0, 64, 0)] = 1;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "clone 0 64 0 0 64 0 5 64 5 move", scope).ok);
    EXPECT_EQ(harness.game.blocks[std::make_tuple(5, 64, 5)], 1);
    EXPECT_EQ(harness.game.blocks[std::make_tuple(0, 64, 0)], 0);
}

TEST(CommandDispatchTest, CloneRefusesToOverlapItsOwnSource) {
    Harness harness;
    harness.game.blocks[std::make_tuple(0, 64, 0)] = 1;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_FALSE(harness.registry.run(origin, "clone 0 64 0 2 64 2 1 64 1", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("overlap"), std::string::npos);
}

TEST(CommandDispatchTest, SpawnpointSetsThePlayersRespawn) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "spawnpoint @s ~ ~ ~", scope).ok);
    ASSERT_EQ(harness.game.spawn_points.size(), 1u);
    EXPECT_DOUBLE_EQ(std::get<0>(harness.game.spawn_points[0]), 0.5);
    EXPECT_DOUBLE_EQ(std::get<1>(harness.game.spawn_points[0]), 64.0);
    EXPECT_DOUBLE_EQ(std::get<2>(harness.game.spawn_points[0]), 0.5);
}

TEST(CommandDispatchTest, SetWorldSpawnMovesTheJoiningPoint) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "setworldspawn 10 70 10", scope).ok);
    EXPECT_TRUE(harness.game.world_spawn_set);
    EXPECT_DOUBLE_EQ(harness.game.world_spawn_x, 10.5);
    EXPECT_DOUBLE_EQ(harness.game.world_spawn_y, 70.0);
    EXPECT_DOUBLE_EQ(harness.game.world_spawn_z, 10.5);
}

TEST(CommandDispatchTest, ClearEmptiesTheCallersInventory) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "clear", scope).ok);
    ASSERT_EQ(harness.game.clears.size(), 1u);
    EXPECT_EQ(harness.game.clears[0].first, 0);
    EXPECT_EQ(harness.game.clears[0].second, 0);
}

TEST(CommandDispatchTest, ClearNamesAnItemAndACount) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "clear @s minecraft:stone 5", scope).ok);
    ASSERT_EQ(harness.game.clears.size(), 1u);
    const auto stone = harness.registry.data().item_ids.find("minecraft:stone");
    ASSERT_NE(stone, harness.registry.data().item_ids.end());
    EXPECT_EQ(harness.game.clears[0].first, stone->second);
    EXPECT_EQ(harness.game.clears[0].second, 5);
}

TEST(CommandDispatchTest, StopAsksTheServerToEnd) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "stop", scope).ok);
    EXPECT_TRUE(harness.game.stop_requested);
}

TEST(CommandDispatchTest, WeatherRainRunsForTheGivenSeconds) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "weather rain 30", scope).ok);
    EXPECT_EQ(harness.game.weather_kind, 1);
    EXPECT_EQ(harness.game.weather_ticks, 30 * 20);
}

TEST(CommandDispatchTest, WeatherClearStopsRainAtOnce) {
    Harness harness;
    harness.game.weather_kind = 1;
    harness.game.weather_ticks = 400;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "weather clear", scope).ok);
    EXPECT_EQ(harness.game.weather_kind, 0);
    EXPECT_EQ(harness.game.weather_ticks, 0);
}

TEST(CommandDispatchTest, WeatherWithoutADurationLastsFiveToFifteenMinutes) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "weather thunder", scope).ok);
    EXPECT_EQ(harness.game.weather_kind, 2);
    EXPECT_GE(harness.game.weather_ticks, 300 * 20);
    EXPECT_LE(harness.game.weather_ticks, 900 * 20);
}

TEST(CommandDispatchTest, SaveAllWritesTheWorld) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "save-all", scope).ok);
    EXPECT_TRUE(harness.game.save_requested);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("Saved the game"), std::string::npos);
}

TEST(CommandDispatchTest, SaveAllAcceptsTheFlushSpelling) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "save-all flush", scope).ok);
    EXPECT_TRUE(harness.game.save_requested);
}

TEST(CommandDispatchTest, SaveAllReportsAWorldThatCouldNotBeWritten) {
    Harness harness;
    harness.game.save_ok = false;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_FALSE(harness.registry.run(origin, "save-all", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("could not be saved"), std::string::npos);
}

TEST(CommandDispatchTest, KickClosesTheTargetWithItsReason) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "kick @s go away", scope).ok);
    ASSERT_EQ(harness.game.kicked.size(), 1u);
    EXPECT_EQ(harness.game.kicked[0], "go away");
}

TEST(CommandDispatchTest, SetIdleTimeoutStoresTheMinutes) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "setidletimeout 5", scope).ok);
    EXPECT_EQ(harness.game.idle_timeout, 5);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("Set player idle timeout to 5 minutes"),
        std::string::npos);
}

TEST(CommandDispatchTest, SetIdleTimeoutWithZeroDisablesIt) {
    Harness harness;
    harness.game.idle_timeout = 5;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "setidletimeout 0", scope).ok);
    EXPECT_EQ(harness.game.idle_timeout, 0);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("Disabled player idle timeout"),
        std::string::npos);
}

TEST(CommandDispatchTest, SetIdleTimeoutRefusesNegativeMinutes) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_FALSE(harness.registry.run(origin, "setidletimeout -1", scope).ok);
    EXPECT_EQ(harness.game.idle_timeout, 0);
}

TEST(CommandDispatchTest, ExecuteIfEntityRunsTheTailOnlyWhenSomethingMatches) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin,
        "execute if entity @a run give minecraft:stone", scope).ok);
    ASSERT_EQ(harness.game.gifts.size(), 1u);

    const auto missed = harness.registry.run(origin,
        "execute if entity @a[name=Nobody] run give minecraft:diamond", scope);
    EXPECT_TRUE(missed.ok);
    EXPECT_EQ(missed.count, 0);
    EXPECT_EQ(harness.game.gifts.size(), 1u);
}

TEST(CommandDispatchTest, ExecuteUnlessRunsWhenTheTestFails) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto ran = harness.registry.run(origin,
        "execute unless entity @a[name=Nobody] run give minecraft:stone", scope);
    EXPECT_TRUE(ran.ok);
    ASSERT_EQ(harness.game.gifts.size(), 1u);

    const auto skipped = harness.registry.run(origin,
        "execute unless entity @a run give minecraft:diamond", scope);
    EXPECT_EQ(skipped.count, 0);
    EXPECT_EQ(harness.game.gifts.size(), 1u);
}

TEST(CommandDispatchTest, ExecuteIfBlockMatchesAnyVariantOfTheNamedBlock) {
    Harness harness;
    harness.game.blocks[std::make_tuple(0, 64, 0)] = 3;   // oak_stairs facing south
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "execute if block 0 64 0 oak_stairs run say hi",
        scope).ok);
    ASSERT_EQ(harness.game.broadcasts.size(), 1u);

    const auto other_facing = harness.registry.run(origin,
        "execute if block 0 64 0 oak_stairs[facing=north] run say hi", scope);
    EXPECT_TRUE(other_facing.ok);
    EXPECT_EQ(other_facing.count, 0);
    EXPECT_EQ(harness.game.broadcasts.size(), 1u);

    const auto other_block = harness.registry.run(origin,
        "execute if block 0 64 0 stone run say hi", scope);
    EXPECT_EQ(other_block.count, 0);
    EXPECT_EQ(harness.game.broadcasts.size(), 1u);
}

TEST(CommandDispatchTest, ExecuteIfDimensionReadsTheSourceAndTheChain) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin,
        "execute if dimension overworld run give minecraft:stone", scope).ok);
    ASSERT_EQ(harness.game.gifts.size(), 1u);

    // `execute in` changes the world the rest of the chain reads from, and the test follows
    // it; the caller's own world is left alone.
    EXPECT_TRUE(harness.registry.run(origin,
        "execute in nether if dimension minecraft:the_nether run give minecraft:diamond",
        scope).ok);
    ASSERT_EQ(harness.game.gifts.size(), 2u);
    EXPECT_TRUE(origin.dimension.empty());

    const auto elsewhere = harness.registry.run(origin,
        "execute if dimension minecraft:the_end run give minecraft:diamond", scope);
    EXPECT_EQ(elsewhere.count, 0);
    EXPECT_EQ(harness.game.gifts.size(), 2u);
}

TEST(CommandDispatchTest, XpAddsPointsAndReadsTheLevelOffThem) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "xp add Alex 30 points", scope).ok);
    ASSERT_EQ(harness.game.experience.count(1), 1u);
    EXPECT_EQ(harness.game.experience[1].first, 30);
    EXPECT_EQ(harness.game.experience[1].second, 3);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("Gave Alex 30 experience points"), std::string::npos);
}

TEST(CommandDispatchTest, XpAddsWholeLevels) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "xp add Alex 2 levels", scope).ok);
    ASSERT_EQ(harness.game.experience.count(1), 1u);
    // Sixteen points is exactly the floor of level two.
    EXPECT_EQ(harness.game.experience[1].first, 16);
    EXPECT_EQ(harness.game.experience[1].second, 2);
}

TEST(CommandDispatchTest, XpSetStartsFromTheLevelFloor) {
    Harness harness;
    harness.game.experience[1] = { 300, 10 };
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "xp set Alex 5 levels", scope).ok);
    EXPECT_EQ(harness.game.experience[1].first, 55);
    EXPECT_EQ(harness.game.experience[1].second, 5);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("Set Alex's experience level to 5"),
        std::string::npos);
}

TEST(CommandDispatchTest, XpNeverGoesBelowZero) {
    Harness harness;
    harness.game.experience[1] = { 10, 1 };
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "xp add Alex -50 points", scope).ok);
    EXPECT_EQ(harness.game.experience[1].first, 0);
    EXPECT_EQ(harness.game.experience[1].second, 0);
}

TEST(CommandDispatchTest, XpQueryReportsPointsAndLevels) {
    Harness harness;
    harness.game.experience[1] = { 30, 3 };
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_TRUE(harness.registry.run(origin, "xp query Alex points", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("Alex has 30 experience points"),
        std::string::npos);

    harness.replies.clear();
    EXPECT_TRUE(harness.registry.run(origin, "xp query @a levels", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("combined total of 3 experience levels"),
        std::string::npos);
}

TEST(CommandDispatchTest, ExecuteIfReportsATestItCannotRun) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin,
        "execute if biome 0 64 0 minecraft:plains run say hi", scope);

    EXPECT_FALSE(result.ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("Unsupported execute test"),
        std::string::npos);
    EXPECT_TRUE(harness.game.broadcasts.empty());
}

TEST(CommandDispatchTest, AdvancementGrantsACriterionToEveryTarget) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin,
        "advancement grant @a only minecraft:story/root crafting_table", scope);

    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.count, 2);
    ASSERT_EQ(harness.game.advancements.size(), 2u);
    EXPECT_EQ(std::get<0>(harness.game.advancements[0]), 1);
    EXPECT_EQ(std::get<1>(harness.game.advancements[0]), "minecraft:story/root");
    EXPECT_EQ(std::get<2>(harness.game.advancements[0]), "crafting_table");
    EXPECT_TRUE(std::get<3>(harness.game.advancements[0]));
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("Granted minecraft:story/root "
        "(crafting_table) to Alex"), std::string::npos);
}

TEST(CommandDispatchTest, AdvancementWithoutACriterionNamesTheWholeOne) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    ASSERT_TRUE(harness.registry.run(origin,
        "advancement revoke Steve only minecraft:story/mine_stone", scope).ok);
    ASSERT_EQ(harness.game.advancements.size(), 1u);
    EXPECT_EQ(std::get<0>(harness.game.advancements[0]), 2);
    EXPECT_TRUE(std::get<2>(harness.game.advancements[0]).empty());
    EXPECT_FALSE(std::get<3>(harness.game.advancements[0]));
}

TEST(CommandDispatchTest, AnUnknownAdvancementIsReportedInsteadOfRun) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin,
        "advancement grant Alex only minecraft:story/nonexistent", scope);

    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(harness.game.advancements.empty());
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("Unknown advancement"), std::string::npos);
}

TEST(CommandDispatchTest, AdvancementNeedsOneOfTheFiveOpenings) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_FALSE(harness.registry.run(origin,
        "advancement grant Alex minecraft:story/root", scope).ok);
    EXPECT_TRUE(harness.game.advancements.empty());
}

TEST(CommandDispatchTest, EverythingWithoutAPackChangesNothing) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "advancement grant @a everything", scope);
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(harness.game.advancements.empty());
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.front().find("no advancements"), std::string::npos);
}

namespace {

    // The hook is one for the process, so a test that installs one puts the module back the
    // way it found it: another test's command tree must not see a stale host behind it.
    struct AdminReset {
        ~AdminReset() { commands::set_plugin_admin({}); }
    };

} // namespace

TEST(CommandDispatchTest, PluginsCommandListsWhatTheHostReports) {
    AdminReset reset;
    Harness harness;
    commands::set_plugin_admin({
        [] {
            return std::vector<std::string>{
                "demo 0.1.0: enabled with 2 capabilities",
                "other 0.2.0: disabled: no grant file at config/plugin-grants/other.json",
            };
        },
        [](std::string_view) { return true; } });

    auto origin = harness.origin();
    commands::RunScope scope;
    const auto result = harness.registry.run(origin, "plugins", scope);

    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.count, 2);
    ASSERT_EQ(harness.replies.size(), 2u);
    EXPECT_EQ(harness.replies[0], "demo 0.1.0: enabled with 2 capabilities");
    EXPECT_NE(harness.replies[1].find("no grant file"), std::string::npos);
}

TEST(CommandDispatchTest, PluginsReloadNamesThePackageItWasGiven) {
    AdminReset reset;
    Harness harness;
    std::string reloaded = "untouched";
    commands::set_plugin_admin({
        [] { return std::vector<std::string>{}; },
        [&reloaded](std::string_view id) {
            reloaded = std::string(id);
            return id == "demo";
        } });

    auto origin = harness.origin();
    commands::RunScope scope;
    EXPECT_TRUE(harness.registry.run(origin, "plugins reload demo", scope).ok);
    EXPECT_EQ(reloaded, "demo");
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("Read demo again from disk"), std::string::npos);

    // A failed read is a failed command: the operator has to see that nothing was picked up.
    EXPECT_FALSE(harness.registry.run(origin, "plugins reload ghost", scope).ok);
    EXPECT_EQ(reloaded, "ghost");
    EXPECT_NE(harness.replies.back().find("No plugin with that id is loaded"),
        std::string::npos);
}

TEST(CommandDispatchTest, PluginsReloadWithoutAnIdReadsEveryPackage) {
    AdminReset reset;
    Harness harness;
    std::string reloaded = "untouched";
    commands::set_plugin_admin({
        [] { return std::vector<std::string>{}; },
        [&reloaded](std::string_view id) {
            reloaded = std::string(id);
            return true;
        } });

    auto origin = harness.origin();
    commands::RunScope scope;
    EXPECT_TRUE(harness.registry.run(origin, "plugins reload", scope).ok);
    EXPECT_TRUE(reloaded.empty()) << "an empty id is how the command asks for every package";
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("every plugin again"), std::string::npos);
}

TEST(CommandDispatchTest, PluginsCommandSaysWhenTheBuildHasNoPlugins) {
    AdminReset reset;
    Harness harness;

    auto origin = harness.origin();
    commands::RunScope scope;
    const auto result = harness.registry.run(origin, "plugins", scope);

    EXPECT_FALSE(result.ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("not available"), std::string::npos);
}

TEST(CommandDispatchTest, PluginsDisableStopsThePackageById) {
    AdminReset reset;
    Harness harness;
    std::string stopped;
    commands::set_plugin_admin({
        [] { return std::vector<std::string>{}; },
        [](std::string_view) { return true; },
        [&stopped](std::string_view id) {
            stopped = std::string(id);
            return id == "demo";
        } });

    auto origin = harness.origin();
    commands::RunScope scope;
    EXPECT_TRUE(harness.registry.run(origin, "plugins disable demo", scope).ok);
    EXPECT_EQ(stopped, "demo");
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("Stopped demo"), std::string::npos);

    EXPECT_FALSE(harness.registry.run(origin, "plugins disable ghost", scope).ok);
    EXPECT_NE(harness.replies.back().find("No plugin with that id is loaded"),
        std::string::npos);
}

TEST(CommandDispatchTest, PluginsInfoPrintsTheDetailOfOnePackage) {
    AdminReset reset;
    Harness harness;
    commands::set_plugin_admin({
        [] { return std::vector<std::string>{}; },
        [](std::string_view) { return true; },
        [](std::string_view) { return true; },
        [](std::string_view id) {
            if (id != "demo") return std::vector<std::string>{};
            return std::vector<std::string>{
                "demo 0.1.0: enabled with 1 capabilities",
                "requested: log.write",
            };
        } });

    auto origin = harness.origin();
    commands::RunScope scope;
    const auto result = harness.registry.run(origin, "plugins info demo", scope);
    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.count, 2);
    ASSERT_EQ(harness.replies.size(), 2u);
    EXPECT_EQ(harness.replies[0], "demo 0.1.0: enabled with 1 capabilities");

    // An id the host knows nothing about answers the way the other subcommands do.
    EXPECT_FALSE(harness.registry.run(origin, "plugins info ghost", scope).ok);
    EXPECT_NE(harness.replies.back().find("No plugin with that id is loaded"),
        std::string::npos);
}

TEST(CommandDispatchTest, EnchantPutsAnEnchantmentOnTheHeldItem) {
    Harness harness;
    harness.game.hands[1] = commands::GameApi::HeldStack{ "minecraft:diamond_sword", nullptr };

    auto origin = harness.origin();
    commands::RunScope scope;
    const auto result = harness.registry.run(origin, "enchant @s minecraft:sharpness 3", scope);
    ASSERT_TRUE(result.ok);
    EXPECT_EQ(result.count, 1);

    const auto& held = harness.game.hands[1];
    ASSERT_NE(held.components, nullptr);
    ASSERT_EQ(held.components->enchantments.size(), 1u);
    EXPECT_EQ(held.components->enchantments[0].id, "minecraft:sharpness");
    EXPECT_EQ(held.components->enchantments[0].level, 3);
    EXPECT_TRUE(held.components->enchantments_present);

    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("Applied enchantment minecraft:sharpness 3"),
        std::string::npos);
}

// Level zero is how the command drops an enchantment, and a stack that carries it is
// refused first: the game's compatibility check never lets an enchantment sit next to
// itself, so the removal is reached on a stack that does not have it yet.
TEST(CommandDispatchTest, EnchantDropsAnEnchantmentAtLevelZero) {
    Harness harness;
    harness.game.hands[1] = commands::GameApi::HeldStack{ "minecraft:diamond_sword", nullptr };

    auto origin = harness.origin();
    commands::RunScope scope;
    ASSERT_TRUE(harness.registry.run(origin, "enchant @s sharpness 0", scope).ok);

    const auto& held = harness.game.hands[1];
    ASSERT_NE(held.components, nullptr);
    EXPECT_TRUE(held.components->enchantments.empty());
    EXPECT_TRUE(held.components->enchantments_present);
}

// The same enchantment twice is a clash, exactly as the command's own compatibility check
// reads it, so there is no way to raise a level through /enchant.
TEST(CommandDispatchTest, EnchantRefusesTheEnchantmentTheItemAlreadyHas) {
    Harness harness;
    auto components = std::make_shared<terila::item::Components>();
    components->enchantments.push_back({ "minecraft:sharpness", 4 });
    components->enchantments_present = true;
    harness.game.hands[1] = commands::GameApi::HeldStack{ "minecraft:diamond_sword", components };

    auto origin = harness.origin();
    commands::RunScope scope;
    EXPECT_FALSE(harness.registry.run(origin, "enchant @s sharpness 5", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("cannot support that enchantment"),
        std::string::npos);
    ASSERT_NE(harness.game.hands[1].components, nullptr);
    ASSERT_EQ(harness.game.hands[1].components->enchantments.size(), 1u);
    EXPECT_EQ(harness.game.hands[1].components->enchantments[0].level, 4);
}

TEST(CommandDispatchTest, EnchantDefaultsToTheFirstLevel) {
    Harness harness;
    harness.game.hands[1] = commands::GameApi::HeldStack{ "minecraft:diamond_sword", nullptr };

    auto origin = harness.origin();
    commands::RunScope scope;
    ASSERT_TRUE(harness.registry.run(origin, "enchant @s minecraft:mending", scope).ok);
    ASSERT_NE(harness.game.hands[1].components, nullptr);
    ASSERT_EQ(harness.game.hands[1].components->enchantments.size(), 1u);
    EXPECT_EQ(harness.game.hands[1].components->enchantments[0].level, 1);
}

TEST(CommandDispatchTest, EnchantRefusesALevelPastTheCap) {
    Harness harness;
    harness.game.hands[1] = commands::GameApi::HeldStack{ "minecraft:diamond_sword", nullptr };

    auto origin = harness.origin();
    commands::RunScope scope;
    EXPECT_FALSE(harness.registry.run(origin, "enchant @s minecraft:sharpness 6", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("maximum level of 5"), std::string::npos);
    EXPECT_EQ(harness.game.hands[1].components, nullptr);
}

TEST(CommandDispatchTest, EnchantRefusesAnItemTheEnchantmentDoesNotGoOn) {
    Harness harness;
    harness.game.hands[1] = commands::GameApi::HeldStack{ "minecraft:diamond_pickaxe", nullptr };

    auto origin = harness.origin();
    commands::RunScope scope;
    EXPECT_FALSE(harness.registry.run(origin, "enchant @s minecraft:sharpness", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("cannot support that enchantment"),
        std::string::npos);
}

TEST(CommandDispatchTest, EnchantRefusesAnEnchantmentThatClashes) {
    Harness harness;
    auto components = std::make_shared<terila::item::Components>();
    components->enchantments.push_back({ "minecraft:smite", 5 });
    components->enchantments_present = true;
    harness.game.hands[1] = commands::GameApi::HeldStack{ "minecraft:diamond_sword", components };

    auto origin = harness.origin();
    commands::RunScope scope;
    EXPECT_FALSE(harness.registry.run(origin, "enchant @s minecraft:sharpness", scope).ok);
    ASSERT_NE(harness.game.hands[1].components, nullptr);
    ASSERT_EQ(harness.game.hands[1].components->enchantments.size(), 1u);
    EXPECT_EQ(harness.game.hands[1].components->enchantments[0].id, "minecraft:smite");
}

TEST(CommandDispatchTest, EnchantSaysWhenTheTargetHoldsNothing) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;
    EXPECT_FALSE(harness.registry.run(origin, "enchant @s minecraft:sharpness", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("is not holding any item"), std::string::npos);
}

TEST(CommandDispatchTest, EnchantRejectsANameThatIsNotAnEnchantment) {
    Harness harness;
    harness.game.hands[1] = commands::GameApi::HeldStack{ "minecraft:diamond_sword", nullptr };

    auto origin = harness.origin();
    commands::RunScope scope;
    EXPECT_FALSE(harness.registry.run(origin, "enchant @s minecraft:nope", scope).ok);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("Unknown enchantment"), std::string::npos);
}

TEST(CommandDispatchTest, EffectGiveDefaultsToThirtySecondsWithParticles) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "effect give @s speed", scope);

    EXPECT_TRUE(result.ok);
    ASSERT_EQ(harness.game.applied_effects.size(), 1u);
    EXPECT_EQ(harness.game.applied_effects[0].entity, 1);
    EXPECT_EQ(harness.game.applied_effects[0].effect, 0);
    EXPECT_EQ(harness.game.applied_effects[0].duration, 600);
    EXPECT_EQ(harness.game.applied_effects[0].amplifier, 0);
    EXPECT_TRUE(harness.game.applied_effects[0].particles);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("Gave minecraft:speed to Alex for 30 seconds"),
        std::string::npos);
}

TEST(CommandDispatchTest, EffectGiveReadsSecondsAmplifierAndHideParticles) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result =
        harness.registry.run(origin, "effect give @s strength 45 2 true", scope);

    EXPECT_TRUE(result.ok);
    ASSERT_EQ(harness.game.applied_effects.size(), 1u);
    EXPECT_EQ(harness.game.applied_effects[0].effect, 4);
    EXPECT_EQ(harness.game.applied_effects[0].duration, 900);
    EXPECT_EQ(harness.game.applied_effects[0].amplifier, 2);
    EXPECT_FALSE(harness.game.applied_effects[0].particles);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("for 45 seconds"), std::string::npos);
}

TEST(CommandDispatchTest, EffectGiveInfiniteLastsForever) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result =
        harness.registry.run(origin, "effect give @s poison infinite 3 false", scope);

    EXPECT_TRUE(result.ok);
    ASSERT_EQ(harness.game.applied_effects.size(), 1u);
    EXPECT_EQ(harness.game.applied_effects[0].effect, 18);
    EXPECT_EQ(harness.game.applied_effects[0].duration, -1);
    EXPECT_EQ(harness.game.applied_effects[0].amplifier, 3);
    EXPECT_TRUE(harness.game.applied_effects[0].particles);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("to Alex forever"), std::string::npos);
}

TEST(CommandDispatchTest, EffectGiveInstantUsesOneTickByDefault) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "effect give @s instant_health", scope);

    EXPECT_TRUE(result.ok);
    ASSERT_EQ(harness.game.applied_effects.size(), 1u);
    EXPECT_EQ(harness.game.applied_effects[0].effect, 5);
    EXPECT_EQ(harness.game.applied_effects[0].duration, 1);
}

TEST(CommandDispatchTest, EffectGiveToSelectorAppliesEveryPlayer) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "effect give @a speed 10", scope);

    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.count, 2);
    EXPECT_EQ(harness.game.applied_effects.size(), 2u);
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("to 2 players for 10 seconds"),
        std::string::npos);
}

TEST(CommandDispatchTest, EffectClearDefaultsToTheCaller) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "effect clear", scope);

    EXPECT_TRUE(result.ok);
    ASSERT_EQ(harness.game.removed_effects.size(), 1u);
    EXPECT_EQ(harness.game.removed_effects[0], (std::pair<std::int32_t, std::int32_t>{ 1, -1 }));
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("Removed all effects from Alex"),
        std::string::npos);
}

TEST(CommandDispatchTest, EffectClearNamesOneEffect) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    const auto result = harness.registry.run(origin, "effect clear @s poison", scope);

    EXPECT_TRUE(result.ok);
    ASSERT_EQ(harness.game.removed_effects.size(), 1u);
    EXPECT_EQ(harness.game.removed_effects[0], (std::pair<std::int32_t, std::int32_t>{ 1, 18 }));
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("Removed minecraft:poison from Alex"),
        std::string::npos);
}

TEST(CommandDispatchTest, EffectRejectsAnUnknownEffectName) {
    Harness harness;
    auto origin = harness.origin();
    commands::RunScope scope;

    EXPECT_FALSE(harness.registry.run(origin, "effect give @s nope", scope).ok);
    EXPECT_TRUE(harness.game.applied_effects.empty());
    ASSERT_FALSE(harness.replies.empty());
    EXPECT_NE(harness.replies.back().find("Unknown effect: minecraft:nope"),
        std::string::npos);
}
