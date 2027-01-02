#pragma once

// server.properties holds the Minecraft-facing settings; how much of the machine the
// process may use is a different question. That half lives in configs/terila.config, which
// is written once on the first start and read back afterwards: the chunk pool, the chunk
// caches and the working-set cap all take their numbers from it.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>

namespace terila::config {

    // The file written inside the configs directory.
    inline constexpr const char* kRuntimeConfigFile = "terila.config";

    // Where the terrain's density field is evaluated. `Auto` asks the device once at start
    // and keeps the CPU when no OpenCL device can run the kernel; `Gpu` does the same but
    // also warns, because the operator asked for the device by name.
    enum class WorldgenBackend {
        Cpu,
        Gpu,
        Auto,
    };

    inline constexpr const char* worldgen_backend_name(WorldgenBackend backend) noexcept {
        switch (backend) {
        case WorldgenBackend::Gpu: return "gpu";
        case WorldgenBackend::Auto: return "auto";
        default: return "cpu";
        }
    }

    // Unknown spellings answer Cpu, which is also the default: a typo must not silently
    // turn the device path on.
    inline WorldgenBackend parse_worldgen_backend(std::string_view text) noexcept {
        if (text == "gpu") return WorldgenBackend::Gpu;
        if (text == "auto") return WorldgenBackend::Auto;
        return WorldgenBackend::Cpu;
    }

    // How cached columns are kept in memory. Lz4 stores the block arrays and the wire
    // payload compressed, which trades some hit latency for a much smaller cache.
    enum class CacheCompression {
        None,
        Lz4,
    };

    inline constexpr const char* cache_compression_name(CacheCompression mode) noexcept {
        return mode == CacheCompression::Lz4 ? "lz4" : "none";
    }

    inline CacheCompression parse_cache_compression(std::string_view text) noexcept {
        if (text == "lz4" || text == "on" || text == "true" || text == "1") {
            return CacheCompression::Lz4;
        }
        return CacheCompression::None;
    }

    // Sizes of the worldgen memo tables. Each field matches the same named field in the
    // generator's cache config, so main copies them straight across at startup.
    struct WorldgenCacheConfig {
        std::size_t surface_height_slots = 131072;
        std::size_t raw_biome_slots = 8192;
        std::size_t block_biome_slots = 16384;
        std::size_t carver_biome_slots = 2048;
        std::size_t column_sets = 2048;
        std::size_t ore_biome_quarter = 8;
        std::size_t ore_height_slots = 4096;
        std::size_t retain_margin = 64;
        std::size_t block_sample_slots = 262144;
        std::size_t cell_slots = 16384;
        std::size_t grid_slots = 32;
        std::size_t mask_slots = 2;
        std::size_t terrain_slots = 128;
        std::size_t climate_slots = 4096;
        std::size_t depth_column_slots = 2048;
        std::size_t structure_plan_slots = 256;
        std::size_t density_column_slots = 1024;
        std::size_t dense_lattices = 6;
    };

    // Tuning for the connection layer. Each field matches the same named field in the
    // network config, so main copies them straight across at startup.
    struct NetworkConfig {
        std::size_t max_read_bytes = 4 * 1024 * 1024;
        std::size_t chunks_per_batch = 8;
        std::size_t chunk_group_bytes = 64 * 1024;
        std::size_t max_write_queue = 8;
        std::size_t max_write_pool = 64;
        std::size_t max_pending_saves = 512;
    };

    // Sizes of the light engine memos. Each field matches the same named field in the light
    // cache config, so main copies them straight across at startup.
    struct LightCacheConfig {
        std::size_t rule_memo_slots = 4096;
        std::size_t property_memo_slots = 128;
    };

    struct RuntimeConfig {
        // Ceiling for the memory the server keeps around, in MiB. 0 disables the ceiling,
        // which leaves the caches on their sizing default.
        std::size_t max_memory_mb = 2048;
        // Memory kept free for the rest of the machine, in MiB. The chunk caches leave
        // this much of the ceiling unused. 0 disables the reserve.
        std::size_t min_memory_mb = 256;

        // Chunk generation workers. The pool starts between the two: never fewer than the
        // minimum, never more than the maximum. The ceiling is generous because a join has
        // to generate the whole view distance at once.
        unsigned max_threads = 16;
        unsigned min_threads = 2;

        // Where the chunk density field is evaluated. Cpu keeps everything on the workers.
        WorldgenBackend worldgen_backend = WorldgenBackend::Cpu;

        // Chunk cache tuning. A zero byte ceiling or column count derives its value from
        // the memory budget; compression defaults to Lz4 so a fresh config is memory-lean.
        std::size_t cache_max_mb = 0;
        std::size_t cache_columns = 0;
        CacheCompression cache_compression = CacheCompression::Lz4;

