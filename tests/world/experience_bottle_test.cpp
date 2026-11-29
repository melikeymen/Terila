#include <gtest/gtest.h>

#include "entity/experience_bottle.hpp"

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

    void flat_ground(entity::ExperienceBottleManager& bottles, double y = 64.0) {
        bottles.set_ground_resolver([y](double, double) { return y; });
    }

} // namespace

TEST(ExperienceBottleTest, BottleFallsAndShattersOnTheGround) {
    entity::ExperienceBottleManager bottles;
    flat_ground(bottles);

    bottles.throw_bottle(1, 0.5, 70.0, 0.5, 0.0, -0.5, 0.0, 0.0f, 45.0f);
    for (int tick = 0; tick < 120 && bottles.splashes().empty(); ++tick) {
        bottles.tick({});
    }

    ASSERT_EQ(bottles.splashes().size(), 1u);
    EXPECT_NEAR(bottles.splashes().front().y, 64.0, 1e-9);
    EXPECT_TRUE(bottles.bottles().empty()) << "the broken bottle is gone";
    ASSERT_EQ(bottles.orbs().size(), 1u);
}

TEST(ExperienceBottleTest, BottleValueIsThreePlusTwoRollsOfZeroToFour) {
    EXPECT_EQ(entity::ExperienceBottleManager::bottle_value(0, 0), 3);
    EXPECT_EQ(entity::ExperienceBottleManager::bottle_value(4, 4), 11);
    EXPECT_EQ(entity::ExperienceBottleManager::bottle_value(5, 9), 7);
}

TEST(ExperienceBottleTest, EveryBottleLeavesAnOrbWorthTheRolledValue) {
    entity::ExperienceBottleManager bottles;
    flat_ground(bottles);

    bottles.throw_bottle(1, 0.5, 65.0, 0.5, 0.0, -0.5, 0.0, 0.0f, 45.0f);
    for (int tick = 0; tick < 40 && bottles.orbs().empty(); ++tick) {
        bottles.tick({});
    }

    ASSERT_EQ(bottles.orbs().size(), 1u);
    EXPECT_GE(bottles.orbs().front().value, 3);
    EXPECT_LE(bottles.orbs().front().value, 11);
}

TEST(ExperienceBottleTest, BottleHitsAPlayerInItsWay) {
    entity::ExperienceBottleManager bottles;
    flat_ground(bottles);

    bottles.throw_bottle(1, 0.5, 65.0, 0.5, 4.0, 0.0, 0.0, 0.0f, 0.0f);
    const std::vector<entity::PlayerPos> players{ player_at(2.5, 64.0, 0.5, 9) };

    for (int tick = 0; tick < 20 && bottles.splashes().empty(); ++tick) {
        bottles.tick(players);
    }

    ASSERT_EQ(bottles.splashes().size(), 1u);
    EXPECT_NEAR(bottles.splashes().front().x, 2.5, 0.4);
    EXPECT_FALSE(bottles.orbs().empty());
}

TEST(ExperienceBottleTest, AThrowerNeverBreaksHisOwnBottle) {
    entity::ExperienceBottleManager bottles;
    flat_ground(bottles);

    bottles.throw_bottle(7, 0.5, 65.0, 0.5, 0.0, 0.0, 0.0, 0.0f, 0.0f);
    const std::vector<entity::PlayerPos> players{ player_at(0.5, 64.0, 0.5, 7) };

    bottles.tick(players);
    EXPECT_TRUE(bottles.splashes().empty()) << "the bottle left from inside the thrower";
}

TEST(ExperienceBottleTest, OrbFliesIntoThePlayerAndIsTaken) {
    entity::ExperienceBottleManager bottles;
    flat_ground(bottles);

    bottles.drop_orbs(0.5, 64.5, 0.5, 7);
    const std::vector<entity::PlayerPos> players{ player_at(4.5, 64.0, 0.5, 77) };

    for (int tick = 0; tick < 200 && bottles.orbs().front().collected_by == 0; ++tick) {
        bottles.tick(players);
    }

    ASSERT_EQ(bottles.orbs().size(), 1u);
    EXPECT_EQ(bottles.orbs().front().collected_by, 77);

    bottles.tick(players);
    EXPECT_TRUE(bottles.orbs().empty()) << "a taken orb is reported once";
}

TEST(ExperienceBottleTest, AnOrbWaitsForAPlayerFarAway) {
    entity::ExperienceBottleManager bottles;
    flat_ground(bottles);

    bottles.drop_orbs(0.5, 64.5, 0.5, 5);
    const std::vector<entity::PlayerPos> players{ player_at(30.5, 64.0, 0.5, 12) };

    for (int tick = 0; tick < 40; ++tick) {
        bottles.tick(players);
    }

    ASSERT_EQ(bottles.orbs().size(), 1u);
    EXPECT_EQ(bottles.orbs().front().collected_by, 0);
}

TEST(ExperienceBottleTest, AnUntakenOrbTimesOutAfterFiveMinutes) {
    entity::ExperienceBottleManager bottles;
    flat_ground(bottles);

    bottles.drop_orbs(0.5, 64.5, 0.5, 5);
    for (int tick = 0; tick < 6001; ++tick) {
        bottles.tick({});
    }
    ASSERT_EQ(bottles.orbs().size(), 1u);
    EXPECT_EQ(bottles.orbs().front().collected_by, -1);

    bottles.tick({});
    EXPECT_TRUE(bottles.orbs().empty());
}
