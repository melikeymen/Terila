#include <gtest/gtest.h>

#include "world/chunk_cache.hpp"

#include <cstdint>
#include <vector>

namespace world = terila::world;

namespace {

    world::Chunk chunk_at(std::int32_t cx, std::int32_t cz) {
        world::Chunk chunk;
        chunk.x = cx;
        chunk.z = cz;
        return chunk;
    }

    std::vector<std::uint8_t> payload(std::uint8_t value) {
        return std::vector<std::uint8_t>{ value };
    }

} // namespace

TEST(ChunkCacheTest, ReturnsWhatWasPut) {
    world::ChunkCache cache;
    cache.put(chunk_at(3, -4), payload(7));

    const auto* entry = cache.find(3, -4);
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->copy_encoded(), payload(7));
    const auto chunk = entry->copy_chunk();
    EXPECT_EQ(chunk.x, 3);
    EXPECT_EQ(chunk.z, -4);
    EXPECT_EQ(cache.find(4, -4), nullptr);
}

TEST(ChunkCacheTest, EvictsTheOldestColumnFirst) {
    world::ChunkCache cache(2);
    cache.put(chunk_at(0, 0), payload(0));
    cache.put(chunk_at(1, 0), payload(1));
    cache.put(chunk_at(2, 0), payload(2));

    EXPECT_EQ(cache.size(), 2u);
    EXPECT_EQ(cache.find(0, 0), nullptr);   // the one that was oldest
    EXPECT_NE(cache.find(1, 0), nullptr);
    EXPECT_NE(cache.find(2, 0), nullptr);
}

TEST(ChunkCacheTest, AHitCountsAsFresh) {
    world::ChunkCache cache(2);
    cache.put(chunk_at(0, 0), payload(0));
    cache.put(chunk_at(1, 0), payload(1));
    ASSERT_NE(cache.find(0, 0), nullptr);   // promotes 0

    cache.put(chunk_at(2, 0), payload(2));
    EXPECT_NE(cache.find(0, 0), nullptr);
    EXPECT_EQ(cache.find(1, 0), nullptr);
}

TEST(ChunkCacheTest, ReplacingAColumnKeepsOneEntry) {
    world::ChunkCache cache(4);
    cache.put(chunk_at(0, 0), payload(0));
    cache.put(chunk_at(0, 0), payload(9));

    EXPECT_EQ(cache.size(), 1u);
    const auto* entry = cache.find(0, 0);
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->copy_encoded(), payload(9));
}

TEST(ChunkCacheTest, Lz4RoundTripsChunkAndPayload) {
    world::ChunkCache cache(4);
    cache.set_compression(world::ChunkCacheCompression::Lz4);

    world::Chunk chunk = chunk_at(2, 5);
    chunk.min_y = -64;
    chunk.section_count = 2;
    world::ChunkSection section;
    section.block_bits = 4;
    section.block_palette = { 1, 2, 3 };
    section.block_states.assign(4096, 1);
    section.block_states[17] = 2;
    section.biome_bits = 2;
    section.biome_palette = { 7, 8 };
    section.biome_states.assign(4096, 0);
    chunk.sections.push_back(section);
    world::Heightmap heightmap;
    heightmap.type_id = 1;
    heightmap.longs.assign(37, 0x0102030405060708LL);
    chunk.heightmaps.push_back(heightmap);
    chunk.light.sky_y_mask.assign(1, 2);
    chunk.light.sky_updates.emplace_back(2048, static_cast<std::uint8_t>(0x12));

    std::vector<std::uint8_t> encoded(512, 0x5A);
    encoded[3] = 0x11;
    cache.put(std::move(chunk), encoded);

    const auto* entry = cache.find(2, 5);
    ASSERT_NE(entry, nullptr);
    EXPECT_TRUE(entry->compressed);
    EXPECT_EQ(entry->copy_encoded(), encoded);
    const auto copied = entry->copy_chunk();
    EXPECT_EQ(copied.x, 2);
    EXPECT_EQ(copied.z, 5);
    EXPECT_EQ(copied.min_y, -64);
    EXPECT_EQ(copied.section_count, 2);
    ASSERT_EQ(copied.sections.size(), 1u);
    EXPECT_EQ(copied.sections[0].block_states[17], 2);
    EXPECT_EQ(copied.sections[0].biome_palette, (std::vector<std::int32_t>{ 7, 8 }));
    ASSERT_EQ(copied.heightmaps.size(), 1u);
    EXPECT_EQ(copied.heightmaps[0].longs[0], 0x0102030405060708LL);
    EXPECT_EQ(entry->light_level(0, -64, 0, world::LightLayer::Sky), 2);
}

TEST(ChunkCacheTest, ErasingAStaleColumnFreesTheSlot) {
    world::ChunkCache cache(1);
    cache.put(chunk_at(5, 5), payload(5));
    cache.erase(5, 5);

    EXPECT_EQ(cache.size(), 0u);
    EXPECT_EQ(cache.find(5, 5), nullptr);
    cache.put(chunk_at(6, 6), payload(6));   // no eviction needed now
    EXPECT_NE(cache.find(6, 6), nullptr);
}
