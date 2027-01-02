#pragma once

// Runtime sizes for the worldgen caches. The config file fills these once at startup,
// before any generator is built, so every thread that allocates a memo table reads the
// same values. A generator copies the numbers when it initialises, so a later change of
// the process-wide struct cannot resize a table that is already in use.

#include <cstddef>

namespace terila::world::worldgen {

    struct CacheConfig {
        // Direct-mapped memo tables, in slots. Each size is rounded to a power of two when
        // the config is read, because the tables index with a mask.
        std::size_t surface_height_slots = 131072;
        std::size_t raw_biome_slots = 8192;
        std::size_t block_biome_slots = 16384;
        std::size_t carver_biome_slots = 2048;
        // Sets of the per-thread column cache; each set holds eight ways.
        std::size_t column_sets = 2048;
        // Half-width of the ore biome ring in quart cells around the view chunk.
        std::size_t ore_biome_quarter = 8;
        // Entries of the ore decoration height memo, one table per height kind and thread.
        std::size_t ore_height_slots = 4096;
        // Columns farther than this many blocks from a chunk in flight are dropped.
        std::size_t retain_margin = 64;
        // Shared halo block cache and column cell cache slot counts.
        std::size_t block_sample_slots = 262144;
        std::size_t cell_slots = 16384;
        // Per-thread terrain grid cache, carving mask cache and finished terrain cache.
        std::size_t grid_slots = 32;
        std::size_t mask_slots = 2;
        std::size_t terrain_slots = 128;
        // Per-thread climate column memo and depth column memo, in slots.
        std::size_t climate_slots = 4096;
        std::size_t depth_column_slots = 2048;
        // Per-thread structure plan cache slots.
        std::size_t structure_plan_slots = 256;
        // Density evaluation context tables: column-wide cache slots and dense lattice count.
        std::size_t density_column_slots = 1024;
        std::size_t dense_lattices = 6;
    };

    inline CacheConfig& cache_config() noexcept {
        static CacheConfig config;
        return config;
    }

} // namespace terila::world::worldgen
