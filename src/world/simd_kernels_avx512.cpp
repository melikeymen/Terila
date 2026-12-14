#include "world/simd_kernels.hpp"

#include <cstdint>
#include <immintrin.h>

#if TERILA_SIMD_HAVE_AVX512

namespace terila::world::simd::avx512 {

    namespace {

        inline int popcount(std::uint32_t bits) {
            int count = 0;
            while (bits != 0) {
                bits &= bits - 1;
                ++count;
            }
            return count;
        }

        inline int popcount64(std::uint64_t bits) {
            int count = 0;
            while (bits != 0) {
                bits &= bits - 1;
                ++count;
            }
            return count;
        }

        inline int lowest_bit(std::uint32_t bits) {
            return popcount((bits & (~bits + 1u)) - 1u);
        }

        inline std::uint32_t same_lanes(__m512i left, __m512i right) {
            return static_cast<std::uint32_t>(_mm512_cmpeq_epi32_mask(left, right));
        }

    } // namespace

    int count_equal(const std::int32_t* values, int count, std::int32_t value) {
        int total = 0;
        int i = 0;
        const __m512i wanted = _mm512_set1_epi32(value);
        for (; i + 16 <= count; i += 16) {
            const __m512i loaded = _mm512_loadu_si512(
                reinterpret_cast<const void*>(values + i));
            total += popcount(same_lanes(loaded, wanted));
        }
        for (; i < count; ++i) {
            if (values[i] == value) ++total;
        }
        return total;
    }

    void map_palette(const std::int32_t* values, int count, const std::int32_t* palette,
        int palette_size, std::int32_t* out) {
        int i = 0;
        if (palette_size > 0 && palette_size <= 32) {
            __m512i lanes[32];
            for (int k = 0; k < palette_size; ++k) {
                lanes[k] = _mm512_set1_epi32(palette[k]);
            }
            for (; i + 16 <= count; i += 16) {
                const __m512i loaded = _mm512_loadu_si512(
                    reinterpret_cast<const void*>(values + i));
                __m512i index = _mm512_setzero_si512();
                for (int k = 0; k < palette_size; ++k) {
                    const std::uint32_t same = same_lanes(loaded, lanes[k]);
                    index = _mm512_mask_mov_epi32(index, static_cast<__mmask16>(same),
                        _mm512_set1_epi32(k));
                }
                _mm512_storeu_si512(reinterpret_cast<void*>(out + i), index);
            }
        }
        for (; i < count; ++i) {
            std::int32_t found = 0;
            for (int k = 0; k < palette_size; ++k) {
                if (palette[k] == values[i]) {
                    found = k;
                    break;
                }
            }
            out[i] = found;
        }
    }

    std::uint32_t non_equal_mask(const std::int32_t* values, int count, std::int32_t value) {
        std::uint32_t mask = 0;
        int i = 0;
        const __m512i wanted = _mm512_set1_epi32(value);
        for (; i + 16 <= count && i < 16; i += 16) {
            const __m512i loaded = _mm512_loadu_si512(
                reinterpret_cast<const void*>(values + i));
            mask |= (~same_lanes(loaded, wanted) & 0xFFFFu) << i;
        }
        for (; i < count && i < 16; ++i) {
            if (values[i] != value) mask |= 1u << i;
        }
        return mask;
    }

    int run_length(const std::int32_t* values, int count, std::int32_t value) {
        int i = 0;
        const __m512i wanted = _mm512_set1_epi32(value);
        for (; i + 16 <= count; i += 16) {
            const __m512i loaded = _mm512_loadu_si512(
                reinterpret_cast<const void*>(values + i));
            const std::uint32_t same = same_lanes(loaded, wanted);
            if (same != 0xFFFFu) return i + lowest_bit(~same & 0xFFFFu);
        }
        for (; i < count; ++i) {
            if (values[i] != value) return i;
        }
        return count;
    }

    int first_difference(const std::int32_t* left, const std::int32_t* right, int count) {
        int i = 0;
        for (; i + 16 <= count; i += 16) {
            const __m512i a = _mm512_loadu_si512(
                reinterpret_cast<const void*>(left + i));
            const __m512i b = _mm512_loadu_si512(
                reinterpret_cast<const void*>(right + i));
            const std::uint32_t same = same_lanes(a, b);
            if (same != 0xFFFFu) return i + lowest_bit(~same & 0xFFFFu);
        }
        for (; i < count; ++i) {
            if (left[i] != right[i]) return i;
        }
        return count;
    }

    void pack_nibbles(const std::uint8_t* levels, int count, std::uint8_t* out) {
        int i = 0;
        const __m512i nibble = _mm512_set1_epi8(0x0F);
        // Neighbouring byte weights 1 and 16, so the multiply and add of a byte pair leaves
        // the even level in the low nibble and the odd one in the high nibble.
        const __m512i weights = _mm512_set1_epi16(0x1001);
        for (; i + 64 <= count; i += 64) {
            const __m512i loaded = _mm512_and_si512(
                _mm512_loadu_si512(reinterpret_cast<const void*>(levels + i)), nibble);
            const __m512i merged = _mm512_maddubs_epi16(loaded, weights);
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i / 2),
                _mm512_cvtepi16_epi8(merged));
        }
        // A section row is sixteen levels, so the 64 byte loop never runs for the light
        // engine's own call; the row is merged in one pair of registers instead.
        const __m128i nibble128 = _mm_set1_epi8(0x0F);
        const __m128i low_byte128 = _mm_set1_epi16(0x00FF);
        for (; i + 16 <= count; i += 16) {
            const __m128i loaded = _mm_and_si128(
                _mm_loadu_si128(reinterpret_cast<const __m128i*>(levels + i)), nibble128);
            const __m128i even = _mm_and_si128(loaded, low_byte128);
            const __m128i odd = _mm_slli_epi16(_mm_srli_epi16(loaded, 8), 4);
            const __m128i packed = _mm_packus_epi16(_mm_or_si128(even, odd),
                _mm_setzero_si128());
            _mm_storel_epi64(reinterpret_cast<__m128i*>(out + i / 2), packed);
        }
        for (; i + 1 < count; i += 2) {
            out[i / 2] = static_cast<std::uint8_t>((levels[i] & 0x0F) |
                ((levels[i + 1] & 0x0F) << 4));
        }
        if (i < count) {
            out[i / 2] = static_cast<std::uint8_t>(levels[i] & 0x0F);
        }
    }

    int count_nonzero(const std::uint8_t* values, int count) {
        int total = 0;
        int i = 0;
        const __m512i zero = _mm512_setzero_si512();
        for (; i + 64 <= count; i += 64) {
            const __m512i loaded = _mm512_loadu_si512(
                reinterpret_cast<const void*>(values + i));
            const std::uint64_t empty = _mm512_cmpeq_epi8_mask(loaded, zero);
            total += popcount64(~empty);
        }
        const __m128i zero128 = _mm_setzero_si128();
        for (; i + 16 <= count; i += 16) {
            const __m128i loaded = _mm_loadu_si128(
                reinterpret_cast<const __m128i*>(values + i));
            total += popcount((~static_cast<std::uint32_t>(
                _mm_movemask_epi8(_mm_cmpeq_epi8(loaded, zero128)))) & 0xFFFFu);
        }
        for (; i < count; ++i) {
            if (values[i] != 0) ++total;
        }
        return total;
    }

} // namespace terila::world::simd::avx512

#endif
