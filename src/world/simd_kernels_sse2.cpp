#include "world/simd_kernels.hpp"

#include <cstdint>
#include <emmintrin.h>

#if TERILA_SIMD_HAVE_SSE2

namespace terila::world::simd::sse2 {

    namespace {

        inline int popcount(std::uint32_t bits) {
            int count = 0;
            while (bits != 0) {
                bits &= bits - 1;
                ++count;
            }
            return count;
        }

        // Index of the lowest set bit, so a lane mask says which lane broke a run or a match.
        inline int lowest_bit(std::uint32_t bits) {
            return popcount((bits & (~bits + 1u)) - 1u);
        }

        inline std::uint32_t same_lanes(__m128i left, __m128i right) {
            return static_cast<std::uint32_t>(
                _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(left, right))));
        }

    } // namespace

    int count_equal(const std::int32_t* values, int count, std::int32_t value) {
        int total = 0;
        int i = 0;
        const __m128i wanted = _mm_set1_epi32(value);
        for (; i + 4 <= count; i += 4) {
            const __m128i loaded = _mm_loadu_si128(
                reinterpret_cast<const __m128i*>(values + i));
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
            __m128i lanes[32];
            for (int k = 0; k < palette_size; ++k) {
                lanes[k] = _mm_set1_epi32(palette[k]);
            }
            for (; i + 4 <= count; i += 4) {
                const __m128i loaded = _mm_loadu_si128(
                    reinterpret_cast<const __m128i*>(values + i));
                __m128i index = _mm_setzero_si128();
                // The palette names distinct states, so at most one entry matches a lane and
                // a later match overwriting an earlier one never happens.
                for (int k = 0; k < palette_size; ++k) {
                    const __m128i same = _mm_cmpeq_epi32(loaded, lanes[k]);
                    index = _mm_or_si128(_mm_and_si128(same, _mm_set1_epi32(k)),
                        _mm_andnot_si128(same, index));
                }
                _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), index);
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
        const __m128i wanted = _mm_set1_epi32(value);
        for (; i + 4 <= count && i < 16; i += 4) {
            const __m128i loaded = _mm_loadu_si128(
                reinterpret_cast<const __m128i*>(values + i));
            mask |= (~same_lanes(loaded, wanted) & 0xFu) << i;
        }
        for (; i < count && i < 16; ++i) {
            if (values[i] != value) mask |= 1u << i;
        }
        return mask;
    }

    int run_length(const std::int32_t* values, int count, std::int32_t value) {
        int i = 0;
        const __m128i wanted = _mm_set1_epi32(value);
        for (; i + 4 <= count; i += 4) {
            const __m128i loaded = _mm_loadu_si128(
                reinterpret_cast<const __m128i*>(values + i));
            const std::uint32_t same = same_lanes(loaded, wanted);
            if (same != 0xFu) return i + lowest_bit(~same & 0xFu);
        }
        for (; i < count; ++i) {
            if (values[i] != value) return i;
        }
        return count;
    }

    int first_difference(const std::int32_t* left, const std::int32_t* right, int count) {
        int i = 0;
        for (; i + 4 <= count; i += 4) {
            const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(left + i));
            const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(right + i));
            const std::uint32_t same = same_lanes(a, b);
            if (same != 0xFu) return i + lowest_bit(~same & 0xFu);
        }
        for (; i < count; ++i) {
            if (left[i] != right[i]) return i;
        }
        return count;
    }

    void pack_nibbles(const std::uint8_t* levels, int count, std::uint8_t* out) {
        int i = 0;
        const __m128i nibble = _mm_set1_epi8(0x0F);
        const __m128i low_byte = _mm_set1_epi16(0x00FF);
        for (; i + 16 <= count; i += 16) {
            // Two levels per output byte: the even byte moves down whole and the odd byte
            // moves up four bits, so one or merges the pair.
            const __m128i loaded = _mm_and_si128(
                _mm_loadu_si128(reinterpret_cast<const __m128i*>(levels + i)), nibble);
            const __m128i even = _mm_and_si128(loaded, low_byte);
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
        const __m128i zero = _mm_setzero_si128();
        for (; i + 16 <= count; i += 16) {
            const __m128i loaded = _mm_loadu_si128(
                reinterpret_cast<const __m128i*>(values + i));
            const std::uint32_t empty = static_cast<std::uint32_t>(
                _mm_movemask_epi8(_mm_cmpeq_epi8(loaded, zero)));
            total += popcount((~empty) & 0xFFFFu);
        }
        for (; i < count; ++i) {
            if (values[i] != 0) ++total;
        }
        return total;
    }

} // namespace terila::world::simd::sse2

#endif
