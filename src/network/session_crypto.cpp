#include "network/session_crypto.hpp"

#include "log/logger.hpp"
#include "world/worldgen/java_random.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/params.h>
#include <openssl/x509.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>

#include <algorithm>
#include <cstring>

namespace terila::network {

    namespace {

        constexpr std::uint8_t kDigestSeparator = 43;

        // The three constants the release mixes into every HKDF salt, written big-endian.
        constexpr std::int64_t kSaltConstants[] = {
            3195254534265565831LL, 8302438179253405948LL, 6794457759077931664LL
        };

        void append_int32(std::vector<std::uint8_t>& out, std::int32_t value) {
            const auto u = static_cast<std::uint32_t>(value);
            out.push_back(static_cast<std::uint8_t>((u >> 24) & 0xFF));
            out.push_back(static_cast<std::uint8_t>((u >> 16) & 0xFF));
            out.push_back(static_cast<std::uint8_t>((u >> 8) & 0xFF));
            out.push_back(static_cast<std::uint8_t>(u & 0xFF));
        }

        void append_int64(std::vector<std::uint8_t>& out, std::int64_t value) {
            const auto u = static_cast<std::uint64_t>(value);
            for (int shift = 56; shift >= 0; shift -= 8) {
                out.push_back(static_cast<std::uint8_t>((u >> shift) & 0xFF));
            }
        }

        void append_string(std::vector<std::uint8_t>& out, const std::string& text) {
            out.insert(out.end(), text.begin(), text.end());
        }

        // Incremental HMAC-SHA256 through OpenSSL's MAC interface.
        class HmacSha256 {
        public:
            HmacSha256(const std::uint8_t* key, std::size_t key_length) {
                EVP_MAC* mac = EVP_MAC_fetch(nullptr, "HMAC", nullptr);
                if (mac == nullptr) {
                    return;
                }
                context_ = EVP_MAC_CTX_new(mac);
                EVP_MAC_free(mac);
                if (context_ == nullptr) {
                    return;
                }
                OSSL_PARAM params[] = {
                    OSSL_PARAM_construct_utf8_string("digest", const_cast<char*>("SHA256"), 0),
                    OSSL_PARAM_construct_end()
                };
                if (EVP_MAC_init(context_, key, key_length, params) != 1) {
                    EVP_MAC_CTX_free(context_);
                    context_ = nullptr;
                }
            }

            ~HmacSha256() {
                if (context_ != nullptr) {
                    EVP_MAC_CTX_free(context_);
                }
            }

            HmacSha256(const HmacSha256&) = delete;
            HmacSha256& operator=(const HmacSha256&) = delete;

            void update(const void* data, std::size_t length) {
                if (context_ != nullptr && length > 0) {
                    EVP_MAC_update(context_, static_cast<const unsigned char*>(data), length);
                }
            }

            std::array<std::uint8_t, 32> finish() {
                std::array<std::uint8_t, 32> out{};
                if (context_ == nullptr) {
                    return out;
                }
                std::size_t length = 0;
                unsigned char raw[64];
                if (EVP_MAC_final(context_, raw, &length, sizeof(raw)) == 1 && length == out.size()) {
                    std::memcpy(out.data(), raw, out.size());
                }
                EVP_MAC_CTX_free(context_);
                context_ = nullptr;
                return out;
            }

        private:
            EVP_MAC_CTX* context_ = nullptr;
        };

        std::array<std::uint8_t, 32> hmac_sha256(const std::uint8_t* key, std::size_t key_length,
            const std::vector<std::uint8_t>& data) {
            HmacSha256 mac(key, key_length);
            mac.update(data.data(), data.size());
            return mac.finish();
        }

