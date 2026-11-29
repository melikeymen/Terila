#include <gtest/gtest.h>

#include "entity/boat.hpp"

#include <cmath>
#include <cstdint>
#include <vector>

namespace entity = terila::entity;

namespace {

    entity::PlayerPos player_at(double x, double y, double z, std::int32_t id) {
        entity::PlayerPos player;
        player.x = x;
        player.y = y;
        player.z = z;
        player.id = id;
        return player;
    }

    void flat_ground(entity::BoatManager& boats, double y = 64.0) {
        boats.set_ground_resolver([y](double, double) { return y; });
    }

    // Water up to a surface: everything below the line is liquid.
    void flat_water(entity::BoatManager& boats, double surface) {
        boats.set_water_resolver([surface](double, double y, double) { return y < surface; });
    }

} // namespace

TEST(BoatTest, SpawnKeepsTheHullTypeAndItsItem) {
    entity::BoatManager boats;
    flat_ground(boats);

    const std::int32_t id = boats.spawn(42, 900, 1.5, 64.0, 2.5, 90.0f, false);

    ASSERT_EQ(boats.boats().size(), 1u);
    const auto* boat = boats.find(id);
    ASSERT_NE(boat, nullptr);
    EXPECT_EQ(boat->type_id, 42);
    EXPECT_EQ(boat->item_id, 900);
    EXPECT_FLOAT_EQ(boat->yaw, 90.0f);
    EXPECT_EQ(boat->rider, 0);
}

TEST(BoatTest, AHullFallsAndRestsOnTheGround) {
    entity::BoatManager boats;
    flat_ground(boats, 64.0);

    boats.spawn(1, 2, 0.5, 70.0, 0.5, 0.0f, false);
    for (int tick = 0; tick < 200; ++tick) {
        boats.tick({});
    }

    ASSERT_EQ(boats.boats().size(), 1u);
    EXPECT_NEAR(boats.boats().front().y, 64.0, 1e-9);
    EXPECT_EQ(boats.boats().front().status, entity::Boat::Status::OnLand);
    EXPECT_DOUBLE_EQ(boats.boats().front().vy, 0.0);
}

TEST(BoatTest, AHullFloatsAtTheSurfaceOfTheWater) {
    entity::BoatManager boats;
    flat_ground(boats, 60.0);
    flat_water(boats, 64.0);

    boats.spawn(1, 2, 0.5, 70.0, 0.5, 0.0f, false);
    for (int tick = 0; tick < 400; ++tick) {
        boats.tick({});
    }

    ASSERT_EQ(boats.boats().size(), 1u);
    const auto& boat = boats.boats().front();
    EXPECT_EQ(boat.status, entity::Boat::Status::InWater);
    EXPECT_GT(boat.y, 62.0);
    EXPECT_LT(boat.y, 64.5) << "the hull settles at the water line instead of sinking";
    EXPECT_FALSE(boat.on_ground);
}

TEST(BoatTest, AHullUnderTheWaterIsClassifiedAndSinks) {
    entity::BoatManager boats;
    flat_ground(boats, 50.0);
    flat_water(boats, 64.0);

    const std::int32_t id = boats.spawn(1, 2, 0.5, 61.0, 0.5, 0.0f, false);
    boats.tick({});
    EXPECT_EQ(boats.find(id)->status, entity::Boat::Status::UnderWater);

    for (int tick = 0; tick < 200; ++tick) {
        boats.tick({});
    }

    const auto* boat = boats.find(id);
    ASSERT_NE(boat, nullptr);
    // The lift a hull gets while fully under the surface is weaker than its own weight,
    // which is the same balance the game has: a boat pushed down keeps sinking.
    EXPECT_LT(boat->y, 61.0);
}

TEST(BoatTest, OneSeatOnly) {
    entity::BoatManager boats;
    flat_ground(boats);

    const std::int32_t id = boats.spawn(1, 2, 0.5, 64.0, 0.5, 0.0f, true);
    EXPECT_TRUE(boats.mount(id, 5));
    EXPECT_EQ(boats.boat_of(5), id);
    EXPECT_FALSE(boats.mount(id, 6)) << "a taken seat is not offered twice";
    EXPECT_EQ(boats.boat_of(6), 0);
}

