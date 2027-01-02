#include <gtest/gtest.h>

#include "commands/registry.hpp"

#include <string>
#include <string_view>
#include <vector>

// Issue #327, phase 2: the per-command capability audit walked every remaining command
// literal against the vanilla Java op levels and confirmed the level each one declares.
// These cases pin those declarations, so a future edit that silently lowers or raises a
// level fails the build here. The gate cases below show the pinned levels in force: an
// Everyone origin is refused the Operator commands and runs the social and query ones, an
// Owner origin reaches the Operator commands, and an Operator origin stays below Owner.

namespace commands = terila::commands;

namespace {

    using terila::commands::Capability;

    bool has_reply(const std::vector<std::string>& replies, std::string_view needle) {
        for (const auto& reply : replies) {
            if (reply.find(needle) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

    // A GameApi with only the pure virtuals implemented, copied from capability_test.cpp so
    // the two suites answer the same way. Every hook these lines touch keeps its default:
    // kill and set_weather answer false, seed answers 0.
    struct FakeGame final : commands::GameApi {
        std::vector<commands::Target> members;
        std::vector<std::string> messages;

        FakeGame() {
            members = {
                commands::Target{ 1, "Alex", 0.0, 64.0, 0.0, 90.0f, 0.0f },
                commands::Target{ 2, "Steve", 10.0, 64.0, 0.0, 180.0f, 0.0f },
            };
        }

        std::vector<commands::Target> players() const override { return members; }

        bool give(std::int32_t, std::int32_t, std::int32_t,
            const terila::item::ComponentsPtr&) override {
            return true;
        }

        bool teleport(std::int32_t, double, double, double, float, float) override {
            return true;
        }

        bool set_gamemode(std::int32_t, int) override { return true; }
        int gamemode(std::int32_t) const override { return 0; }

        bool summon(std::string_view, double, double, double) override { return true; }
        bool summonable(std::string_view) const override { return true; }

        bool tell(std::int32_t entity, std::string_view text) override {
            messages.emplace_back(std::to_string(entity) + ":" + std::string(text));
            return true;
        }

        std::int64_t game_time() const override { return 0; }
        std::int64_t time_of_day() const override { return 0; }
        bool night() const override { return false; }
        void set_time(std::int64_t) override {}
        void add_time(std::int64_t) override {}
        void sync_time() override {}
    };

    struct Harness {
        terila::data::RegistryData data;
        terila::item::ComponentIds components;
        commands::Registry registry;
        FakeGame game;
        std::vector<std::string> replies;

        Harness() : registry(data, components) {
            registry.install_all();
        }

        commands::Origin origin(commands::Capability capability) {
            commands::Origin origin;
            origin.entity = 1;
            origin.name = "Alex";
            origin.x = 0.0;
            origin.y = 64.0;
            origin.z = 0.0;
            origin.yaw = 90.0f;
            origin.capability = capability;
            origin.reply = [this](std::string_view text) {
                replies.emplace_back(text);
            };
            origin.game = &game;
            return origin;
        }
    };

} // namespace

TEST(AuditVerifiedLevels, VerifiedLevelsAreDeclared) {
    // The audit's verdict, one line per command: the level the grammar declares is the
    // level vanilla runs it at. ASSERT first so a renamed command fails loudly instead of
    // pinning nothing.
    struct Pin {
        std::string_view name;
        Capability need;
    };
    const Pin pins[] = {
        // Everyone (0): the social and query commands.
        { "msg", Capability::Everyone },
        { "tell", Capability::Everyone },
        { "w", Capability::Everyone },
        { "list", Capability::Everyone },
        { "version", Capability::Everyone },
        { "help", Capability::Everyone },
        // Operator (2): everything that changes the world or reads the server's state.
        { "seed", Capability::Operator },
        { "difficulty", Capability::Operator },
        { "defaultgamemode", Capability::Operator },
        { "spawnpoint", Capability::Operator },
        { "setworldspawn", Capability::Operator },
        { "weather", Capability::Operator },
        { "setblock", Capability::Operator },
        { "fill", Capability::Operator },
        { "clone", Capability::Operator },
        { "damage", Capability::Operator },
        { "effect", Capability::Operator },
        { "enchant", Capability::Operator },
        { "kill", Capability::Operator },
        // Owner (3): the server-control commands.
        { "plugins", Capability::Owner },
    };

    Harness harness;
    for (const auto& pin : pins) {
        SCOPED_TRACE(std::string("/") + std::string(pin.name));
        const commands::Node* node = harness.registry.root().find_literal(pin.name);
        ASSERT_NE(node, nullptr) << "/" << pin.name << " is gone from the grammar";
        EXPECT_EQ(node->need, pin.need);
    }

    // The plugins children are Owner too: a package runs inside the server, so what may do
    // to it is the grant an operator wrote.
    const commands::Node* plugins = harness.registry.root().find_literal("plugins");
    ASSERT_NE(plugins, nullptr);
    for (const std::string_view child : { "reload", "disable", "info" }) {
        SCOPED_TRACE(std::string("/plugins ") + std::string(child));
        const commands::Node* node = plugins->find_literal(child);
        ASSERT_NE(node, nullptr);
        EXPECT_EQ(node->need, Capability::Owner);
    }
}

TEST(AuditVerifiedLevels, EveryoneIsRefusedOperatorCommands) {
    // The gate in force: an origin nobody told its level runs none of these. Each line is
    // minimal but valid, so the only thing that can refuse it is the capability gate: the
    // answer is the unknown-command message and nothing else — the executor never ran.
    Harness harness;
    const std::vector<std::string> lines = {
        "weather clear",
        "difficulty peaceful",
        "setblock 0 64 0 minecraft:stone",
        "kill @s",
        "enchant @s sharpness 1",
        "seed",
        "plugins",
    };

    for (const auto& line : lines) {
        SCOPED_TRACE(line);
        harness.replies.clear();
        auto origin = harness.origin(Capability::Everyone);
        commands::RunScope scope;
        const auto result = harness.registry.run(origin, line, scope);
        EXPECT_FALSE(result.ok);
        EXPECT_TRUE(has_reply(harness.replies, "nknown or incomplete command"));
        EXPECT_EQ(harness.replies.size(), 1u)
            << "a refused line must answer the unknown-command message and nothing else";
    }
}

TEST(AuditVerifiedLevels, EveryoneMayRunTheSocialAndQueryCommands) {
    // The other side of the gate: the commands every player may run, reached and answered.
    // /seed is not one of them — the audit verified it at Operator — so it stays on the
    // refused side above.
    Harness harness;
    auto origin = harness.origin(Capability::Everyone);
    commands::RunScope scope;

    harness.replies.clear();
    const auto whispered = harness.registry.run(origin, "msg Steve hello there", scope);
    EXPECT_TRUE(whispered.ok);
    EXPECT_TRUE(has_reply(harness.replies, "You whisper to Steve"));
    EXPECT_FALSE(has_reply(harness.replies, "nknown or incomplete command"));
    ASSERT_EQ(harness.game.messages.size(), 1u);
    EXPECT_NE(harness.game.messages.front().find("whispers to you"), std::string::npos);

    for (const std::string line : { "list", "version", "help" }) {
        SCOPED_TRACE(line);
        harness.replies.clear();
        const auto result = harness.registry.run(origin, line, scope);
        EXPECT_TRUE(result.ok);
        EXPECT_FALSE(has_reply(harness.replies, "nknown or incomplete command"));
    }
}

TEST(AuditVerifiedLevels, OwnerReachesTheOperatorCommands) {
    // Reachability, not success: the default FakeGame refuses the writes, so these lines
    // answer the executor's own failure. The proof is that the answer is NOT the
    // unknown-command message — the gate let the Owner through.
    Harness harness;
    auto origin = harness.origin(Capability::Owner);
    commands::RunScope scope;

    harness.replies.clear();
    const auto weather = harness.registry.run(origin, "weather clear", scope);
    EXPECT_FALSE(weather.ok);
    EXPECT_FALSE(has_reply(harness.replies, "nknown or incomplete command"));
    EXPECT_TRUE(has_reply(harness.replies, "The weather could not be changed"));

    harness.replies.clear();
    harness.registry.run(origin, "kill @s", scope);
    EXPECT_FALSE(has_reply(harness.replies, "nknown or incomplete command"));
}

TEST(AuditVerifiedLevels, OperatorIsRefusedOwnerCommands) {
    // One level below Owner: the plugins node is invisible, so the line is unknown — the
    // same direction capability_test pins for the store, on the verified command itself.
    Harness harness;
    harness.replies.clear();
    auto origin = harness.origin(Capability::Operator);
    commands::RunScope scope;
    const auto refused = harness.registry.run(origin, "plugins", scope);
    EXPECT_FALSE(refused.ok);
    EXPECT_TRUE(has_reply(harness.replies, "nknown or incomplete command"));
    EXPECT_FALSE(has_reply(harness.replies, "Plugins are not available"));
}