        // HKDF-SHA256 expand for one info string; the extract step already produced the PRK.
        std::vector<std::uint8_t> hkdf_expand(const std::array<std::uint8_t, 32>& prk,
            const std::string& info, std::size_t length) {
            std::vector<std::uint8_t> out;
            std::array<std::uint8_t, 32> previous{};
            bool has_previous = false;
            std::uint8_t counter = 1;
            while (out.size() < length) {
                HmacSha256 mac(prk.data(), prk.size());
                if (has_previous) {
                    mac.update(previous.data(), previous.size());
                }
                mac.update(info.data(), info.size());
                mac.update(&counter, sizeof(counter));
                previous = mac.finish();
                has_previous = true;
                const std::size_t need = length - out.size();
                const std::size_t take = std::min(need, previous.size());
                out.insert(out.end(), previous.begin(),
                    previous.begin() + static_cast<std::ptrdiff_t>(take));
                ++counter;
            }
            return out;
        }

        // Empty result means the CSPRNG failed; callers must refuse the session rather than
        // derive keys from a zero buffer.
        std::vector<std::uint8_t> random_bytes(std::size_t length) {
            std::vector<std::uint8_t> out(length);
            if (RAND_bytes(out.data(), static_cast<int>(out.size())) != 1) {
                LOG_ERROR(Network, "RAND_bytes failed for {} bytes", length);
                out.clear();
            }
            return out;
        }

        std::vector<std::uint8_t> encode_public_key(EVP_PKEY* key) {
            std::vector<std::uint8_t> out;
            if (key == nullptr) {
                return out;
            }
            const int length = i2d_PUBKEY(key, nullptr);
            if (length <= 0) {
                return out;
            }
            out.resize(static_cast<std::size_t>(length));
            unsigned char* cursor = out.data();
            if (i2d_PUBKEY(key, &cursor) != length) {
                out.clear();
            }
            return out;
        }

        EVP_PKEY* decode_x25519_public_key(const std::vector<std::uint8_t>& der) {
            if (der.empty()) {
                return nullptr;
            }
            const unsigned char* cursor = der.data();
            EVP_PKEY* key = d2i_PUBKEY(nullptr, &cursor, static_cast<long>(der.size()));
            if (key == nullptr) {
                return nullptr;
            }
            if (!EVP_PKEY_is_a(key, "X25519")) {
                EVP_PKEY_free(key);
                return nullptr;
            }
            return key;
        }

        struct RsaServerKey {
            EVP_PKEY* key = nullptr;
            std::vector<std::uint8_t> public_der;

            ~RsaServerKey() {
                if (key != nullptr) {
                    EVP_PKEY_free(key);
                }
            }
        };

        RsaServerKey make_rsa_server_key() {
            RsaServerKey result;
            EVP_PKEY_CTX* context = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
            if (context == nullptr) {
                return result;
            }
            if (EVP_PKEY_keygen_init(context) <= 0 ||
                EVP_PKEY_CTX_set_rsa_keygen_bits(context, 1024) <= 0 ||
                EVP_PKEY_keygen(context, &result.key) <= 0) {
                EVP_PKEY_CTX_free(context);
                result.key = nullptr;
                return result;
            }
            EVP_PKEY_CTX_free(context);
            result.public_der = encode_public_key(result.key);
            return result;
        }

        const RsaServerKey& server_rsa_key() {
            static RsaServerKey key = make_rsa_server_key();
            return key;
        }

        bool rsa_decrypt(EVP_PKEY* key, const std::vector<std::uint8_t>& input,
            std::vector<std::uint8_t>& output) {
            output.clear();
            if (key == nullptr || input.empty()) {
                return false;
            }
            EVP_PKEY_CTX* context = EVP_PKEY_CTX_new(key, nullptr);
            if (context == nullptr) {
                return false;
            }
            bool ok = false;
            if (EVP_PKEY_decrypt_init(context) > 0 &&
                EVP_PKEY_CTX_set_rsa_padding(context, RSA_PKCS1_PADDING) > 0) {
                std::size_t length = 0;
                if (EVP_PKEY_decrypt(context, nullptr, &length, input.data(), input.size()) > 0) {
                    output.resize(length);
                    if (EVP_PKEY_decrypt(context, output.data(), &length, input.data(),
                            input.size()) > 0) {
                        output.resize(length);
                        ok = true;
                    }
                }
            }
            EVP_PKEY_CTX_free(context);
            return ok;
        }

