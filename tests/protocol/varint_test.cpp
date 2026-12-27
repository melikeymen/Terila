#include <gtest/gtest.h>
#include "protocol/varint.hpp"

TEST(VarIntTest, Roundtrip) {
    const std::int32_t values[] = { 0, 1, 127, 128, 300, -1, INT32_MAX, INT32_MIN };

    for (std::int32_t value : values) {
        std::vector<std::uint8_t> buffer;
        terila::protocol::write_varint(buffer, value);
        auto result = terila::protocol::read_varint(buffer.data(), buffer.size());

        ASSERT_TRUE(result.has_value()) << "value: " << value;
        EXPECT_EQ(result->value, value);
        EXPECT_EQ(result->consumed, buffer.size());
    }
}

TEST(VarIntTest, EncodesKnownValues) {
    std::vector<std::uint8_t> buffer;
    terila::protocol::write_varint(buffer, 300);
    EXPECT_EQ(buffer.size(), 2);
    EXPECT_EQ(buffer[0], 0xAC);
    EXPECT_EQ(buffer[1], 0x02);
}

TEST(VarIntTest, RejectsInvalidInput) {
    EXPECT_FALSE(terila::protocol::read_varint(nullptr, 0).has_value());

    std::uint8_t data1[] = { 0x01 };
    EXPECT_FALSE(terila::protocol::read_varint(data1, 0).has_value());

    std::uint8_t data2[] = { 0x80 };
    EXPECT_FALSE(terila::protocol::read_varint(data2, 1).has_value());

    std::uint8_t data3[] = { 0x80, 0x80, 0x80, 0x80, 0x80, 0x01 };
    EXPECT_FALSE(terila::protocol::read_varint(data3, 6).has_value());
}

TEST(VarIntTest, StopsAtFirstVarInt) {

    std::uint8_t data[] = { 0x05, 0xFF, 0xFF };
    auto result = terila::protocol::read_varint(data, 3);

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->value, 5);
    EXPECT_EQ(result->consumed, 1);

}

TEST(VarIntTest, EncodesNegativeAsFiveBytes) {
    std::vector<std::uint8_t> buffer;
    terila::protocol::write_varint(buffer, -1);
    EXPECT_EQ(buffer.size(), 5);
    EXPECT_EQ(buffer[0], 0xFF);
    EXPECT_EQ(buffer[4], 0x0F);
}

TEST(VarIntTest, Size) {
    EXPECT_EQ(terila::protocol::varint_size(INT32_MIN), 5);
    EXPECT_EQ(terila::protocol::varint_size(INT32_MAX), 5);
    EXPECT_EQ(terila::protocol::varint_size(1), 1);
    EXPECT_EQ(terila::protocol::varint_size(127), 1);
    EXPECT_EQ(terila::protocol::varint_size(128), 2);
    EXPECT_EQ(terila::protocol::varint_size(16384), 3);
    EXPECT_EQ(terila::protocol::varint_size(0), 1);
    EXPECT_EQ(terila::protocol::varint_size(300), 2);
    EXPECT_EQ(terila::protocol::varint_size(16383), 2);
    EXPECT_EQ(terila::protocol::varint_size(-1), 5);
}

TEST(VarIntTest, SizeMatchesWriteVarint) {
    const std::int32_t values[] = { 0, 1, 127, 128, 300, 16383, 16384, -1, INT32_MAX, INT32_MIN };

    for (std::int32_t value : values) {
        std::vector<std::uint8_t> buffer;
        terila::protocol::write_varint(buffer, value);
        EXPECT_EQ(terila::protocol::varint_size(value), buffer.size()) << "value: " << value;
    }
}

TEST(VarIntTest, EncodesBoundariesAtEachByteCount) {
    struct Case {
        std::int32_t value;
        std::size_t size;
    };
    const Case cases[] = {
        { 127, 1 }, { 128, 2 },
        { 16383, 2 }, { 16384, 3 },
        { 2097151, 3 }, { 2097152, 4 },
        { 268435455, 4 }, { 268435456, 5 },
    };

    for (const auto& item : cases) {
        std::vector<std::uint8_t> buffer;
        terila::protocol::write_varint(buffer, item.value);
        EXPECT_EQ(buffer.size(), item.size) << "value: " << item.value;
        EXPECT_EQ(terila::protocol::varint_size(item.value), item.size) << "value: " << item.value;

        const auto read = terila::protocol::read_varint(buffer.data(), buffer.size());
        ASSERT_TRUE(read.has_value()) << "value: " << item.value;
        EXPECT_EQ(read->value, item.value);
        EXPECT_EQ(read->consumed, buffer.size());
    }
}

TEST(VarIntTest, Encodes128AsTwoBytes) {
    std::vector<std::uint8_t> buffer;
    terila::protocol::write_varint(buffer, 128);
    EXPECT_EQ(buffer, (std::vector<std::uint8_t>{ 0x80, 0x01 }));

    buffer.clear();
    terila::protocol::write_varint(buffer, 127);
    EXPECT_EQ(buffer, (std::vector<std::uint8_t>{ 0x7F }));
}

TEST(VarIntTest, Int32MinUsesFiveBytes) {
    std::vector<std::uint8_t> buffer;
    terila::protocol::write_varint(buffer, INT32_MIN);
    ASSERT_EQ(buffer.size(), 5u);
    EXPECT_EQ(buffer, (std::vector<std::uint8_t>{ 0x80, 0x80, 0x80, 0x80, 0x08 }));

    const auto read = terila::protocol::read_varint(buffer.data(), buffer.size());
    ASSERT_TRUE(read.has_value());
    EXPECT_EQ(read->value, INT32_MIN);
}

TEST(VarIntTest, RejectsFiveContinuationBytes) {
    const std::uint8_t data[] = { 0x80, 0x80, 0x80, 0x80, 0x80 };
    EXPECT_FALSE(terila::protocol::read_varint(data, sizeof(data)).has_value());
}

TEST(VarIntTest, AppendsToExistingBuffer) {
    std::vector<std::uint8_t> buffer = { 0xAA };
    terila::protocol::write_varint(buffer, 300);
    EXPECT_EQ(buffer, (std::vector<std::uint8_t>{ 0xAA, 0xAC, 0x02 }));
}