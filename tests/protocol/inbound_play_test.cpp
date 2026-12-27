#include <gtest/gtest.h>

#include "protocol/block.hpp"
#include "protocol/play.hpp"
#include "protocol/player_state.hpp"

#include <cstring>
#include <vector>

namespace {

    void put_int64(std::vector<std::uint8_t>& out, std::uint64_t value) {
        for (int i = 7; i >= 0; --i) {
            out.push_back(static_cast<std::uint8_t>((value >> (i * 8)) & 0xFF));
        }
    }

    void put_varint(std::vector<std::uint8_t>& out, std::uint32_t value) {
        terila::protocol::write_varint(out, static_cast<std::int32_t>(value));
    }

    void put_short(std::vector<std::uint8_t>& out, std::int32_t value) {
        out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
        out.push_back(static_cast<std::uint8_t>(value & 0xFF));
    }

} // namespace

// The shovel bug: a pick from the creative menu has to arrive as the item it is. Reading
// the stack one byte late turned every pick into an empty slot, so the server thought the
// hand was empty while the client showed the tool.
TEST(ReadCreativeSlot, ReadsTheStackRightAfterTheSlotNumber) {
    std::vector<std::uint8_t> payload;
    put_short(payload, 36);                 // hotbar slot 0
    put_varint(payload, 1);                 // one shovel
    put_varint(payload, 1052);              // minecraft:diamond_pickaxe
    std::vector<std::uint8_t> components{ 0x00 };   // empty component patch
    payload.insert(payload.end(), components.begin(), components.end());

    const auto update = terila::protocol::read_creative_slot(payload.data(), payload.size());

    ASSERT_TRUE(update.has_value());
    EXPECT_EQ(update->slot, 36);
    EXPECT_EQ(update->count, 1);
    EXPECT_EQ(update->item_id, 1052);
}

TEST(ReadCreativeSlot, AnEmptySlotCarriesNoItem) {
    std::vector<std::uint8_t> payload;
    put_short(payload, 44);
    put_varint(payload, 0);

    const auto update = terila::protocol::read_creative_slot(payload.data(), payload.size());

    ASSERT_TRUE(update.has_value());
    EXPECT_EQ(update->slot, 44);
    EXPECT_EQ(update->count, 0);
    EXPECT_EQ(update->item_id, 0);
}

TEST(ReadCreativeSlot, RejectsATruncatedPacket) {
    std::vector<std::uint8_t> payload;
    put_short(payload, 36);

    EXPECT_FALSE(terila::protocol::read_creative_slot(payload.data(), payload.size()).has_value());
}

// use_item_on: hand, then the hit result (position, face, cursor, inside-block flag), then
// the sequence. The face and the position drive the placement, so they are what has to
// survive the cursor fields.
TEST(ReadUseItemOn, ReadsPositionFaceAndSequence) {
    std::vector<std::uint8_t> payload;
    put_varint(payload, 0);                                     // main hand
    put_int64(payload, terila::protocol::pack_block_pos(264, 65, 264));
    put_varint(payload, 1);                                     // top face
    for (int i = 0; i < 3; ++i) {
        payload.insert(payload.end(), { 0x00, 0x00, 0x00, 0x00 });   // cursor at the corner
    }
    payload.push_back(0x01);                                    // inside the block
    put_varint(payload, 42);                                    // sequence

    const auto use = terila::protocol::read_use_item_on(payload.data(), payload.size());

    ASSERT_TRUE(use.has_value());
    EXPECT_EQ(use->pos.x, 264);
    EXPECT_EQ(use->pos.y, 65);
    EXPECT_EQ(use->pos.z, 264);
    EXPECT_EQ(use->face, 1);
    EXPECT_EQ(use->sequence, 42);
}

TEST(ReadUseItemOn, AMissingSequenceStillLeavesAPlacement) {
    std::vector<std::uint8_t> payload;
    put_varint(payload, 0);
    put_int64(payload, terila::protocol::pack_block_pos(-17, 70, 3));
    put_varint(payload, 4);
    payload.insert(payload.end(), 13, 0x00);   // cursor and inside flag, no sequence

    const auto use = terila::protocol::read_use_item_on(payload.data(), payload.size());

    ASSERT_TRUE(use.has_value());
    EXPECT_EQ(use->pos.x, -17);
    EXPECT_EQ(use->pos.z, 3);
    EXPECT_EQ(use->face, 4);
    EXPECT_EQ(use->sequence, 0);
}

static void put_float_be(std::vector<std::uint8_t>& out, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    for (int i = 3; i >= 0; --i) {
        out.push_back(static_cast<std::uint8_t>((bits >> (i * 8)) & 0xFF));
    }
}