        // Java's BigInteger(byte[]).toString(16): two's complement with a leading minus when
        // the high bit is set, lowercase and without leading zeros.
        std::string signed_hex_big_integer(const std::uint8_t* data, std::size_t length) {
            if (length == 0) {
                return "0";
            }
            const bool negative = (data[0] & 0x80) != 0;
            std::vector<std::uint8_t> magnitude(data, data + length);
            if (negative) {
                for (auto& byte : magnitude) {
                    byte = static_cast<std::uint8_t>(~byte);
                }
                int carry = 1;
                for (std::size_t i = magnitude.size(); i > 0; --i) {
                    const int sum = static_cast<int>(magnitude[i - 1]) + carry;
                    magnitude[i - 1] = static_cast<std::uint8_t>(sum & 0xFF);
                    carry = sum >> 8;
                }
            }
            std::size_t start = 0;
            while (start + 1 < magnitude.size() && magnitude[start] == 0) {
                ++start;
            }
            static constexpr char kHex[] = "0123456789abcdef";
            std::string out;
            if (negative) {
                out.push_back('-');
            }
            for (std::size_t i = start; i < magnitude.size(); ++i) {
                out.push_back(kHex[(magnitude[i] >> 4) & 0x0F]);
                out.push_back(kHex[magnitude[i] & 0x0F]);
            }
            return out;
        }

        std::array<std::uint8_t, 20> digest_sha1(const std::vector<std::uint8_t>& data) {
            std::array<std::uint8_t, 20> out{};
            unsigned int length = 0;
            if (EVP_Digest(data.data(), data.size(), out.data(), &length, EVP_sha1(), nullptr) != 1 ||
                length != out.size()) {
                LOG_ERROR(Network, "SHA-1 digest failed during legacy key exchange");
                out.fill(0);
            }
            return out;
        }

    } // namespace

    namespace session_crypto {

        std::array<std::uint8_t, 32> iv_seeds_from_signature(
            const std::array<std::uint8_t, 32>& signature) {
            std::uint32_t hash = 1;
            for (const std::uint8_t byte : signature) {
                hash = hash * 31u + static_cast<std::uint32_t>(
                    static_cast<std::int32_t>(static_cast<std::int8_t>(byte)));
            }
            const auto signed_hash = static_cast<std::int64_t>(static_cast<std::int32_t>(hash));
            terila::world::worldgen::LegacyRandom random(
                static_cast<std::uint64_t>(signed_hash));

            std::array<std::uint8_t, 32> out{};
            const auto fill = [&random](std::uint8_t* target, std::size_t size) {
                std::size_t index = 0;
                while (index < size) {
                    auto bits = static_cast<std::uint32_t>(random.next_int());
                    const std::size_t take = std::min<std::size_t>(4, size - index);
                    for (std::size_t i = 0; i < take; ++i) {
                        target[index++] = static_cast<std::uint8_t>(bits & 0xFF);
                        bits >>= 8;
                    }
                }
            };
            fill(out.data(), 16);
            fill(out.data() + 16, 16);
            return out;
        }

        std::string base32_hex_encode(const std::uint8_t* data, std::size_t length) {
            static constexpr char kAlphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUV";
            std::string out;
            std::uint32_t buffer = 0;
            int bits = 0;
            for (std::size_t i = 0; i < length; ++i) {
                buffer = (buffer << 8) | data[i];
                bits += 8;
                while (bits >= 5) {
                    bits -= 5;
                    out.push_back(kAlphabet[(buffer >> bits) & 0x1F]);
                }
            }
            if (bits > 0) {
                out.push_back(kAlphabet[(buffer << (5 - bits)) & 0x1F]);
            }
            while (out.size() % 8 != 0) {
                out.push_back('=');
            }
            return out;
        }

    } // namespace session_crypto

    struct StreamCipher::Impl {
        EVP_CIPHER_CTX* context = nullptr;
        bool encrypting = false;
        std::vector<std::uint8_t> scratch;

        ~Impl() {
            if (context != nullptr) {
                EVP_CIPHER_CTX_free(context);
            }
        }
    };

