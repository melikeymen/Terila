#include <gtest/gtest.h>

#include "protocol/block.hpp"
#include "world/block_world.hpp"

#include <tuple>
#include <vector>

TEST(BlockPosTest, RoundTripsNegativeAndPositiveCoords) {
    const std::tuple<std::int32_t, std::int32_t, std::int32_t> cases[] = {
        { 8, -59, 8 },
        { -33, 4, -17 },
        { 0, 0, 0 },
        { -33554432, -2048, 33554431 },
    };

    for (const auto& [x, y, z] : cases) {
        const auto packed = terila::protocol::pack_block_pos(x, y, z);

        std::vector<std::uint8_t> bytes(8);
        for (int i = 0; i < 8; ++i) {
            bytes[static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>((static_cast<std::uint64_t>(packed) >> ((7 - i) * 8)) & 0xFF);
        }

        const auto out = terila::protocol::unpack_block_pos(bytes.data(), bytes.size());
        EXPECT_EQ(out.x, x);
        EXPECT_EQ(out.y, y);
        EXPECT_EQ(out.z, z);
    }
}

TEST(BlockUpdateTest, WritesPackedPositionThenStateVarint) {
    terila::protocol::packet_ids().play_block_update = 0x08;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_block_update(out, 1, 2, 3, 5));

    ASSERT_EQ(out.size(), 11u);
    EXPECT_EQ(out[0], 0x0A);   // packet length: id + 8 byte position + 1 byte state
    EXPECT_EQ(out[1], 0x08);
    EXPECT_EQ(out[10], 0x05);
}

TEST(BlockWorldTest, StoresOverridesPerChunk) {
    terila::world::BlockWorld world;
    const terila::world::BlockPos pos{ 5, -60, 5 };

    EXPECT_FALSE(world.chunk_modified(0, 0));
    EXPECT_EQ(world.get(pos, 7), 7);

    world.set(pos, 42);
    EXPECT_TRUE(world.chunk_modified(0, 0));
    EXPECT_EQ(world.get(pos, 7), 42);
    EXPECT_EQ(world.get(terila::world::BlockPos{ 6, -60, 5 }, 7), 7);
}

TEST(BlockWorldTest, ApplyGrowsThePaletteAndTracksBlockCount) {
    terila::world::Chunk chunk;
    chunk.min_y = -64;
    chunk.section_count = 24;
    chunk.sections.resize(24);

    terila::world::ChunkSection& bottom = chunk.sections[0];
    bottom.block_bits = 0;
    bottom.block_palette = { 0 };      // air
    bottom.block_states.assign(4096, 0);
    bottom.block_count = 0;

    terila::world::BlockWorld world;
    world.set(terila::world::BlockPos{ 1, -64, 1 }, 99);
    world.apply(chunk, 0);

    const int index = (0 * 16 + 1) * 16 + 1;
    EXPECT_EQ(terila::world::section_state(chunk.sections[0], index), 99);
    EXPECT_EQ(chunk.sections[0].block_count, 1);
    EXPECT_EQ(chunk.sections[0].block_bits, 4);
}

TEST(BlockPosTest, PacksEachAxisIntoItsField) {
    EXPECT_EQ(terila::protocol::pack_block_pos(0, 0, 0), 0);
    EXPECT_EQ(terila::protocol::pack_block_pos(0, 1, 0), 1);
    EXPECT_EQ(terila::protocol::pack_block_pos(0, 0, 1), 1LL << 12);
    EXPECT_EQ(terila::protocol::pack_block_pos(1, 0, 0), 1LL << 38);

    // The y field keeps its sign in the low twelve bits.
    const auto negative_y = static_cast<std::uint64_t>(terila::protocol::pack_block_pos(0, -1, 0));
    EXPECT_EQ(negative_y & 0xFFF, 0xFFF);
}

TEST(BlockPosTest, UnpackShortDataReturnsZero) {
    const std::uint8_t data[] = { 0x01, 0x02, 0x03 };
    const auto pos = terila::protocol::unpack_block_pos(data, sizeof(data));
    EXPECT_EQ(pos.x, 0);
    EXPECT_EQ(pos.y, 0);
    EXPECT_EQ(pos.z, 0);
    EXPECT_EQ(terila::protocol::unpack_block_pos(nullptr, 0).x, 0);
}

TEST(BlockUpdateTest, BlockChangedAckCarriesTheSequence) {
    terila::protocol::packet_ids().play_block_changed_ack = 0x09;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_block_changed_ack(out, 300));
    EXPECT_EQ(out, (std::vector<std::uint8_t>{ 0x03, 0x09, 0xAC, 0x02 }));
}

TEST(BlockUpdateTest, BlockUpdateStateUsesAVarint) {
    terila::protocol::packet_ids().play_block_update = 0x08;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_block_update(out, 0, 0, 0, 300));
    ASSERT_EQ(out.size(), 12u);
    EXPECT_EQ(out[0], 0x0B);
    EXPECT_EQ(out[1], 0x08);
    EXPECT_EQ(out[10], 0xAC);
    EXPECT_EQ(out[11], 0x02);
}

TEST(BlockUpdateTest, SectionBlocksUpdateWritesPositionsThenStates) {
    terila::protocol::packet_ids().play_section_blocks_update = 0x4F;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_section_blocks_update(out, -1, 2, 3,
        { { 0x0102, 5 }, { 0x0304, 300 } }));

    std::vector<std::uint8_t> expected_payload;
    const std::int64_t section_pos =
        (static_cast<std::int64_t>(-1 & 0x3FFFFF) << 42) |
        (static_cast<std::int64_t>(3 & 0x3FFFFF) << 20) |
        static_cast<std::int64_t>(2 & 0xFFFFF);
    terila::protocol::write_int64(expected_payload, section_pos);
    expected_payload.push_back(2);
    expected_payload.insert(expected_payload.end(), { 0x01, 0x02, 0x03, 0x04 });
    expected_payload.insert(expected_payload.end(), { 0x05, 0xAC, 0x02 });

    std::vector<std::uint8_t> expected;
    ASSERT_TRUE(terila::protocol::write_packet(expected, 0x4F, expected_payload));
    EXPECT_EQ(out, expected);
}