// use_item: a use in the air carries its own sequence number, and the two angles follow it.
// Reading one field late leaves the sequence wrong and the reach in the wrong direction.
TEST(ReadUseItem, ReadsHandSequenceAndTheTwoAngles) {
    std::vector<std::uint8_t> payload;
    put_varint(payload, 1);                     // off hand
    put_varint(payload, 77);                    // sequence
    put_float_be(payload, 90.5f);               // yaw
    put_float_be(payload, -12.25f);             // pitch

    const auto use = terila::protocol::read_use_item(payload.data(), payload.size());

    ASSERT_TRUE(use.has_value());
    EXPECT_EQ(use->hand, 1);
    EXPECT_EQ(use->sequence, 77);
    EXPECT_EQ(use->yaw, 90.5f);
    EXPECT_EQ(use->pitch, -12.25f);
}

TEST(ReadUseItem, RejectsAPacketThatEndsInsideTheAngles) {
    std::vector<std::uint8_t> payload;
    put_varint(payload, 0);
    put_varint(payload, 5);
    put_float_be(payload, 1.0f);
    payload.insert(payload.end(), { 0x00, 0x00 });   // the pitch never arrives

    EXPECT_FALSE(terila::protocol::read_use_item(payload.data(), payload.size()).has_value());
}

// player_command: an action on the sender's own entity. A packet with no action byte must not
// be read as a shift press.
TEST(ReadPlayerCommand, ReadsTheActionAfterTheEntity) {
    std::vector<std::uint8_t> payload;
    put_varint(payload, 12);
    put_varint(payload, 2);

    const auto action = terila::protocol::read_player_command(payload);

    ASSERT_TRUE(action.has_value());
    EXPECT_EQ(*action, 2);
}

TEST(ReadPlayerCommand, RejectsAPacketWithoutAnAction) {
    std::vector<std::uint8_t> payload;
    put_varint(payload, 12);

    EXPECT_FALSE(terila::protocol::read_player_command(payload).has_value());
}

TEST(ReadCreativeSlot, RejectsACountWithoutAnItem) {
    std::vector<std::uint8_t> payload;
    put_short(payload, 36);
    put_varint(payload, 1);

    EXPECT_FALSE(terila::protocol::read_creative_slot(payload.data(), payload.size()).has_value());
}

TEST(ReadCreativeSlot, NegativeCountStillReadsAsEmpty) {
    std::vector<std::uint8_t> payload;
    put_short(payload, 10);
    put_varint(payload, static_cast<std::uint32_t>(-1));

    const auto update = terila::protocol::read_creative_slot(payload.data(), payload.size());
    ASSERT_TRUE(update.has_value());
    EXPECT_EQ(update->slot, 10);
    EXPECT_EQ(update->count, 0);
}

TEST(ReadUseItemOn, ReadsTheCursorPosition) {
    std::vector<std::uint8_t> payload;
    put_varint(payload, 1);
    put_int64(payload, terila::protocol::pack_block_pos(1, 64, -1));
    put_varint(payload, 3);
    put_float_be(payload, 0.25f);
    put_float_be(payload, 0.5f);
    put_float_be(payload, 0.75f);
    payload.push_back(0x00);
    put_varint(payload, 9);

    const auto use = terila::protocol::read_use_item_on(payload.data(), payload.size());
    ASSERT_TRUE(use.has_value());
    EXPECT_EQ(use->pos.x, 1);
    EXPECT_EQ(use->pos.y, 64);
    EXPECT_EQ(use->pos.z, -1);
    EXPECT_EQ(use->face, 3);
    EXPECT_FLOAT_EQ(use->cursor_x, 0.25f);
    EXPECT_FLOAT_EQ(use->cursor_y, 0.5f);
    EXPECT_FLOAT_EQ(use->cursor_z, 0.75f);
    EXPECT_EQ(use->sequence, 9);
}

TEST(ReadUseItemOn, RejectsATruncatedPacket) {
    std::vector<std::uint8_t> payload;
    put_varint(payload, 0);
    put_int64(payload, terila::protocol::pack_block_pos(1, 2, 3));

    EXPECT_FALSE(terila::protocol::read_use_item_on(payload.data(), payload.size()).has_value());
    EXPECT_FALSE(terila::protocol::read_use_item_on(nullptr, 0).has_value());
}

TEST(ReadUseItem, RejectsAPacketWithoutASequence) {
    std::vector<std::uint8_t> payload;
    put_varint(payload, 0);

    EXPECT_FALSE(terila::protocol::read_use_item(payload.data(), payload.size()).has_value());
}