    StreamCipher::StreamCipher(bool encrypting, const std::array<std::uint8_t, 16>& key,
        const std::array<std::uint8_t, 16>& iv)
        : impl_(std::make_unique<Impl>()) {
        impl_->encrypting = encrypting;
        impl_->context = EVP_CIPHER_CTX_new();
        if (impl_->context == nullptr ||
            EVP_CipherInit_ex(impl_->context, EVP_aes_128_cfb8(), nullptr, key.data(), iv.data(),
                encrypting ? 1 : 0) != 1) {
            LOG_ERROR(Network, "AES/CFB8 context setup failed");
        }
        EVP_CIPHER_CTX_set_padding(impl_->context, 0);
    }

    StreamCipher::~StreamCipher() = default;

    void StreamCipher::process(std::uint8_t* data, std::size_t length) {
        if (length == 0 || impl_ == nullptr || impl_->context == nullptr) {
            return;
        }
        impl_->scratch.resize(length);
        int written = 0;
        const int result = impl_->encrypting
            ? EVP_EncryptUpdate(impl_->context, impl_->scratch.data(), &written, data,
                  static_cast<int>(length))
            : EVP_DecryptUpdate(impl_->context, impl_->scratch.data(), &written, data,
                  static_cast<int>(length));
        if (result != 1 || written <= 0) {
            LOG_ERROR(Network, "AES/CFB8 {} failed ({} bytes)", impl_->encrypting ? "encrypt" : "decrypt",
                length);
            return;
        }
        std::memcpy(data, impl_->scratch.data(), static_cast<std::size_t>(written));
    }

    struct LoginSession::Impl {
        enum class Mode { None, Xdh, Rsa };

        Mode mode = Mode::None;
        bool authenticate = false;
        int protocol_version = 0;
        std::string client_name;
        std::int64_t salt = 0;
        std::vector<std::uint8_t> public_key;
        std::vector<std::uint8_t> challenge;
        EVP_PKEY* own_key = nullptr;
        std::array<std::uint8_t, 16> inbound_key{};
        std::array<std::uint8_t, 16> outbound_key{};
        std::array<std::uint8_t, 16> inbound_iv{};
        std::array<std::uint8_t, 16> outbound_iv{};
        std::string authentication_digest;
        bool ready = false;

        ~Impl() {
            if (own_key != nullptr) {
                EVP_PKEY_free(own_key);
            }
        }
    };

    LoginSession::LoginSession() : impl_(std::make_unique<Impl>()) {}
    LoginSession::~LoginSession() = default;

    std::unique_ptr<LoginSession> LoginSession::create_xdh(int protocol_version,
        const std::string& client_name, bool authenticate, std::optional<std::int64_t> salt,
        const std::array<std::uint8_t, 32>* private_key) {
        auto session = std::unique_ptr<LoginSession>(new LoginSession());
        auto& impl = *session->impl_;
        impl.mode = Impl::Mode::Xdh;
        impl.authenticate = authenticate;
        impl.protocol_version = protocol_version;
        impl.client_name = client_name;

        std::array<std::uint8_t, 32> scalar{};
        if (private_key != nullptr) {
            scalar = *private_key;
        }
        else {
            const auto bytes = random_bytes(scalar.size());
            if (bytes.size() != scalar.size()) {
                return nullptr;
            }
            std::copy(bytes.begin(), bytes.end(), scalar.begin());
        }

        impl.own_key = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, scalar.data(),
            scalar.size());
        if (impl.own_key == nullptr) {
            LOG_ERROR(Network, "X25519 key generation failed");
            return nullptr;
        }
        impl.public_key = encode_public_key(impl.own_key);
        if (impl.public_key.empty()) {
            LOG_ERROR(Network, "X25519 public key encoding failed");
            return nullptr;
        }

