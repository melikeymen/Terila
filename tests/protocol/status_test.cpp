#include <gtest/gtest.h>
#include "protocol/status.hpp"

TEST(StatusTest, SmokeTest) {
    std::vector<std::uint8_t> buffer;
    terila::protocol::write_status_request(buffer);
    EXPECT_TRUE(terila::protocol::read_status_request(buffer.data(), buffer.size()));
}

TEST(StatusTest, PingRoundTrip) {
    std::vector<std::uint8_t> buffer;
    terila::protocol::write_ping(buffer, 1234567890);
    auto result = terila::protocol::read_ping(buffer.data(), buffer.size());
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result.value(), 1234567890);
}

TEST(StatusTest, PayloadReadersTakeTheFramedBody) {
    std::vector<std::uint8_t> buffer;
    terila::protocol::write_status_request(buffer);
    auto packet = terila::protocol::read_packet(buffer.data(), buffer.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_TRUE(terila::protocol::read_status_request_payload(
        packet->payload.data(), packet->payload.size()));

    buffer.clear();
    terila::protocol::write_ping(buffer, -42);
    packet = terila::protocol::read_packet(buffer.data(), buffer.size());
    ASSERT_TRUE(packet.has_value());
    auto ping = terila::protocol::read_ping_payload(
        packet->payload.data(), packet->payload.size());
    ASSERT_TRUE(ping.has_value());
    EXPECT_EQ(ping.value(), -42);
}

TEST(StatusTest, PingRejectsWrongId) {
    std::vector<std::uint8_t> buffer;
    std::vector<std::uint8_t> payload = { 0x01, 0x02 };
    terila::protocol::write_packet(buffer, 0x00, payload);   // yanlış ID (Status, Ping değil)

    EXPECT_FALSE(terila::protocol::read_ping(buffer.data(), buffer.size()).has_value());
}

TEST(StatusTest, PongRoundTrip) {

    std::vector<std::uint8_t> buffer;

    terila::protocol::write_pong(buffer, -1);
    auto result = terila::protocol::read_pong(buffer.data(), buffer.size());

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result.value(), -1);
}

TEST(StatusTest, PongRejectsWrongId) {

    std::vector<std::uint8_t> buffer;

    std::vector<std::uint8_t> payload = { 0x01, 0x02 };
    terila::protocol::write_packet(buffer, 0x00, payload);

    EXPECT_FALSE(terila::protocol::read_pong(buffer.data(), buffer.size()).has_value());
}

TEST(StatusTest, StatusResponseRoundTrip) {

    terila::protocol::StatusResponse response;
    response.version_name = "26.3";
    response.version_protocol = 777;
    response.players_max = 20;
    response.players_online = 0;
    response.description = "Terila Server";
    response.favicon = "data:image/png;base64,ABC";

    std::vector<std::uint8_t> buffer;

    EXPECT_TRUE(terila::protocol::write_status_response(buffer, response));
    auto result = terila::protocol::read_status_response(buffer.data(), buffer.size());

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->version_name, "26.3");
    EXPECT_EQ(result->version_protocol, 777);
    EXPECT_EQ(result->players_max, 20);
    EXPECT_EQ(result->players_online, 0);
    EXPECT_EQ(result->description, "Terila Server");
    EXPECT_EQ(result->favicon, "data:image/png;base64,ABC");
}

TEST(StatusTest, StatusRequestRejectsWrongIdAndData) {
    std::vector<std::uint8_t> buffer;
    terila::protocol::write_packet(buffer, 0x01, {});
    EXPECT_FALSE(terila::protocol::read_status_request(buffer.data(), buffer.size()));

    buffer.clear();
    terila::protocol::write_packet(buffer, terila::protocol::packet_ids().status_request, { 0x01 });
    EXPECT_FALSE(terila::protocol::read_status_request(buffer.data(), buffer.size()));
}

TEST(StatusTest, PayloadReadersRejectWrongShapes) {
    EXPECT_TRUE(terila::protocol::read_status_request_payload(nullptr, 0));
    EXPECT_FALSE(terila::protocol::read_status_request_payload(nullptr, 2));
    EXPECT_FALSE(terila::protocol::read_ping_payload(nullptr, 0).has_value());
    EXPECT_FALSE(terila::protocol::read_ping_payload(nullptr, 7).has_value());

    const std::uint8_t ping_short[] = { 0x00, 0x00, 0x00, 0x01 };
    EXPECT_FALSE(terila::protocol::read_ping_payload(ping_short, sizeof(ping_short)).has_value());
}

TEST(StatusTest, PingAndPongRejectShortPayloads) {
    std::vector<std::uint8_t> buffer;
    terila::protocol::write_packet(buffer, terila::protocol::packet_ids().ping, { 0x01, 0x02, 0x03 });
    EXPECT_FALSE(terila::protocol::read_ping(buffer.data(), buffer.size()).has_value());

    buffer.clear();
    terila::protocol::write_packet(buffer, terila::protocol::packet_ids().status_pong, { 0x01 });
    EXPECT_FALSE(terila::protocol::read_pong(buffer.data(), buffer.size()).has_value());
}

TEST(StatusTest, StatusResponseWithoutFaviconRoundTrips) {
    terila::protocol::StatusResponse response;
    response.version_name = "26.4.1";
    response.version_protocol = 779;
    response.players_max = 10;
    response.players_online = 3;
    response.description = "Hello";

    std::vector<std::uint8_t> buffer;
    ASSERT_TRUE(terila::protocol::write_status_response(buffer, response));
    const auto result = terila::protocol::read_status_response(buffer.data(), buffer.size());
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->version_name, "26.4.1");
    EXPECT_EQ(result->version_protocol, 779);
    EXPECT_EQ(result->players_max, 10);
    EXPECT_EQ(result->players_online, 3);
    EXPECT_EQ(result->description, "Hello");
    EXPECT_TRUE(result->favicon.empty());
}

TEST(StatusTest, StatusResponseEscapesItsStrings) {
    terila::protocol::StatusResponse response;
    response.description = "Say \"hi\"";

    std::vector<std::uint8_t> buffer;
    ASSERT_TRUE(terila::protocol::write_status_response(buffer, response));
    const auto result = terila::protocol::read_status_response(buffer.data(), buffer.size());
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->description, "Say \"hi\"");
}

namespace {
    std::vector<std::uint8_t> status_response_with_json(const std::string& json) {
        std::vector<std::uint8_t> payload;
        terila::protocol::write_string(payload, json);
        std::vector<std::uint8_t> out;
        terila::protocol::write_packet(out, terila::protocol::packet_ids().status_response, payload);
        return out;
    }
}

TEST(StatusTest, StatusResponseRejectsBadJson) {
    for (const std::string& json : { std::string("not json"), std::string("{}"),
             std::string("{\"version\":{},\"players\":{}}") }) {
        const auto frame = status_response_with_json(json);
        EXPECT_FALSE(
            terila::protocol::read_status_response(frame.data(), frame.size()).has_value())
            << json;
    }
}

TEST(StatusTest, StatusResponseRejectsWrongPacketId) {
    std::vector<std::uint8_t> payload;
    terila::protocol::write_string(payload, "{}");
    std::vector<std::uint8_t> buffer;
    terila::protocol::write_packet(buffer, terila::protocol::packet_ids().status_response + 1, payload);
    EXPECT_FALSE(
        terila::protocol::read_status_response(buffer.data(), buffer.size()).has_value());
}