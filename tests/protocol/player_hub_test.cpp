#include <gtest/gtest.h>

#include "network/player_hub.hpp"

#include <cstdint>
#include <vector>

namespace {

    struct Delivered {
        int count = 0;
        std::vector<std::int32_t> who;
    };

    void join(terila::network::PlayerHub& hub, std::int32_t entity_id, double x, double z,
        Delivered& delivered) {
        hub.join(entity_id, {}, "player" + std::to_string(entity_id), 0, {},
            terila::network::PlayerHub::Position{ x, 0.0, z, 0.0f, 0.0f },
            [](const std::vector<std::uint8_t>&) {});
        hub.set_giver(entity_id,
            [&delivered, entity_id](std::int32_t, std::int32_t,
                const terila::item::ComponentsPtr&) {
                ++delivered.count;
                delivered.who.push_back(entity_id);
                return true;
            });
    }

} // namespace

TEST(PlayerHubTest, GiveToAllReachesEveryMember) {
    terila::network::PlayerHub hub;
    Delivered first;
    Delivered second;
    join(hub, 11, 0.0, 0.0, first);
    join(hub, 22, 40.0, 0.0, second);

    EXPECT_EQ(hub.give_to_all(1050, 1, nullptr), 2u);
    EXPECT_EQ(first.count, 1);
    EXPECT_EQ(second.count, 1);
}

TEST(PlayerHubTest, GiveToOneLeavesTheOthersAlone) {
    terila::network::PlayerHub hub;
    Delivered first;
    Delivered second;
    join(hub, 11, 0.0, 0.0, first);
    join(hub, 22, 40.0, 0.0, second);

    EXPECT_TRUE(hub.give_to(22, 1050, 1, nullptr));
    EXPECT_EQ(first.count, 0);
    EXPECT_EQ(second.count, 1);
    EXPECT_FALSE(hub.give_to(99, 1050, 1, nullptr));
}

TEST(PlayerHubTest, NearestIsTheClosestColumn) {
    terila::network::PlayerHub hub;
    Delivered close_by;
    Delivered far_away;
    join(hub, 11, 3.0, 4.0, close_by);
    join(hub, 22, 80.0, 0.0, far_away);

    EXPECT_EQ(hub.nearest_to(0.0, 0.0), 11);
    EXPECT_EQ(hub.nearest_to(70.0, 0.0), 22);
    EXPECT_EQ(hub.nearest_to(-5.0, -5.0), 11);
}

TEST(PlayerHubTest, ABlockWriteReachesTheOtherPlayersInTheDimension) {
    terila::network::PlayerHub hub;
    std::vector<std::uint8_t> first_packet;
    std::vector<std::uint8_t> second_packet;
    std::int32_t applied_by = -1;
    std::int32_t applied_state = -1;

    hub.join(11, {}, "one", 0, {},
        terila::network::PlayerHub::Position{ 0.0, 0.0, 0.0, 0.0f, 0.0f },
        [&first_packet](const std::vector<std::uint8_t>& packet) {
            first_packet = packet;
        });
    hub.set_block_setter(11, [&](std::int32_t, std::int32_t, std::int32_t, std::int32_t state) {
        applied_by = 11;
        applied_state = state;
        return true;
    });
    hub.join(22, {}, "two", 0, {},
        terila::network::PlayerHub::Position{ 0.0, 0.0, 0.0, 0.0f, 0.0f },
        [&second_packet](const std::vector<std::uint8_t>& packet) {
            second_packet = packet;
        });
    hub.set_block_setter(22, [&](std::int32_t, std::int32_t, std::int32_t, std::int32_t state) {
        applied_by = 22;
        applied_state = state;
        return true;
    });

    first_packet.clear();
    second_packet.clear();
    EXPECT_TRUE(hub.set_block(terila::world::DimensionKind::Overworld, 1, 64, 1, 5));
    EXPECT_EQ(applied_state, 5);
    EXPECT_TRUE(applied_by == 11 || applied_by == 22);
    const bool other_told = applied_by == 11 ? !second_packet.empty() : !first_packet.empty();
    EXPECT_TRUE(other_told);

    // A dimension nobody stands in has no connection to apply the edit.
    EXPECT_FALSE(hub.set_block(terila::world::DimensionKind::Nether, 1, 64, 1, 5));
}

TEST(PlayerHubTest, LeavingRemovesTheGiver) {
    terila::network::PlayerHub hub;
    Delivered first;
    join(hub, 11, 0.0, 0.0, first);
    hub.leave(11);

    EXPECT_EQ(hub.give_to_all(1050, 1, nullptr), 0u);
    EXPECT_EQ(first.count, 0);
    EXPECT_EQ(hub.random_member(), -1);
}