        if (salt.has_value()) {
            impl.salt = *salt;
        }
        else {
            const auto bytes = random_bytes(8);
            if (bytes.size() != 8) {
                return nullptr;
            }
            std::uint64_t value = 0;
            for (const std::uint8_t byte : bytes) {
                value = (value << 8) | byte;
            }
            impl.salt = static_cast<std::int64_t>(value);
        }
        return session;
    }

    std::unique_ptr<LoginSession> LoginSession::create_rsa(bool authenticate) {
        auto session = std::unique_ptr<LoginSession>(new LoginSession());
        auto& impl = *session->impl_;
        impl.mode = Impl::Mode::Rsa;
        impl.authenticate = authenticate;
        impl.public_key = server_rsa_key().public_der;
        if (impl.public_key.empty()) {
            LOG_ERROR(Network, "RSA server key is unavailable");
            return nullptr;
        }
        const auto bytes = random_bytes(4);
        if (bytes.size() != 4) {
            return nullptr;
        }
        impl.challenge.assign(bytes.begin(), bytes.end());
        return session;
    }

    std::int64_t LoginSession::salt() const { return impl_->salt; }
    const std::vector<std::uint8_t>& LoginSession::public_key() const { return impl_->public_key; }
    const std::vector<std::uint8_t>& LoginSession::challenge() const { return impl_->challenge; }
    bool LoginSession::should_authenticate() const { return impl_->authenticate; }
    const std::string& LoginSession::authentication_digest() const {
        return impl_->authentication_digest;
    }

    bool LoginSession::accept_client_key(const std::vector<std::uint8_t>& client_key,
        const std::array<std::uint8_t, 32>& signature) {
        auto& impl = *impl_;
        if (impl.mode != Impl::Mode::Xdh || impl.own_key == nullptr) {
            return false;
        }
        EVP_PKEY* peer = decode_x25519_public_key(client_key);
        if (peer == nullptr) {
            LOG_WARN(Network, "client sent an invalid X25519 public key");
            return false;
        }

        std::vector<std::uint8_t> shared;
        EVP_PKEY_CTX* context = EVP_PKEY_CTX_new(impl.own_key, nullptr);
        bool derived = false;
        if (context != nullptr && EVP_PKEY_derive_init(context) > 0 &&
            EVP_PKEY_derive_set_peer(context, peer) > 0) {
            std::size_t length = 0;
            if (EVP_PKEY_derive(context, nullptr, &length) > 0) {
                shared.resize(length);
                if (EVP_PKEY_derive(context, shared.data(), &length) > 0) {
                    shared.resize(length);
                    derived = length == 32;
                }
            }
        }
        if (context != nullptr) {
            EVP_PKEY_CTX_free(context);
        }
        EVP_PKEY_free(peer);
        if (!derived) {
            LOG_WARN(Network, "X25519 key agreement failed");
            return false;
        }

        // HKDF extract: the salt is the connection salt followed by the protocol constants.
        std::vector<std::uint8_t> salt_bytes;
        append_int64(salt_bytes, impl.salt);
        for (const std::int64_t constant : kSaltConstants) {
            append_int64(salt_bytes, constant);
        }
        const auto prk = hmac_sha256(salt_bytes.data(), salt_bytes.size(), shared);

        const std::string server_name = "server";
        const std::string connection_params = "a=" + server_name + ";b=" + impl.client_name +
            ";protocol=" + std::to_string(impl.protocol_version);
        const std::string auth_params = "a=" + server_name + ";b=" + impl.client_name;

        const auto a_to_b = hkdf_expand(prk, "a_to_b;" + connection_params, 16);
        const auto b_to_a = hkdf_expand(prk, "b_to_a;" + connection_params, 16);
        const auto auth_key = hkdf_expand(prk, "authenticate;" + auth_params, 32);
        const auto integrity_key = hkdf_expand(prk, "verify;" + auth_params, 32);

        // Integrity signature: common info, then peer A (server), then peer B (client).
        std::vector<std::uint8_t> signed_data;
        append_int32(signed_data, impl.protocol_version);
        signed_data.push_back(kDigestSeparator);
        append_int64(signed_data, impl.salt);
        signed_data.push_back(kDigestSeparator);
        signed_data.push_back(impl.authenticate ? 1 : 2);
        signed_data.push_back(kDigestSeparator);
        append_string(signed_data, server_name);
        signed_data.push_back(kDigestSeparator);
        signed_data.insert(signed_data.end(), impl.public_key.begin(), impl.public_key.end());
        signed_data.push_back(kDigestSeparator);
        append_string(signed_data, impl.client_name);
        signed_data.push_back(kDigestSeparator);
        signed_data.insert(signed_data.end(), client_key.begin(), client_key.end());

        HmacSha256 integrity(integrity_key.data(), integrity_key.size());
        integrity.update(signed_data.data(), signed_data.size());
        const auto computed = integrity.finish();
        if (CRYPTO_memcmp(computed.data(), signature.data(), computed.size()) != 0) {
            LOG_WARN(Network, "client key signature mismatch");
            return false;
        }

        // Authentication digest: HMAC over server key || separator || client key, first 25 bytes.
        std::vector<std::uint8_t> auth_input;
        auth_input.insert(auth_input.end(), impl.public_key.begin(), impl.public_key.end());
        auth_input.push_back(kDigestSeparator);
        auth_input.insert(auth_input.end(), client_key.begin(), client_key.end());
        const auto auth_mac = hmac_sha256(auth_key.data(), auth_key.size(), auth_input);
        impl.authentication_digest = session_crypto::base32_hex_encode(auth_mac.data(), 25);

        const auto ivs = session_crypto::iv_seeds_from_signature(computed);
        std::copy(b_to_a.begin(), b_to_a.end(), impl.inbound_key.begin());
        std::copy(a_to_b.begin(), a_to_b.end(), impl.outbound_key.begin());
        std::copy(ivs.begin() + 16, ivs.begin() + 32, impl.inbound_iv.begin());
        std::copy(ivs.begin(), ivs.begin() + 16, impl.outbound_iv.begin());
        impl.ready = true;
        return true;
    }

    bool LoginSession::accept_rsa_key(const std::vector<std::uint8_t>& encrypted_key,
        const std::vector<std::uint8_t>& encrypted_challenge) {
        auto& impl = *impl_;
        if (impl.mode != Impl::Mode::Rsa) {
            return false;
        }
        const RsaServerKey& server_key = server_rsa_key();
        std::vector<std::uint8_t> secret;
        std::vector<std::uint8_t> challenge;
        if (!rsa_decrypt(server_key.key, encrypted_key, secret) ||
            !rsa_decrypt(server_key.key, encrypted_challenge, challenge)) {
            LOG_WARN(Network, "RSA key exchange decryption failed");
            return false;
        }
        if (challenge.size() != impl.challenge.size() ||
            CRYPTO_memcmp(challenge.data(), impl.challenge.data(), challenge.size()) != 0) {
            LOG_WARN(Network, "client key challenge mismatch");
            return false;
        }
        if (secret.size() != 16) {
            LOG_WARN(Network, "client key has an unexpected length ({})", secret.size());
            return false;
        }

        std::vector<std::uint8_t> digest_input;
        // The legacy serverId is empty, so only the secret and the public key feed the digest.
        digest_input.insert(digest_input.end(), secret.begin(), secret.end());
        digest_input.insert(digest_input.end(), impl.public_key.begin(), impl.public_key.end());
        const auto digest = digest_sha1(digest_input);
        impl.authentication_digest = signed_hex_big_integer(digest.data(), digest.size());

        std::copy(secret.begin(), secret.end(), impl.inbound_key.begin());
        std::copy(secret.begin(), secret.end(), impl.outbound_key.begin());
        std::copy(secret.begin(), secret.end(), impl.inbound_iv.begin());
        std::copy(secret.begin(), secret.end(), impl.outbound_iv.begin());
        impl.ready = true;
        return true;
    }

    std::unique_ptr<StreamCipher> LoginSession::make_inbound() const {
        if (!impl_->ready) {
            return nullptr;
        }
        return std::make_unique<StreamCipher>(false, impl_->inbound_key, impl_->inbound_iv);
    }

    std::unique_ptr<StreamCipher> LoginSession::make_outbound() const {
        if (!impl_->ready) {
            return nullptr;
        }
        return std::make_unique<StreamCipher>(true, impl_->outbound_key, impl_->outbound_iv);
    }

} // namespace terila::network
