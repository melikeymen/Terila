#include <gtest/gtest.h>

#include "world/block_world.hpp"
#include "world/column_build.hpp"
#include "world/world_generator.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace {

    namespace world = terila::world;

    constexpr std::int32_t kAir = 0;
    constexpr std::int32_t kBedrock = 7;
    constexpr std::int32_t kStone = 1;
    constexpr std::int32_t kDirt = 13;
    constexpr std::int32_t kGrass = 42;

    std::optional<std::int32_t> mock_block(std::string_view name) {
        if (name == "minecraft:air")         return kAir;
        if (name == "minecraft:bedrock")     return kBedrock;
        if (name == "minecraft:stone")       return kStone;
        if (name == "minecraft:dirt")        return kDirt;
        if (name == "minecraft:grass_block") return kGrass;
        return std::nullopt;
    }

    std::optional<std::int32_t> mock_biome(std::string_view name) {
        if (name == "minecraft:plains") return 3;
        return std::nullopt;
    }

    // A flat world needs five block names and one biome, so the build can be checked without
    // the extracted vanilla data.
    world::WorldGenerator flat_generator() {
        world::WorldGenerator generator;
        EXPECT_TRUE(generator.init(world::WorldType::Flat, -64, 24, 0, mock_block, mock_biome));
        return generator;
    }

    std::int32_t state_at(const world::Chunk& chunk, std::int32_t x, std::int32_t y,
        std::int32_t z) {
        const int local_y = y - chunk.min_y;
        if (local_y < 0 || local_y >= chunk.section_count * 16) {
            return -1;
        }
        const auto& section = chunk.sections[static_cast<std::size_t>(local_y / 16)];
        const int index = ((local_y % 16) * 16 + (z & 15)) * 16 + (x & 15);
        return world::section_state(section, index);
    }

    world::BlockPos pos(std::int32_t x, std::int32_t y, std::int32_t z) {
        return world::BlockPos{ x, y, z };
    }

} // namespace

TEST(ColumnBuildTest, BuildAppliesTheSnapshotAndKeepsTheRestGenerated) {
    auto generator = flat_generator();
    ASSERT_TRUE(generator.ready());

    world::ColumnEdits edits;
    edits.cells.emplace_back(pos(8, 0, 8), kStone);

    const auto plain = generator.generate(0, 0);
    const auto built = world::build_edited_column(world::DimensionKind::Overworld, generator,
        0, 0, edits, kAir);

    EXPECT_EQ(state_at(plain, 8, 0, 8), kAir);
    EXPECT_EQ(state_at(built, 8, 0, 8), kStone);
    // A cell the snapshot never named still comes from the generator, not from an empty one.
    EXPECT_EQ(state_at(built, 0, 0, 0), state_at(plain, 0, 0, 0));
    EXPECT_EQ(state_at(built, 4, 0, 4), state_at(plain, 4, 0, 4));
}

TEST(ColumnBuildTest, SnapshotTakesTheNineColumnsAroundTheCentre) {
    world::BlockWorld overlay;
    overlay.set(pos(8, 0, 8), 1);          // the centre column
    overlay.set(pos(-1, 0, 8), 2);         // column (-1, 0), a neighbour
    overlay.set(pos(32, 0, 8), 3);         // column (2, 0), too far away

    const auto edits = world::collect_edits(overlay, 0, 0, world::DimensionKind::Overworld);

    EXPECT_EQ(edits.cells.size(), 2u);
    EXPECT_EQ(edits.version, 1u);
}

TEST(ColumnBuildTest, VersionMovesOnlyWhenAColumnChanges) {
    world::BlockWorld overlay;
    EXPECT_EQ(overlay.version(0, 0), 0u);

    overlay.set(pos(8, 0, 8), 1);
    const auto first = overlay.version(0, 0);
    EXPECT_EQ(first, 1u);

    // Writing the value a cell already holds is not an edit, so a build that started before
    // it keeps its answer instead of rebuilding the column for nothing.
    overlay.set(pos(8, 0, 8), 1);
    EXPECT_EQ(overlay.version(0, 0), first);

    overlay.set(pos(8, 0, 8), 2);
    EXPECT_EQ(overlay.version(0, 0), first + 1);
    EXPECT_EQ(overlay.version(5, 5), 0u);
}
