#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace terila::network {

    // AES-128-CFB8 over the whole TCP stream. One instance owns one direction, and its
    // state carries across calls, so packet boundaries never reset the cipher.
    class StreamCipher {
    public:
        StreamCipher(bool encrypting, const std::array<std::uint8_t, 16>& key,
            const std::array<std::uint8_t, 16>& iv);
        ~StreamCipher();
        StreamCipher(const StreamCipher&) = delete;
        StreamCipher& operator=(const StreamCipher&) = delete;

        void process(std::uint8_t* data, std::size_t length);
        void process(std::vector<std::uint8_t>& data) {
            if (!data.empty()) {
                process(data.data(), data.size());
            }
        }

    private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };

    namespace session_crypto {

        // Java's Random.nextBytes over the Arrays.hashCode seed of the integrity signature.
        // The pair is server-to-client first, then client-to-server.
        std::array<std::uint8_t, 32> iv_seeds_from_signature(
            const std::array<std::uint8_t, 32>& signature);

        // Uppercase Base32 with the hex alphabet, padded to a multiple of eight characters.
        std::string base32_hex_encode(const std::uint8_t* data, std::size_t length);

    } // namespace session_crypto

    // One login key exchange. The 26.4+ releases derive the stream keys from an X25519
    // exchange and an HKDF expansion, while 26.3 wraps a random AES key with the server RSA
    // key. The class keeps the pending handshake and produces the two stream ciphers once
    // the client's key packet has been accepted.
    class LoginSession {
    public:
        ~LoginSession();
        LoginSession(const LoginSession&) = delete;
        LoginSession& operator=(const LoginSession&) = delete;

        // 26.4+ key exchange. The optional salt and private scalar are for deterministic tests.
        static std::unique_ptr<LoginSession> create_xdh(int protocol_version,
            const std::string& client_name, bool authenticate,
            std::optional<std::int64_t> salt = std::nullopt,
            const std::array<std::uint8_t, 32>* private_key = nullptr);

        // 26.3 RSA key exchange with a server-lifetime key pair.
        static std::unique_ptr<LoginSession> create_rsa(bool authenticate);

        std::int64_t salt() const;
        const std::vector<std::uint8_t>& public_key() const;
        const std::vector<std::uint8_t>& challenge() const;
        bool should_authenticate() const;

        bool accept_client_key(const std::vector<std::uint8_t>& client_key,
            const std::array<std::uint8_t, 32>& signature);
        bool accept_rsa_key(const std::vector<std::uint8_t>& encrypted_key,
            const std::vector<std::uint8_t>& encrypted_challenge);

        // The digest sent to the session server, set once the key packet is accepted.
        const std::string& authentication_digest() const;

        std::unique_ptr<StreamCipher> make_inbound() const;
        std::unique_ptr<StreamCipher> make_outbound() const;

    private:
        LoginSession();
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };

} // namespace terila::network
