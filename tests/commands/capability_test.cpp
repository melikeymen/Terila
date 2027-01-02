#include <gtest/gtest.h>

#include "commands/registry.hpp"
#include "permissions/op_store.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// Issue #319: the capability a joined player runs with comes from the world's operator
// store, keyed by the uuid the login resolved. These cases pin the gate the wiring feeds:
// a default origin may run nothing but the commands every player may run, the store's
// level becomes the origin's capability, and `execute` hands the sender's capability to
// the chain it runs.

namespace commands = terila::commands;

namespace {

    namespace fs = std::filesystem;
    namespace permissions = terila::permissions;

    using terila::commands::Capability;

    // The uuids the store cases share.
    constexpr std::string_view kLevel0Uuid = "aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa";
    constexpr std::string_view kLevel1Uuid = "bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb";
    constexpr std::string_view kLevel2Uuid = "cccccccc-cccc-cccc-cccc-cccccccccccc";
    constexpr std::string_view kLevel3Uuid = "eeeeeeee-eeee-eeee-eeee-eeeeeeeeeeee";
    constexpr std::string_view kUnknownUuid = "dddddddd-dddd-dddd-dddd-dddddddddddd";

    // The dashed, lowercase form a protocol uuid arrives as, spelled back into the bytes
    // Connection::uuid_ holds.
    std::array<std::uint8_t, 16> uuid_bytes(std::string_view dashed) {
        std::array<std::uint8_t, 16> out{};
        std::size_t byte = 0;
        int high = -1;
        for (const char c : dashed) {
            if (c == '-') {
                continue;
            }
            const int value = (c >= '0' && c <= '9') ? c - '0'
                : ((c >= 'a' && c <= 'f') ? c - 'a' + 10 : c - 'A' + 10);
            if (high < 0) {
                high = value;
            }
            else {
                out[byte++] = static_cast<std::uint8_t>(high * 16 + value);
                high = -1;
            }
        }
        return out;
    }

