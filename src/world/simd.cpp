#include "world/simd.hpp"
#include "world/simd_kernels.hpp"

#include <atomic>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <immintrin.h>
#include <intrin.h>
#elif defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif

namespace {

    struct Machine {
        bool sse2 = false;
        bool avx2 = false;
        bool avx512 = false;
    };

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))

    Machine detect_machine() {
        Machine cpu;
        int regs[4] = {};
        __cpuid(regs, 0);
        const int max_leaf = regs[0];
        __cpuid(regs, 1);
        cpu.sse2 = (regs[3] & (1 << 26)) != 0;
        const bool osxsave = (regs[2] & (1 << 27)) != 0;
        const bool avx = (regs[2] & (1 << 28)) != 0;
        if (!osxsave || !avx) return cpu;
        // The operating system has to save the wide register state as well, otherwise the
        // instructions fault on the first context switch.
        const unsigned long long state = _xgetbv(0);
        if ((state & 0x6) != 0x6) return cpu;
        if (max_leaf < 7) return cpu;
        __cpuidex(regs, 7, 0);
        cpu.avx2 = (regs[1] & (1 << 5)) != 0;
        const bool avx512f = (regs[1] & (1 << 16)) != 0;
        const bool avx512bw = (regs[1] & (1 << 30)) != 0;
        cpu.avx512 = avx512f && avx512bw && (state & 0xE6) == 0xE6;
        return cpu;
    }

#elif defined(__x86_64__) || defined(__i386__)

    Machine detect_machine() {
        __builtin_cpu_init();
        Machine cpu;
        cpu.sse2 = __builtin_cpu_supports("sse2") != 0;
        cpu.avx2 = __builtin_cpu_supports("avx2") != 0;
        cpu.avx512 = __builtin_cpu_supports("avx512f") != 0 &&
            __builtin_cpu_supports("avx512bw") != 0;
        return cpu;
    }

#else

    Machine detect_machine() {
        return Machine{};
    }

#endif

    const Machine& machine() {
        static const Machine detected = detect_machine();
        return detected;
    }

} // namespace

namespace terila::world::simd {

    namespace {

        // -1 means "whatever this machine and build can do"; a pinned value is the ceiling.
        std::atomic<int> pinned_backend{ -1 };

        Backend widest() {
            const Machine& cpu = machine();
            Backend best = Backend::Scalar;
#if TERILA_SIMD_HAVE_SSE2
            if (cpu.sse2) best = Backend::Sse2;
#endif
#if TERILA_SIMD_HAVE_AVX2
            if (cpu.avx2) best = Backend::Avx2;
#endif
#if TERILA_SIMD_HAVE_AVX512
            if (cpu.avx512) best = Backend::Avx512;
#endif
            return best;
        }

        Backend detected() {
            static const Backend best = widest();
            return best;
        }

    } // namespace

    Backend backend() {
        const int chosen = pinned_backend.load(std::memory_order_relaxed);
        if (chosen >= 0) return static_cast<Backend>(chosen);
        return detected();
    }

    bool available(Backend want) {
        switch (want) {
        case Backend::Scalar:
            return true;
        case Backend::Sse2:
#if TERILA_SIMD_HAVE_SSE2
            return machine().sse2;
#else
            return false;
#endif
        case Backend::Avx2:
#if TERILA_SIMD_HAVE_AVX2
            return machine().avx2;
#else
            return false;
#endif
        case Backend::Avx512:
#if TERILA_SIMD_HAVE_AVX512
            return machine().avx512;
#else
            return false;
#endif
        }
        return false;
    }

    bool pin_backend(Backend want) {
        if (!available(want)) return false;
        pinned_backend.store(static_cast<int>(want), std::memory_order_relaxed);
        return true;
    }

    void unpin_backend() {
        pinned_backend.store(-1, std::memory_order_relaxed);
    }

    const char* backend_name(Backend backend) {
        switch (backend) {
        case Backend::Sse2: return "sse2";
        case Backend::Avx2: return "avx2";
        case Backend::Avx512: return "avx512";
        case Backend::Scalar: break;
        }
        return "scalar";
    }

    int lane_count(Backend backend) {
        switch (backend) {
        case Backend::Sse2: return 4;
        case Backend::Avx2: return 8;
        case Backend::Avx512: return 16;
        case Backend::Scalar: break;
        }
        return 1;
    }

