#include <gtest/gtest.h>
#include "protocol/packet.hpp"

TEST(PacketTest, WritesSimple) {
    std::vector<std::uint8_t> payload = { 0x01, 0x02 };
    std::vector<std::uint8_t> buffer;
    EXPECT_TRUE(terila::protocol::write_packet(buffer, 0x00, payload));
    EXPECT_EQ(buffer.size(), 4);
    EXPECT_EQ(buffer[0], 0x03);
    EXPECT_EQ(buffer[1], 0x00);
    EXPECT_EQ(buffer[2], 0x01);
    EXPECT_EQ(buffer[3], 0x02);
}

TEST(PacketTest, RejectsInvalidInputWrite) {
    std::vector<std::uint8_t> payload = { 0x01, 0x02 };
    std::vector<std::uint8_t> buffer;
    EXPECT_FALSE(terila::protocol::write_packet(buffer, -1, payload));
}

TEST(PacketTest, RoundTrip) {
    std::vector<std::uint8_t> payload = { 0xAA, 0xBB, 0xCC };
    std::vector<std::uint8_t> buffer;

    EXPECT_TRUE(terila::protocol::write_packet(buffer, 0x05, payload));

    auto result = terila::protocol::read_packet(buffer.data(), buffer.size());
    ASSERT_TRUE(result.has_value());

    EXPECT_EQ(result->id, 0x05);
    EXPECT_EQ(result->payload, payload);
    EXPECT_EQ(result->consumed, buffer.size());
}

TEST(PacketTest, ReadsPrefix) {
    std::vector<std::uint8_t> buffer;

    EXPECT_TRUE(terila::protocol::write_packet(buffer, 0x01, { 'x' }));
    EXPECT_TRUE(terila::protocol::write_packet(buffer, 0x02, { 'y' }));

    auto r1 = terila::protocol::read_packet(buffer.data(), buffer.size());
    ASSERT_TRUE(r1.has_value());
    EXPECT_EQ(r1->id, 0x01);
    EXPECT_EQ(r1->payload, std::vector<std::uint8_t>{ 'x' });

    auto r2 = terila::protocol::read_packet(buffer.data() + r1->consumed, buffer.size() - r1->consumed);
    ASSERT_TRUE(r2.has_value());
    EXPECT_EQ(r2->id, 0x02);
    EXPECT_EQ(r2->payload, std::vector<std::uint8_t>{ 'y' });
}

TEST(PacketTest, MultiBytePacketIdRoundTrips) {
    std::vector<std::uint8_t> buffer;
    ASSERT_TRUE(terila::protocol::write_packet(buffer, 300, { 'x' }));
    EXPECT_EQ(buffer, (std::vector<std::uint8_t>{ 0x03, 0xAC, 0x02, 'x' }));

    const auto result = terila::protocol::read_packet(buffer.data(), buffer.size());
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->id, 300);
    EXPECT_EQ(result->payload, (std::vector<std::uint8_t>{ 'x' }));
    EXPECT_EQ(result->consumed, buffer.size());
}

TEST(PacketTest, EmptyPayloadRoundTrips) {
    std::vector<std::uint8_t> buffer;
    ASSERT_TRUE(terila::protocol::write_packet(buffer, 0, {}));
    EXPECT_EQ(buffer, (std::vector<std::uint8_t>{ 0x01, 0x00 }));

    const auto result = terila::protocol::read_packet(buffer.data(), buffer.size());
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->id, 0);
    EXPECT_TRUE(result->payload.empty());
    EXPECT_EQ(result->consumed, 2u);
}

TEST(PacketTest, RejectsOversizedPackets) {
    std::vector<std::uint8_t> buffer;
    const std::vector<std::uint8_t> too_big(2 * 1024 * 1024, 0);
    EXPECT_FALSE(terila::protocol::write_packet(buffer, 0, too_big));
    EXPECT_TRUE(buffer.empty());

    // A frame that claims more than the 2 MB limit is refused before it is read.
    std::vector<std::uint8_t> length;
    terila::protocol::write_varint(length, 2 * 1024 * 1024 + 1);
    const auto result = terila::protocol::read_packet(length.data(), length.size());
    EXPECT_FALSE(result.has_value());
}

TEST(PacketTest, RejectsMalformedFrames) {
    EXPECT_FALSE(terila::protocol::read_packet(nullptr, 0).has_value());

    // The length says three bytes but only two follow.
    const std::uint8_t truncated[] = { 0x03, 0x00, 0x01 };
    EXPECT_FALSE(terila::protocol::read_packet(truncated, sizeof(truncated)).has_value());

    // A negative length is not a frame.
    const std::uint8_t negative_length[] = { 0xFF, 0xFF, 0xFF, 0xFF, 0x0F, 0x00 };
    EXPECT_FALSE(terila::protocol::read_packet(negative_length, sizeof(negative_length)).has_value());

    // A packet whose whole length is the id varint reads as a negative id.
    const std::uint8_t negative_id[] = { 0x05, 0xFF, 0xFF, 0xFF, 0xFF, 0x0F };
    EXPECT_FALSE(terila::protocol::read_packet(negative_id, sizeof(negative_id)).has_value());

    // The id varint runs off the end of the declared packet length.
    const std::uint8_t id_overflow[] = { 0x01, 0x80 };
    EXPECT_FALSE(terila::protocol::read_packet(id_overflow, sizeof(id_overflow)).has_value());
}