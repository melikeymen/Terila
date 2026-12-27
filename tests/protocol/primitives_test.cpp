#include <gtest/gtest.h>
#include "protocol/primitives.hpp"

TEST(Primitives, Uint16Roundtrip) {

	std::vector<std::uint8_t> buffer;

	terila::protocol::write_uint16(buffer, 25565);
	auto result = terila::protocol::read_uint16(buffer.data(), buffer.size());
	ASSERT_TRUE(result.has_value());
	EXPECT_EQ(result.value(), 25565);
	EXPECT_EQ(buffer.size(), 2);

}

TEST(Primitives, Int64Roundtrip) {
	std::vector<std::uint8_t> buffer;

	terila::protocol::write_int64(buffer, 100'000);
	auto result = terila::protocol::read_int64(buffer.data(), buffer.size());
	ASSERT_TRUE(result.has_value());
	EXPECT_EQ(result.value(), 100'000);
	EXPECT_EQ(buffer.size(), 8);
}

TEST(Primitives, NegativeInt64) {
	std::vector<std::uint8_t> buffer;
	terila::protocol::write_int64(buffer, -1);
	auto result = terila::protocol::read_int64(buffer.data(), buffer.size());
	ASSERT_TRUE(result.has_value());
	EXPECT_EQ(result.value(), -1);
	EXPECT_EQ(buffer.size(), 8);
}

TEST(Primitives, RejectsShortInput) {
	EXPECT_FALSE(terila::protocol::read_uint16(nullptr, 0).has_value());

	std::uint8_t data1[] = { 0x01 };
	EXPECT_FALSE(terila::protocol::read_uint16(data1, 1).has_value());

	std::uint8_t data2[7] = {};
	EXPECT_FALSE(terila::protocol::read_int64(data2, 7).has_value());
}

TEST(Primitives, Uint16IsBigEndian) {
	std::vector<std::uint8_t> buffer;
	terila::protocol::write_uint16(buffer, 25565);
	ASSERT_EQ(buffer.size(), 2u);
	EXPECT_EQ(buffer[0], 0x63);
	EXPECT_EQ(buffer[1], 0xDD);
	EXPECT_EQ(terila::protocol::read_uint16(buffer.data(), buffer.size()).value(), 25565);
}

TEST(Primitives, Int16IsBigEndianAndKeepsSign) {
	std::vector<std::uint8_t> buffer;
	terila::protocol::write_int16(buffer, -2);
	ASSERT_EQ(buffer.size(), 2u);
	EXPECT_EQ(buffer[0], 0xFF);
	EXPECT_EQ(buffer[1], 0xFE);

	buffer.clear();
	terila::protocol::write_int16(buffer, 0x1234);
	EXPECT_EQ(buffer[0], 0x12);
	EXPECT_EQ(buffer[1], 0x34);
}

TEST(Primitives, Int32IsBigEndian) {
	std::vector<std::uint8_t> buffer;
	terila::protocol::write_int32(buffer, 0x01020304);
	EXPECT_EQ(buffer, (std::vector<std::uint8_t>{ 0x01, 0x02, 0x03, 0x04 }));

	buffer.clear();
	terila::protocol::write_int32(buffer, -1);
	EXPECT_EQ(buffer, (std::vector<std::uint8_t>{ 0xFF, 0xFF, 0xFF, 0xFF }));
}

TEST(Primitives, FloatIsBigEndianAndRoundTrips) {
	std::vector<std::uint8_t> buffer;
	terila::protocol::write_float(buffer, 1.0f);
	ASSERT_EQ(buffer.size(), 4u);
	EXPECT_EQ(buffer[0], 0x3F);
	EXPECT_EQ(buffer[1], 0x80);
	EXPECT_EQ(buffer[2], 0x00);
	EXPECT_EQ(buffer[3], 0x00);

	const float values[] = { 0.0f, -2.5f, 90.5f, 1.0e-7f };
	for (const float value : values) {
		buffer.clear();
		terila::protocol::write_float(buffer, value);
		const auto read = terila::protocol::read_float(buffer.data(), buffer.size());
		ASSERT_TRUE(read.has_value());
		EXPECT_EQ(*read, value);
	}
}

TEST(Primitives, ReadFloatHonoursOffset) {
	const std::uint8_t data[] = { 0xFF, 0x3F, 0x80, 0x00, 0x00 };
	const auto value = terila::protocol::read_float(data, sizeof(data), 1);
	ASSERT_TRUE(value.has_value());
	EXPECT_FLOAT_EQ(*value, 1.0f);

	EXPECT_FALSE(terila::protocol::read_float(data, sizeof(data), 2).has_value());
	EXPECT_FALSE(terila::protocol::read_float(data, sizeof(data), 9).has_value());
	EXPECT_FALSE(terila::protocol::read_float(nullptr, 0).has_value());
}

TEST(Primitives, DoubleIsBigEndianAndRoundTrips) {
	std::vector<std::uint8_t> buffer;
	terila::protocol::write_double(buffer, 1.0);
	ASSERT_EQ(buffer.size(), 8u);
	EXPECT_EQ(buffer[0], 0x3F);
	EXPECT_EQ(buffer[1], 0xF0);

	const double values[] = { 0.0, -2.5, 123456.789, -0.0001 };
	for (const double value : values) {
		buffer.clear();
		terila::protocol::write_double(buffer, value);
		const auto read = terila::protocol::read_double(buffer.data(), buffer.size());
		ASSERT_TRUE(read.has_value());
		EXPECT_EQ(*read, value);
	}
}

TEST(Primitives, ReadDoubleHonoursOffset) {
	const std::uint8_t data[] = { 0xFF, 0x3F, 0xF0, 0, 0, 0, 0, 0, 0 };
	const auto value = terila::protocol::read_double(data, sizeof(data), 1);
	ASSERT_TRUE(value.has_value());
	EXPECT_DOUBLE_EQ(*value, 1.0);

	EXPECT_FALSE(terila::protocol::read_double(data, sizeof(data), 2).has_value());
	EXPECT_FALSE(terila::protocol::read_double(data, sizeof(data), 10).has_value());
	EXPECT_FALSE(terila::protocol::read_double(nullptr, 0).has_value());
}
