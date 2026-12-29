#pragma once

#include "protocol/varint.hpp"
#include "protocol/packet.hpp"
#include "protocol/primitives.hpp"
#include "protocol/packet_ids.hpp"
#include "protocol/player_info.hpp"
#include "protocol/string.hpp"
#include "log/logger.hpp"
#include "version/features.hpp"
#include <vector>
#include <optional>
#include <cstdint>
#include <string>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <utility>

namespace terila::protocol {

	struct LoginStartResult {
		std::string username;

		// The profile the client claims. A premium launcher puts the account's real UUID in
		// the hello packet and an offline one the UUID derived from the name — the same one
		// the server would compute. It is a claim, not a proof: the trust the name already
		// has, nothing more.
		std::array<std::uint8_t, 16> uuid{};
		bool has_uuid = false;
	};

	// 3-16 chars, only a-z, A-Z, 0-9 and '_'
	inline bool is_valid_username(const std::string& name) {
		if (name.size() < 3 || name.size() > 16) {
			return false;
		}
		for (char c : name) {
			// Explicit ranges: std::isalnum would depend on the process locale.
			const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
			const bool digit = (c >= '0' && c <= '9');
			if (!(alpha || digit || c == '_')) {
				return false;
			}
		}
		return true;
	}

	// A complete packet that carries a name the server will not take is a refusal, not a
	// packet still in flight: the caller has to answer it instead of waiting for more bytes,
	// and `rejected` is how it tells the two apart.
	inline std::optional<LoginStartResult> read_login_start(const std::uint8_t* data, std::size_t length,
		bool* rejected = nullptr) {
		if (rejected != nullptr) {
			*rejected = false;
		}

		auto result = read_packet(data, length);
		if (!result.has_value()) {
			LOG_TRACE(Protocol, "read_login_start: incomplete packet ({} bytes)", length);
			return std::nullopt;
		}

		if (result->id != packet_ids().login_start) {
			LOG_WARN(Protocol, "read_login_start: unexpected packet id=0x{:02X} (expected 0x{:02X})", result->id, packet_ids().login_start);
			if (rejected != nullptr) {
				*rejected = true;
			}
			return std::nullopt;
		}

		auto username_result = read_string(result->payload.data(), result->payload.size());

		if (!username_result.has_value()) {
			LOG_WARN(Protocol, "read_login_start: failed to read username (payload={} bytes)",
				result->payload.size());
			if (rejected != nullptr) {
				*rejected = true;
			}
			return std::nullopt;
		}

		if (!is_valid_username(username_result->value)) {
			LOG_WARN(Protocol, "read_login_start: invalid username length={} (expected 3-16, a-z/A-Z/0-9/_)",
				username_result->value.size());
			if (rejected != nullptr) {
				*rejected = true;
			}
			return std::nullopt;
		}

		LOG_DEBUG(Protocol, "read_login_start: username={}", username_result->value);

		LoginStartResult start{ username_result->value };
		const std::size_t offset = username_result->consumed;
		if (result->payload.size() >= offset + 16) {
			std::copy_n(result->payload.begin() + static_cast<std::ptrdiff_t>(offset), 16,
				start.uuid.begin());
			start.has_uuid = true;
		}
		else {
			LOG_DEBUG(Protocol, "read_login_start: no profile UUID in the packet ({} bytes)",
				result->payload.size());
		}
		return start;
	}

	inline bool write_login_success(std::vector<std::uint8_t>& output, const std::string& username, const std::array<std::uint8_t, 16>& uuid, const std::array<std::uint8_t, 16>& session_id, const std::vector<ProfileProperty>& properties = {}) {

		if (!is_valid_username(username)) {
			LOG_WARN(Protocol, "write_login_success: invalid username length={} (expected 3-16, a-z/A-Z/0-9/_)",
				username.size());
			return false;
		}

		std::vector<std::uint8_t> payload;

		payload.insert(payload.end(), uuid.begin(), uuid.end());

		if (!write_string(payload, username)) {
			LOG_WARN(Protocol, "write_login_success: failed to write username ({} chars)", username.size());
			return false;
		}

		// The login finished packet carries the full GameProfile: the skin and cape textures
		// travel with the account's properties here as well as in the player list.
		write_profile_properties(payload, properties);

		payload.insert(payload.end(), session_id.begin(), session_id.end());

#ifdef TERILA_HAS_CONNECTION_OPTIONS
		// The client is told which of the optional login steps were applied: this server runs
		// without encryption and without compression, so no flag of the pair is set.
		payload.push_back(0);
#endif

		if (!write_packet(output, packet_ids().login_success, payload)) {
			LOG_WARN(Protocol, "write_login_success: failed to write packet for username={}", username);
			return false;
		}

		LOG_DEBUG(Protocol, "write_login_success: username={} payload={} bytes",
			username, payload.size());

		return true;
	}

