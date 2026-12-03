#pragma once

// The vector layer the chunk packing loops are written against: four 32 bit lanes where the
// target has SSE2, which every x64 build does, and the same answers in scalar form
// everywhere else. Only integer work lives here, so a vector result equals the scalar one
// bit for bit and the encoded chunk never depends on which path ran.

#include <cstddef>
#include <cstdint>

#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE2__) || defined(__x86_64__)
#include <emmintrin.h>
#define TERILA_SIMD_SSE2 1
#else
#define TERILA_SIMD_SSE2 0
#endif

namespace terila::world::simd {

    inline constexpr int kWidth = TERILA_SIMD_SSE2 ? 4 : 1;

    namespace detail {

        inline int popcount(std::uint32_t bits) {
            int count = 0;
            while (bits != 0) {
                bits &= bits - 1;
                ++count;
            }
            return count;
        }

    } // namespace detail

    // How many of the `count` entries hold `value`.
    inline int count_equal(const std::int32_t* values, int count, std::int32_t value) {
        int total = 0;
        int i = 0;
#if TERILA_SIMD_SSE2
        const __m128i wanted = _mm_set1_epi32(value);
        for (; i + 4 <= count; i += 4) {
            const __m128i loaded = _mm_loadu_si128(
                reinterpret_cast<const __m128i*>(values + i));
            const __m128i same = _mm_cmpeq_epi32(loaded, wanted);
            total += detail::popcount(static_cast<std::uint32_t>(
                _mm_movemask_ps(_mm_castsi128_ps(same))));
        }
#endif
        for (; i < count; ++i) {
            if (values[i] == value) ++total;
        }
        return total;
    }

    // The palette index of every entry, written to `out`. `palette` holds every value the
    // caller counts on finding, in the order the packed indices address it.
    inline void map_palette(const std::int32_t* values, int count, const std::int32_t* palette,
        int palette_size, std::int32_t* out) {
        int i = 0;
#if TERILA_SIMD_SSE2
        if (palette_size > 0 && palette_size <= 32) {
            __m128i lanes[32];
            for (int k = 0; k < palette_size; ++k) {
                lanes[k] = _mm_set1_epi32(palette[k]);
            }
            for (; i + 4 <= count; i += 4) {
                const __m128i loaded = _mm_loadu_si128(
                    reinterpret_cast<const __m128i*>(values + i));
                __m128i index = _mm_setzero_si128();
                // A later entry wins over an earlier one exactly when it matches, which is
                // what the scalar search returning the first match also does: the entries are
                // distinct, so only one of them can match a value.
                for (int k = 0; k < palette_size; ++k) {
                    const __m128i same = _mm_cmpeq_epi32(loaded, lanes[k]);
                    index = _mm_or_si128(_mm_and_si128(same, _mm_set1_epi32(k)),
                        _mm_andnot_si128(same, index));
                }
                _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), index);
            }
        }
#endif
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

    // Bit i of the result is set when values[i] is not `value`, for up to sixteen entries.
    // The heightmap scan reads a row of a chunk with it and stops looking at a column once
    // its bit is set.
    inline std::uint32_t non_equal_mask(const std::int32_t* values, int count,
        std::int32_t value) {
        std::uint32_t mask = 0;
        int i = 0;
#if TERILA_SIMD_SSE2
        const __m128i wanted = _mm_set1_epi32(value);
        for (; i + 4 <= count && i < 16; i += 4) {
            const __m128i loaded = _mm_loadu_si128(
                reinterpret_cast<const __m128i*>(values + i));
            const __m128i same = _mm_cmpeq_epi32(loaded, wanted);
            const std::uint32_t equal = static_cast<std::uint32_t>(
                _mm_movemask_ps(_mm_castsi128_ps(same)));
            mask |= (~equal & 0xFu) << i;
        }
#endif
        for (; i < count && i < 16; ++i) {
            if (values[i] != value) mask |= 1u << i;
        }
        return mask;
    }

} // namespace terila::world::simd
