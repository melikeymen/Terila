#pragma once

#include "log/logger.hpp"
#include <vector>
#include "protocol/varint.hpp"
#include "protocol/string.hpp"
#include "protocol/packet.hpp"
#include "protocol/packet_ids.hpp"
#include "protocol/primitives.hpp"
#include "data/json_dom.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <cstddef>

namespace terila::protocol {

    struct StatusResponse {
        std::string      version_name;      // "26.3"
        std::int32_t version_protocol;      // 779 in 26.4.1
        std::int32_t      players_max;      // 20
        std::int32_t   players_online;      // 0
        std::string       description;      // "Terila Server"
        std::string           favicon;      // "data:image/png;base64,..." or ""
    };

    inline void write_status_request(std::vector<std::uint8_t>& output) {
        write_packet(output, packet_ids().status_request, {});
    }

    inline bool read_status_request(const std::uint8_t* data, std::size_t length) {
        auto result = read_packet(data, length);

        if (!result.has_value()) {
            return false;
        }

        if (result->id != packet_ids().status_request) {
            LOG_WARN(Protocol, "read_status_request: unexpected packet id=0x{:02X} (expected 0x{:02X})", result->id, packet_ids().status_request);
            return false;
        }

        if (!result->payload.empty()) {
            LOG_WARN(Protocol, "read_status_request: expected empty payload, got {} bytes", result->payload.size());
            return false;
        }

        return true;
    }

    // Payload-level readers for the dispatcher's already-framed bodies; the read_*
    // variants above take a whole packet off the wire instead.
    inline bool read_status_request_payload(const std::uint8_t* data, std::size_t length) {
        (void)data;
        if (length != 0) {
            LOG_WARN(Protocol, "read_status_request_payload: expected empty payload, got {} bytes", length);
            return false;
        }
        return true;
    }

    inline std::optional<std::int64_t> read_ping_payload(const std::uint8_t* data, std::size_t length) {
        auto value = read_int64(data, length);
        if (!value.has_value()) {
            LOG_WARN(Protocol, "read_ping_payload: failed to read int64 (payload={} bytes)", length);
            return std::nullopt;
        }
        LOG_TRACE(Protocol, "read_ping_payload: value={}", *value);
        return value;
    }

    inline void write_ping(std::vector<std::uint8_t>& output, std::int64_t value) {
        std::vector<std::uint8_t> payload;

        write_int64(payload, value);
        write_packet(output, packet_ids().ping, payload);

        LOG_TRACE(Protocol, "write_ping: value={}", value);
    }

    inline std::optional<std::int64_t> read_ping(const std::uint8_t* data, std::size_t length) {
        auto result = read_packet(data, length);

        if (!result.has_value()) {
            return std::nullopt;
        }

        if (result->id != packet_ids().ping) {
            LOG_WARN(Protocol, "read_ping: unexpected packet id=0x{:02X} (expected 0x{:02X})", result->id, packet_ids().ping);
            return std::nullopt;
        }

        auto value = read_int64(result->payload.data(), result->payload.size());
        if (!value.has_value()) {
            LOG_WARN(Protocol, "read_ping: failed to read int64 (payload={} bytes)", result->payload.size());
            return std::nullopt;
        }

        LOG_TRACE(Protocol, "read_ping: value={}", *value);
        return value;
    }

    inline void write_pong(std::vector<std::uint8_t>& output, std::int64_t value) {
        std::vector<std::uint8_t> payload;

        write_int64(payload, value);
        write_packet(output, packet_ids().status_pong, payload);

        LOG_TRACE(Protocol, "write_pong: value={}", value);
    }

    inline std::optional<std::int64_t> read_pong(const std::uint8_t* data, std::size_t length) {
        auto result = read_packet(data, length);

        if (!result.has_value()) {
            return std::nullopt;
        }

        // The reply carries its own id; ping and pong happen to share 0x01 today, which is
        // exactly why the check has to name the direction it expects.
        if (result->id != packet_ids().status_pong) {
            LOG_WARN(Protocol, "read_pong: unexpected packet id=0x{:02X} (expected 0x{:02X})", result->id, packet_ids().status_pong);
            return std::nullopt;
        }

        auto value = read_int64(result->payload.data(), result->payload.size());
        if (!value.has_value()) {
            LOG_WARN(Protocol, "read_pong: failed to read int64 (payload={} bytes)", result->payload.size());
            return std::nullopt;
        }

        return value;
    }

    inline bool write_status_response(std::vector<std::uint8_t>& output, const StatusResponse& response) {
        std::string json_str;
        json_str.reserve(256);
        json_str += "{\"version\":{\"name\":";
        json_str += data::json::quote(response.version_name);
        json_str += ",\"protocol\":";
        json_str += std::to_string(response.version_protocol);
        json_str += "},\"players\":{\"max\":";
        json_str += std::to_string(response.players_max);
        json_str += ",\"online\":";
        json_str += std::to_string(response.players_online);
        json_str += "},\"description\":{\"text\":";
        json_str += data::json::quote(response.description);
        json_str += "}";
        if (!response.favicon.empty()) {
            json_str += ",\"favicon\":";
            json_str += data::json::quote(response.favicon);
        }
        json_str += "}";

        std::vector<std::uint8_t> payload;
        if (!write_string(payload, json_str)) {
            LOG_WARN(Protocol, "write_status_response: failed to write json string ({} bytes)", json_str.size());
            return false;
        }

        if (!write_packet(output, packet_ids().status_response, payload)) {
            LOG_WARN(Protocol, "write_status_response: failed to write packet");
            return false;
        }

        LOG_DEBUG(Protocol, "write_status_response: {} players online, json={} bytes",
            response.players_online, json_str.size());
        return true;
    }

    inline std::optional<StatusResponse> read_status_response(const std::uint8_t* data, std::size_t length) {

        auto packet = read_packet(data, length);

        if (!packet.has_value()) {
            return std::nullopt;
        }

        if (packet->id != packet_ids().status_response) {
            LOG_WARN(Protocol, "read_status_response: unexpected packet id=0x{:02X} (expected 0x{:02X})", packet->id, packet_ids().status_response);
            return std::nullopt;
        }

        auto json_result = read_string(packet->payload.data(), packet->payload.size());
        if (!json_result.has_value()) {
            LOG_WARN(Protocol, "read_status_response: failed to read json string (payload={} bytes)",
                packet->payload.size());
            return std::nullopt;
        }

        data::json::Document document;
        if (std::string error; !document.load_text(json_result->value, error)) {
            LOG_WARN(Protocol, "read_status_response: json parse failed: {}", error);
            return std::nullopt;
        }
        const data::json::Value root{ document.root(), true };
        if (!root.is_object() || !root.contains("version") || !root.contains("players") ||
            !root.contains("description")) {
            LOG_WARN(Protocol, "read_status_response: json is missing a required object");
            return std::nullopt;
        }

        StatusResponse response;
        response.version_name = root.at("version").at("name").text();
        response.version_protocol =
            static_cast<std::int32_t>(root.at("version").at("protocol").integer());
        response.players_max =
            static_cast<std::int32_t>(root.at("players").at("max").integer());
        response.players_online =
            static_cast<std::int32_t>(root.at("players").at("online").integer());
        response.description = root.at("description").at("text").text();
        response.favicon = root.at("favicon").text();
        return response;
    }
}