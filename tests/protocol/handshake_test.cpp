#include <gtest/gtest.h>
#include "protocol/handshake.hpp"

TEST(HandshakeTest, WriteAndRead) {

	std::vector<std::uint8_t> buffer;

	EXPECT_TRUE(terila::protocol::write_handshake(buffer, 777, "192.168.1.100", 25565, 2));
	auto result = terila::protocol::read_handshake(buffer.data(), buffer.size());
	ASSERT_TRUE(result.has_value());
	EXPECT_EQ(result->protocol, 777);
	EXPECT_EQ(result->address, "192.168.1.100");
	EXPECT_EQ(result->port, 25565);
	EXPECT_EQ(result->next_state, 2);

}

TEST(HandshakeTest, ParsesAnAlreadyFramedPayload) {

	std::vector<std::uint8_t> buffer;
	ASSERT_TRUE(terila::protocol::write_handshake(buffer, 778, "localhost", 25565, 1));
	auto packet = terila::protocol::read_packet(buffer.data(), buffer.size());
	ASSERT_TRUE(packet.has_value());

	auto result = terila::protocol::parse_handshake_payload(
		packet->payload.data(), packet->payload.size());
	ASSERT_TRUE(result.has_value());
	EXPECT_EQ(result->protocol, 778);
	EXPECT_EQ(result->address, "localhost");
	EXPECT_EQ(result->port, 25565);
	EXPECT_EQ(result->next_state, 1);

	EXPECT_FALSE(terila::protocol::parse_handshake_payload(nullptr, 0).has_value());
}

TEST(HandshakeTest, RejectsWrongId) {

	std::vector<std::uint8_t> buffer;
	std::vector<std::uint8_t> payload = { 0x01, 0x02 };
	terila::protocol::write_packet(buffer, 0x01, payload); // its not handshake

	auto result = terila::protocol::read_handshake(buffer.data(), buffer.size());
	EXPECT_FALSE(result.has_value());

	EXPECT_FALSE(terila::protocol::read_handshake(nullptr, 0).has_value());

	std::uint8_t data[] = { 0x05, 0x00, 0x01 };
	EXPECT_FALSE(terila::protocol::read_handshake(data, 3).has_value());
}

TEST(HandshakeTest, RoundTripsPortExtremes) {
	const std::uint16_t ports[] = { 0, 1, 25565, 65535 };
	for (const auto port : ports) {
		std::vector<std::uint8_t> buffer;
		ASSERT_TRUE(terila::protocol::write_handshake(buffer, 779, "play.example.com", port, 2));
		const auto result = terila::protocol::read_handshake(buffer.data(), buffer.size());
		ASSERT_TRUE(result.has_value());
		EXPECT_EQ(result->port, port);
		EXPECT_EQ(result->protocol, 779);
		EXPECT_EQ(result->address, "play.example.com");
		EXPECT_EQ(result->next_state, 2);
	}
}

TEST(HandshakeTest, ParseRejectsMissingPortAndNextState) {
	std::vector<std::uint8_t> payload;
	terila::protocol::write_varint(payload, 779);
	terila::protocol::write_string(payload, "localhost");
	EXPECT_FALSE(terila::protocol::parse_handshake_payload(payload.data(), payload.size()).has_value());

	payload.push_back(0x63);
	payload.push_back(0xDD);
	EXPECT_FALSE(terila::protocol::parse_handshake_payload(payload.data(), payload.size()).has_value());

	terila::protocol::write_varint(payload, 1);
	const auto parsed = terila::protocol::parse_handshake_payload(payload.data(), payload.size());
	ASSERT_TRUE(parsed.has_value());
	EXPECT_EQ(parsed->port, 25565);
	EXPECT_EQ(parsed->next_state, 1);
}

TEST(HandshakeTest, ParseRejectsBadAddressAndProtocol) {
	const std::uint8_t bad_address[] = { 0x00, 0x05, 'a', 'b' };
	EXPECT_FALSE(terila::protocol::parse_handshake_payload(bad_address, sizeof(bad_address)).has_value());

	const std::uint8_t no_protocol[] = { 0x80 };
	EXPECT_FALSE(terila::protocol::parse_handshake_payload(no_protocol, sizeof(no_protocol)).has_value());
}