    int count_equal(const std::int32_t* values, int count, std::int32_t value) {
        switch (backend()) {
#if TERILA_SIMD_HAVE_AVX512
        case Backend::Avx512: return avx512::count_equal(values, count, value);
#endif
#if TERILA_SIMD_HAVE_AVX2
        case Backend::Avx2: return avx2::count_equal(values, count, value);
#endif
#if TERILA_SIMD_HAVE_SSE2
        case Backend::Sse2: return sse2::count_equal(values, count, value);
#endif
        default: break;
        }
        return plain::count_equal(values, count, value);
    }

    void map_palette(const std::int32_t* values, int count, const std::int32_t* palette,
        int palette_size, std::int32_t* out) {
        switch (backend()) {
#if TERILA_SIMD_HAVE_AVX512
        case Backend::Avx512:
            return avx512::map_palette(values, count, palette, palette_size, out);
#endif
#if TERILA_SIMD_HAVE_AVX2
        case Backend::Avx2:
            return avx2::map_palette(values, count, palette, palette_size, out);
#endif
#if TERILA_SIMD_HAVE_SSE2
        case Backend::Sse2:
            return sse2::map_palette(values, count, palette, palette_size, out);
#endif
        default: break;
        }
        plain::map_palette(values, count, palette, palette_size, out);
    }

    std::uint32_t non_equal_mask(const std::int32_t* values, int count, std::int32_t value) {
        switch (backend()) {
#if TERILA_SIMD_HAVE_AVX512
        case Backend::Avx512: return avx512::non_equal_mask(values, count, value);
#endif
#if TERILA_SIMD_HAVE_AVX2
        case Backend::Avx2: return avx2::non_equal_mask(values, count, value);
#endif
#if TERILA_SIMD_HAVE_SSE2
        case Backend::Sse2: return sse2::non_equal_mask(values, count, value);
#endif
        default: break;
        }
        return plain::non_equal_mask(values, count, value);
    }

    int run_length(const std::int32_t* values, int count, std::int32_t value) {
        switch (backend()) {
#if TERILA_SIMD_HAVE_AVX512
        case Backend::Avx512: return avx512::run_length(values, count, value);
#endif
#if TERILA_SIMD_HAVE_AVX2
        case Backend::Avx2: return avx2::run_length(values, count, value);
#endif
#if TERILA_SIMD_HAVE_SSE2
        case Backend::Sse2: return sse2::run_length(values, count, value);
#endif
        default: break;
        }
        return plain::run_length(values, count, value);
    }

    int first_difference(const std::int32_t* left, const std::int32_t* right, int count) {
        switch (backend()) {
#if TERILA_SIMD_HAVE_AVX512
        case Backend::Avx512: return avx512::first_difference(left, right, count);
#endif
#if TERILA_SIMD_HAVE_AVX2
        case Backend::Avx2: return avx2::first_difference(left, right, count);
#endif
#if TERILA_SIMD_HAVE_SSE2
        case Backend::Sse2: return sse2::first_difference(left, right, count);
#endif
        default: break;
        }
        return plain::first_difference(left, right, count);
    }

    void pack_nibbles(const std::uint8_t* levels, int count, std::uint8_t* out) {
        switch (backend()) {
#if TERILA_SIMD_HAVE_AVX512
        case Backend::Avx512: return avx512::pack_nibbles(levels, count, out);
#endif
#if TERILA_SIMD_HAVE_AVX2
        case Backend::Avx2: return avx2::pack_nibbles(levels, count, out);
#endif
#if TERILA_SIMD_HAVE_SSE2
        case Backend::Sse2: return sse2::pack_nibbles(levels, count, out);
#endif
        default: break;
        }
        plain::pack_nibbles(levels, count, out);
    }

    int count_nonzero(const std::uint8_t* values, int count) {
        switch (backend()) {
#if TERILA_SIMD_HAVE_AVX512
        case Backend::Avx512: return avx512::count_nonzero(values, count);
#endif
#if TERILA_SIMD_HAVE_AVX2
        case Backend::Avx2: return avx2::count_nonzero(values, count);
#endif
#if TERILA_SIMD_HAVE_SSE2
        case Backend::Sse2: return sse2::count_nonzero(values, count);
#endif
        default: break;
        }
        return plain::count_nonzero(values, count);
    }

} // namespace terila::world::simd
