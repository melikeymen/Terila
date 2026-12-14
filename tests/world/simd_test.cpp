#include <gtest/gtest.h>

#include "world/simd.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {

    using terila::world::simd::Backend;

    std::uint32_t next_random(std::uint32_t& seed) {
        seed = seed * 1664525u + 1013904223u;
        return seed >> 8;
    }

    // Every set this build carries and this machine can run, widest last.
    std::vector<Backend> runnable_backends() {
        std::vector<Backend> sets{ Backend::Scalar };
        for (const Backend candidate : { Backend::Sse2, Backend::Avx2, Backend::Avx512 }) {
            if (terila::world::simd::available(candidate)) {
                sets.push_back(candidate);
            }
        }
        return sets;
    }

} // namespace

// The layer exists to make the world faster without changing a single byte of it, so every
// set has to answer exactly like the plain loops on data of every awkward size: shorter than
// one vector, one short of it, unaligned by one entry, and a full section.
TEST(SimdLayer, EveryBackendAgreesWithTheScalarReference) {
    using namespace terila::world::simd;

    std::uint32_t seed = 20261203;
    std::vector<std::int32_t> values(4097);
    for (auto& value : values) {
        value = static_cast<std::int32_t>(next_random(seed) % 24u);
    }
    std::vector<std::uint8_t> levels(4097);
    for (auto& level : levels) {
        level = static_cast<std::uint8_t>(next_random(seed) % 16u);
    }

    std::vector<std::vector<std::int32_t>> palettes{
        { 0 },
        { 0, 1 },
        { 0, 1, 2, 3 },
        { 0, 1, 2, 3, 5, 7, 11, 13 },
        { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
    };
    {
        // One palette past the width the vector sets keep in registers, so the kernel's own
        // fallback runs at every level.
        std::vector<std::int32_t> wide;
        for (std::int32_t k = 0; k < 40; ++k) wide.push_back(k);
        palettes.push_back(wide);
    }

    const std::vector<int> sizes{ 0, 1, 2, 3, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64,
        65, 129, 256, 4096 };

    const std::vector<Backend> sets = runnable_backends();
    ASSERT_FALSE(sets.empty());

    for (const Backend set : sets) {
        ASSERT_TRUE(pin_backend(set)) << backend_name(set);
        EXPECT_EQ(backend(), set);

        for (const int size : sizes) {
            for (int shift = 0; shift < 2; ++shift) {
                const std::int32_t* window = values.data() + shift;
                const std::uint8_t* bytes = levels.data() + shift;

                EXPECT_EQ(count_equal(window, size, 3), plain::count_equal(window, size, 3))
                    << backend_name(set) << " count size " << size << " shift " << shift;
                EXPECT_EQ(count_equal(window, size, 99), plain::count_equal(window, size, 99))
                    << backend_name(set) << " count miss size " << size;
                EXPECT_EQ(non_equal_mask(window, size, 3),
                    plain::non_equal_mask(window, size, 3))
                    << backend_name(set) << " mask size " << size;

                std::vector<std::int32_t> expected(static_cast<std::size_t>(size), -1);
                std::vector<std::int32_t> actual(static_cast<std::size_t>(size), -1);
                for (const auto& palette : palettes) {
                    plain::map_palette(window, size, palette.data(),
                        static_cast<int>(palette.size()), expected.data());
                    map_palette(window, size, palette.data(), static_cast<int>(palette.size()),
                        actual.data());
                    EXPECT_EQ(expected, actual) << backend_name(set) << " palette "
                                                << palette.size() << " size " << size;
                }

                std::vector<std::int32_t> runs(static_cast<std::size_t>(size) + 2, 9);
                const int planted = size / 2;
                for (int i = 0; i < planted; ++i) {
                    runs[static_cast<std::size_t>(i)] = 7;
                }
                EXPECT_EQ(run_length(runs.data(), size, 7), plain::run_length(runs.data(), size, 7))
                    << backend_name(set) << " run size " << size;

                std::vector<std::int32_t> left(static_cast<std::size_t>(size), 4);
                std::vector<std::int32_t> right = left;
                if (size > 0) {
                    right[static_cast<std::size_t>(size - 1)] = 5;
                }
                EXPECT_EQ(first_difference(left.data(), right.data(), size),
                    plain::first_difference(left.data(), right.data(), size))
                    << backend_name(set) << " difference size " << size;

                std::vector<std::uint8_t> packed_expected(static_cast<std::size_t>(size) + 1, 0);
                std::vector<std::uint8_t> packed_actual(static_cast<std::size_t>(size) + 1, 0);
                plain::pack_nibbles(bytes, size, packed_expected.data());
                pack_nibbles(bytes, size, packed_actual.data());
                EXPECT_EQ(packed_expected, packed_actual)
                    << backend_name(set) << " nibbles size " << size;

                EXPECT_EQ(count_nonzero(bytes, size), plain::count_nonzero(bytes, size))
                    << backend_name(set) << " nonzero size " << size;
            }
        }
    }

    unpin_backend();
}

// A pin above the machine is refused instead of trusted: running an AVX-512 kernel on a CPU
// without it faults, and only the layer knows the difference.
TEST(SimdLayer, RefusesASetTheMachineCannotRun) {
    using namespace terila::world::simd;

    const Backend before = backend();
    for (const Backend candidate : { Backend::Sse2, Backend::Avx2, Backend::Avx512 }) {
        EXPECT_EQ(pin_backend(candidate), available(candidate)) << backend_name(candidate);
        unpin_backend();
    }
    EXPECT_TRUE(pin_backend(Backend::Scalar));
    EXPECT_EQ(backend(), Backend::Scalar);
    unpin_backend();
    EXPECT_EQ(backend(), before);
}

// What each set buys on one section's worth of state. Run with TERILA_BENCH=1; the numbers
// are the layer alone, not a chunk generation, so they say which kernel is faster and
// nothing about the server as a whole.
TEST(WorldgenPackingBench, Backends) {
    using namespace terila::world::simd;

    if (std::getenv("TERILA_BENCH") == nullptr) {
        return;
    }

    std::uint32_t seed = 987654321u;
    std::vector<std::int32_t> values(4096);
    for (auto& value : values) {
        value = static_cast<std::int32_t>(next_random(seed) % 24u);
    }
    std::vector<std::uint8_t> levels(4096);
    for (auto& level : levels) {
        level = static_cast<std::uint8_t>(next_random(seed) % 16u);
    }
    const std::int32_t palette[8] = { 0, 1, 5, 9, 12, 17, 21, 23 };
    constexpr int kRounds = 1000;
    std::vector<std::int32_t> mapped(4096, 0);
    std::vector<std::int32_t> other = values;
    other[4095] = -1;
    std::vector<std::uint8_t> packed(2048, 0);
    // The light engine packs one sixteen byte section row per call, not a whole section, so
    // the same kernels are timed at the size they are really asked for.
    const std::uint8_t* row = levels.data();
    std::vector<std::uint8_t> row_packed(8, 0);

    const auto time = [](auto&& body) {
        const auto start = std::chrono::steady_clock::now();
        body();
        return std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
    };

    std::cout << "simd layer, " << kRounds << " rounds over 4096 cells" << std::endl;
    for (const Backend set : runnable_backends()) {
        ASSERT_TRUE(pin_backend(set));
        const double counts = time([&] {
            int total = 0;
            for (int round = 0; round < kRounds; ++round) {
                total += count_equal(values.data(), 4096, 0);
                total += count_equal(values.data(), 4096, 1);
            }
            ASSERT_GE(total, 0);
        });
        const double maps = time([&] {
            for (int round = 0; round < kRounds; ++round) {
                map_palette(values.data(), 4096, palette, 8, mapped.data());
            }
        });
        const double compares = time([&] {
            for (int round = 0; round < kRounds; ++round) {
                ASSERT_EQ(first_difference(values.data(), other.data(), 4096), 4095);
            }
        });
        const double nibbles = time([&] {
            for (int round = 0; round < kRounds; ++round) {
                pack_nibbles(levels.data(), 4096, packed.data());
            }
        });
        const double rows = time([&] {
            int total = 0;
            for (int round = 0; round < kRounds; ++round) {
                total += count_nonzero(row, 16);
                pack_nibbles(row, 16, row_packed.data());
            }
            ASSERT_GE(total, 0);
        });
        std::cout << "  " << backend_name(set) << " (" << lane_count(set) << " lanes): "
                  << "count " << counts << " ms, map " << maps << " ms, compare "
                  << compares << " ms, nibbles " << nibbles << " ms, rows " << rows
                  << " ms" << std::endl;
    }
    unpin_backend();
}