    bool has_reply(const std::vector<std::string>& replies, std::string_view needle) {
        for (const auto& reply : replies) {
            if (reply.find(needle) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

    // A GameApi with only the pure virtuals implemented: the capability cases run lines
    // that read the player list and nothing else.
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

    // The store cases need a real ops.json under a temporary directory, the way the
    // permissions suite does it: the sandbox denies the system temp directory, and
    // temp_directory_path() honors the TEMP the test run sets.
    class CapabilityStoreTest : public ::testing::Test {
    public:
        void SetUp() override {
            static std::atomic<std::uint64_t> counter{ 0 };
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            dir_ = fs::temp_directory_path() / ("terila_capability_test_" +
                std::to_string(stamp) + "_" + std::to_string(counter++));
            fs::create_directories(dir_);
        }

        void TearDown() override {
            std::error_code ec;
            fs::remove_all(dir_, ec);
        }

    protected:
        fs::path dir_;
    };

} // namespace

TEST(CapabilityTest, DefaultOriginCapabilityIsEveryone) {
    // A site that forgets the wiring fails closed: an origin nobody told its level runs
    // nothing but the commands every player may run.
    const commands::Origin origin;
    EXPECT_EQ(origin.capability, Capability::Everyone);
}

TEST_F(CapabilityStoreTest, StoreLevelMapsToOriginCapability) {
    permissions::OpStore store = permissions::OpStore::load(dir_ / "ops.json");
    EXPECT_TRUE(store.set(kLevel0Uuid, "level0", Capability::Everyone));
    EXPECT_TRUE(store.set(kLevel1Uuid, "level1", Capability::Helper));
    EXPECT_TRUE(store.set(kLevel2Uuid, "level2", Capability::Operator));
    EXPECT_TRUE(store.set(kLevel3Uuid, "level3", Capability::Owner));

    struct Case {
        std::string_view uuid;
        Capability expected;
        // True only for the Owner level: the plugins node is Owner-gated, so it is the
        // one line that reaches its executor at that level.
        bool runs;
    };
    const Case cases[] = {
        { kLevel0Uuid, Capability::Everyone, false },
        { kLevel1Uuid, Capability::Helper, false },
        { kLevel2Uuid, Capability::Operator, false },
        { kLevel3Uuid, Capability::Owner, true },
        { kUnknownUuid, Capability::Everyone, false },
    };

    Harness harness;
    for (const auto& item : cases) {
        SCOPED_TRACE(std::string("uuid ") + std::string(item.uuid));

        const Capability level = store.level_for(uuid_bytes(item.uuid));
        EXPECT_EQ(level, item.expected);

        harness.replies.clear();
        auto origin = harness.origin(level);
        commands::RunScope scope;
        const auto result = harness.registry.run(origin, "plugins", scope);

        // The plugins node runs only at Owner. It answers "Plugins are not available in
        // this build" because no hook is installed, so the reply is the evidence the node
        // was reached; a refused line never gets that far and answers the unknown-command
        // message instead.
        EXPECT_EQ(has_reply(harness.replies, "Plugins are not available"), item.runs);
        if (!item.runs) {
            EXPECT_FALSE(result.ok);
            EXPECT_TRUE(has_reply(harness.replies, "nknown or incomplete command"));
        }
    }
}

TEST(CapabilityTest, ExecuteAsKeepsTheSendersCapability) {
    Harness harness;
    const std::vector<std::string> lines = {
        "execute as Steve run plugins",
        "execute at Steve run plugins",
        "execute rotated as Steve run plugins",
    };

    for (const auto& line : lines) {
        SCOPED_TRACE(line);

        // The sender is an Owner: `execute` copies the origin and changes only the target,
        // so the inner plugins node sees the inherited capability and runs.
        harness.replies.clear();
        auto owner = harness.origin(Capability::Owner);
        commands::RunScope scope;
        harness.registry.run(owner, line, scope);
        EXPECT_TRUE(has_reply(harness.replies, "Plugins are not available"));

        // The sender is Everyone: the copy carries Everyone, the inner node is invisible
        // to it, and the same line is refused.
        harness.replies.clear();
        auto everyone = harness.origin(Capability::Everyone);
        const auto result = harness.registry.run(everyone, line, scope);
        EXPECT_FALSE(result.ok);
        EXPECT_TRUE(has_reply(harness.replies, "nknown or incomplete command"));
        EXPECT_FALSE(has_reply(harness.replies, "Plugins are not available"));
    }
}

TEST(CapabilityTest, ExecuteItselfIsOperatorGated) {
    Harness harness;
    commands::RunScope scope;

    // The execute node is gated at Operator like the game gates it: a sender below that
    // level never starts the chain. The plugins line shows the refusal from the top:
    // Everyone is turned away at the gate, while Owner reaches the inner node and gets
    // its evidence reply.
    harness.replies.clear();
    auto everyone = harness.origin(Capability::Everyone);
    const auto refused = harness.registry.run(everyone, "execute as Steve run plugins", scope);
    EXPECT_FALSE(refused.ok);
    EXPECT_TRUE(has_reply(harness.replies, "nknown or incomplete command"));
    EXPECT_FALSE(has_reply(harness.replies, "Plugins are not available"));

    harness.replies.clear();
    auto owner = harness.origin(Capability::Owner);
    harness.registry.run(owner, "execute as Steve run plugins", scope);
    EXPECT_TRUE(has_reply(harness.replies, "Plugins are not available"));

    // The gate sits on execute itself, not on what the chain runs: `list` is one of the
    // commands every player may run, so its answer is the evidence that an Owner sender
    // started the chain, and the unknown-command reply is the evidence that a sender
    // below Operator never did.
    harness.replies.clear();
    const auto list_refused =
        harness.registry.run(everyone, "execute as Steve run list", scope);
    EXPECT_FALSE(list_refused.ok);
    EXPECT_TRUE(has_reply(harness.replies, "nknown or incomplete command"));
    EXPECT_FALSE(has_reply(harness.replies, "players online"));

    harness.replies.clear();
    const auto list_ran = harness.registry.run(owner, "execute as Steve run list", scope);
    EXPECT_TRUE(list_ran.ok);
    EXPECT_TRUE(has_reply(harness.replies, "players online"));

    // The boundary is the level itself: Helper sits one tier under the node and is turned
    // away just like Everyone, so the gate is pinned at Operator and not merely "not
    // Everyone".
    harness.replies.clear();
    auto helper = harness.origin(Capability::Helper);
    const auto helper_refused =
        harness.registry.run(helper, "execute as Steve run list", scope);
    EXPECT_FALSE(helper_refused.ok);
    EXPECT_TRUE(has_reply(harness.replies, "nknown or incomplete command"));
}

TEST(CapabilityTest, OperatorCannotRunOwnerCommands) {
    Harness harness;

    // Operator sits one level below Owner: the plugins node is not visible, so the line
    // is unknown. This is the direction the old hardcoded Owner used to hide.
    harness.replies.clear();
    auto operator_origin = harness.origin(Capability::Operator);
    commands::RunScope scope;
    const auto refused = harness.registry.run(operator_origin, "plugins", scope);
    EXPECT_FALSE(refused.ok);
    EXPECT_TRUE(has_reply(harness.replies, "nknown or incomplete command"));
    EXPECT_FALSE(has_reply(harness.replies, "Plugins are not available"));

    // Owner sees the node and runs it.
    harness.replies.clear();
    auto owner = harness.origin(Capability::Owner);
    harness.registry.run(owner, "plugins", scope);
    EXPECT_TRUE(has_reply(harness.replies, "Plugins are not available"));
}