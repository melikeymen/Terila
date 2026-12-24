#include "world/trf/trf_region.hpp"

#include "world/trf/trf_crc32c.hpp"
#include "world/trf/trf_lz4.hpp"

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>

namespace terila::world::trf {

    namespace {

        std::uint64_t entry_offset(std::uint32_t id) noexcept {
            return header_size + static_cast<std::uint64_t>(id) * index_entry_size;
        }

        std::uint64_t slot_offset_of(std::uint32_t id, int slot) noexcept {
            return entry_offset(id) + static_cast<std::uint64_t>(slot) * slot_size;
        }

        // One staging buffer per thread: a load allocates nothing once the largest record it
        // has seen fits, and the read that fills it copies the bytes out of the file so the
        // decode can run without the region lock.
        std::vector<std::byte>& record_buffer() {
            static thread_local std::vector<std::byte> buffer;
            return buffer;
        }

        TrfError io_error(std::string detail) {
            return make_error(TrfErrorCode::Io, std::move(detail));
        }

        Header fresh_header(const RegionOptions& options) {
            Header header;
            header.region_x = options.region_x;
            header.region_z = options.region_z;
            header.seed = static_cast<std::int64_t>(options.seed);
            header.world_uuid = options.world_uuid;
            header.generator_id = options.generator_id;
            header.generator_version = options.generator_version;
            header.default_compression = options.default_compression;
            header.flags = options.extra_flags & ~header_flags::sealed;
            header.data_end = static_cast<std::uint32_t>(data_start);
            header.created_ms = now_ms();
            header.modified_ms = header.created_ms;
            return header;
        }

    }

    TrfRegion::~TrfRegion() {
        close();
    }

    void TrfRegion::close(bool sync) noexcept {
        if (!file_.valid()) {
            return;
        }
        if (header_dirty_ || footer_dirty_) {
            // close() cannot report a failure, so the flush stays best effort.
            (void)write_footer(false);
            (void)write_header();
        }
        if (sync) {
            (void)file_.barrier();
        }
        file_.close();
    }

    std::expected<void, TrfError> TrfRegion::initialise(const std::filesystem::path& path,
        const RegionOptions& options) {

        auto temporary = path;
        temporary += ".tmp";
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);

        if (auto created = TrfFile::create(path, initial_region_size); !created) {
            return std::unexpected(created.error());
        }

        auto file = TrfFile::open(path);
        if (!file) {
            return std::unexpected(file.error());
        }

        Header header = fresh_header(options);

        std::array<std::byte, header_size> header_bytes{};
        header.encode(header_bytes);
        if (auto written = file->write_at(0, header_bytes); !written) {
            return std::unexpected(written.error());
        }

        Footer footer = Footer::from_header(header);
        std::array<std::byte, footer_size> footer_bytes{};
        footer.encode(footer_bytes);
        if (auto written = file->write_at(initial_region_size - footer_size, footer_bytes); !written) {
            return std::unexpected(written.error());
        }

        if (auto synced = file->barrier(); !synced) {
            return std::unexpected(synced.error());
        }
        file->close();

