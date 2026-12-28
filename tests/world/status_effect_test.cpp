#include <gtest/gtest.h>

#include "world/status_effect.hpp"

#include <cstdint>

namespace world = terila::world;

TEST(StatusEffectTest, AStrongerAmplifierReplacesTheEffect) {
    world::EffectSet effects;
    world::ActiveEffect weak{ 0, 400, 0, true, true, false };
    ASSERT_TRUE(effects.apply(weak));

    world::ActiveEffect stronger{ 0, 100, 2, true, true, false };
    EXPECT_TRUE(effects.apply(stronger));
    ASSERT_NE(effects.find(0), nullptr);
    EXPECT_EQ(effects.find(0)->amplifier, 2);
    EXPECT_EQ(effects.find(0)->duration_ticks, 100);

    world::ActiveEffect weaker{ 0, 999, 1, true, true, false };
    EXPECT_FALSE(effects.apply(weaker));
    EXPECT_EQ(effects.find(0)->amplifier, 2);
}

TEST(StatusEffectTest, AnEqualAmplifierNeedsALongerOrEqualDuration) {
    world::EffectSet effects;
    ASSERT_TRUE(effects.apply({ 1, 400, 1, true, true, false }));

    EXPECT_FALSE(effects.apply({ 1, 200, 1, true, true, false }));
    EXPECT_EQ(effects.find(1)->duration_ticks, 400);

    EXPECT_TRUE(effects.apply({ 1, 600, 1, false, false, false }));
    EXPECT_EQ(effects.find(1)->duration_ticks, 600);
    EXPECT_FALSE(effects.find(1)->show_particles);

    EXPECT_TRUE(effects.apply({ 1, world::kInfiniteEffectTicks, 1, false, false, false }));
    EXPECT_EQ(effects.find(1)->duration_ticks, world::kInfiniteEffectTicks);

    // An infinite effect cannot be shortened by a finite one of the same strength.
    EXPECT_FALSE(effects.apply({ 1, 1000, 1, true, true, false }));
    EXPECT_EQ(effects.find(1)->duration_ticks, world::kInfiniteEffectTicks);
}

TEST(StatusEffectTest, TicksCountDownFiniteEffectsAndLeaveInfiniteOnes) {
    world::EffectSet effects;
    ASSERT_TRUE(effects.apply({ 0, 2, 0, true, true, false }));
    ASSERT_TRUE(effects.apply({ 4, world::kInfiniteEffectTicks, 0, true, true, false }));

    EXPECT_TRUE(effects.advance_tick().empty());
    EXPECT_EQ(effects.find(0)->duration_ticks, 1);

    const auto expired = effects.advance_tick();
    ASSERT_EQ(expired.size(), 1u);
    EXPECT_EQ(expired[0], 0);
    EXPECT_EQ(effects.find(0), nullptr);
    ASSERT_NE(effects.find(4), nullptr);
    EXPECT_EQ(effects.find(4)->duration_ticks, world::kInfiniteEffectTicks);
}

TEST(StatusEffectTest, ClearAndRemoveReportWhatLeft) {
    world::EffectSet effects;
    ASSERT_TRUE(effects.apply({ 0, 20, 0, true, true, false }));
    ASSERT_TRUE(effects.apply({ 2, 40, 0, true, true, false }));

    EXPECT_FALSE(effects.remove(9));
    EXPECT_TRUE(effects.remove(0));
    EXPECT_EQ(effects.size(), 1u);

    const auto removed = effects.clear();
    ASSERT_EQ(removed.size(), 1u);
    EXPECT_EQ(removed[0].effect_id, 2);
    EXPECT_TRUE(effects.empty());
}

TEST(StatusEffectTest, InstantEffectsAreNamedWithOrWithoutNamespace) {
    EXPECT_TRUE(world::is_instant_effect("minecraft:instant_health"));
    EXPECT_TRUE(world::is_instant_effect("instant_damage"));
    EXPECT_TRUE(world::is_instant_effect("saturation"));
    EXPECT_FALSE(world::is_instant_effect("minecraft:speed"));
    EXPECT_FALSE(world::is_instant_effect("strength"));
}
