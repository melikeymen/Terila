#include <gtest/gtest.h>

#include "commands/registry.hpp"
#include "permissions/op_store.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Issue #320: /op, /deop and /ops read and write the world's operator store through the
// OpAdmin hooks the server installs. These cases pin the grammar the commands build and
// the guards the executors carry: the capability gate on the nodes, the default and the
// written level, the refusal when the store cannot name the player, the last-owner guard,
// the listing, and the "unavailable" answer of a build without a store.

namespace commands = terila::commands;

namespace {

    namespace fs = std::filesystem;
    namespace permissions = terila::permissions;

    using terila::commands::Capability;

    // The uuids the identity map hands out, one per joined player.
    constexpr std::string_view kAlexUuid = "aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa";
    constexpr std::string_view kSteveUuid = "bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb";

    bool has_reply(const std::vector<std::string>& replies, std::string_view needle) {
        for (const auto& reply : replies) {
            if (reply.find(needle) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

    // A GameApi with only the pure virtuals implemented: the op cases run lines that read
    // the player list and nothing else.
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

    // The hook the commands read is one for the whole process and outlives a single test
    // case, so the state it acts on lives in slots here and every SetUp rebinds the slots
    // to the case that is running: a case that leaves the hook set leaves a store and an
    // identity map behind it that still answer, never a dangling fixture.
    std::optional<permissions::OpStore>& store_slot() {
        static std::optional<permissions::OpStore> slot;
        return slot;
    }

    // Entity id to the uuid and name the store would know the player by.
    std::map<std::int32_t, std::pair<std::string, std::string>>& identities_slot() {
        static std::map<std::int32_t, std::pair<std::string, std::string>> slot;
        return slot;
    }

    class OpAdminTest : public ::testing::Test {
    public:
        void SetUp() override {
            static std::atomic<std::uint64_t> counter{ 0 };
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            dir_ = fs::temp_directory_path() / ("terila_op_admin_test_" +
                std::to_string(stamp) + "_" + std::to_string(counter++));
            fs::create_directories(dir_);

            store_slot() = permissions::OpStore::load(dir_ / "ops.json");
            identities_slot() = {
                { 1, { std::string(kAlexUuid), "Alex" } },
                { 2, { std::string(kSteveUuid), "Steve" } },
            };

            commands::OpAdmin hook;
            hook.identity_of = [](std::int32_t entity, std::string& uuid,
                std::string& name) -> bool {
                const auto found = identities_slot().find(entity);
                if (found == identities_slot().end()) {
                    return false;
                }
                uuid = found->second.first;
                name = found->second.second;
                return true;
            };
            hook.grant = [](std::string_view uuid, std::string_view name,
                commands::Capability level) {
                return store_slot()->set(uuid, name, level);
            };
            hook.revoke = [](std::string_view uuid) { return store_slot()->remove(uuid); };
            hook.list = [] {
                std::vector<commands::OpEntry> out;
                for (const auto& entry : store_slot()->entries()) {
                    out.push_back(commands::OpEntry{ entry.uuid, entry.name, entry.level });
                }
                return out;
            };
            commands::set_op_admin(std::move(hook));
        }

        void TearDown() override {
            std::error_code ec;
            fs::remove_all(dir_, ec);
        }

    protected:
        fs::path dir_;
    };

} // namespace

TEST_F(OpAdminTest, EveryoneCannotRunOp) {
    Harness harness;
    harness.replies.clear();
    auto origin = harness.origin(Capability::Everyone);
    commands::RunScope scope;
    const auto result = harness.registry.run(origin, "op Steve", scope);

    // The node is Owner-gated: a default origin never reaches the executor, so the line
    // is unknown and the store is untouched.
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(has_reply(harness.replies, "nknown or incomplete command"));
    EXPECT_TRUE(store_slot()->entries().empty());
}

TEST_F(OpAdminTest, OperatorCannotRunOp) {
    Harness harness;
    harness.replies.clear();
    auto origin = harness.origin(Capability::Operator);
    commands::RunScope scope;
    const auto result = harness.registry.run(origin, "op Steve", scope);

    // Operator sits one level below Owner: the node is invisible, so the line is unknown.
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(has_reply(harness.replies, "nknown or incomplete command"));
    EXPECT_TRUE(store_slot()->entries().empty());
}

TEST_F(OpAdminTest, OwnerOpsWithDefaultLevel) {
    Harness harness;
    harness.replies.clear();
    auto owner = harness.origin(Capability::Owner);
    commands::RunScope scope;
    const auto result = harness.registry.run(owner, "op Steve", scope);

    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.count, 1);
    EXPECT_TRUE(has_reply(harness.replies, "Opped Steve"));
    EXPECT_EQ(store_slot()->level_for(kSteveUuid), Capability::Operator);
    const auto entries = store_slot()->entries();
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries[0].uuid, kSteveUuid);
    EXPECT_EQ(entries[0].name, "Steve");
    EXPECT_EQ(entries[0].level, Capability::Operator);
}

TEST_F(OpAdminTest, OwnerOpsWithExplicitLevel) {
    Harness harness;
    auto owner = harness.origin(Capability::Owner);
    commands::RunScope scope;

    harness.replies.clear();
    const auto top = harness.registry.run(owner, "op Steve 3", scope);
    EXPECT_TRUE(top.ok);
    EXPECT_EQ(store_slot()->level_for(kSteveUuid), Capability::Owner);
    EXPECT_TRUE(has_reply(harness.replies, "Opped Steve at level 3"));

    harness.replies.clear();
    const auto none = harness.registry.run(owner, "op Alex 0", scope);
    EXPECT_TRUE(none.ok);
    EXPECT_EQ(store_slot()->level_for(kAlexUuid), Capability::Everyone);
    EXPECT_TRUE(has_reply(harness.replies, "Opped Alex at level 0"));
}

TEST_F(OpAdminTest, OpOnUnknownEntityFails) {
    // Steve is still selectable, but the identity map has no line for him: the command
    // reaches the store step and fails there instead of writing an entry nobody can be
    // found by.
    identities_slot().erase(2);

    Harness harness;
    harness.replies.clear();
    auto owner = harness.origin(Capability::Owner);
    commands::RunScope scope;
    const auto result = harness.registry.run(owner, "op Steve", scope);

    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.count, 0);
    EXPECT_TRUE(has_reply(harness.replies, "Could not op Steve"));
    EXPECT_TRUE(store_slot()->entries().empty());
}

