#include "world/trf/trf_crc32c.hpp"

#include <array>
#include <cstring>

#if (defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__))
#define TERILA_TRF_CRC32C_X86 1
#include <nmmintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#else
#define TERILA_TRF_CRC32C_X86 0
#endif

// GCC and Clang only accept the CRC32 intrinsics inside a function compiled for
// the feature, even when the call is guarded by a runtime CPU check.
#if TERILA_TRF_CRC32C_X86 && !defined(_MSC_VER)
#define TERILA_TRF_SSE42 __attribute__((target("sse4.2")))
#else
#define TERILA_TRF_SSE42
#endif

#if defined(__ARM_FEATURE_CRC32)
#define TERILA_TRF_CRC32C_ARM 1
#include <arm_acle.h>
#else
#define TERILA_TRF_CRC32C_ARM 0
#endif

namespace terila::world::trf {

    namespace {

        constexpr std::array<std::uint32_t, 256> make_table() noexcept {
            std::array<std::uint32_t, 256> table{};
            for (std::uint32_t i = 0; i < 256; ++i) {
                std::uint32_t c = i;
                for (int bit = 0; bit < 8; ++bit) {
                    c = (c & 1u) ? ((c >> 1) ^ crc32c_polynomial) : (c >> 1);
                }
                table[i] = c;
            }
            return table;
        }

        constexpr std::array<std::uint32_t, 256> table = make_table();

        bool detect_hardware() noexcept {
#if TERILA_TRF_CRC32C_X86
#if defined(_MSC_VER)
            int regs[4] = { 0, 0, 0, 0 };
            __cpuid(regs, 1);
            return (regs[2] & (1 << 20)) != 0;
#elif defined(__GNUC__)
            return __builtin_cpu_supports("sse4.2");
#else
            return false;
#endif
#elif TERILA_TRF_CRC32C_ARM
            return true;
#else
            return false;
#endif
        }

        const bool hardware_available = detect_hardware();

        // One lane of the wide path, in bytes. It is a multiple of eight so the lane loops
        // stay on whole words, and it is small enough that the tail after the last full
        // triple stays short for a 32 KiB chunk.
        constexpr std::size_t kLaneBlock = 1024;

        // Advancing a checksum over a block of zero bytes is a linear map on its 32 bits, so
        // it splits into four byte-indexed tables. Two tables are enough: joining three lanes
        // of equal length means advancing the first by two blocks and the second by one.
        using AdvanceTable = std::array<std::array<std::uint32_t, 256>, 4>;

        // A table holds the linear part of the advance; joining also needs the constant the
        // advance adds, which is the checksum of the block of zeroes on its own.
        struct LaneTables {
            AdvanceTable by_one{};
            AdvanceTable by_two{};
            std::uint32_t one_constant = 0;
            std::uint32_t two_constant = 0;
        };

        const LaneTables& lane_tables() {
            static const LaneTables tables = [] {
                static const std::array<std::byte, 2 * kLaneBlock> zeros{};
                const auto span_of = [](std::size_t length) {
                    return std::span<const std::byte>(zeros.data(), length);
                };

                LaneTables built;
                built.one_constant = crc32c(span_of(kLaneBlock), 0);
                built.two_constant = crc32c(span_of(2 * kLaneBlock), 0);
                for (std::size_t part = 0; part < 4; ++part) {
                    for (std::uint32_t value = 0; value < 256; ++value) {
                        const auto start = value << (part * 8);
                        built.by_one[part][value] = crc32c(span_of(kLaneBlock), start);
                        built.by_two[part][value] = crc32c(span_of(2 * kLaneBlock), start);
                    }
                }
                return built;
            }();
            return tables;
        }

        std::uint32_t advance(const AdvanceTable& table, std::uint32_t crc) noexcept {
            return table[0][crc & 0xFFu] ^ table[1][(crc >> 8) & 0xFFu] ^
                table[2][(crc >> 16) & 0xFFu] ^ table[3][(crc >> 24) & 0xFFu];
        }

    }