TEST(BoatTest, ARiderOnlyEverSitsInOneHull) {
    entity::BoatManager boats;
    flat_ground(boats);

    const std::int32_t first = boats.spawn(1, 2, 0.5, 64.0, 0.5, 0.0f, true);
    const std::int32_t second = boats.spawn(1, 2, 4.5, 64.0, 0.5, 0.0f, true);
    ASSERT_TRUE(boats.mount(first, 5));
    ASSERT_TRUE(boats.mount(second, 5));

    EXPECT_EQ(boats.find(first)->rider, 0);
    EXPECT_EQ(boats.find(second)->rider, 5);
    EXPECT_EQ(boats.boat_of(5), second);
}

TEST(BoatTest, ARiderWhoLeavesTheWorldFreesTheSeat) {
    entity::BoatManager boats;
    flat_ground(boats);

    const std::int32_t id = boats.spawn(1, 2, 0.5, 64.0, 0.5, 0.0f, true);
    ASSERT_TRUE(boats.mount(id, 5));

    boats.tick({ player_at(0.5, 64.0, 0.5, 5) });
    EXPECT_EQ(boats.find(id)->rider, 5);

    boats.tick({});
    EXPECT_EQ(boats.find(id)->rider, 0);
}

TEST(BoatTest, ASingleBlowOnlyChipsTheHull) {
    entity::BoatManager boats;
    flat_ground(boats);

    const std::int32_t id = boats.spawn(1, 900, 0.5, 64.0, 0.5, 0.0f, true);
    EXPECT_EQ(boats.hit(id, 4.0f), 0) << "the game breaks a hull above forty, not at it";
    EXPECT_FLOAT_EQ(boats.find(id)->damage, 40.0f);
    EXPECT_FALSE(boats.find(id)->broken);
}

TEST(BoatTest, BlowsAddUpUntilTheHullBreaks) {
    entity::BoatManager boats;
    flat_ground(boats);

    const std::int32_t id = boats.spawn(1, 900, 0.5, 64.0, 0.5, 0.0f, true);
    ASSERT_TRUE(boats.mount(id, 5));

    std::int32_t item = 0;
    for (int blow = 0; blow < 5 && item == 0; ++blow) {
        item = boats.hit(id, 1.0f);
    }

    EXPECT_EQ(item, 900);
    EXPECT_EQ(boats.find(id)->rider, 0) << "the rider is put down by the break";
    EXPECT_EQ(boats.hit(id, 1.0f), 0) << "a broken hull cannot be broken twice";

    boats.tick({});
    EXPECT_TRUE(boats.boats().empty());
}

TEST(BoatTest, TheClientCannotTeleportItsHull) {
    entity::BoatManager boats;
    flat_ground(boats);

    const std::int32_t id = boats.spawn(1, 2, 0.5, 64.0, 0.5, 0.0f, true);
    EXPECT_TRUE(boats.move_to(id, 0.9, 64.0, 0.5, 10.0f));
    EXPECT_FLOAT_EQ(boats.find(id)->yaw, 10.0f);

    EXPECT_FALSE(boats.move_to(id, 400.0, 64.0, 0.5, 0.0f));
    EXPECT_NEAR(boats.find(id)->x, 0.9, 1e-9) << "a jump that no tick explains is refused";
}

TEST(BoatTest, ASeatedHullIsLeftToItsClient) {
    entity::BoatManager boats;
    flat_ground(boats, 60.0);
    flat_water(boats, 64.0);

    const std::int32_t id = boats.spawn(1, 2, 0.5, 63.0, 0.5, 0.0f, false);
    ASSERT_TRUE(boats.mount(id, 7));

    for (int tick = 0; tick < 20; ++tick) {
        boats.tick({ player_at(0.5, 63.0, 0.5, 7) });
    }

    const auto* boat = boats.find(id);
    ASSERT_NE(boat, nullptr);
    EXPECT_NEAR(boat->y, 63.0, 1e-9) << "the server does not move a hull its client steers";
    EXPECT_DOUBLE_EQ(boat->vy, 0.0);
}