TEST_F(OpAdminTest, DeopRemovesTheEntry) {
    Harness harness;
    auto owner = harness.origin(Capability::Owner);
    commands::RunScope scope;

    ASSERT_TRUE(harness.registry.run(owner, "op Steve", scope).ok);
    ASSERT_EQ(store_slot()->entries().size(), 1u);

    harness.replies.clear();
    const auto deopped = harness.registry.run(owner, "deop Steve", scope);
    EXPECT_TRUE(deopped.ok);
    EXPECT_EQ(deopped.count, 1);
    EXPECT_TRUE(has_reply(harness.replies, "Deopped Steve"));
    EXPECT_TRUE(store_slot()->entries().empty());

    // The second deop has nothing to drop: the store says so and the command fails.
    harness.replies.clear();
    const auto again = harness.registry.run(owner, "deop Steve", scope);
    EXPECT_FALSE(again.ok);
    EXPECT_TRUE(has_reply(harness.replies, "Steve is not an operator"));
}

TEST_F(OpAdminTest, DeopRefusesTheLastOwner) {
    Harness harness;
    auto owner = harness.origin(Capability::Owner);
    commands::RunScope scope;

    ASSERT_TRUE(store_slot()->set(kAlexUuid, "Alex", Capability::Owner));

    // The one owner cannot be deopped: the refusal leaves the entry in place.
    harness.replies.clear();
    const auto refused = harness.registry.run(owner, "deop Alex", scope);
    EXPECT_FALSE(refused.ok);
    EXPECT_TRUE(has_reply(harness.replies, "Refusing to deop the last owner"));
    EXPECT_EQ(store_slot()->entries().size(), 1u);

    // The same refusal through a selector that resolves to the owner among others.
    harness.replies.clear();
    const auto refused_all = harness.registry.run(owner, "deop @a", scope);
    EXPECT_FALSE(refused_all.ok);
    EXPECT_TRUE(has_reply(harness.replies, "Refusing to deop the last owner"));
    EXPECT_EQ(store_slot()->entries().size(), 1u);

    // With a second owner in the list, taking one out leaves an operator behind.
    ASSERT_TRUE(store_slot()->set(kSteveUuid, "Steve", Capability::Owner));
    harness.replies.clear();
    const auto one_gone = harness.registry.run(owner, "deop Alex", scope);
    EXPECT_TRUE(one_gone.ok);
    EXPECT_TRUE(has_reply(harness.replies, "Deopped Alex"));
    const auto entries = store_slot()->entries();
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries[0].uuid, kSteveUuid);
}

TEST_F(OpAdminTest, OpsListsTheStore) {
    Harness harness;
    commands::RunScope scope;

    // An empty store answers rather than failing, the way the plugins list answers an
    // empty pack.
    harness.replies.clear();
    auto operator_origin = harness.origin(Capability::Operator);
    const auto empty = harness.registry.run(operator_origin, "ops", scope);
    EXPECT_TRUE(empty.ok);
    EXPECT_TRUE(has_reply(harness.replies, "No players are op"));

    ASSERT_TRUE(store_slot()->set(kSteveUuid, "Steve", Capability::Operator));
    harness.replies.clear();
    const auto listed = harness.registry.run(operator_origin, "ops", scope);
    EXPECT_TRUE(listed.ok);
    EXPECT_EQ(listed.count, 1);
    EXPECT_TRUE(has_reply(harness.replies, "Steve (bbbbbbbb) level 2"));

    // The listing is an operator line: everyone is refused at the gate.
    harness.replies.clear();
    auto everyone = harness.origin(Capability::Everyone);
    const auto refused = harness.registry.run(everyone, "ops", scope);
    EXPECT_FALSE(refused.ok);
    EXPECT_TRUE(has_reply(harness.replies, "nknown or incomplete command"));
}

TEST_F(OpAdminTest, WithoutAStoreTheCommandsAnswerUnavailable) {
    // The hook is one for the process: an empty one is what a build without a store
    // leaves behind, and the command answers that it cannot run instead of failing
    // silently.
    commands::set_op_admin(commands::OpAdmin{});

    Harness harness;
    harness.replies.clear();
    auto owner = harness.origin(Capability::Owner);
    commands::RunScope scope;
    const auto result = harness.registry.run(owner, "op Steve", scope);

    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(has_reply(harness.replies, "not available"));
    EXPECT_TRUE(store_slot()->entries().empty());
}