        // Sizes of the worldgen memo tables. The defaults are the tuned values the generator
        // ships with; the config file lets an operator trade memory for cache hit rate.
        WorldgenCacheConfig worldgen_cache;

        // Sizes of the light engine memos.
        LightCacheConfig light_cache;

        // Connection layer tuning.
        NetworkConfig network;

        // What the caches may actually spend: the ceiling minus the reserve.
        std::size_t usable_memory_mb() const noexcept;

        // The worker count the pool starts with. One core is left to the io thread, so the
        // pool derives from the machine instead of always taking the maximum.
        unsigned worker_threads() const noexcept;
    };

    // The text of a freshly written terila.config, with the given values in place.
    std::string default_runtime_config_text(const RuntimeConfig& config);

    // Creates `directory` when it is missing and writes terila.config inside it when that
    // file is missing. An existing config is never rewritten. `written` receives the path
    // that was created, or stays empty when nothing had to be written.
    bool ensure_runtime_config(const std::filesystem::path& directory,
        const RuntimeConfig& defaults, std::filesystem::path* written = nullptr);

    // Reads the file; a missing or unreadable file leaves `out` untouched, and values out
    // of range fall back to the defaults with a warning.
    bool load_runtime_config(RuntimeConfig& out, const std::filesystem::path& path);

    // Applies the ceiling to the process working set where the platform allows it. The
    // caches are already sized from it, so a refusal only costs the hard cap.
    void apply_memory_limits(const RuntimeConfig& config);

    // How many columns one dimension's cache may hold inside the memory budget. A cached
    // column costs its block array plus its encoded payload, so the fit is computed from
    // the section count instead of guessing a count per view distance.
    std::size_t chunk_cache_capacity(const RuntimeConfig& config, int sections);

    // The byte ceiling one dimension's cache may hold inside the memory budget. The count
    // fit above assumes an average payload size; this caps the real total so a run of
    // larger-than-estimated columns cannot push the cache past its share.
    std::size_t chunk_cache_max_bytes(const RuntimeConfig& config);

    namespace detail {

        // Below this a ceiling is nonsense for a server that holds a world in memory.
        inline constexpr std::size_t kMinMemoryMb = 256;
        // 1 TiB: anything above this is a typo, not a limit.
        inline constexpr std::size_t kMaxMemoryMb = std::size_t{ 1 } << 20;
        inline constexpr unsigned kMinThreads = 1;
        inline constexpr unsigned kMaxThreads = 64;
        inline constexpr std::size_t kMaxCacheColumns = 65536;
        inline constexpr std::size_t kMinFastSlots = 64;
        inline constexpr std::size_t kMaxFastSlots = std::size_t{ 1 } << 21;
        inline constexpr std::size_t kMinCellSlots = 256;
        inline constexpr std::size_t kMaxCellSlots = std::size_t{ 1 } << 20;
        inline constexpr std::size_t kMaxBlockSlots = std::size_t{ 1 } << 22;
        inline constexpr std::size_t kMinColumnSets = 64;
        inline constexpr std::size_t kMaxColumnSets = 16384;
        inline constexpr std::size_t kMaxGridSlots = 512;
        inline constexpr std::size_t kMaxMaskSlots = 16;
        inline constexpr std::size_t kMaxTerrainSlots = 1024;
        inline constexpr std::size_t kMaxClimateSlots = std::size_t{ 1 } << 20;
        inline constexpr std::size_t kMaxDepthColumnSlots = std::size_t{ 1 } << 18;
        inline constexpr std::size_t kMaxStructurePlanSlots = 65536;
        inline constexpr std::size_t kMaxDensityColumnSlots = std::size_t{ 1 } << 16;
        inline constexpr std::size_t kMaxDenseLattices = 32;
        inline constexpr std::size_t kMaxLightRuleSlots = std::size_t{ 1 } << 16;
        inline constexpr std::size_t kMaxLightPropertySlots = 4096;
        inline constexpr std::size_t kMinReadBytes = 64 * 1024;
        inline constexpr std::size_t kMaxReadBytes = 64 * 1024 * 1024;
        inline constexpr std::size_t kMaxChunksPerBatch = 64;
        inline constexpr std::size_t kMinChunkGroupBytes = 4 * 1024;
        inline constexpr std::size_t kMaxChunkGroupBytes = 1024 * 1024;
        inline constexpr std::size_t kMaxWriteQueueLimit = 64;
        inline constexpr std::size_t kMaxWritePoolLimit = 512;
        inline constexpr std::size_t kMinPendingSaves = 16;
        inline constexpr std::size_t kMaxPendingSavesLimit = 4096;

