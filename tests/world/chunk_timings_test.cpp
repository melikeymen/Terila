#include <gtest/gtest.h>

#include "world/chunk_timings.hpp"

#include <chrono>

namespace world = terila::world;
using std::chrono::microseconds;

namespace {

    // Distinct primes, so a stage that is added to the wrong field or left out of the total
    // cannot pass by coincidence.
    world::ColumnStages populated() {
        world::ColumnStages stages{};
        stages.store = microseconds{ 3 };
        stages.decode = microseconds{ 5 };
        stages.generate = microseconds{ 7 };
        stages.overlay = microseconds{ 11 };
        stages.relight = microseconds{ 13 };
        stages.encode = microseconds{ 17 };
        return stages;
    }

} // namespace

TEST(ChunkTimingsTest, AddSumsEveryStage) {
    world::ColumnStages total{};
    const auto stages = populated();

    total.add(stages);
    total.add(stages);

    EXPECT_EQ(total.store, microseconds{ 6 });
    EXPECT_EQ(total.decode, microseconds{ 10 });
    EXPECT_EQ(total.generate, microseconds{ 14 });
    EXPECT_EQ(total.overlay, microseconds{ 22 });
    EXPECT_EQ(total.relight, microseconds{ 26 });
    EXPECT_EQ(total.encode, microseconds{ 34 });
}

TEST(ChunkTimingsTest, TotalCoversEveryStage) {
    EXPECT_EQ(populated().total(), microseconds{ 56 });
}

TEST(ChunkTimingsTest, ResetClearsEveryStage) {
    auto stages = populated();
    stages.reset();

    EXPECT_EQ(stages.total(), microseconds{ 0 });
    EXPECT_EQ(stages.store.count(), 0);
    EXPECT_EQ(stages.decode.count(), 0);
    EXPECT_EQ(stages.generate.count(), 0);
    EXPECT_EQ(stages.overlay.count(), 0);
    EXPECT_EQ(stages.relight.count(), 0);
    EXPECT_EQ(stages.encode.count(), 0);
}
