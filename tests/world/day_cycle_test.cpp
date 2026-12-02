#include <gtest/gtest.h>

#include "world/world_clock.hpp"

#include <algorithm>
#include <cstdint>

namespace world = terila::world;

// The keyframes are the ones the game's overworld timeline uses: full sky light from just
// after sunrise until 11867, a ramp down to the night level at 13670, the night level until
// 22330, and the ramp back up that closes at tick 133 of the next day.
TEST(SkyLightTest, TheDayHoldsFullSkyLight) {
    world::WorldClock clock;
    clock.set_time_of_day(world::WorldClock::kNoon);
    EXPECT_FLOAT_EQ(clock.sky_light_level(), 15.0f);
    EXPECT_EQ(clock.sky_darken_level(), 0) << "nothing is subtracted at noon";

    clock.set_time_of_day(133);
    EXPECT_FLOAT_EQ(clock.sky_light_level(), 15.0f) << "the dawn ramp has just closed";

    clock.set_time_of_day(11867);
    EXPECT_FLOAT_EQ(clock.sky_light_level(), 15.0f) << "the dusk ramp has not started";
}

TEST(SkyLightTest, DuskRampsDownToTheNightLevel) {
    world::WorldClock clock;
    clock.set_time_of_day(11868);
    EXPECT_LT(clock.sky_light_level(), 15.0f) << "the first tick past the keyframe moves";

    clock.set_time_of_day(13669);
    EXPECT_GT(clock.sky_light_level(), 4.0f);

    clock.set_time_of_day(13670);
    EXPECT_FLOAT_EQ(clock.sky_light_level(), 4.0f);
    EXPECT_EQ(clock.sky_darken_level(), 11);
}

TEST(SkyLightTest, TheNightHoldsTheNightLevel) {
    world::WorldClock clock;
    for (const std::int64_t tick : { 13670, 18000, 22330 }) {
        clock.set_time_of_day(tick);
        EXPECT_FLOAT_EQ(clock.sky_light_level(), 4.0f) << "tick " << tick;
        EXPECT_EQ(clock.sky_darken_level(), 11) << "tick " << tick;
    }
}

TEST(SkyLightTest, TheDawnRampClosesAfterMidnight) {
    world::WorldClock clock;
    clock.set_time_of_day(22331);
    EXPECT_GT(clock.sky_light_level(), 4.0f) << "the ramp back up has started";

    clock.set_time_of_day(23999);
    EXPECT_LT(clock.sky_light_level(), 15.0f);

    clock.set_time_of_day(0);
    EXPECT_LT(clock.sky_light_level(), 15.0f) << "the ramp is carried into the next day";

    clock.set_time_of_day(133);
    EXPECT_FLOAT_EQ(clock.sky_light_level(), 15.0f);
}

TEST(SkyLightTest, TheLevelStaysInsideItsBand) {
    world::WorldClock clock;
    for (std::int64_t tick = -1000; tick < 26000; tick += 13) {
        clock.set_time_of_day(tick);
        const float level = clock.sky_light_level();
        EXPECT_GE(level, 4.0f) << "tick " << tick;
        EXPECT_LE(level, 15.0f) << "tick " << tick;
    }
}

TEST(SkyLightTest, TheRampsOnlyMoveOneWayInTheirWindow) {
    world::WorldClock clock;

    float previous = 15.0f;
    for (std::int64_t tick = 11867; tick <= 13670; ++tick) {
        clock.set_time_of_day(tick);
        const float level = clock.sky_light_level();
        EXPECT_LE(level, previous + 1e-4f) << "dusk brightened at tick " << tick;
        previous = level;
    }

    previous = 4.0f;
    for (std::int64_t tick = 22330; tick <= 24000; ++tick) {
        clock.set_time_of_day(tick);
        const float level = clock.sky_light_level();
        EXPECT_GE(level, previous - 1e-4f) << "dawn darkened at tick " << tick;
        previous = level;
    }
}

TEST(SkyLightTest, TheClockWrapsWhateverItIsGiven) {
    world::WorldClock clock;
    clock.set_time_of_day(-1);
    EXPECT_EQ(clock.time_of_day, world::WorldClock::kDayLength - 1);

    clock.set_time_of_day(world::WorldClock::kDayLength * 3 + 5);
    EXPECT_EQ(clock.time_of_day, 5);

    clock.set_time_of_day(2);
    clock.tick(world::WorldClock::kDayLength);
    EXPECT_EQ(clock.time_of_day, 2);
    EXPECT_EQ(clock.game_time, world::WorldClock::kDayLength);
}
