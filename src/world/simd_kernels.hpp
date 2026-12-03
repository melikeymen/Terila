#pragma once

// The per-instruction-set entry points behind simd.hpp. Each set is compiled into its own
// translation unit with the flags that set needs, so no caller of the layer ever has to be
// built for a wider instruction set than the machine it will run on.

#include <cstdint>

#ifndef TERILA_SIMD_HAVE_SSE2
#define TERILA_SIMD_HAVE_SSE2 0
#endif
#ifndef TERILA_SIMD_HAVE_AVX2
#define TERILA_SIMD_HAVE_AVX2 0
#endif
#ifndef TERILA_SIMD_HAVE_AVX512
#define TERILA_SIMD_HAVE_AVX512 0
#endif

namespace terila::world::simd {

#if TERILA_SIMD_HAVE_SSE2
    namespace sse2 {

        int count_equal(const std::int32_t* values, int count, std::int32_t value);
        void map_palette(const std::int32_t* values, int count, const std::int32_t* palette,
            int palette_size, std::int32_t* out);
        std::uint32_t non_equal_mask(const std::int32_t* values, int count, std::int32_t value);
        int run_length(const std::int32_t* values, int count, std::int32_t value);
        int first_difference(const std::int32_t* left, const std::int32_t* right, int count);
        void pack_nibbles(const std::uint8_t* levels, int count, std::uint8_t* out);
        int count_nonzero(const std::uint8_t* values, int count);

    } // namespace sse2
#endif

#if TERILA_SIMD_HAVE_AVX2
    namespace avx2 {

        int count_equal(const std::int32_t* values, int count, std::int32_t value);
        void map_palette(const std::int32_t* values, int count, const std::int32_t* palette,
            int palette_size, std::int32_t* out);
        std::uint32_t non_equal_mask(const std::int32_t* values, int count, std::int32_t value);
        int run_length(const std::int32_t* values, int count, std::int32_t value);
        int first_difference(const std::int32_t* left, const std::int32_t* right, int count);
        void pack_nibbles(const std::uint8_t* levels, int count, std::uint8_t* out);
        int count_nonzero(const std::uint8_t* values, int count);

    } // namespace avx2
#endif

#if TERILA_SIMD_HAVE_AVX512
    namespace avx512 {

        int count_equal(const std::int32_t* values, int count, std::int32_t value);
        void map_palette(const std::int32_t* values, int count, const std::int32_t* palette,
            int palette_size, std::int32_t* out);
        std::uint32_t non_equal_mask(const std::int32_t* values, int count, std::int32_t value);
        int run_length(const std::int32_t* values, int count, std::int32_t value);
        int first_difference(const std::int32_t* left, const std::int32_t* right, int count);
        void pack_nibbles(const std::uint8_t* levels, int count, std::uint8_t* out);
        int count_nonzero(const std::uint8_t* values, int count);

    } // namespace avx512
#endif

} // namespace terila::world::simd
