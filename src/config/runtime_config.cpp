#include "config/runtime_config.hpp"

#include "log/logger.hpp"

#include <cctype>
#include <fstream>
#include <sstream>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace terila::config {

    namespace {

        std::string trim(std::string_view text) {
            auto start = text.begin();
            while (start != text.end() && std::isspace(static_cast<unsigned char>(*start))) {
                ++start;
            }
            auto end = text.end();
            while (end != start && std::isspace(static_cast<unsigned char>(*(end - 1)))) {
                --end;
            }
            return std::string(start, end);
        }

        std::string lowered(std::string text) {
            for (char& c : text) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return text;
        }

        bool parse_number(const std::string& value, std::size_t& out) {
            try {
                std::size_t consumed = 0;
                const auto parsed = std::stoll(value, &consumed);
                if (consumed != value.size() || parsed < 0) {
                    return false;
                }
                out = static_cast<std::size_t>(parsed);
                return true;
            }
            catch (...) {
                return false;
            }
        }

    } // namespace

    std::string default_runtime_config_text(const RuntimeConfig& config) {
        std::ostringstream out;
        out <<
            "# Terila runtime configuration.\n"
            "#\n"
            "# Written on the first start and read back on every start afterwards; delete this\n"
            "# file to have the defaults written again. server.properties keeps the\n"
            "# Minecraft-facing settings (port, view distance, gamemode), this file decides how\n"
            "# much of the machine the process may use.\n"
            "#\n"
            "# Values are plain integers. A missing or unreadable value falls back to the\n"
            "# default instead of stopping the server.\n"
            "\n"
            "[memory]\n"
            "# Ceiling for the memory the server keeps around, in MiB. The chunk caches are\n"
            "# sized from it, and the working set is capped to it where the platform allows.\n"
            "# 0 disables the ceiling.\n"
            "max-megabytes=" << config.max_memory_mb << "\n"
            "\n"
            "# Memory kept free for the rest of the machine, in MiB. The caches leave this\n"
            "# much of the ceiling unused. 0 disables the reserve.\n"
            "min-megabytes=" << config.min_memory_mb << "\n"
            "\n"
            "[threads]\n"
            "# Upper bound for the chunk generation workers. One core is left to the io\n"
            "# thread, so the pool usually starts with one less than the machine has.\n"
            "max=" << config.max_threads << "\n"
            "\n"
            "# Lower bound: the pool never starts fewer than this, even on a small machine.\n"
            "min=" << config.min_threads << "\n"
            "\n"
            "[worldgen]\n"
            "# Where the terrain's density field is evaluated. 'cpu' keeps the chunk workers,\n"
            "# 'gpu' sends the field of each chunk to an OpenCL device, and 'auto' uses the\n"
            "# device when one can run the kernel and the CPU otherwise. The device and the\n"
            "# CPU produce the same field; the setting only decides where it is computed.\n"
            "backend=" << worldgen_backend_name(config.worldgen_backend) << "\n"
            "\n"
            "[cache]\n"
            "# How cached columns are stored in memory. 'lz4' compresses the block arrays and\n"
            "# the wire payload, so one cache entry takes a fraction of its raw size.\n"
            "# 'none' keeps the raw chunk and payload for the fastest cache hits.\n"
            "compression=" << cache_compression_name(config.cache_compression) << "\n"
            "\n"
            "# Byte ceiling for one dimension's chunk cache, in MiB. 0 derives it from the\n"
            "# memory budget: one third of the usable memory.\n"
            "max-megabytes=" << config.cache_max_mb << "\n"
            "\n"
            "# Maximum columns kept per dimension cache. 0 derives the count from the byte\n"
            "# ceiling and the column size.\n"
            "columns=" << config.cache_columns << "\n"
            "\n"
            "[worldgen.cache]\n"
            "# Sizes of the worldgen memo tables. Slot counts are rounded to a power of two.\n"
            "# Larger tables keep more answers and cost memory per worker thread.\n"
            "\n"
            "# Decoration surface height memo: columns outside the decoration ring that\n"
            "# neighbouring chunks ask for again.\n"
            "surface-height-slots=" << config.worldgen_cache.surface_height_slots << "\n"
            "\n"
            "# Raw noise biome memo, keyed by quart cell.\n"
            "raw-biome-slots=" << config.worldgen_cache.raw_biome_slots << "\n"
            "\n"
            "# Block resolution biome memo and carver biome memo.\n"
            "block-biome-slots=" << config.worldgen_cache.block_biome_slots << "\n"
            "carver-biome-slots=" << config.worldgen_cache.carver_biome_slots << "\n"
            "\n"
            "# Sets of the per-thread column cache; each set holds eight ways.\n"
            "column-sets=" << config.worldgen_cache.column_sets << "\n"
            "\n"
            "# Half-width of the ore biome ring around the view chunk, in quart cells.\n"
            "ore-biome-quarter=" << config.worldgen_cache.ore_biome_quarter << "\n"
            "\n"
            "# Slots of the ore decoration height memo, per height kind and thread.\n"
            "ore-height-slots=" << config.worldgen_cache.ore_height_slots << "\n"
            "\n"
            "# Columns farther than this from a chunk in flight are dropped from the memo.\n"
            "retain-margin=" << config.worldgen_cache.retain_margin << "\n"
            "\n"
            "# Shared halo block sample cache and column cell cache slots.\n"
            "block-sample-slots=" << config.worldgen_cache.block_sample_slots << "\n"
            "cell-slots=" << config.worldgen_cache.cell_slots << "\n"
            "\n"
            "# Per-thread terrain grid cache, carving mask cache and finished terrain\n"
            "# cache slots.\n"
            "grid-slots=" << config.worldgen_cache.grid_slots << "\n"
            "mask-slots=" << config.worldgen_cache.mask_slots << "\n"
            "terrain-slots=" << config.worldgen_cache.terrain_slots << "\n"
            "\n"
            "# Per-thread climate column memo and depth column memo slots.\n"
            "climate-slots=" << config.worldgen_cache.climate_slots << "\n"
            "depth-column-slots=" << config.worldgen_cache.depth_column_slots << "\n"
            "\n"
            "# Per-thread structure plan cache slots.\n"
            "structure-plan-slots=" << config.worldgen_cache.structure_plan_slots << "\n"
            "\n"
            "# Density evaluation context tables: column-wide cache slots and dense\n"
            "# lattice count.\n"
            "density-column-slots=" << config.worldgen_cache.density_column_slots << "\n"
            "dense-lattices=" << config.worldgen_cache.dense_lattices << "\n"
            "\n"
            "[light]\n"
            "# Slots of the light rule memo that maps a block state to its light properties.\n"
            "# Slot counts are rounded to a power of two.\n"
            "rule-memo-slots=" << config.light_cache.rule_memo_slots << "\n"
            "\n"
            "# Slots of the per-pass memo of packed light properties.\n"
            "property-memo-slots=" << config.light_cache.property_memo_slots << "\n"
            "\n"
            "[network]\n"
            "# Largest packet accumulator a peer may build before the connection closes.\n"
            "max-read-bytes=" << config.network.max_read_bytes << "\n"
            "\n"
            "# Chunks handed to the workers at once for one streaming player.\n"
            "chunks-per-batch=" << config.network.chunks_per_batch << "\n"
            "\n"
            "# Framed chunk packets share one write until the group reaches this size.\n"
            "chunk-group-bytes=" << config.network.chunk_group_bytes << "\n"
            "\n"
            "# Packets the socket takes per gathered write and retired buffers kept.\n"
            "max-write-queue=" << config.network.max_write_queue << "\n"
            "max-write-pool=" << config.network.max_write_pool << "\n"
            "\n"
            "# Chunk saves a player may queue before the connection waits.\n"
            "max-pending-saves=" << config.network.max_pending_saves << "\n";
        return out.str();
    }

    bool ensure_runtime_config(const std::filesystem::path& directory,
        const RuntimeConfig& defaults, std::filesystem::path* written) {
        if (written != nullptr) {
            written->clear();
        }

        std::error_code ec;
        std::filesystem::create_directories(directory, ec);
        if (!std::filesystem::is_directory(directory, ec)) {
            LOG_WARN(Config, "cannot create the configs directory '{}': {}",
                directory.string(), ec.message());
            return false;
        }

        const auto path = directory / kRuntimeConfigFile;
        if (std::filesystem::exists(path, ec) && !ec) {
            return true;
        }

        std::ofstream out(path, std::ios::binary);
        if (!out) {
            LOG_WARN(Config, "cannot write '{}'", path.string());
            return false;
        }
        out << default_runtime_config_text(defaults);
        if (!out.good()) {
            LOG_WARN(Config, "cannot write '{}'", path.string());
            return false;
        }
        if (written != nullptr) {
            *written = path;
        }
        return true;
    }

    bool load_runtime_config(RuntimeConfig& out, const std::filesystem::path& path) {
        std::ifstream in(path);
        if (!in) {
            return false;
        }

        std::string line;
        std::string section;
        bool saw_value = false;

        while (std::getline(in, line)) {
            line = trim(line);
            if (line.empty() || line[0] == '#' || line[0] == ';') {
                continue;
            }

            // [memory] and [threads] group the keys; a key that already carries its
            // section (memory.max-megabytes) works without one.
            if (line.front() == '[' && line.back() == ']') {
                section = lowered(trim(std::string_view(line).substr(1, line.size() - 2)));
                continue;
            }

            const auto eq = line.find('=');
            if (eq == std::string::npos) {
                continue;
            }

            auto key = lowered(trim(std::string_view(line).substr(0, eq)));
            const auto value = trim(std::string_view(line).substr(eq + 1));
            if (key.find('.') == std::string::npos && !section.empty()) {
                key = section + "." + key;
            }

            std::size_t number = 0;
            if (key == "memory.max-megabytes" || key == "memory.max" ||
                key == "max-megabytes") {
                if (parse_number(value, number)) {
                    out.max_memory_mb = number;
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid memory ceiling '{}', keeping {} MiB", value,
                        out.max_memory_mb);
                }
            }
            else if (key == "memory.min-megabytes" || key == "memory.min" ||
                key == "min-megabytes") {
                if (parse_number(value, number)) {
                    out.min_memory_mb = number;
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid memory reserve '{}', keeping {} MiB", value,
                        out.min_memory_mb);
                }
            }
            else if (key == "threads.max" || key == "threads.max-threads" ||
                key == "max-threads") {
                if (parse_number(value, number)) {
                    out.max_threads = static_cast<unsigned>(
                        std::min<std::size_t>(number, detail::kMaxThreads));
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid thread ceiling '{}', keeping {}", value,
                        out.max_threads);
                }
            }
            else if (key == "threads.min" || key == "threads.min-threads" ||
                key == "min-threads") {
                if (parse_number(value, number)) {
                    out.min_threads = static_cast<unsigned>(
                        std::min<std::size_t>(number, detail::kMaxThreads));
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid thread floor '{}', keeping {}", value,
                        out.min_threads);
                }
            }
            else if (key == "worldgen.backend" || key == "backend") {
                const std::string name = lowered(value);
                if (name == "cpu" || name == "gpu" || name == "auto") {
                    out.worldgen_backend = parse_worldgen_backend(name);
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "unknown worldgen backend '{}', keeping {}", value,
                        worldgen_backend_name(out.worldgen_backend));
                }
            }
            else if (key == "cache.compression" || key == "compression") {
                const std::string name = lowered(value);
                if (name == "lz4" || name == "on" || name == "true" || name == "1") {
                    out.cache_compression = CacheCompression::Lz4;
                    saw_value = true;
                }
                else if (name == "none" || name == "off" || name == "false" ||
                    name == "0") {
                    out.cache_compression = CacheCompression::None;
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "unknown cache compression '{}', keeping {}", value,
                        cache_compression_name(out.cache_compression));
                }
            }
            else if (key == "cache.max-megabytes" || key == "cache.max") {
                if (parse_number(value, number)) {
                    out.cache_max_mb = number;
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid cache byte ceiling '{}', keeping {}", value,
                        out.cache_max_mb);
                }
            }
            else if (key == "cache.columns" || key == "cache.max-columns" ||
                key == "cache.capacity") {
                if (parse_number(value, number)) {
                    out.cache_columns = number;
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid cache column count '{}', keeping {}", value,
                        out.cache_columns);
                }
            }
            else if (key == "light.rule-memo-slots" || key == "rule-memo-slots" ||
                key == "light.rule-slots") {
                if (parse_number(value, number)) {
                    out.light_cache.rule_memo_slots = number;
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid light rule memo size '{}', keeping {}", value,
                        out.light_cache.rule_memo_slots);
                }
            }
            else if (key == "light.property-memo-slots" || key == "property-memo-slots" ||
                key == "light.property-slots") {
                if (parse_number(value, number)) {
                    out.light_cache.property_memo_slots = number;
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid light property memo size '{}', keeping {}", value,
                        out.light_cache.property_memo_slots);
                }
            }
            else if (key == "network.max-read-bytes" || key == "max-read-bytes") {
                if (parse_number(value, number)) {
                    out.network.max_read_bytes = number;
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid max read bytes '{}', keeping {}", value,
                        out.network.max_read_bytes);
                }
            }
            else if (key == "network.chunks-per-batch" || key == "chunks-per-batch") {
                if (parse_number(value, number)) {
                    out.network.chunks_per_batch = number;
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid chunks per batch '{}', keeping {}", value,
                        out.network.chunks_per_batch);
                }
            }
            else if (key == "network.chunk-group-bytes" || key == "chunk-group-bytes") {
                if (parse_number(value, number)) {
                    out.network.chunk_group_bytes = number;
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid chunk group bytes '{}', keeping {}", value,
                        out.network.chunk_group_bytes);
                }
            }
            else if (key == "network.max-write-queue" || key == "max-write-queue") {
                if (parse_number(value, number)) {
                    out.network.max_write_queue = number;
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid max write queue '{}', keeping {}", value,
                        out.network.max_write_queue);
                }
            }
            else if (key == "network.max-write-pool" || key == "max-write-pool") {
                if (parse_number(value, number)) {
                    out.network.max_write_pool = number;
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid max write pool '{}', keeping {}", value,
                        out.network.max_write_pool);
                }
            }
            else if (key == "network.max-pending-saves" || key == "max-pending-saves") {
                if (parse_number(value, number)) {
                    out.network.max_pending_saves = number;
                    saw_value = true;
                }
                else {
                    LOG_WARN(Config, "invalid max pending saves '{}', keeping {}", value,
                        out.network.max_pending_saves);
                }
            }
            else {
                const auto read_slot = [&](std::size_t& target, const char* label) {
                    if (parse_number(value, number)) {
                        target = number;
                        saw_value = true;
                    }
                    else {
                        LOG_WARN(Config, "invalid {} '{}', keeping {}", label, value,
                            target);
                    }
                };
                WorldgenCacheConfig& wc = out.worldgen_cache;
                if (key == "worldgen.cache.surface-height-slots" ||
                    key == "surface-height-slots") {
                    read_slot(wc.surface_height_slots, "surface height cache size");
                }
                else if (key == "worldgen.cache.raw-biome-slots" ||
                    key == "raw-biome-slots") {
                    read_slot(wc.raw_biome_slots, "raw biome cache size");
                }
                else if (key == "worldgen.cache.block-biome-slots" ||
                    key == "block-biome-slots") {
                    read_slot(wc.block_biome_slots, "block biome cache size");
                }
                else if (key == "worldgen.cache.carver-biome-slots" ||
                    key == "carver-biome-slots") {
                    read_slot(wc.carver_biome_slots, "carver biome cache size");
                }
                else if (key == "worldgen.cache.column-sets" ||
                    key == "column-sets") {
                    read_slot(wc.column_sets, "column cache sets");
                }
                else if (key == "worldgen.cache.ore-biome-quarter" ||
                    key == "ore-biome-quarter") {
                    read_slot(wc.ore_biome_quarter, "ore biome ring width");
                }
                else if (key == "worldgen.cache.ore-height-slots" ||
                    key == "ore-height-slots") {
                    read_slot(wc.ore_height_slots, "ore height cache size");
                }
                else if (key == "worldgen.cache.retain-margin" ||
                    key == "retain-margin") {
                    read_slot(wc.retain_margin, "column retain margin");
                }
                else if (key == "worldgen.cache.block-sample-slots" ||
                    key == "block-sample-slots") {
                    read_slot(wc.block_sample_slots, "block sample cache size");
                }
                else if (key == "worldgen.cache.cell-slots" || key == "cell-slots") {
                    read_slot(wc.cell_slots, "cell cache size");
                }
                else if (key == "worldgen.cache.grid-slots" || key == "grid-slots") {
                    read_slot(wc.grid_slots, "terrain grid cache size");
                }
                else if (key == "worldgen.cache.mask-slots" || key == "mask-slots") {
                    read_slot(wc.mask_slots, "carving mask cache size");
                }
                else if (key == "worldgen.cache.terrain-slots" || key == "terrain-slots") {
                    read_slot(wc.terrain_slots, "terrain block cache size");
                }
                else if (key == "worldgen.cache.climate-slots" || key == "climate-slots") {
                    read_slot(wc.climate_slots, "climate cache size");
                }
                else if (key == "worldgen.cache.depth-column-slots" ||
                    key == "depth-column-slots") {
                    read_slot(wc.depth_column_slots, "depth column cache size");
                }
                else if (key == "worldgen.cache.structure-plan-slots" ||
                    key == "structure-plan-slots") {
                    read_slot(wc.structure_plan_slots, "structure plan cache size");
                }
                else if (key == "worldgen.cache.density-column-slots" ||
                    key == "density-column-slots") {
                    read_slot(wc.density_column_slots, "density column cache size");
                }
                else if (key == "worldgen.cache.dense-lattices" ||
                    key == "dense-lattices") {
                    read_slot(wc.dense_lattices, "dense lattice count");
                }
            }
        }

        detail::sanitize(out);
        return saw_value;
    }

    void apply_memory_limits(const RuntimeConfig& config) {
#ifdef _WIN32
        if (config.max_memory_mb == 0) {
            LOG_DEBUG(Config, "memory ceiling disabled, the caches use their sizing default");
            return;
        }

        const auto to_bytes = [](std::size_t megabytes) {
            return static_cast<SIZE_T>(megabytes) * 1024 * 1024;
        };
        // A zero minimum asks for the default, so the smaller limit is one MiB instead.
        const SIZE_T min_bytes = to_bytes(config.min_memory_mb == 0 ? 1 : config.min_memory_mb);
        const SIZE_T max_bytes = to_bytes(config.max_memory_mb);
        if (!SetProcessWorkingSetSize(GetCurrentProcess(), min_bytes, max_bytes)) {
            LOG_WARN(Config, "cannot cap the working set at {} MiB (error {}); the ceiling "
                "still sizes the chunk caches", config.max_memory_mb,
                static_cast<unsigned long>(GetLastError()));
            return;
        }
        LOG_INFO(Config, "working set capped between {} and {} MiB", min_bytes / (1024 * 1024),
            max_bytes / (1024 * 1024));
#else
        LOG_DEBUG(Config, "memory ceiling sizes the chunk caches; this platform has no "
            "working-set cap");
        (void)config;
#endif
    }

} // namespace terila::config