        return TrfFile::sync_directory(path.parent_path());
    }

    std::expected<std::unique_ptr<TrfRegion>, TrfError> TrfRegion::open(
        const std::filesystem::path& path, const RegionOptions& options) {

        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) {
            if (!options.create_if_missing) {
                return std::unexpected(make_error(TrfErrorCode::NotFound,
                    "region file does not exist: " + path.string()));
            }
            if (auto created = initialise(path, options); !created) {
                return std::unexpected(created.error());
            }
        }

        auto file = TrfFile::open(path);
        if (!file) {
            return std::unexpected(file.error());
        }
        if (auto locked = file->lock_exclusive(); !locked) {
            return std::unexpected(locked.error());
        }

        auto region = std::unique_ptr<TrfRegion>(new TrfRegion());
        region->path_ = path;
        region->file_ = std::move(*file);

        auto size = region->file_.size();
        if (!size) {
            return std::unexpected(size.error());
        }
        region->file_size_ = *size;

        if (auto metadata = region->read_metadata(options); !metadata) {
            if (auto adopted = region->adopt_blank(options, metadata.error()); !adopted) {
                return std::unexpected(adopted.error());
            }
        }
        if (auto counters = region->rebuild_counters(region->file_size_); !counters) {
            return std::unexpected(counters.error());
        }
        if (region->header_dirty_ && !region->header_.sealed()) {
            if (auto written = region->write_header(); !written) {
                return std::unexpected(written.error());
            }
        }
        if (region->footer_dirty_) {
            if (auto written = region->write_footer(false); !written) {
                return std::unexpected(written.error());
            }
        }

        return region;
    }

    std::expected<void, TrfError> TrfRegion::read_metadata(const RegionOptions& options) {
        // The index between them is part of the layout: a file shorter than the full
        // metadata would fail later as a read error instead of the corruption it is.
        if (file_size_ < data_start + footer_size) {
            return std::unexpected(make_error(TrfErrorCode::CorruptHeader,
                "file is smaller than one header, one index and one footer"));
        }

        auto temporary = path_;
        temporary += ".tmp";
        if (std::filesystem::exists(temporary)) {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
        }

        std::array<std::byte, header_size> header_bytes{};
        if (auto read = file_.read_at(0, header_bytes); !read) {
            return std::unexpected(read.error());
        }

        std::optional<Footer> footer;
        std::array<std::byte, footer_size> footer_bytes{};
        if (auto read = file_.read_at(file_size_ - footer_size, footer_bytes); read) {
            footer = Footer::decode(footer_bytes);
        }

        auto decoded = Header::decode(header_bytes);
        if (!decoded) {
            // A torn header is rebuilt from a valid footer (§12 step 3): the digest it
            // carried described a header that no longer exists, so SEALED is dropped.
            if (!footer || footer->region_x != options.region_x ||
                footer->region_z != options.region_z) {
                return std::unexpected(decoded.error());
            }

            Header rebuilt;
            rebuilt.region_x = options.region_x;
            rebuilt.region_z = options.region_z;
            rebuilt.seed = static_cast<std::int64_t>(options.seed);
            rebuilt.world_uuid = options.world_uuid;
            rebuilt.generator_id = options.generator_id;
            rebuilt.generator_version = options.generator_version;
            rebuilt.default_compression = options.default_compression;
            rebuilt.generation = footer->generation;
            rebuilt.data_end = footer->data_end;
            rebuilt.chunk_count = footer->chunk_count;
            rebuilt.created_ms = now_ms();
            rebuilt.modified_ms = rebuilt.created_ms;
            header_ = rebuilt;
            header_dirty_ = true;
            footer_dirty_ = false;
            // The index itself was not the torn part, so it is still read below. Returning
            // here would leave slots_ empty, and the counter rebuild would then report an
            // empty region over a file that still holds every column.
        }
        else {
            header_ = *decoded;

            if (header_.region_x != options.region_x || header_.region_z != options.region_z) {
                return std::unexpected(make_error(TrfErrorCode::CoordinateMismatch,
                    "header coordinates do not match the region file name"));
            }
            if (!is_zero(std::span<const std::byte>(options.world_uuid.data(), options.world_uuid.size())) &&
                header_.world_uuid != options.world_uuid) {
                return std::unexpected(make_error(TrfErrorCode::WorldMismatch,
                    "region belongs to a different world"));
            }
            if (options.generator_id != 0 && header_.generator_id != options.generator_id) {
                return std::unexpected(make_error(TrfErrorCode::GeneratorMismatch,
                    "region was generated by a different generator"));
            }
            if (options.seed != 0 && header_.seed != static_cast<std::int64_t>(options.seed)) {
                return std::unexpected(make_error(TrfErrorCode::WorldMismatch,
                    "region seed does not match the world seed"));
            }

            if (footer) {
                if (footer->generation > header_.generation) {
                    // Footer written, header write lost: adopt the newer counters (§12 step 4).
                    header_.generation = footer->generation;
                    header_.data_end = footer->data_end;
                    header_.chunk_count = footer->chunk_count;
                    header_dirty_ = true;
                }
                if (header_.sealed()) {
                    if (footer->sha256 != header_.sha256) {
                        return std::unexpected(make_error(TrfErrorCode::CorruptHeader,
                            "header and footer digests disagree"));
                    }
                    if (is_zero(std::span<const std::byte>(header_.sha256.data(), header_.sha256.size()))) {
                        return std::unexpected(make_error(TrfErrorCode::CorruptHeader,
                            "sealed header carries an all-zero digest"));
                    }
                }
                else {
                    footer_dirty_ = !is_zero(
                        std::span<const std::byte>(footer->sha256.data(), footer->sha256.size()));
                }
            }
            else {
                if (header_.sealed()) {
                    return std::unexpected(make_error(TrfErrorCode::CorruptFooter,
                        "sealed region has no readable footer"));
                }
                footer_dirty_ = true;
            }
        }

        // The flag is part of the file, so the region honours it even when the caller asked
        // for a writable open: every save then answers ReadOnly instead of appending.
        read_only_ = (header_.flags & header_flags::read_only) != 0;

        index_bytes_.resize(index_size);
        if (auto read = file_.read_at(header_size, index_bytes_); !read) {
            return std::unexpected(read.error());
        }

        // The bytes that came off disk are kept, so a later slot update touches 64 bytes of
        // this buffer instead of encoding the whole table again.
        index_crc32c_ = crc32c(index_bytes_);
        index_dirty_ = false;

        // A sealed index is covered by the footer checksum; without this check a rewritten
        // index would only show up much later as chunks that fail to decode.
        if (header_.sealed() && footer && footer->index_crc32c != index_crc32c_) {
            return std::unexpected(make_error(TrfErrorCode::CorruptHeader,
                "sealed index does not match its footer checksum"));
        }

        for (std::uint32_t id = 0; id < index_capacity; ++id) {
            const std::byte* entry = index_bytes_.data() + static_cast<std::size_t>(id) * index_entry_size;
            slots_[id][0] = Slot::decode(std::span<const std::byte, slot_size>(entry, slot_size));
            slots_[id][1] = Slot::decode(
                std::span<const std::byte, slot_size>(entry + slot_size, slot_size));
        }

        return {};
    }

    std::expected<void, TrfError> TrfRegion::rebuild_counters(std::uint64_t file_size) {
        struct Range {
            std::uint64_t begin = 0;
            std::uint64_t end = 0;
            std::uint32_t id = 0;
            int slot = 0;
        };

        bool dropped = false;
        for (std::uint32_t id = 0; id < index_capacity; ++id) {
            for (int s = 0; s < 2; ++s) {
                if (!slots_[id][s]) {
                    continue;
                }
                const auto valid = slots_[id][s]->validate(file_size, id);
                if (!valid) {
                    slots_[id][s].reset();
                    dropped = true;
                }
            }
        }

        std::vector<Range> ranges;
        ranges.reserve(index_capacity);
        for (std::uint32_t id = 0; id < index_capacity; ++id) {
            for (int s = 0; s < 2; ++s) {
                const auto& slot = slots_[id][s];
                if (!slot || !slot->addresses_record()) {
                    continue;
                }
                ranges.push_back(Range{
                    slot->record_offset,
                    static_cast<std::uint64_t>(slot->record_offset) + slot->stored_size,
                    id, s });
            }
        }

        std::sort(ranges.begin(), ranges.end(), [](const Range& a, const Range& b) {
            return a.begin < b.begin;
            });

        // Two records cannot share bytes. The younger generation is the one a crashed append
        // left unfinished, so only it is dropped; a tie leaves no way to tell, and both go.
        for (std::size_t i = 1; i < ranges.size(); ++i) {
            if (ranges[i].begin >= ranges[i - 1].end) {
                continue;
            }
            auto& current = slots_[ranges[i].id][ranges[i].slot];
            auto& previous = slots_[ranges[i - 1].id][ranges[i - 1].slot];
            if (!current || !previous) {
                continue;
            }
            if (current->slot_generation < previous->slot_generation) {
                current.reset();
            }
            else if (previous->slot_generation < current->slot_generation) {
                previous.reset();
            }
            else {
                current.reset();
                previous.reset();
            }
            dropped = true;
        }

        std::uint32_t live_chunks = 0;
        std::uint64_t live_bytes = 0;
        std::uint64_t data_end = data_start;

        for (std::uint32_t id = 0; id < index_capacity; ++id) {
            const auto chosen = winner(id);
            if (!chosen) {
                continue;
            }
            if (chosen->addresses_record()) {
                data_end = std::max<std::uint64_t>(data_end,
                    static_cast<std::uint64_t>(chosen->record_offset) + chosen->stored_size);
                if (!chosen->deleted() && !chosen->damaged()) {
                    live_bytes += chosen->stored_size;
                }
            }
            if (!chosen->deleted() && !chosen->damaged()) {
                ++live_chunks;
            }
        }

        live_bytes_ = live_bytes;

        // Bytes not covered by a live record are dead space; the clamp keeps a wrapped
        // subtraction from reporting a nearly full region as nearly empty.
        const std::uint64_t span = data_end - data_start;
        const std::uint64_t dead = span > live_bytes ? span - live_bytes : 0;

        if (header_.chunk_count != live_chunks ||
            header_.data_end != static_cast<std::uint32_t>(data_end) ||
            header_.dead_bytes != static_cast<std::uint32_t>(dead)) {
            header_.chunk_count = live_chunks;
            header_.data_end = static_cast<std::uint32_t>(data_end);
            header_.dead_bytes = static_cast<std::uint32_t>(dead);
            header_dirty_ = true;
        }

        // The buffer still holds the entries that were just rejected, so it is built from the
        // slots that survived instead of left claiming bytes the region no longer trusts.
        if (dropped) {
            refresh_index();
        }

        return {};
    }

    std::optional<Slot> TrfRegion::winner(std::uint32_t id) const noexcept {
        return winning_slot(slots_[id][0], slots_[id][1]);
    }

    int TrfRegion::winner_slot(std::uint32_t id) const noexcept {
        if (slots_[id][1] &&
            (!slots_[id][0] || slots_[id][1]->slot_generation > slots_[id][0]->slot_generation)) {
            return 1;
        }
        return 0;
    }

    int TrfRegion::shadow_slot(std::uint32_t id) const noexcept {
        if (!slots_[id][0]) {
            return 0;
        }
        if (!slots_[id][1]) {
            return 1;
        }
        const auto chosen = winning_slot(slots_[id][0], slots_[id][1]);
        // Slot B wins only when it is strictly newer; a tie belongs to slot A (§6 rule 2).
        if (chosen && slots_[id][1] && chosen->slot_generation == slots_[id][1]->slot_generation &&
            slots_[id][0] && slots_[id][1]->slot_generation > slots_[id][0]->slot_generation) {
            return 0;
        }
        return 1;
    }

    void TrfRegion::refresh_index() {
        index_bytes_.assign(index_size, std::byte{ 0 });
        for (std::uint32_t id = 0; id < index_capacity; ++id) {
            for (int s = 0; s < 2; ++s) {
                if (!slots_[id][s]) {
                    continue;
                }
                std::array<std::byte, slot_size> encoded{};
                slots_[id][s]->encode(encoded);
                std::memcpy(index_bytes_.data() +
                    static_cast<std::size_t>(id) * index_entry_size + static_cast<std::size_t>(s) * slot_size,
                    encoded.data(), slot_size);
            }
        }
        index_crc32c_ = crc32c(index_bytes_);
        index_dirty_ = false;
    }

    void TrfRegion::refresh_index_crc() {
        // A region that was just created has no buffer yet; nothing has been written to it.
        if (index_bytes_.size() != index_size) {
            refresh_index();
            return;
        }
        if (!index_dirty_) {
            return;
        }
        index_crc32c_ = crc32c(index_bytes_);
        index_dirty_ = false;
    }

    void TrfRegion::store_index_slot(std::uint32_t id, int slot,
        const std::optional<Slot>& entry) {

        if (index_bytes_.size() != index_size) {
            refresh_index();
            return;
        }
        auto* target = index_bytes_.data() +
            static_cast<std::size_t>(id) * index_entry_size + static_cast<std::size_t>(slot) * slot_size;
        std::array<std::byte, slot_size> encoded{};
        if (entry) {
            entry->encode(encoded);
        }
        std::memcpy(target, encoded.data(), slot_size);
        // 128 KiB of checksum is not worth paying on every save; the footer asks for it once.
        index_dirty_ = true;
    }

    std::expected<void, TrfError> TrfRegion::adopt_blank(const RegionOptions& options,
        const TrfError& failure) {
        if (failure.code != TrfErrorCode::CorruptHeader) {
            return std::unexpected(failure);
        }

        // Only a file with no byte written at all is safe to write again: a torn header with
        // a valid footer is rebuilt above, and a header with payload behind it is a real
        // file whose contents this path must never throw away.
        std::array<std::byte, 64 * 1024> block{};
        for (std::uint64_t offset = 0; offset < file_size_; offset += block.size()) {
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(block.size(),
                file_size_ - offset));
            if (auto read = file_.read_at(offset, std::span<std::byte>(block.data(), count));
                !read) {
                return std::unexpected(read.error());
            }
            const auto end = block.begin() + static_cast<std::ptrdiff_t>(count);
            if (std::any_of(block.begin(), end, [](std::byte value) {
                    return value != std::byte{ 0 };
                })) {
                return std::unexpected(failure);
            }
        }

        header_ = fresh_header(options);
        if (auto written = write_header(); !written) {
            return std::unexpected(written.error());
        }
        if (auto written = write_footer(false); !written) {
            return std::unexpected(written.error());
        }
        return {};
    }

    std::expected<void, TrfError> TrfRegion::write_header() {
        std::array<std::byte, header_size> bytes{};
        header_.encode(bytes);
        if (auto written = file_.write_at(0, bytes); !written) {
            return std::unexpected(written.error());
        }
        header_dirty_ = false;
        footer_dirty_ = true;
        return {};
    }

    std::expected<void, TrfError> TrfRegion::write_footer(bool sync) {
        Footer footer = Footer::from_header(header_);
        refresh_index_crc();
        footer.index_crc32c = index_crc32c_;

        std::array<std::byte, footer_size> bytes{};
        footer.encode(bytes);
        if (auto written = file_.write_at(file_size_ - footer_size, bytes); !written) {
            return std::unexpected(written.error());
        }
        footer_dirty_ = false;

        if (sync) {
            if (auto barrier = file_.barrier(); !barrier) {
                return std::unexpected(barrier.error());
            }
        }
        return {};
    }

    std::expected<void, TrfError> TrfRegion::write_index() {
        refresh_index_crc();
        return file_.write_at(header_size, index_bytes_);
    }

    std::expected<void, TrfError> TrfRegion::unseal() {
        header_.flags &= ~header_flags::sealed;
        header_.sha256 = Sha256Digest{};
        if (auto written = write_header(); !written) {
            return std::unexpected(written.error());
        }
        if (auto barrier = file_.barrier(); !barrier) {
            return std::unexpected(barrier.error());
        }
        if (auto written = write_footer(true); !written) {
            return std::unexpected(written.error());
        }
        return {};
    }

    std::expected<void, TrfError> TrfRegion::read_record(const Slot& slot) const {
        auto& stored = record_buffer();
        stored.resize(slot.stored_size);
        return file_.read_at(slot.record_offset, stored);
    }

    std::expected<void, TrfError> TrfRegion::decode_record(const Slot& slot, std::uint32_t id,
        std::vector<std::byte>& out) const {

        const auto& buffer = record_buffer();
        const auto stored = std::span<const std::byte>(buffer.data(), slot.stored_size);

        const std::uint32_t prefix_size = load_u32(stored.data());
        const std::uint32_t prefix_crc = load_u32(stored.data() + 4);
        if (prefix_size != slot.raw_size) {
            return std::unexpected(make_chunk_error(TrfErrorCode::CrcMismatch, id,
                "record prefix size disagrees with the index"));
        }

        const auto payload = stored.subspan(record_prefix_size);
        const std::uint32_t computed = crc32c(payload);
        if (computed != prefix_crc || computed != slot.stored_crc32c) {
            return std::unexpected(make_chunk_error(TrfErrorCode::CrcMismatch, id,
                "stored payload CRC mismatch"));
        }

        if (slot.compression == compression::stored) {
            out.assign(payload.begin(), payload.end());
        }
        else if (slot.compression == compression::lz4) {
            out.resize(slot.raw_size);
            if (auto decoded = lz4_decompress(payload, out, id); !decoded) {
                out.clear();
                return std::unexpected(decoded.error());
            }
            // The prefix and the slot CRC cover the bytes on disk; the raw CRC covers what
            // they expand to, so a block that decodes to the wrong text is caught too.
            if (crc32c(out) != slot.raw_crc32c) {
                out.clear();
                return std::unexpected(make_chunk_error(TrfErrorCode::CrcMismatch, id,
                    "raw payload CRC mismatch"));
            }
        }
        else {
            return std::unexpected(make_chunk_error(TrfErrorCode::CompressionFailed, id,
                "unknown compression codec"));
        }
        return {};
    }

    std::expected<LoadResult, TrfError> TrfRegion::load_chunk(std::int32_t cx, std::int32_t cz,
        std::vector<std::byte>& out) {

        const std::uint32_t id = chunk_id(cx, cz);
        std::optional<Slot> primary;
        std::optional<Slot> fallback;

        // Readers share the region: a read names its own offset in the handle, so two threads
        // copy records out of one region at the same time. A writer takes the region alone,
        // which is what keeps a compaction from swapping the handle under a running read.
        {
            std::shared_lock<std::shared_mutex> lock(mutex_);
            const auto chosen = winner(id);

            LoadResult result;
            if (!chosen) {
                return result;
            }

            result.generation = chosen->slot_generation;
            if (chosen->deleted()) {
                result.tombstone = true;
                return result;
            }
            if (chosen->damaged() || !chosen->addresses_record()) {
                return result;
            }

            // A power cut between the record and its index slot leaves the newer slot pointing
            // at bytes that no longer match. The older generation in the other half still
            // holds the column, so it is kept as the fallback.
            const int winning = winner_slot(id);
            const auto& first = slots_[id][winning];
            const auto& second = slots_[id][1 - winning];
            if (first && !first->deleted() && !first->damaged() && first->addresses_record()) {
                primary = *first;
            }
            if (second && !second->deleted() && !second->damaged() && second->addresses_record()) {
                fallback = *second;
            }

            if (!primary) {
                return LoadResult{};
            }

            // The record leaves the file while the region is held, because the handle itself
            // belongs to the region; the checksum and the decompression below run without it.
            if (auto read = read_record(*primary); !read) {
                return std::unexpected(read.error());
            }
        }

        const auto loaded = [](const Slot& slot) {
            LoadResult result;
            result.present = true;
            result.generation = slot.slot_generation;
            result.compression = slot.compression;
            result.edited = slot.edited();
            result.wire_ready = slot.wire_ready();
            result.wire_current = slot.wire_current();
            result.light_full = slot.light_full();
            return result;
        };

        auto read = decode_record(*primary, id, out);
        if (read) {
            return loaded(*primary);
        }

        // Only damaged bytes fall back; an I/O error or a broken codec would fail the other
        // half the same way.
        if (read.error().code != TrfErrorCode::CrcMismatch) {
            out.clear();
            return std::unexpected(read.error());
        }
        out.clear();

        if (fallback) {
            {
                std::shared_lock<std::shared_mutex> lock(mutex_);
                if (auto again = read_record(*fallback); !again) {
                    return std::unexpected(again.error());
                }
            }
            auto older = decode_record(*fallback, id, out);
            if (older) {
                return loaded(*fallback);
            }
            return std::unexpected(older.error());
        }

        return std::unexpected(read.error());
    }

    std::expected<LoadResult, TrfError> TrfRegion::peek(std::int32_t cx, std::int32_t cz) const {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        const auto chosen = winner(chunk_id(cx, cz));

        LoadResult result;
        if (!chosen) {
            return result;
        }
        result.generation = chosen->slot_generation;
        if (chosen->deleted()) {
            result.tombstone = true;
            return result;
        }
        if (chosen->damaged() || !chosen->addresses_record()) {
            return result;
        }
        result.present = true;
        result.compression = chosen->compression;
        result.edited = chosen->edited();
        result.wire_ready = chosen->wire_ready();
        result.wire_current = chosen->wire_current();
        result.light_full = chosen->light_full();
        return result;
    }

    std::expected<void, TrfError> TrfRegion::ensure_capacity(std::uint64_t needed_end) {
        if (needed_end + footer_size <= file_size_) {
            return {};
        }

        std::uint64_t target = std::max<std::uint64_t>(file_size_ * 2, needed_end + footer_size);
        target = align_up(target, region_grow_quantum);
        if (target > region_size) {
            target = region_size;
        }
        if (needed_end + footer_size > target) {
            return std::unexpected(make_error(TrfErrorCode::TooLarge,
                "region has reached its 4 GiB capacity"));
        }

        if (auto resized = file_.resize(target); !resized) {
            return std::unexpected(resized.error());
        }
        file_size_ = target;
        footer_dirty_ = true;
        return write_footer(false);
    }

    std::expected<void, TrfError> TrfRegion::append_record(std::uint32_t id,
        std::span<const std::byte> payload, std::uint8_t flags) {

        // Records are compressed when the codec actually saves bytes; an incompressible
        // chunk stays Stored, which the index and §21 both accept alongside it.
        std::vector<std::byte> compressed;
        std::span<const std::byte> stored = payload;
        std::uint8_t codec = compression::stored;
        if (payload.size() >= lz4_min_input) {
            compressed = lz4_compress(payload);
            if (!compressed.empty() &&
                compressed.size() + stored_framing_overhead >= min_compressed_stored_size &&
                compressed.size() + stored_framing_overhead < payload.size()) {
                stored = compressed;
                codec = compression::lz4;
            }
        }

        const std::uint32_t stored_size = static_cast<std::uint32_t>(stored.size()) +
            stored_framing_overhead;
        std::uint64_t offset = align_up(std::max<std::uint64_t>(header_.data_end, data_start),
            data_align);

        if (auto capacity = ensure_capacity(offset + stored_size); !capacity) {
            // Growth is capped by the 4 GiB region, so reclaim dead records and retry once.
            if (auto compacted = compact_locked(); !compacted) {
                return std::unexpected(compacted.error());
            }
            offset = align_up(std::max<std::uint64_t>(header_.data_end, data_start), data_align);
            if (auto retried = ensure_capacity(offset + stored_size); !retried) {
                return std::unexpected(make_chunk_error(TrfErrorCode::TooLarge, id,
                    "region cannot hold this record"));
            }
        }

        // The prefix and the payload go out as two writes instead of one copy of the whole
        // record, which for a chunk is tens of kilobytes of memcpy per save.
        std::array<std::byte, record_prefix_size> prefix{};
        store_u32(prefix.data(), static_cast<std::uint32_t>(payload.size()));
        const std::uint32_t stored_crc = crc32c(stored);
        store_u32(prefix.data() + 4, stored_crc);

        if (auto written = file_.write_at(offset, prefix); !written) {
            return std::unexpected(written.error());
        }
        if (auto written = file_.write_at(offset + record_prefix_size, stored); !written) {
            return std::unexpected(written.error());
        }

        const auto previous = winner(id);

        Slot slot;
        slot.record_offset = static_cast<std::uint32_t>(offset);
        slot.stored_size = stored_size;
        slot.raw_size = static_cast<std::uint32_t>(payload.size());
        slot.compression = codec;
        slot.flags = flags;
        slot.lx = static_cast<std::uint8_t>(id & 31);
        slot.lz = static_cast<std::uint8_t>((id >> 5) & 31);
        slot.stored_crc32c = stored_crc;
        slot.raw_crc32c = codec == compression::stored ? stored_crc : crc32c(payload);
        slot.slot_generation = next_slot_generation(slots_[id][0], slots_[id][1]);

        // The slot is written whole and carries its own CRC, so the zero pass that used to
        // precede it only doubled the writes; a torn write fails its CRC either way.
        const int target = shadow_slot(id);
        std::array<std::byte, slot_size> encoded{};
        slot.encode(encoded);
        if (auto written = file_.write_at(slot_offset_of(id, target), encoded); !written) {
            return std::unexpected(written.error());
        }

        slots_[id][target] = slot;
        store_index_slot(id, target, slots_[id][target]);

        // The padding between two records is dead space the same way a replaced record is, so
        // the running total counts it here. Without it a reopen, which sizes the dead space
        // from the gap between the first and the last record, would report a larger total.
        if (offset > header_.data_end) {
            header_.dead_bytes += static_cast<std::uint32_t>(offset - header_.data_end);
        }

        // The running total moves by the one slot that changed, so the save no longer scans
        // the whole index to learn how much of the file the live records cover.
        if (!previous || previous->deleted() || previous->damaged()) {
            header_.chunk_count += 1;
            live_bytes_ += stored_size;
        }
        else {
            header_.dead_bytes += previous->stored_size;
            live_bytes_ = live_bytes_ >= previous->stored_size
                ? live_bytes_ - previous->stored_size + stored_size
                : stored_size;
        }
        header_.data_end = static_cast<std::uint32_t>(offset + stored_size);

        // Clamp the dead total so a uint32 wrap can never turn a full region into an
        // apparently empty one (§10.1 step 6).
        const std::uint64_t span = static_cast<std::uint64_t>(header_.data_end) - data_start;
        const std::uint64_t dead_limit = span > live_bytes_ ? span - live_bytes_ : 0;
        if (header_.dead_bytes > dead_limit) {
            header_.dead_bytes = static_cast<std::uint32_t>(dead_limit);
        }

        header_dirty_ = true;
        reclaim_dead_space();
        return {};
    }

    void TrfRegion::reclaim_dead_space() {
        if (file_size_ < compact_min_file_size ||
            static_cast<std::uint64_t>(header_.dead_bytes) <= file_size_ / 2) {
            return;
        }
        // The save that reached this point is already on disk, and a failed rewrite leaves the
        // file as it was, so the caller is not told; the next save tries again.
        (void)compact_locked();
    }

    std::expected<void, TrfError> TrfRegion::save_chunk(std::int32_t cx, std::int32_t cz,
        std::span<const std::byte> payload, std::uint8_t flags) {

        std::unique_lock<std::shared_mutex> lock(mutex_);
        if (read_only_) {
            return std::unexpected(make_error(TrfErrorCode::ReadOnly, "region is open read-only"));
        }
        if (payload.empty() || payload.size() > max_raw_size) {
            return std::unexpected(make_chunk_error(TrfErrorCode::TooLarge, chunk_id(cx, cz),
                "payload size is outside the record bounds"));
        }

        if (header_.sealed()) {
            if (auto cleared = unseal(); !cleared) {
                return std::unexpected(cleared.error());
            }
        }

        return append_record(chunk_id(cx, cz), payload, flags);
    }

    std::expected<bool, TrfError> TrfRegion::delete_chunk(std::int32_t cx, std::int32_t cz) {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        if (read_only_) {
            return std::unexpected(make_error(TrfErrorCode::ReadOnly, "region is open read-only"));
        }

        if (header_.sealed()) {
            if (auto cleared = unseal(); !cleared) {
                return std::unexpected(cleared.error());
            }
        }

        const std::uint32_t id = chunk_id(cx, cz);
        const auto previous = winner(id);
        // Delete is idempotent: nothing to remove is not an error.
        if (!previous || previous->deleted() || !previous->addresses_record()) {
            return false;
        }

        // The tombstone keeps the dead record's coordinates and sizes so the bytes it
        // orphaned stay accounted for, and it carries no payload flags (§10.4).
        Slot tombstone;
        tombstone.record_offset = previous->record_offset;
        tombstone.stored_size = previous->stored_size;
        tombstone.raw_size = previous->raw_size;
        tombstone.compression = previous->compression;
        tombstone.stored_crc32c = previous->stored_crc32c;
        tombstone.raw_crc32c = previous->raw_crc32c;
        tombstone.lx = previous->lx;
        tombstone.lz = previous->lz;
        tombstone.flags = slot_flags::deleted;
        tombstone.slot_generation = next_slot_generation(slots_[id][0], slots_[id][1]);

        const int target = shadow_slot(id);
        std::array<std::byte, slot_size> encoded{};
        tombstone.encode(encoded);
        if (auto written = file_.write_at(slot_offset_of(id, target), encoded); !written) {
            return std::unexpected(written.error());
        }

        slots_[id][target] = tombstone;
        store_index_slot(id, target, slots_[id][target]);

        if (header_.chunk_count > 0) {
            header_.chunk_count -= 1;
        }
        header_.dead_bytes += previous->stored_size;
        live_bytes_ = live_bytes_ >= previous->stored_size
            ? live_bytes_ - previous->stored_size
            : 0;

        // Same clamp as the save path: dead_bytes must never wrap around.
        const std::uint64_t span = static_cast<std::uint64_t>(header_.data_end) - data_start;
        const std::uint64_t dead_limit = span > live_bytes_ ? span - live_bytes_ : 0;
        if (header_.dead_bytes > dead_limit) {
            header_.dead_bytes = static_cast<std::uint32_t>(dead_limit);
        }

        header_dirty_ = true;
        reclaim_dead_space();
        return true;
    }

    std::expected<void, TrfError> TrfRegion::compact() {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        if (read_only_) {
            return std::unexpected(make_error(TrfErrorCode::ReadOnly, "region is open read-only"));
        }
        return compact_locked();
    }

    std::expected<void, TrfError> TrfRegion::reopen_handle(
        std::optional<std::uint64_t> expected_generation) {

        file_.close();
        auto opened = TrfFile::open(path_);
        if (!opened) {
            return std::unexpected(opened.error());
        }
        if (auto locked = opened->lock_exclusive(); !locked) {
            return std::unexpected(locked.error());
        }

        auto size = opened->size();
        if (!size) {
            return std::unexpected(size.error());
        }
        if (*size < data_start + footer_size) {
            return std::unexpected(make_error(TrfErrorCode::CorruptHeader,
                "region file shrank below its metadata after the swap"));
        }

        if (expected_generation) {
            std::array<std::byte, header_size> bytes{};
            if (auto read = opened->read_at(0, bytes); !read) {
                return std::unexpected(read.error());
            }
            const auto decoded = Header::decode(bytes);
            if (!decoded || decoded->generation != *expected_generation) {
                return std::unexpected(make_error(TrfErrorCode::CorruptHeader,
                    "region file after the swap is not the one that was written"));
            }
        }

        file_ = std::move(*opened);
        file_size_ = *size;
        return {};
    }

    std::expected<void, TrfError> TrfRegion::compact_locked() {
        auto temporary = path_;
        temporary += ".tmp";
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);

        // Sizing the copy from the surviving records lets compaction shrink a region that
        // accumulated dead space instead of keeping its old footprint.
        // The same walk the write loop below makes, alignment included: sizing without the
        // padding undercounts by up to seven bytes per record, and the footer would then be
        // written over the tail of the last one.
        std::uint64_t needed = data_start;
        for (std::uint32_t probe = 0; probe < index_capacity; ++probe) {
            const auto survivor = winner(probe);
            if (survivor && survivor->addresses_record() && !survivor->deleted() &&
                !survivor->damaged()) {
                needed = align_up(needed, data_align);
                needed += survivor->stored_size;
            }
        }
        needed = align_up(needed, data_align);
        needed += footer_size;

        if (needed > region_size) {
            return std::unexpected(make_error(TrfErrorCode::TooLarge,
                "compacted region would exceed the 4 GiB cap"));
        }

        std::uint64_t target_size = align_up(needed, region_grow_quantum);
        target_size = std::max<std::uint64_t>(target_size, initial_region_size);
        if (target_size > region_size) {
            target_size = region_size;
        }

        if (auto created = TrfFile::create(temporary, target_size); !created) {
            return std::unexpected(created.error());
        }

        auto out = TrfFile::open(temporary);
        if (!out) {
            return std::unexpected(out.error());
        }

        Header next = header_;
        next.generation = header_.generation + 1;
        next.flags &= ~header_flags::sealed;
        next.sha256 = Sha256Digest{};
        next.dead_bytes = 0;
        next.chunk_count = 0;
        next.data_end = static_cast<std::uint32_t>(data_start);
        next.modified_ms = now_ms();

        std::array<std::array<std::optional<Slot>, 2>, index_capacity> rebuilt{};
        std::uint64_t offset = data_start;
        std::uint64_t live_bytes = 0;

        for (std::uint32_t id = 0; id < index_capacity; ++id) {
            const auto chosen = winner(id);
            if (!chosen) {
                continue;
            }

            if (chosen->deleted()) {
                // A delete must survive compaction, and losing the record turns it into
                // the canonical form that needs no bytes (§16).
                Slot tombstone;
                tombstone.lx = chosen->lx;
                tombstone.lz = chosen->lz;
                tombstone.flags = slot_flags::deleted;
                tombstone.slot_generation = chosen->slot_generation + 1;
                rebuilt[id][0] = tombstone;
                continue;
            }
            if (chosen->damaged() || !chosen->addresses_record()) {
                continue;
            }

            auto& record = record_buffer();
            record.resize(chosen->stored_size);
            if (auto read = file_.read_at(chosen->record_offset, record); !read) {
                return std::unexpected(read.error());
            }
            if (auto written = out->write_at(offset, record); !written) {
                return std::unexpected(written.error());
            }

            Slot slot = *chosen;
            slot.record_offset = static_cast<std::uint32_t>(offset);
            slot.slot_generation = chosen->slot_generation + 1;
            rebuilt[id][0] = slot;

            offset = align_up(offset + chosen->stored_size, data_align);
            next.chunk_count += 1;
            live_bytes += slot.stored_size;
        }

        next.data_end = static_cast<std::uint32_t>(offset);
        // The last record ends on an alignment boundary, so what is left between it and the
        // footer is padding; the header reports that instead of a zero a reopen would
        // contradict.
        live_bytes_ = live_bytes;
        next.dead_bytes = static_cast<std::uint32_t>(offset - data_start - live_bytes);

        // The new table is built on the side: a failure before the swap must leave the region
        // describing the file it still has open.
        std::vector<std::byte> compacted_index(index_size, std::byte{ 0 });
        for (std::uint32_t id = 0; id < index_capacity; ++id) {
            for (int s = 0; s < 2; ++s) {
                if (!rebuilt[id][s]) {
                    continue;
                }
                std::array<std::byte, slot_size> encoded{};
                rebuilt[id][s]->encode(encoded);
                std::memcpy(compacted_index.data() +
                    static_cast<std::size_t>(id) * index_entry_size + static_cast<std::size_t>(s) * slot_size,
                    encoded.data(), slot_size);
            }
        }

        if (auto written = out->write_at(header_size, compacted_index); !written) {
            return std::unexpected(written.error());
        }

        const std::uint32_t compacted_crc = crc32c(compacted_index);
        Footer footer = Footer::from_header(next);
        footer.index_crc32c = compacted_crc;
        footer.sha256 = Sha256Digest{};
        std::array<std::byte, footer_size> footer_bytes{};
        footer.encode(footer_bytes);
        if (auto written = out->write_at(target_size - footer_size, footer_bytes); !written) {
            return std::unexpected(written.error());
        }

        std::array<std::byte, header_size> header_bytes{};
        next.encode(header_bytes);
        if (auto written = out->write_at(0, header_bytes); !written) {
            return std::unexpected(written.error());
        }

        if (auto barrier = out->barrier(); !barrier) {
            return std::unexpected(barrier.error());
        }
        out->close();

