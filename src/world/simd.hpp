#pragma once

// The integer vector layer the world code is written against. One scalar reference set, an
// SSE2 set on every x86 build, and AVX2 and AVX-512 sets that are picked at run time when the
// machine can run them. Only integer work lives here, so every set answers with the same
// bits and the encoded chunk, the light arrays and the packed sections never depend on which
// one ran.

#include <cstddef>
#include <cstdint>

namespace terila::world::simd {

    enum class Backend : std::uint8_t { Scalar = 0, Sse2 = 1, Avx2 = 2, Avx512 = 3 };

    // The set the dispatched kernels use: the widest one this build carries and this machine
    // can run, unless a caller pinned a narrower one.
    Backend backend();

    // Whether that set is both compiled in and runnable here.
    bool available(Backend backend);

    // Lowers the layer to one set, for a test that compares the sets or a benchmark that
    // times them. Pinning above what the machine has is refused, so no kernel can run on a
    // CPU that does not carry its instructions. Scalar is always accepted.
    bool pin_backend(Backend backend);
    void unpin_backend();

    const char* backend_name(Backend backend);

    // Lanes of 32 bit integer work one step of that set covers.
    int lane_count(Backend backend);

    // The reference every other set is checked against: plain loops, no intrinsics.
    namespace plain {

        inline int count_equal(const std::int32_t* values, int count, std::int32_t value) {
            int total = 0;
            for (int i = 0; i < count; ++i) {
                if (values[i] == value) ++total;
            }
            return total;
        }

        // The palette index of every entry. `palette` holds distinct values and the first
        // match wins; an entry the palette does not name becomes zero.
        inline void map_palette(const std::int32_t* values, int count, const std::int32_t* palette,
            int palette_size, std::int32_t* out) {
            for (int i = 0; i < count; ++i) {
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

        // Bit i is set when values[i] is not `value`, for the first sixteen entries.
        inline std::uint32_t non_equal_mask(const std::int32_t* values, int count,
            std::int32_t value) {
            std::uint32_t mask = 0;
            for (int i = 0; i < count && i < 16; ++i) {
                if (values[i] != value) mask |= 1u << i;
            }
            return mask;
        }

        // How many leading entries hold `value`.
        inline int run_length(const std::int32_t* values, int count, std::int32_t value) {
            int length = 0;
            while (length < count && values[length] == value) ++length;
            return length;
        }

        // The index of the first entry the two arrays disagree on, or `count` when they match.
        inline int first_difference(const std::int32_t* left, const std::int32_t* right,
            int count) {
            for (int i = 0; i < count; ++i) {
                if (left[i] != right[i]) return i;
            }
            return count;
        }

        // Two levels per byte, the even one in the low nibble and the odd one in the high
        // nibble, which is the layout the client reads a light array in.
        inline void pack_nibbles(const std::uint8_t* levels, int count, std::uint8_t* out) {
            int i = 0;
            for (; i + 1 < count; i += 2) {
                out[i / 2] = static_cast<std::uint8_t>((levels[i] & 0x0F) |
                    ((levels[i + 1] & 0x0F) << 4));
            }
            if (i < count) {
                out[i / 2] = static_cast<std::uint8_t>(levels[i] & 0x0F);
            }
        }

        inline int count_nonzero(const std::uint8_t* values, int count) {
            int total = 0;
            for (int i = 0; i < count; ++i) {
                if (values[i] != 0) ++total;
            }
            return total;
        }

    } // namespace plain

    int count_equal(const std::int32_t* values, int count, std::int32_t value);
    void map_palette(const std::int32_t* values, int count, const std::int32_t* palette,
        int palette_size, std::int32_t* out);
    std::uint32_t non_equal_mask(const std::int32_t* values, int count, std::int32_t value);
    int run_length(const std::int32_t* values, int count, std::int32_t value);
    int first_difference(const std::int32_t* left, const std::int32_t* right, int count);
    void pack_nibbles(const std::uint8_t* levels, int count, std::uint8_t* out);
    int count_nonzero(const std::uint8_t* values, int count);

} // namespace terila::world::simd
