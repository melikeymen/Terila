#pragma once

#include "world/trf/trf_error.hpp"
#include "world/trf/trf_file.hpp"
#include "world/trf/trf_format.hpp"
#include "world/trf/trf_header.hpp"
#include "world/trf/trf_slot.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <vector>

namespace terila::world::trf {

    struct RegionOptions {
        bool create_if_missing = true;
        std::int32_t region_x = 0;
        std::int32_t region_z = 0;
        std::uint64_t seed = 0;
        std::array<std::byte, 16> world_uuid{};
        std::uint32_t generator_id = 0;
        std::uint16_t generator_version = 0;
        std::uint32_t default_compression = compression::stored;
        std::uint32_t extra_flags = 0;
    };

    // §13: three outcomes, distinguished because absence and deletion mean different
    // things to the world layer.
    struct LoadResult {
        bool present = false;
        bool tombstone = false;
        std::uint32_t generation = 0;
        bool wire_ready = false;
        // The payload was saved in the wire layout this build encodes. Older saves are checked
        // by the reader before they are streamed.
        bool wire_current = false;
        bool edited = false;
        // The stored light was computed by the current light rules. Saves from before the
        // rules knew about light sources carry false here, which is what tells the loader to
        // light the column again instead of streaming a copy that is dark around a lamp.
        bool light_full = false;
        std::uint8_t compression = 0;
    };

    class TrfRegion {
    public:
        static std::expected<std::unique_ptr<TrfRegion>, TrfError> open(
            const std::filesystem::path& path, const RegionOptions& options);

        ~TrfRegion();

        TrfRegion(const TrfRegion&) = delete;
        TrfRegion& operator=(const TrfRegion&) = delete;

        std::expected<LoadResult, TrfError> load_chunk(std::int32_t cx, std::int32_t cz,
            std::vector<std::byte>& out);

        // The index entry alone, without reading the payload: the stream asks this before it
        // spends a worker generating a column the region already answers.
        std::expected<LoadResult, TrfError> peek(std::int32_t cx, std::int32_t cz) const;

        std::expected<void, TrfError> save_chunk(std::int32_t cx, std::int32_t cz,
            std::span<const std::byte> payload, std::uint8_t flags);

        std::expected<bool, TrfError> delete_chunk(std::int32_t cx, std::int32_t cz);

        std::expected<void, TrfError> compact();

        std::expected<void, TrfError> seal();

        std::expected<void, TrfError> flush();

        // Writes the metadata and closes the file. A caller that only drops the last
        // reference passes sync = false: the bytes reach the OS cache and the store's own
        // flush() pushes them to the disk, which keeps an eviction from waiting on a disk
        // round trip that the next flush would do anyway.
        void close(bool sync = true) noexcept;

        const Header& header() const noexcept { return header_; }
        const std::filesystem::path& path() const noexcept { return path_; }
        bool sealed() const noexcept { return header_.sealed(); }

    private:
        TrfRegion() = default;

        static std::expected<void, TrfError> initialise(const std::filesystem::path& path,
            const RegionOptions& options);

        std::expected<void, TrfError> read_metadata(const RegionOptions& options);

        // A region file a killed writer left as a block of zeroes has neither a header nor a
        // footer to rebuild from. It holds no column, so it is written again from the options
        // instead of failing every save for the rest of the world's life.
        std::expected<void, TrfError> adopt_blank(const RegionOptions& options,
            const TrfError& failure);
        std::expected<void, TrfError> rebuild_counters(std::uint64_t file_size);

        // Opens the file again after a swap and takes its lock. The size and, when a
        // generation is given, the header are read back, because a rename that kept the old
        // bytes would leave every later append at an offset that no header describes.
        std::expected<void, TrfError> reopen_handle(std::optional<std::uint64_t> expected_generation);

        std::expected<void, TrfError> write_header();
        std::expected<void, TrfError> write_footer(bool barrier);
        std::expected<void, TrfError> write_index();
        std::expected<void, TrfError> unseal();

        std::optional<Slot> winner(std::uint32_t id) const noexcept;
        int winner_slot(std::uint32_t id) const noexcept;
        int shadow_slot(std::uint32_t id) const noexcept;

        // The file read copies the record into a per-thread buffer while the region is held
        // for reading; decode_record checks its CRC and expands it with the lock released.
        // Readers share the lock and a writer takes it alone, so loading two columns of one
        // region does not queue them behind each other.
        std::expected<void, TrfError> read_record(const Slot& slot) const;
        std::expected<void, TrfError> decode_record(const Slot& slot, std::uint32_t id,
            std::vector<std::byte>& out) const;

        std::expected<void, TrfError> append_record(std::uint32_t id, std::span<const std::byte> payload,
            std::uint8_t flags);

        // Grows the file (never past the 4 GiB cap) so the record fits before the footer.
        std::expected<void, TrfError> ensure_capacity(std::uint64_t needed_end);

        // compact() takes the lock; the save path already holds it and calls this instead
        // (§16 step 1 forbids re-locking the same mutex).
        std::expected<void, TrfError> compact_locked();

        // Rewrites a region that is mostly dead space once it is large enough for the copy
        // to pay off. Called after a save or a delete, best effort.
        void reclaim_dead_space();

        // Rebuilds index_bytes_ from slots_ and refreshes index_crc32c_.
        void refresh_index();

        // Recomputes index_crc32c_ when index_dirty_; refreshes the buffer first if it
        // has not been sized yet (a freshly created region).
        void refresh_index_crc();

        // Writes one slot's encoding into index_bytes_ without touching the rest.
        void store_index_slot(std::uint32_t id, int slot, const std::optional<Slot>& entry);

        std::filesystem::path path_;
        TrfFile file_;
        Header header_{};
        std::uint64_t file_size_ = 0;
        bool header_dirty_ = false;
        bool footer_dirty_ = false;
        bool read_only_ = false;
        std::array<std::array<std::optional<Slot>, 2>, index_capacity> slots_{};
        std::vector<std::byte> index_bytes_;
        std::uint32_t index_crc32c_ = 0;
        bool index_dirty_ = true;
        // Bytes the surviving records occupy, kept in step with slots_ as records come and
        // go, so a save does not walk all 1024 entries to find the dead-space limit.
        std::uint64_t live_bytes_ = 0;
        mutable std::shared_mutex mutex_;
    };

}