        // Rounds a size up to a power of two inside the range, because the memo tables index
        // with a mask. `maximum` must itself be a power of two.
        inline std::size_t pow2_in_range(std::size_t value, std::size_t minimum,
            std::size_t maximum) {
            value = std::clamp(value, minimum, maximum);
            std::size_t rounded = 1;
            while (rounded < value && rounded < maximum) {
                rounded <<= 1;
            }
            return std::min(rounded, maximum);
        }
        // LZ4 cuts a cached column to roughly a quarter of its raw estimate, so the count
        // fit uses that ratio while the byte ceiling still tracks the real total.
        inline constexpr std::size_t kCompressedEstimateDivisor = 4;

        // The budget used when the ceiling is disabled: the same 2 GiB a first start writes.
        inline constexpr std::size_t kSizingDefaultMb = 2048;

        // The chunk cache gets a third of the usable budget; the generators, the save
        // queues and the connections share the rest.
        inline constexpr std::size_t kCacheShares = 3;

        // A column of block states plus its encoded payload, which is what a cache entry
        // actually holds. The payload is estimated at 96 KiB, the size of an overworld
        // column with its light.
        inline constexpr std::size_t kEncodedBytesEstimate = 96 * 1024;

        inline void sanitize(RuntimeConfig& config) {
            if (config.max_memory_mb != 0) {
                config.max_memory_mb = std::clamp(config.max_memory_mb, kMinMemoryMb, kMaxMemoryMb);
            }
            if (config.min_memory_mb >= config.max_memory_mb && config.max_memory_mb != 0) {
                config.min_memory_mb = config.max_memory_mb / 4;
            }
            if (config.max_threads == 0) {
                config.max_threads = 1;
            }
            config.max_threads = std::clamp(config.max_threads, kMinThreads, kMaxThreads);
            config.min_threads = std::min(config.min_threads, config.max_threads);
            if (config.cache_max_mb != 0) {
                config.cache_max_mb = std::clamp(config.cache_max_mb, std::size_t{ 1 },
                    kMaxMemoryMb);
            }
            if (config.cache_columns != 0) {
                config.cache_columns = std::min(config.cache_columns, kMaxCacheColumns);
            }
            WorldgenCacheConfig& wc = config.worldgen_cache;
            wc.surface_height_slots = pow2_in_range(wc.surface_height_slots,
                kMinFastSlots, kMaxFastSlots);
            wc.raw_biome_slots = pow2_in_range(wc.raw_biome_slots,
                kMinFastSlots, kMaxFastSlots);
            wc.block_biome_slots = pow2_in_range(wc.block_biome_slots,
                kMinFastSlots, kMaxFastSlots);
            wc.carver_biome_slots = pow2_in_range(wc.carver_biome_slots,
                kMinFastSlots, kMaxFastSlots);
            wc.column_sets = pow2_in_range(wc.column_sets,
                kMinColumnSets, kMaxColumnSets);
            wc.ore_height_slots = pow2_in_range(wc.ore_height_slots,
                kMinFastSlots, kMinFastSlots * 1024);
            wc.block_sample_slots = pow2_in_range(wc.block_sample_slots,
                kMinFastSlots * 16, kMaxBlockSlots);
            wc.cell_slots = pow2_in_range(wc.cell_slots,
                kMinCellSlots, kMaxCellSlots);
            wc.ore_biome_quarter = std::clamp<std::size_t>(wc.ore_biome_quarter, 1, 16);
            wc.retain_margin = std::clamp<std::size_t>(wc.retain_margin, 8, 512);
            wc.grid_slots = pow2_in_range(wc.grid_slots, 4, kMaxGridSlots);
            wc.mask_slots = pow2_in_range(wc.mask_slots, 1, kMaxMaskSlots);
            wc.terrain_slots = pow2_in_range(wc.terrain_slots, 4, kMaxTerrainSlots);
            wc.climate_slots = pow2_in_range(wc.climate_slots, 256, kMaxClimateSlots);
            wc.depth_column_slots = pow2_in_range(wc.depth_column_slots, 64,
                kMaxDepthColumnSlots);
            wc.structure_plan_slots = pow2_in_range(wc.structure_plan_slots, 32,
                kMaxStructurePlanSlots);
            wc.density_column_slots = pow2_in_range(wc.density_column_slots, 64,
                kMaxDensityColumnSlots);
            wc.dense_lattices = pow2_in_range(wc.dense_lattices, 1, kMaxDenseLattices);
            LightCacheConfig& lc = config.light_cache;
            lc.rule_memo_slots = pow2_in_range(lc.rule_memo_slots, 64, kMaxLightRuleSlots);
            lc.property_memo_slots = pow2_in_range(lc.property_memo_slots, 16,
                kMaxLightPropertySlots);
            NetworkConfig& net = config.network;
            net.max_read_bytes = std::clamp(net.max_read_bytes, kMinReadBytes,
                kMaxReadBytes);
            net.chunks_per_batch = std::clamp<std::size_t>(net.chunks_per_batch, 1,
                kMaxChunksPerBatch);
            net.chunk_group_bytes = std::clamp(net.chunk_group_bytes,
                kMinChunkGroupBytes, kMaxChunkGroupBytes);
            net.max_write_queue = std::clamp<std::size_t>(net.max_write_queue, 1,
                kMaxWriteQueueLimit);
            net.max_write_pool = std::clamp<std::size_t>(net.max_write_pool, 1,
                kMaxWritePoolLimit);
            net.max_pending_saves = std::clamp(net.max_pending_saves, kMinPendingSaves,
                kMaxPendingSavesLimit);
        }

    } // namespace detail

