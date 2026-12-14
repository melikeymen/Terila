#pragma once

#include "world/trf/trf_error.hpp"
#include "world/trf/trf_format.hpp"
#include "world/trf/trf_region.hpp"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace terila::world::trf {

    // Identity every region of one world carries, so a region file copied in from another
    // world is rejected instead of silently merged (§5, §5.1).
    struct WorldIdentity {
        std::uint64_t seed = 0;   // the seed the world was created with
        std::array<std::byte, 16> world_uuid{};
        std::uint32_t generator_id = 0;
        std::uint16_t generator_version = 1;
    };

    // Reads world/world.trfmeta, creating it with a fresh identity on first run. The seed
    // is stored in that new descriptor: an explicit value (including 0, which is a real
    // seed) is used as given, and std::nullopt draws a random one, so a world keeps its
    // seed across restarts while every new random world starts somewhere else.
    std::expected<WorldIdentity, TrfError> load_or_create_world(
        const std::filesystem::path& world_root, std::optional<std::uint32_t> seed = std::nullopt);

    // §4 directory layout: world/dimensions/<namespace>/<path>/region/r.<cx>.<cz>.trf.
    std::filesystem::path default_region_directory(const std::filesystem::path& world_root,
        const std::string& dimension = "overworld");

    // One open file per region, bounded by an LRU budget (§18).
    class ChunkStore {
    public:
        ChunkStore(std::filesystem::path region_directory, WorldIdentity identity);

        std::expected<LoadResult, TrfError> load_chunk(std::int32_t cx, std::int32_t cz,
            std::vector<std::byte>& out);

        // The index entry of a column, opening its region if it is already on disk. A region
        // that does not exist yet answers "absent" rather than being created, so asking is
        // free for the columns that were never written.
        std::expected<LoadResult, TrfError> peek_chunk(std::int32_t cx, std::int32_t cz);

        std::expected<void, TrfError> save_chunk(std::int32_t cx, std::int32_t cz,
            std::span<const std::byte> payload, std::uint8_t flags);

        std::expected<bool, TrfError> delete_chunk(std::int32_t cx, std::int32_t cz);

        std::expected<void, TrfError> flush();

        // How many region files the cache holds right now. Never more than
        // max_open_regions; a test reads it to see that eviction runs.
        std::size_t open_region_count() const;

        static constexpr std::size_t max_open_regions = 64;

        const std::filesystem::path& region_directory() const noexcept { return directory_; }

    private:
        std::expected<std::shared_ptr<TrfRegion>, TrfError> region_for(std::int32_t cx,
            std::int32_t cz, bool create = true);
        std::filesystem::path region_path(std::int32_t rx, std::int32_t rz) const;

        // The iterator points into lru_, so a hit moves the entry to the front with a
        // splice instead of searching the cache for the oldest counter.
        struct CachedRegion {
            std::shared_ptr<TrfRegion> region;
            std::list<std::uint64_t>::iterator lru;
        };

        std::filesystem::path directory_;
        WorldIdentity identity_;
        mutable std::mutex cache_mutex_;
        std::condition_variable open_cv_;
        std::unordered_map<std::uint64_t, CachedRegion> regions_;
        // Keys a thread is opening right now. A second viewer waits for the first instead of
        // opening the same file, because two handles would fight over the exclusive lock.
        std::unordered_set<std::uint64_t> opening_;
        // Least recently used first. The back() entry is the one an insert evicts.
        std::list<std::uint64_t> lru_;
    };

    std::uint8_t chunk_flags(bool edited, bool wire_ready, bool light_full);

}
