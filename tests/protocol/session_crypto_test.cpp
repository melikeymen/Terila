#include <gtest/gtest.h>

#include "network/session_crypto.hpp"
#include "protocol/login.hpp"
#include "protocol/packet.hpp"
#include "protocol/primitives.hpp"
#include "protocol/string.hpp"
#include "protocol/varint.hpp"
#include "version/features.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

    std::vector<std::uint8_t> from_hex(const std::string& text) {
        std::vector<std::uint8_t> out;
        out.reserve(text.size() / 2);
        for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
            const auto nibble = [](char c) -> unsigned {
                return c >= '0' && c <= '9' ? static_cast<unsigned>(c - '0')
                    : c >= 'a' && c <= 'f' ? static_cast<unsigned>(c - 'a' + 10)
                    : static_cast<unsigned>(c - 'A' + 10);
            };
            out.push_back(static_cast<std::uint8_t>((nibble(text[i]) << 4) | nibble(text[i + 1])));
        }
        return out;
    }

    std::string to_hex(const std::uint8_t* data, std::size_t length) {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        out.reserve(length * 2);
        for (std::size_t i = 0; i < length; ++i) {
            out.push_back(kHex[(data[i] >> 4) & 0x0F]);
            out.push_back(kHex[data[i] & 0x0F]);
        }
        return out;
    }

    template <std::size_t N>
    std::array<std::uint8_t, N> array_from_hex(const std::string& text) {
        const auto bytes = from_hex(text);
        std::array<std::uint8_t, N> out{};
        std::memcpy(out.data(), bytes.data(), std::min(N, bytes.size()));
        return out;
    }

} // namespace

TEST(SessionCryptoTest, Base32HexMatchesTheCommonsCodecTable) {
    std::array<std::uint8_t, 25> input{};
    for (std::size_t i = 0; i < input.size(); ++i) {
        input[i] = static_cast<std::uint8_t>(i);
    }
    EXPECT_EQ(terila::network::session_crypto::base32_hex_encode(input.data(), input.size()),
        "000G40O40K30E209185GO38E1S8124GJ2GAHC5OO");
}

TEST(SessionCryptoTest, IvSeedsFollowJavaRandomOverTheSignature) {
    std::array<std::uint8_t, 32> signature{};
    for (std::size_t i = 0; i < signature.size(); ++i) {
        signature[i] = static_cast<std::uint8_t>(i);
    }
    const auto seeds = terila::network::session_crypto::iv_seeds_from_signature(signature);
    EXPECT_EQ(to_hex(seeds.data(), 16), "f0ba49b4f5d82dbd0c6350fa25fd6bb8");
    EXPECT_EQ(to_hex(seeds.data() + 16, 16), "b4a098933f1cb3a1e01ee5728ee7ad71");
}

TEST(SessionCryptoTest, AesCfb8RoundTripsAcrossChunkBoundaries) {
    std::array<std::uint8_t, 16> key{};
    std::array<std::uint8_t, 16> iv{};
    for (std::size_t i = 0; i < 16; ++i) {
        key[i] = static_cast<std::uint8_t>(0x10 + i);
        iv[i] = static_cast<std::uint8_t>(0x80 + i);
    }
    std::vector<std::uint8_t> plain(257);
    for (std::size_t i = 0; i < plain.size(); ++i) {
        plain[i] = static_cast<std::uint8_t>((i * 7 + 3) & 0xFF);
    }

    terila::network::StreamCipher encryptor(true, key, iv);
    std::vector<std::uint8_t> encrypted = plain;
    std::size_t offset = 0;
    const std::size_t sizes[] = { 1, 7, 13, 31, 64, 141 };
    for (const std::size_t size : sizes) {
        const std::size_t take = std::min(size, encrypted.size() - offset);
        if (take == 0) {
            break;
        }
        encryptor.process(encrypted.data() + offset, take);
        offset += take;
    }
    ASSERT_EQ(offset, encrypted.size());
    EXPECT_NE(encrypted, plain);

    terila::network::StreamCipher decryptor(false, key, iv);
    std::vector<std::uint8_t> decrypted = encrypted;
    offset = 0;
    const std::size_t other_sizes[] = { 5, 1, 100, 2, 149 };
    for (const std::size_t size : other_sizes) {
        const std::size_t take = std::min(size, decrypted.size() - offset);
        if (take == 0) {
            break;
        }
        decryptor.process(decrypted.data() + offset, take);
        offset += take;
    }
    ASSERT_EQ(offset, decrypted.size());
    EXPECT_EQ(decrypted, plain);
}