    inline std::size_t RuntimeConfig::usable_memory_mb() const noexcept {
        const std::size_t ceiling =
            max_memory_mb == 0 ? detail::kSizingDefaultMb : max_memory_mb;
        return ceiling > min_memory_mb ? ceiling - min_memory_mb : ceiling / 2;
    }

    inline unsigned RuntimeConfig::worker_threads() const noexcept {
        const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
        const unsigned derived = hardware > 1 ? hardware - 1 : 1;
        const unsigned low = std::max(1u, std::min(min_threads, max_threads));
        const unsigned high = std::max(low, max_threads);
        return std::clamp(derived, low, high);
    }

    // Copies the worldgen cache sizes into the generator's process-wide cache config. The
    // target is a template so this header does not need the worldgen headers; main passes
    // the generator's CacheConfig and tests can pass any struct with the same fields.
    template<class Cache>
    void apply_worldgen_cache(const RuntimeConfig& config, Cache& cache) noexcept {
        const WorldgenCacheConfig& wc = config.worldgen_cache;
        cache.surface_height_slots = wc.surface_height_slots;
        cache.raw_biome_slots = wc.raw_biome_slots;
        cache.block_biome_slots = wc.block_biome_slots;
        cache.carver_biome_slots = wc.carver_biome_slots;
        cache.column_sets = wc.column_sets;
        cache.ore_biome_quarter = wc.ore_biome_quarter;
        cache.ore_height_slots = wc.ore_height_slots;
        cache.retain_margin = wc.retain_margin;
        cache.block_sample_slots = wc.block_sample_slots;
        cache.cell_slots = wc.cell_slots;
        cache.grid_slots = wc.grid_slots;
        cache.mask_slots = wc.mask_slots;
        cache.terrain_slots = wc.terrain_slots;
        cache.climate_slots = wc.climate_slots;
        cache.depth_column_slots = wc.depth_column_slots;
        cache.structure_plan_slots = wc.structure_plan_slots;
        cache.density_column_slots = wc.density_column_slots;
        cache.dense_lattices = wc.dense_lattices;
    }

    // Copies the light memo sizes into the light engine's process-wide config. The target is
    // a template so this header does not need the light headers.
    template<class Cache>
    void apply_light_cache(const RuntimeConfig& config, Cache& cache) noexcept {
        cache.rule_memo_slots = config.light_cache.rule_memo_slots;
        cache.property_memo_slots = config.light_cache.property_memo_slots;
    }

    // Copies the network tuning into the connection layer's process-wide config.
    template<class Config>
    void apply_network_config(const RuntimeConfig& config, Config& target) noexcept {
        target.max_read_bytes = config.network.max_read_bytes;
        target.chunks_per_batch = config.network.chunks_per_batch;
        target.chunk_group_bytes = config.network.chunk_group_bytes;
        target.max_write_queue = config.network.max_write_queue;
        target.max_write_pool = config.network.max_write_pool;
        target.max_pending_saves = config.network.max_pending_saves;
    }

    inline std::size_t chunk_cache_max_bytes(const RuntimeConfig& config) {
        const std::size_t megabytes = config.cache_max_mb != 0
            ? config.cache_max_mb
            : std::max<std::size_t>(1, config.usable_memory_mb() / detail::kCacheShares);
        return megabytes * 1024 * 1024;
    }

    inline std::size_t chunk_cache_capacity(const RuntimeConfig& config, int sections) {
        if (config.cache_columns != 0) {
            return std::min(config.cache_columns, detail::kMaxCacheColumns);
        }
        std::size_t bytes_per_chunk =
            static_cast<std::size_t>(std::max(sections, 1)) * 4096 * sizeof(std::int32_t) +
            detail::kEncodedBytesEstimate;
        if (config.cache_compression == CacheCompression::Lz4) {
            bytes_per_chunk = std::max<std::size_t>(
                1, bytes_per_chunk / detail::kCompressedEstimateDivisor);
        }
        const std::size_t fit = chunk_cache_max_bytes(config) / bytes_per_chunk;
        return std::clamp<std::size_t>(fit, 128, 65536);
    }

} // namespace terila::config
