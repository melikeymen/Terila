#include <gtest/gtest.h>

#include "world/worldgen/java_random.hpp"

#include <bit>
#include <cstdint>
#include <vector>

namespace worldgen = terila::world::worldgen;

namespace {

    std::vector<std::int32_t> draw_bounded(std::uint64_t seed, int bound, int count) {
        worldgen::LegacyRandom random(seed);
        std::vector<std::int32_t> values;
        for (int i = 0; i < count; ++i) {
            values.push_back(random.next_int(bound));
        }
        return values;
    }

} // namespace

// The numbers below come from java.util.Random with the same seed. Every placement seed in
// the generator is drawn here, so a draw that drifts from Java moves structures and features.
TEST(LegacyRandomTest, NextIntMatchesTheJavaGenerator) {
    worldgen::LegacyRandom random(0);
    const std::int32_t first[] = { -1155484576, -723955400, 1033096058, -1690734402,
        -1557280266 };
    for (const auto expected : first) {
        EXPECT_EQ(random.next_int(), expected);
    }

    random.set_seed(12345);
    const std::int32_t second[] = { 1553932502, -2090749135, -287790814, -355989640,
        -716867186 };
    for (const auto expected : second) {
        EXPECT_EQ(random.next_int(), expected);
    }
}

TEST(LegacyRandomTest, BoundedDrawsMatchTheJavaGenerator) {
    // A power of two takes the shift path, the other two take the rejection loop.
    EXPECT_EQ(draw_bounded(0, 64, 5), (std::vector<std::int32_t>{ 46, 53, 15, 38, 40 }));
    EXPECT_EQ(draw_bounded(0, 10, 5), (std::vector<std::int32_t>{ 0, 8, 9, 7, 5 }));
    EXPECT_EQ(draw_bounded(0, 1000, 5), (std::vector<std::int32_t>{ 360, 948, 29, 447, 515 }));

    EXPECT_EQ(draw_bounded(12345, 64, 5), (std::vector<std::int32_t>{ 23, 32, 59, 58, 53 }));
    EXPECT_EQ(draw_bounded(12345, 10, 5), (std::vector<std::int32_t>{ 1, 0, 1, 8, 5 }));
    EXPECT_EQ(draw_bounded(12345, 1000, 5),
        (std::vector<std::int32_t>{ 251, 80, 241, 828, 55 }));
}

TEST(LegacyRandomTest, ALongDrawsItsHighHalfFirst) {
    worldgen::LegacyRandom random(0);
    const std::int64_t expected[] = { -4962768465676381896ll, 4437113781045784766ll,
        -6688467811848818630ll };
    for (const auto value : expected) {
        EXPECT_EQ(random.next_long(), value);
    }

    random.set_seed(12345);
    const std::int64_t second[] = { 6674089274190705457ll, -1236052134575208584ll,
        -3078921119283744887ll };
    for (const auto value : second) {
        EXPECT_EQ(random.next_long(), value);
    }
}

TEST(LegacyRandomTest, FloatAndDoubleMatchTheJavaGenerator) {
    worldgen::LegacyRandom random(0);
    const std::uint32_t floats[] = { 1060839604u, 1062525265u, 1047940908u };
    for (const auto expected : floats) {
        EXPECT_EQ(std::bit_cast<std::uint32_t>(random.next_float()), expected);
    }

    random.set_seed(0);
    const std::uint64_t doubles[] = { 4604759192054975113ull, 4597834257986432532ull,
        4603916565303848833ull };
    for (const auto expected : doubles) {
        EXPECT_EQ(std::bit_cast<std::uint64_t>(random.next_double()), expected);
    }

    random.set_seed(12345);
    const std::uint64_t second[] = { 4600189285272263474ull, 4606578877770645563ull,
        4605679039322859388ull };
    for (const auto expected : second) {
        EXPECT_EQ(std::bit_cast<std::uint64_t>(random.next_double()), expected);
    }
}

TEST(LegacyRandomTest, ANonPositiveBoundDrawsNothing) {
    worldgen::LegacyRandom random(7);
    EXPECT_EQ(random.next_int(0), 0);
    EXPECT_EQ(random.next_int(-4), 0);

    // Those two answered without touching the state, unlike a real bound of one, which is a
    // power of two and so takes a draw that always lands on zero.
    worldgen::LegacyRandom untouched(7);
    EXPECT_EQ(random.next_int(), untouched.next_int());

    worldgen::LegacyRandom used(7);
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(used.next_int(1), 0);
    }
    worldgen::LegacyRandom advanced(7);
    for (int i = 0; i < 3; ++i) {
        advanced.next_bits(31);
    }
    EXPECT_EQ(used.next_int(), advanced.next_int());
}

TEST(LegacyRandomTest, ReseedingRestartsTheSequence) {
    worldgen::LegacyRandom random(99);
    const int first = random.next_int();
    random.next_int();
    random.next_double();

    random.set_seed(99);
    EXPECT_EQ(random.next_int(), first);
}

TEST(LegacyRandomTest, TheLargeFeatureSeedDependsOnBothAxes) {
    worldgen::LegacyRandom random(0);

    const auto draw = [&random](std::uint64_t seed, int x, int z) {
        random.set_large_feature_seed(seed, x, z);
        std::vector<std::int64_t> values;
        for (int i = 0; i < 3; ++i) {
            values.push_back(random.next_long());
        }
        return values;
    };

    const auto base = draw(123, 4, -9);
    EXPECT_EQ(draw(123, 4, -9), base) << "the same position and seed replay the same draw";
    EXPECT_NE(draw(123, 5, -9), base) << "a step along x is a new place";
    EXPECT_NE(draw(123, 4, -8), base) << "a step along z is a new place";
    EXPECT_NE(draw(124, 4, -9), base) << "a new world is a new place";
}
