#include "world/simd_kernels.hpp"

#include <cstdint>
#include <immintrin.h>

#if TERILA_SIMD_HAVE_AVX2

namespace terila::world::simd::avx2 {

    namespace {

        inline int popcount(std::uint32_t bits) {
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

        inline std::uint32_t same_lanes(__m256i left, __m256i right) {
            return static_cast<std::uint32_t>(
                _mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(left, right))));
        }

    } // namespace

    int count_equal(const std::int32_t* values, int count, std::int32_t value) {
        int total = 0;
        int i = 0;
        const __m256i wanted = _mm256_set1_epi32(value);
        for (; i + 8 <= count; i += 8) {
            const __m256i loaded = _mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(values + i));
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
            __m256i lanes[32];
            for (int k = 0; k < palette_size; ++k) {
                lanes[k] = _mm256_set1_epi32(palette[k]);
            }
            for (; i + 8 <= count; i += 8) {
                const __m256i loaded = _mm256_loadu_si256(
                    reinterpret_cast<const __m256i*>(values + i));
                __m256i index = _mm256_setzero_si256();
                for (int k = 0; k < palette_size; ++k) {
                    const __m256i same = _mm256_cmpeq_epi32(loaded, lanes[k]);
                    index = _mm256_or_si256(_mm256_and_si256(same, _mm256_set1_epi32(k)),
                        _mm256_andnot_si256(same, index));
                }
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i), index);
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
        const __m256i wanted = _mm256_set1_epi32(value);
        for (; i + 8 <= count && i < 16; i += 8) {
            const __m256i loaded = _mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(values + i));
            mask |= (~same_lanes(loaded, wanted) & 0xFFu) << i;
        }
        for (; i < count && i < 16; ++i) {
            if (values[i] != value) mask |= 1u << i;
        }
        return mask;
    }

    int run_length(const std::int32_t* values, int count, std::int32_t value) {
        int i = 0;
        const __m256i wanted = _mm256_set1_epi32(value);
        for (; i + 8 <= count; i += 8) {
            const __m256i loaded = _mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(values + i));
            const std::uint32_t same = same_lanes(loaded, wanted);
            if (same != 0xFFu) return i + lowest_bit(~same & 0xFFu);
        }
        for (; i < count; ++i) {
            if (values[i] != value) return i;
        }
        return count;
    }

    int first_difference(const std::int32_t* left, const std::int32_t* right, int count) {
        int i = 0;
        for (; i + 8 <= count; i += 8) {
            const __m256i a = _mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(left + i));
            const __m256i b = _mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(right + i));
            const std::uint32_t same = same_lanes(a, b);
            if (same != 0xFFu) return i + lowest_bit(~same & 0xFFu);
        }
        for (; i < count; ++i) {
            if (left[i] != right[i]) return i;
        }
        return count;
    }

    void pack_nibbles(const std::uint8_t* levels, int count, std::uint8_t* out) {
        int i = 0;
        const __m256i nibble = _mm256_set1_epi8(0x0F);
        const __m256i low_byte = _mm256_set1_epi16(0x00FF);
        for (; i + 32 <= count; i += 32) {
            const __m256i loaded = _mm256_and_si256(
                _mm256_loadu_si256(reinterpret_cast<const __m256i*>(levels + i)), nibble);
            const __m256i even = _mm256_and_si256(loaded, low_byte);
            const __m256i odd = _mm256_slli_epi16(_mm256_srli_epi16(loaded, 8), 4);
            const __m256i merged = _mm256_or_si256(even, odd);
            // packus works per 128 bit lane, so the two halves go in as they are.
            const __m128i packed = _mm_packus_epi16(_mm256_castsi256_si128(merged),
                _mm256_extracti128_si256(merged, 1));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i / 2), packed);
        }
        // A section row is sixteen levels, so the wide loop alone would send every call to
        // the scalar tail below.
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
        const __m256i zero = _mm256_setzero_si256();
        for (; i + 32 <= count; i += 32) {
            const __m256i loaded = _mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(values + i));
            total += popcount(static_cast<std::uint32_t>(
                ~static_cast<std::uint32_t>(
                    _mm256_movemask_epi8(_mm256_cmpeq_epi8(loaded, zero)))));
        }
        // The same sixteen byte row the light engine asks for, still in registers.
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

} // namespace terila::world::simd::avx2

#endif