#ifdef TERILA_HAS_XDH_SESSION_KEYS

// The expected values below were produced by the release's own Java key exchange
// (X25519, HKDF-SHA256, HMAC-SHA256, Base32 hex and AES/CFB8) with the same fixed inputs.
TEST(SessionCryptoTest, XdhSessionMatchesTheJavaRelease) {
    const auto server_scalar = array_from_hex<32>(
        "265e97d3e1b6148836d7d5a96440d0bb6b89d2484de4f3269419c8ad9c15e056");
    const auto client_key = from_hex(
        "302a300506032b656e0321005cf2b1b6ac4a24ce0725e8e06c4d8e51a08df7f6f5a8966f23fe1d74593fdd37");
    const auto signature = array_from_hex<32>(
        "936639606f7d68c325bc7eb3fd9f0aba640f1fd5d082b84905dce42dcbc55efe");
    const auto salt = static_cast<std::int64_t>(0x1122334455667788LL);

    auto session = terila::network::LoginSession::create_xdh(779, "Steve", true, salt,
        &server_scalar);
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(to_hex(session->public_key().data(), session->public_key().size()),
        "302a300506032b656e032100f4ca43e23d7f239e3832590266721c36ad47368fcb299173094d0a91c58b1936");
    EXPECT_EQ(session->salt(), salt);
    EXPECT_TRUE(session->should_authenticate());

    EXPECT_TRUE(session->accept_client_key(client_key, signature));
    EXPECT_EQ(session->authentication_digest(), "60KTBGICJJDP90SRH58M8C3RHQ92AFUBL4KIO9JL");

    const auto plain = from_hex("0104070a0d101316191c1f2225282b2e3134373a3d404346494c4f5255585b5e");
    const auto server_to_client = from_hex(
        "4afa4e9d4f3a1e61ae301712c389bf3a020020cece50e10fa6c1c08a70e48a0e");
    const auto client_to_server = from_hex(
        "fcf69919ec5c2d73290e92d770ed3cd49ebb1c50b5c66d58a15f563fb93112da");

    auto outbound = session->make_outbound();
    ASSERT_NE(outbound, nullptr);
    std::vector<std::uint8_t> encrypted = plain;
    outbound->process(encrypted);
    EXPECT_EQ(encrypted, server_to_client);

    auto inbound = session->make_inbound();
    ASSERT_NE(inbound, nullptr);
    std::vector<std::uint8_t> decrypted = client_to_server;
    inbound->process(decrypted);
    EXPECT_EQ(decrypted, plain);
}

TEST(SessionCryptoTest, XdhSessionRejectsAWrongSignature) {
    const auto server_scalar = array_from_hex<32>(
        "265e97d3e1b6148836d7d5a96440d0bb6b89d2484de4f3269419c8ad9c15e056");
    const auto client_key = from_hex(
        "302a300506032b656e0321005cf2b1b6ac4a24ce0725e8e06c4d8e51a08df7f6f5a8966f23fe1d74593fdd37");
    std::array<std::uint8_t, 32> signature{};
    signature[0] = 1;

    auto session = terila::network::LoginSession::create_xdh(779, "Steve", true,
        static_cast<std::int64_t>(0x1122334455667788LL), &server_scalar);
    ASSERT_NE(session, nullptr);
    EXPECT_FALSE(session->accept_client_key(client_key, signature));
}