    std::uint32_t crc32c_software(std::span<const std::byte> data, std::uint32_t seed) noexcept {
        std::uint32_t crc = ~seed;
        for (const std::byte b : data) {
            const auto index = static_cast<std::uint8_t>(crc) ^ static_cast<std::uint8_t>(b);
            crc = table[index] ^ (crc >> 8);
        }
        return ~crc;
    }

#if TERILA_TRF_CRC32C_X86
    TERILA_TRF_SSE42 std::uint32_t crc32c_x86(std::span<const std::byte> data,
        std::uint32_t seed) noexcept {
        std::uint32_t crc = ~seed;
        const std::byte* p = data.data();
        std::size_t remaining = data.size();

#if defined(_M_X64) || defined(__x86_64__)
        // The instruction has a three cycle latency but one cycle of throughput, so one lane
        // runs at a third of the hardware speed. Three lanes that carry their own checksum and
        // join at the end use the whole pipe; the join is four table lookups per lane.
        if (remaining >= 3 * kLaneBlock) {
            const auto& tables = lane_tables();
            std::uint32_t running = ~crc;
            while (remaining >= 3 * kLaneBlock) {
                std::uint32_t lane0 = ~running;
                std::uint32_t lane1 = 0;
                std::uint32_t lane2 = 0;
                const std::byte* lane1_at = p + kLaneBlock;
                const std::byte* lane2_at = p + 2 * kLaneBlock;
                for (std::size_t at = 0; at < kLaneBlock; at += 8) {
                    std::uint64_t word0 = 0;
                    std::uint64_t word1 = 0;
                    std::uint64_t word2 = 0;
                    std::memcpy(&word0, p + at, 8);
                    std::memcpy(&word1, lane1_at + at, 8);
                    std::memcpy(&word2, lane2_at + at, 8);
                    lane0 = static_cast<std::uint32_t>(_mm_crc32_u64(lane0, word0));
                    lane1 = static_cast<std::uint32_t>(_mm_crc32_u64(lane1, word1));
                    lane2 = static_cast<std::uint32_t>(_mm_crc32_u64(lane2, word2));
                }
                running = advance(tables.by_two, ~lane0) ^ tables.two_constant ^
                    advance(tables.by_one, ~lane1) ^ tables.one_constant ^ ~lane2;
                p += 3 * kLaneBlock;
                remaining -= 3 * kLaneBlock;
            }
            crc = ~running;
        }

        while (remaining >= 8) {
            std::uint64_t word = 0;
            std::memcpy(&word, p, 8);
            crc = static_cast<std::uint32_t>(_mm_crc32_u64(crc, word));
            p += 8;
            remaining -= 8;
        }
#else
        while (remaining >= 4) {
            std::uint32_t word = 0;
            std::memcpy(&word, p, 4);
            crc = _mm_crc32_u32(crc, word);
            p += 4;
            remaining -= 4;
        }
#endif
        while (remaining > 0) {
            crc = _mm_crc32_u8(crc, static_cast<std::uint8_t>(*p));
            ++p;
            --remaining;
        }
        return ~crc;
    }
#endif

    std::uint32_t crc32c(std::span<const std::byte> data, std::uint32_t seed) noexcept {
        if (!hardware_available) {
            return crc32c_software(data, seed);
        }

#if TERILA_TRF_CRC32C_X86
        return crc32c_x86(data, seed);
#elif TERILA_TRF_CRC32C_ARM
        std::uint32_t crc = ~seed;
        const std::byte* p = data.data();
        std::size_t remaining = data.size();

        while (remaining >= 8) {
            std::uint64_t word = 0;
            std::memcpy(&word, p, 8);
            crc = __crc32cd(crc, word);
            p += 8;
            remaining -= 8;
        }
        while (remaining > 0) {
            crc = __crc32cb(crc, static_cast<std::uint8_t>(*p));
            ++p;
            --remaining;
        }
        return ~crc;
#else
        return crc32c_software(data, seed);
#endif
    }

    bool crc32c_uses_hardware() noexcept {
        return hardware_available;
    }

}