#ifdef _WIN32
        // ReplaceFileW refuses a target that still has open handles, so the region
        // releases its own descriptor before the swap (§16 step 4).
        file_.close();
#endif

        if (auto replaced = TrfFile::replace(temporary, path_); !replaced) {
            // The old file is still in place, but this region closed its handle for the swap:
            // without opening it again every later save would fail on a closed file.
            (void)reopen_handle(std::nullopt);
            return std::unexpected(replaced.error());
        }
        // A directory flush is advisory: the rename already happened, so a failure here
        // leaves nothing to roll back.
        (void)TrfFile::sync_directory(path_.parent_path());

        if (auto reopened = reopen_handle(next.generation); !reopened) {
            // The bytes on disk may be the compacted file already, so the in-memory header is
            // no longer trusted; a handle without the check keeps later calls from writing
            // through a closed file.
            const auto failure = reopened.error();
            (void)reopen_handle(std::nullopt);
            return std::unexpected(failure);
        }

        header_ = next;
        slots_ = rebuilt;
        index_bytes_ = std::move(compacted_index);
        index_crc32c_ = compacted_crc;
        index_dirty_ = false;
        header_dirty_ = false;
        footer_dirty_ = false;
        return {};
    }

    std::expected<void, TrfError> TrfRegion::seal() {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        if (read_only_) {
            return std::unexpected(make_error(TrfErrorCode::ReadOnly, "region is open read-only"));
        }
        if (header_.sealed()) {
            return {};
        }

        header_.flags |= header_flags::sealed;
        header_.generation += 1;
        header_.sha256 = Sha256Digest{};
        header_.modified_ms = now_ms();

        std::array<std::byte, header_size> header_bytes{};
        header_.encode(header_bytes);

        refresh_index_crc();
        const auto& index_bytes = index_bytes_;

        std::vector<std::byte> covered;
        covered.reserve(header_size + index_size);
        covered.insert(covered.end(), header_bytes.begin(), header_bytes.begin() + header_crc_coverage + 4);
        covered.insert(covered.end(), header_bytes.begin() + header_reserved_offset, header_bytes.end());
        covered.insert(covered.end(), index_bytes.begin(), index_bytes.end());

        const auto digest = sha256(covered);
        if (!digest) {
            header_.flags &= ~header_flags::sealed;
            header_.generation -= 1;
            return std::unexpected(make_error(TrfErrorCode::Io,
                "cannot compute the seal digest"));
        }

        Footer footer = Footer::from_header(header_);
        footer.sha256 = *digest;
        footer.index_crc32c = crc32c(index_bytes);
        std::array<std::byte, footer_size> footer_bytes{};
        footer.encode(footer_bytes);

        if (auto written = file_.write_at(file_size_ - footer_size, footer_bytes); !written) {
            return std::unexpected(written.error());
        }
        if (auto barrier = file_.barrier(); !barrier) {
            header_.flags &= ~header_flags::sealed;
            header_.generation -= 1;
            return std::unexpected(barrier.error());
        }

        header_.sha256 = *digest;
        if (auto written = write_header(); !written) {
            return std::unexpected(written.error());
        }
        footer_dirty_ = false;

        if (auto barrier = file_.barrier(); !barrier) {
            // Neither write was confirmed, so the region must not keep claiming to be sealed:
            // the next save would otherwise append to a file the header says is finished.
            header_.flags &= ~header_flags::sealed;
            header_.generation -= 1;
            header_.sha256 = Sha256Digest{};
            header_dirty_ = true;
            return std::unexpected(barrier.error());
        }
        return {};
    }

    std::expected<void, TrfError> TrfRegion::flush() {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        if (!file_.valid() || read_only_) {
            return {};
        }
        if (footer_dirty_) {
            if (auto written = write_footer(false); !written) {
                return std::unexpected(written.error());
            }
        }
        if (header_dirty_) {
            if (auto written = write_header(); !written) {
                return std::unexpected(written.error());
            }
        }
        return file_.barrier();
    }

}