	// The 26.4+ key request carries a connection salt, the server name and the X25519 public
	// key, then says whether the client should authenticate against the session server.
	inline bool write_login_key_request(std::vector<std::uint8_t>& output, std::int32_t packet_id,
		std::int64_t salt, const std::string& server_id, const std::vector<std::uint8_t>& public_key,
		bool should_authenticate) {
		std::vector<std::uint8_t> payload;
		write_int64(payload, salt);
		if (!write_string(payload, server_id)) {
			return false;
		}
		write_varint(payload, static_cast<std::int32_t>(public_key.size()));
		payload.insert(payload.end(), public_key.begin(), public_key.end());
		payload.push_back(should_authenticate ? 1 : 0);
		return write_packet(output, packet_id, payload);
	}

	struct LoginKeyResponse {
		std::vector<std::uint8_t> client_key;
		std::array<std::uint8_t, 32> signature{};
	};

	inline std::optional<std::vector<std::uint8_t>> read_login_byte_array(
		const std::uint8_t* data, std::size_t length, std::size_t& offset) {
		if (offset > length) {
			return std::nullopt;
		}
		auto length_result = read_varint(data + offset, length - offset);
		if (!length_result.has_value() || length_result->value < 0 ||
			length_result->value > 4096) {
			return std::nullopt;
		}
		const std::size_t size = static_cast<std::size_t>(length_result->value);
		offset += length_result->consumed;
		if (size > length - offset) {
			return std::nullopt;
		}
		std::vector<std::uint8_t> out(data + offset, data + offset + size);
		offset += size;
		return out;
	}

	inline std::optional<LoginKeyResponse> read_login_key_response(
		const std::uint8_t* data, std::size_t length) {
		if (data == nullptr) {
			return std::nullopt;
		}
		std::size_t offset = 0;
		auto key = read_login_byte_array(data, length, offset);
		if (!key.has_value() || length - offset != 32) {
			return std::nullopt;
		}
		LoginKeyResponse response;
		response.client_key = std::move(*key);
		std::copy_n(data + offset, 32, response.signature.begin());
		return response;
	}

	// The 26.3 hello asks for an RSA-wrapped AES key and carries a four-byte challenge.
	inline bool write_login_hello(std::vector<std::uint8_t>& output, std::int32_t packet_id,
		const std::string& server_id, const std::vector<std::uint8_t>& public_key,
		const std::vector<std::uint8_t>& challenge, bool should_authenticate) {
		std::vector<std::uint8_t> payload;
		if (!write_string(payload, server_id)) {
			return false;
		}
		write_varint(payload, static_cast<std::int32_t>(public_key.size()));
		payload.insert(payload.end(), public_key.begin(), public_key.end());
		write_varint(payload, static_cast<std::int32_t>(challenge.size()));
		payload.insert(payload.end(), challenge.begin(), challenge.end());
		payload.push_back(should_authenticate ? 1 : 0);
		return write_packet(output, packet_id, payload);
	}

	struct LegacyKeyResponse {
		std::vector<std::uint8_t> encrypted_key;
		std::vector<std::uint8_t> encrypted_challenge;
	};

	inline std::optional<LegacyKeyResponse> read_legacy_key_response(
		const std::uint8_t* data, std::size_t length) {
		if (data == nullptr) {
			return std::nullopt;
		}
		std::size_t offset = 0;
		auto key = read_login_byte_array(data, length, offset);
		auto challenge = read_login_byte_array(data, length, offset);
		if (!key.has_value() || !challenge.has_value() || offset != length) {
			return std::nullopt;
		}
		return LegacyKeyResponse{ std::move(*key), std::move(*challenge) };
	}

	inline bool write_login_apply_options(std::vector<std::uint8_t>& output, std::int32_t packet_id,
		std::uint8_t options) {
		std::vector<std::uint8_t> payload{ options };
		return write_packet(output, packet_id, payload);
	}

	inline bool read_login_options_applied(const std::uint8_t* data, std::size_t length) {
		(void)data;
		return length == 0;
	}

	// The brand names the server on the client's debug screen. It travels as a custom payload
	// whose body is the identifier "minecraft:brand" and then the name itself, and the client
	// keeps it for the rest of the session.
	inline bool write_server_brand(std::vector<std::uint8_t>& output, const std::string& brand) {
		std::vector<std::uint8_t> payload;
		if (!write_string(payload, "minecraft:brand") || !write_string(payload, brand)) {
			LOG_WARN(Protocol, "write_server_brand: failed to write the brand payload");
			return false;
		}

		if (!write_packet(output, packet_ids().config_custom_payload, payload)) {
			LOG_WARN(Protocol, "write_server_brand: failed to write the packet");
			return false;
		}

		LOG_DEBUG(Protocol, "write_server_brand: brand={}", brand);
		return true;
	}
}