TEST(SessionCryptoTest, KeyRequestPacketCarriesEveryField) {
    const std::vector<std::uint8_t> key = from_hex("302a300506032b656e032100aabb");
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(terila::protocol::write_login_key_request(frame, 0x01,
        static_cast<std::int64_t>(0x0102030405060708LL), "server", key, true));
    const auto packet = terila::protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->id, 0x01);

    const auto& payload = packet->payload;
    const auto salt = terila::protocol::read_int64(payload.data(), payload.size());
    ASSERT_TRUE(salt.has_value());
    EXPECT_EQ(*salt, static_cast<std::int64_t>(0x0102030405060708LL));

    const auto server_id = terila::protocol::read_string(payload.data() + 8, payload.size() - 8);
    ASSERT_TRUE(server_id.has_value());
    EXPECT_EQ(server_id->value, "server");

    std::size_t offset = 8 + server_id->consumed;
    const auto key_length = terila::protocol::read_varint(payload.data() + offset,
        payload.size() - offset);
    ASSERT_TRUE(key_length.has_value());
    offset += key_length->consumed;
    ASSERT_GE(payload.size(), offset + static_cast<std::size_t>(key_length->value) + 1);
    std::vector<std::uint8_t> parsed_key(payload.begin() + static_cast<std::ptrdiff_t>(offset),
        payload.begin() + static_cast<std::ptrdiff_t>(offset + key_length->value));
    EXPECT_EQ(parsed_key, key);
    EXPECT_EQ(payload.back(), 1);
}

TEST(SessionCryptoTest, KeyResponseReadsTheKeyAndFixedSignature) {
    std::vector<std::uint8_t> payload;
    const std::vector<std::uint8_t> key{ 1, 2, 3, 4 };
    terila::protocol::write_varint(payload, static_cast<std::int32_t>(key.size()));
    payload.insert(payload.end(), key.begin(), key.end());
    for (int i = 0; i < 32; ++i) {
        payload.push_back(static_cast<std::uint8_t>(i));
    }
    const auto response = terila::protocol::read_login_key_response(payload.data(),
        payload.size());
    ASSERT_TRUE(response.has_value());
    EXPECT_EQ(response->client_key, key);
    EXPECT_EQ(response->signature[0], 0);
    EXPECT_EQ(response->signature[31], 31);

    payload.pop_back();
    EXPECT_FALSE(terila::protocol::read_login_key_response(payload.data(), payload.size()));
}

TEST(SessionCryptoTest, ApplyOptionsIsOneByteAndAppliedIsEmpty) {
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(terila::protocol::write_login_apply_options(frame, 0x06, 1));
    const auto packet = terila::protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->id, 0x06);
    ASSERT_EQ(packet->payload.size(), 1u);
    EXPECT_EQ(packet->payload[0], 1);

    EXPECT_TRUE(terila::protocol::read_login_options_applied(nullptr, 0));
    const std::uint8_t extra = 0;
    EXPECT_FALSE(terila::protocol::read_login_options_applied(&extra, 1));
}

#else

TEST(SessionCryptoTest, LegacyHelloPacketCarriesKeyAndChallenge) {
    const std::vector<std::uint8_t> key = from_hex("01020304");
    const std::vector<std::uint8_t> challenge = from_hex("aabbccdd");
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(terila::protocol::write_login_hello(frame, 0x01, "", key, challenge, true));
    const auto packet = terila::protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->id, 0x01);
    EXPECT_GT(packet->payload.size(), 0u);
}

TEST(SessionCryptoTest, LegacyKeyResponseReadsBothByteArrays) {
    std::vector<std::uint8_t> payload;
    terila::protocol::write_varint(payload, 2);
    payload.push_back(9);
    payload.push_back(8);
    terila::protocol::write_varint(payload, 3);
    payload.push_back(7);
    payload.push_back(6);
    payload.push_back(5);
    const auto response = terila::protocol::read_legacy_key_response(payload.data(),
        payload.size());
    ASSERT_TRUE(response.has_value());
    EXPECT_EQ(response->encrypted_key, (std::vector<std::uint8_t>{ 9, 8 }));
    EXPECT_EQ(response->encrypted_challenge, (std::vector<std::uint8_t>{ 7, 6, 5 }));
}

#endif
