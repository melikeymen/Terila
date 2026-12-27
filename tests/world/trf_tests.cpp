#include <gtest/gtest.h>

#include "world/trf/trf_crc32c.hpp"
#include "world/trf/trf_format.hpp"
#include "world/trf/trf_header.hpp"
#include "world/trf/trf_lz4.hpp"
#include "world/trf/trf_region.hpp"
#include "world/trf/trf_slot.hpp"
#include "world/trf/trf_store.hpp"
#include "version/mc_version.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <thread>
#include <string>
#include <string_view>
#include <vector>

namespace {

    namespace fs = std::filesystem;
    namespace trf = terila::world::trf;

    class TempDir {
    public:
        TempDir() {
            static std::atomic<std::uint64_t> counter{ 0 };
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            path_ = fs::temp_directory_path() / ("terila_trf_" + std::to_string(stamp) + "_" +
                std::to_string(counter++));
            fs::create_directories(path_);
        }
        ~TempDir() {
            std::error_code ec;
            fs::remove_all(path_, ec);
        }

        TempDir(const TempDir&) = delete;
        TempDir& operator=(const TempDir&) = delete;

        const fs::path& path() const { return path_; }

    private:
        fs::path path_;
    };

    trf::RegionOptions region_options(std::int32_t rx = 0, std::int32_t rz = 0) {
        trf::RegionOptions options;
        options.region_x = rx;
        options.region_z = rz;
        options.seed = 1337;
        return options;
    }

    std::vector<std::byte> payload_bytes(std::size_t size, std::uint8_t salt) {
        std::vector<std::byte> bytes(size);
        for (std::size_t i = 0; i < size; ++i) {
            bytes[i] = static_cast<std::byte>((i * 31u + salt) & 0xFFu);
        }
        return bytes;
    }

    std::span<const std::byte> as_span(const std::vector<std::byte>& bytes) {
        return std::span<const std::byte>(bytes);
    }

    std::span<const std::byte> as_span(std::string_view text) {
        return std::span<const std::byte>(
            reinterpret_cast<const std::byte*>(text.data()), text.size());
    }

} // namespace

// --- §9 checksums -----------------------------------------------------------

TEST(TrfCrc32cTest, MatchesTheStandardCheckValue) {
    EXPECT_EQ(trf::crc32c(as_span(std::string_view("123456789"))), 0xE3069283u);
    EXPECT_EQ(trf::crc32c_software(as_span(std::string_view("123456789"))), 0xE3069283u);
}

TEST(TrfCrc32cTest, EmptyInputIsZero) {
    EXPECT_EQ(trf::crc32c({}), 0u);
    EXPECT_EQ(trf::crc32c_software({}), 0u);
}

TEST(TrfCrc32cTest, HardwareAndSoftwareAgree) {
    const auto bytes = payload_bytes(4096, 0x5A);
    EXPECT_EQ(trf::crc32c(as_span(bytes)), trf::crc32c_software(as_span(bytes)));
}

// The hardware path splits a large buffer into three lanes and joins their checksums, so the
// lengths around a lane block are where a wrong join shows up.
TEST(TrfCrc32cTest, WidePathAgreesWithTheByteWiseChecksum) {
    const std::uint32_t seed = 0x9E3779B9u;
    for (const std::size_t size : { std::size_t{ 1 }, std::size_t{ 3071 }, std::size_t{ 3072 },
             std::size_t{ 3073 }, std::size_t{ 6144 }, std::size_t{ 6145 },
             std::size_t{ 50000 } }) {
        const auto bytes = payload_bytes(size, 0x21);
        EXPECT_EQ(trf::crc32c(as_span(bytes)), trf::crc32c_software(as_span(bytes))) << size;
        EXPECT_EQ(trf::crc32c(as_span(bytes), seed),
            trf::crc32c_software(as_span(bytes), seed)) << size;
    }
}

TEST(TrfCrc32cTest, ChainedSeedMatchesTheWholeBuffer) {
    const auto head = trf::crc32c(as_span(std::string_view("123")));
    EXPECT_EQ(trf::crc32c(as_span(std::string_view("456789")), head),
        trf::crc32c(as_span(std::string_view("123456789"))));
}

// --- §5 header -------------------------------------------------------------

TEST(TrfHeaderTest, RoundTripsEveryField) {
    trf::Header header;
    header.flags = trf::header_flags::generated | trf::header_flags::sealed;
    header.region_x = -3;
    header.region_z = 7;
    header.chunk_count = 42;
    header.data_end = static_cast<std::uint32_t>(trf::data_start + 8192);
    header.dead_bytes = 512;
    header.generation = 11;
    header.created_ms = 1234;
    header.modified_ms = 5678;
    header.seed = -99;
    header.world_uuid[3] = std::byte{ 0xAB };
    header.generator_version = 2;
    header.generator_id = 0xDEADBEEFu;
    header.default_compression = trf::compression::stored;

    std::array<std::byte, trf::header_size> bytes{};
    header.encode(bytes);

    const auto decoded = trf::Header::decode(bytes);
    ASSERT_TRUE(decoded.has_value()) << trf::to_string(decoded.error().code);
    EXPECT_EQ(decoded->version_major, header.version_major);
    EXPECT_EQ(decoded->flags, header.flags);
    EXPECT_EQ(decoded->region_x, header.region_x);
    EXPECT_EQ(decoded->region_z, header.region_z);
    EXPECT_EQ(decoded->chunk_count, header.chunk_count);
    EXPECT_EQ(decoded->data_end, header.data_end);
    EXPECT_EQ(decoded->dead_bytes, header.dead_bytes);
    EXPECT_EQ(decoded->generation, header.generation);
    EXPECT_EQ(decoded->created_ms, header.created_ms);
    EXPECT_EQ(decoded->modified_ms, header.modified_ms);
    EXPECT_EQ(decoded->seed, header.seed);
    EXPECT_EQ(decoded->world_uuid, header.world_uuid);
    EXPECT_EQ(decoded->generator_version, header.generator_version);
    EXPECT_EQ(decoded->generator_id, header.generator_id);
    EXPECT_EQ(decoded->default_compression, header.default_compression);
}

TEST(TrfHeaderTest, RejectsATamperedByte) {
    trf::Header header;
    std::array<std::byte, trf::header_size> bytes{};
    header.encode(bytes);
    bytes[0x10] ^= std::byte{ 0xFF };

    const auto decoded = trf::Header::decode(bytes);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code, trf::TrfErrorCode::CorruptHeader);
}

TEST(TrfHeaderTest, RejectsAnUnsupportedMajorVersion) {
    trf::Header header;
    header.version_major = 2;
    std::array<std::byte, trf::header_size> bytes{};
    header.encode(bytes);

    const auto decoded = trf::Header::decode(bytes);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code, trf::TrfErrorCode::UnsupportedFormat);
}

// --- §6/§7.3 footer --------------------------------------------------------

TEST(TrfFooterTest, RoundTripsAndMatchesTheHeader) {
    trf::Header header;
    header.chunk_count = 9;
    header.data_end = static_cast<std::uint32_t>(trf::data_start + 4096);
    header.generation = 3;
    header.region_x = -2;
    header.region_z = 5;

    const auto footer = trf::Footer::from_header(header);
    EXPECT_EQ(footer.chunk_count, header.chunk_count);
    EXPECT_EQ(footer.data_end, header.data_end);
    EXPECT_EQ(footer.generation, header.generation);

    std::array<std::byte, trf::footer_size> bytes{};
    footer.encode(bytes);
    const auto decoded = trf::Footer::decode(bytes);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->chunk_count, footer.chunk_count);
    EXPECT_EQ(decoded->region_x, footer.region_x);
    EXPECT_EQ(decoded->region_z, footer.region_z);
}

TEST(TrfFooterTest, RejectsATamperedByte) {
    trf::Footer footer;
    std::array<std::byte, trf::footer_size> bytes{};
    footer.encode(bytes);
    bytes[0x08] ^= std::byte{ 0x7F };
    EXPECT_FALSE(trf::Footer::decode(bytes).has_value());
}

// --- §6 index slots -------------------------------------------------------

TEST(TrfSlotTest, RoundTripsTheAddressingFields) {
    trf::Slot slot;
    slot.record_offset = static_cast<std::uint32_t>(trf::data_start + 64);
    slot.stored_size = 512;
    slot.raw_size = 504;
    slot.compression = trf::compression::stored;
    slot.flags = static_cast<std::uint8_t>(
        trf::slot_flags::edited | trf::slot_flags::wire_ready);
    slot.lx = 3;
    slot.lz = 4;
    slot.slot_generation = 9;

    std::array<std::byte, trf::slot_size> bytes{};
    slot.encode(bytes);

    const auto decoded = trf::Slot::decode(bytes);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->record_offset, slot.record_offset);
    EXPECT_EQ(decoded->stored_size, slot.stored_size);
    EXPECT_EQ(decoded->raw_size, slot.raw_size);
    EXPECT_EQ(decoded->compression, slot.compression);
    EXPECT_EQ(decoded->flags, slot.flags);
    EXPECT_EQ(decoded->lx, slot.lx);
    EXPECT_EQ(decoded->lz, slot.lz);
    EXPECT_EQ(decoded->slot_generation, slot.slot_generation);
    EXPECT_TRUE(decoded->addresses_record());
    EXPECT_TRUE(decoded->edited());
    EXPECT_TRUE(decoded->wire_ready());
    EXPECT_FALSE(decoded->deleted());
}

TEST(TrfSlotTest, RejectsATamperedSlot) {
    trf::Slot slot;
    slot.record_offset = static_cast<std::uint32_t>(trf::data_start);
    slot.stored_size = 64;
    slot.raw_size = 56;
    slot.compression = trf::compression::stored;

    std::array<std::byte, trf::slot_size> bytes{};
    slot.encode(bytes);
    bytes[0] ^= std::byte{ 0x01 };

    EXPECT_FALSE(trf::Slot::decode(bytes).has_value());
}

TEST(TrfSlotTest, RecognisesTheCanonicalTombstone) {
    trf::Slot tombstone;
    tombstone.flags = trf::slot_flags::deleted;
    EXPECT_TRUE(tombstone.is_canonical_tombstone());
    EXPECT_TRUE(tombstone.deleted());
    EXPECT_FALSE(tombstone.addresses_record());

    trf::Slot pointing = tombstone;
    pointing.record_offset = 4096;
    EXPECT_FALSE(pointing.is_canonical_tombstone());
}

TEST(TrfSlotTest, RejectsARecordOutsideTheFile) {
    trf::Slot slot;
    slot.record_offset = 0xFFFFFF00u;
    slot.stored_size = 1024;
    slot.raw_size = 1016;
    slot.compression = trf::compression::stored;

    const auto valid = slot.validate(1024 * 1024, trf::no_chunk_id);
    EXPECT_FALSE(valid.has_value());
}

// --- §10/§13 region storage -----------------------------------------------

TEST(TrfRegionTest, SavesAndLoadsPayloadBytes) {
    TempDir dir;
    auto opened = trf::TrfRegion::open(dir.path() / "r.0.0.trf", region_options());
    ASSERT_TRUE(opened.has_value()) << trf::to_string(opened.error().code);
    auto& region = **opened;

    const auto payload = payload_bytes(2048, 7);
    ASSERT_TRUE(region.save_chunk(3, 5, as_span(payload),
        trf::chunk_flags(true, true, false)).has_value());

    std::vector<std::byte> loaded;
    const auto result = region.load_chunk(3, 5, loaded);
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->present);
    EXPECT_FALSE(result->tombstone);
    EXPECT_TRUE(result->edited);
    EXPECT_TRUE(result->wire_ready);
    EXPECT_EQ(loaded, payload);
}

// The loader tells a column whose light was computed by the current rules from one saved
// before the rules knew about placed light sources; without the flag an edited column would
// stream back with its lamps dark.
// A killed writer can leave a region file as a block of zeroes: no header, no footer, and no
// column to lose. Opening it writes the header again instead of failing every later save.
TEST(TrfRegionTest, WritesABlankRegionFileAgain) {
    TempDir dir;
    const auto path = dir.path() / "r.2.0.trf";
    {
        std::FILE* file = std::fopen(path.string().c_str(), "wb");
        ASSERT_NE(file, nullptr);
        const std::vector<char> zeroes(static_cast<std::size_t>(trf::initial_region_size), 0);
        ASSERT_EQ(std::fwrite(zeroes.data(), 1, zeroes.size(), file), zeroes.size());
        std::fclose(file);
    }

    auto opened = trf::TrfRegion::open(path, region_options(2));
    ASSERT_TRUE(opened.has_value()) << trf::to_string(opened.error().code);
    auto& region = **opened;

    const auto payload = payload_bytes(512, 3);
    ASSERT_TRUE(region.save_chunk(1, 1, as_span(payload),
        trf::chunk_flags(false, false, false)).has_value());

    std::vector<std::byte> loaded;
    const auto result = region.load_chunk(1, 1, loaded);
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->present);
    EXPECT_EQ(loaded, payload);
}

TEST(TrfRegionTest, TellsACurrentWireLayoutFromAnOlderSave) {
    TempDir dir;
    auto opened = trf::TrfRegion::open(dir.path() / "r.1.0.trf", region_options());
    ASSERT_TRUE(opened.has_value());
    auto& region = **opened;

    std::vector<std::byte> loaded;
    const auto payload = payload_bytes(512, 3);
    ASSERT_TRUE(region.save_chunk(1, 1, as_span(payload),
        trf::chunk_flags(false, true, true)).has_value());
    const auto current = region.load_chunk(1, 1, loaded);
    ASSERT_TRUE(current.has_value());
    EXPECT_TRUE(current->wire_current);

    // A slot written before the layout was tagged lacks the flag but still loads.
    const auto old_flags = static_cast<std::uint8_t>(
        trf::slot_flags::wire_ready | trf::slot_flags::light_full);
    ASSERT_TRUE(region.save_chunk(2, 2, as_span(payload), old_flags).has_value());
    const auto older = region.load_chunk(2, 2, loaded);
    ASSERT_TRUE(older.has_value());
    EXPECT_TRUE(older->present);
    EXPECT_FALSE(older->wire_current);
}

TEST(TrfRegionTest, TheLightFullFlagSurvivesTheRoundTrip) {
    TempDir dir;
    auto opened = trf::TrfRegion::open(dir.path() / "r.1.0.trf", region_options());
    ASSERT_TRUE(opened.has_value());
    auto& region = **opened;

    std::vector<std::byte> loaded;
    const auto payload = payload_bytes(512, 3);
    ASSERT_TRUE(region.save_chunk(2, 4, as_span(payload),
        trf::chunk_flags(true, true, false)).has_value());
    ASSERT_TRUE(region.load_chunk(2, 4, loaded).has_value());
    EXPECT_FALSE(region.load_chunk(2, 4, loaded)->light_full);

    ASSERT_TRUE(region.save_chunk(2, 4, as_span(payload),
        trf::chunk_flags(true, true, true)).has_value());
    const auto result = region.load_chunk(2, 4, loaded);
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->light_full);
}

TEST(TrfRegionTest, ReportsAbsentChunksWithoutAnError) {
    TempDir dir;
    auto opened = trf::TrfRegion::open(dir.path() / "r.0.0.trf", region_options());
    ASSERT_TRUE(opened.has_value());
    auto& region = **opened;

    std::vector<std::byte> loaded;
    const auto result = region.load_chunk(1, 2, loaded);
    ASSERT_TRUE(result.has_value());
    EXPECT_FALSE(result->present);
    EXPECT_FALSE(result->tombstone);
    EXPECT_TRUE(loaded.empty());
}

TEST(TrfRegionTest, DeleteWritesATombstoneAndIsIdempotent) {
    TempDir dir;
    auto opened = trf::TrfRegion::open(dir.path() / "r.0.0.trf", region_options());
    ASSERT_TRUE(opened.has_value());
    auto& region = **opened;

    ASSERT_TRUE(region.save_chunk(4, 4, as_span(payload_bytes(256, 1)),
        trf::chunk_flags(false, true, false)).has_value());

    const auto deleted = region.delete_chunk(4, 4);
    ASSERT_TRUE(deleted.has_value());
    EXPECT_TRUE(*deleted);

    std::vector<std::byte> loaded;
    const auto result = region.load_chunk(4, 4, loaded);
    ASSERT_TRUE(result.has_value());
    EXPECT_FALSE(result->present);
    EXPECT_TRUE(result->tombstone);

    const auto again = region.delete_chunk(4, 4);
    ASSERT_TRUE(again.has_value());
    EXPECT_FALSE(*again);
}

TEST(TrfRegionTest, SurvivesAReopen) {
    TempDir dir;
    const auto path = dir.path() / "r.0.0.trf";
    const auto payload = payload_bytes(1024, 3);

    {
        auto opened = trf::TrfRegion::open(path, region_options());
        ASSERT_TRUE(opened.has_value());
        auto& region = **opened;
        ASSERT_TRUE(region.save_chunk(0, 0, as_span(payload),
            trf::chunk_flags(true, true, false)).has_value());
        region.close();
    }

    auto reopened = trf::TrfRegion::open(path, region_options());
    ASSERT_TRUE(reopened.has_value()) << trf::to_string(reopened.error().code);
    auto& region = **reopened;
    EXPECT_EQ(region.header().chunk_count, 1u);

    std::vector<std::byte> loaded;
    const auto result = region.load_chunk(0, 0, loaded);
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->present);
    EXPECT_EQ(loaded, payload);
}

TEST(TrfRegionTest, SealMarksTheFileAndSavingUnsealsIt) {
    TempDir dir;
    const auto path = dir.path() / "r.0.0.trf";

    {
        auto opened = trf::TrfRegion::open(path, region_options());
        ASSERT_TRUE(opened.has_value());
        auto& region = **opened;
        ASSERT_TRUE(region.save_chunk(0, 0, as_span(payload_bytes(128, 1)),
            trf::chunk_flags(false, true, false)).has_value());
        ASSERT_TRUE(region.seal().has_value());
        EXPECT_TRUE(region.sealed());
        region.close();
    }

    auto reopened = trf::TrfRegion::open(path, region_options());
    ASSERT_TRUE(reopened.has_value());
    auto& region = **reopened;
    EXPECT_TRUE(region.sealed());

    ASSERT_TRUE(region.save_chunk(1, 0, as_span(payload_bytes(128, 2)),
        trf::chunk_flags(false, true, false)).has_value());
    EXPECT_FALSE(region.sealed());
}

TEST(TrfRegionTest, SecondOpenOfTheSameFileIsLockedOut) {
    TempDir dir;
    const auto path = dir.path() / "r.0.0.trf";

    auto first = trf::TrfRegion::open(path, region_options());
    ASSERT_TRUE(first.has_value());

    const auto second = trf::TrfRegion::open(path, region_options());
    ASSERT_FALSE(second.has_value());
    EXPECT_EQ(second.error().code, trf::TrfErrorCode::Locked);
}

TEST(TrfRegionTest, RejectsAWrongRegionCoordinate) {
    TempDir dir;
    const auto path = dir.path() / "r.0.0.trf";

    {
        auto first = trf::TrfRegion::open(path, region_options(0, 0));
        ASSERT_TRUE(first.has_value());
        (*first)->close();
    }

    const auto wrong = trf::TrfRegion::open(path, region_options(1, 0));
    ASSERT_FALSE(wrong.has_value());
    EXPECT_EQ(wrong.error().code, trf::TrfErrorCode::CoordinateMismatch);
}

TEST(TrfRegionTest, CompactReclaimsDeadBytesAndKeepsTheLatestPayload) {
    TempDir dir;
    auto opened = trf::TrfRegion::open(dir.path() / "r.0.0.trf", region_options());
    ASSERT_TRUE(opened.has_value());
    auto& region = **opened;

    for (int i = 0; i < 50; ++i) {
        ASSERT_TRUE(region.save_chunk(0, 0,
            as_span(payload_bytes(1024, static_cast<std::uint8_t>(i))),
            trf::chunk_flags(false, true, false)).has_value());
    }

    const auto dead_before = region.header().dead_bytes;
    const auto generation = region.header().generation;
    ASSERT_GT(dead_before, 0u);
    ASSERT_TRUE(region.compact().has_value());
    EXPECT_LT(region.header().dead_bytes, dead_before);
    EXPECT_EQ(region.header().generation, generation + 1);

    std::vector<std::byte> loaded;
    const auto result = region.load_chunk(0, 0, loaded);
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->present);
    EXPECT_EQ(loaded, payload_bytes(1024, 49));

    // The swap replaces the handle, so a save that follows it must reach the new file.
    const auto next = payload_bytes(640, 7);
    ASSERT_TRUE(region.save_chunk(4, 5, as_span(next),
        trf::chunk_flags(false, true, false)).has_value());
    loaded.clear();
    const auto reloaded = region.load_chunk(4, 5, loaded);
    ASSERT_TRUE(reloaded.has_value());
    EXPECT_TRUE(reloaded->present);
    EXPECT_EQ(loaded, next);
}

// The dead-byte total drives both the clamp and the rewrite rule, so it has to agree with what
// a full walk of the index finds after saves, a rewrite and a delete.
TEST(TrfRegionTest, KeepsTheDeadByteTotalInStepWithTheIndex) {
    TempDir dir;
    const auto path = dir.path() / "r.0.0.trf";
    std::uint32_t dead = 0;
    std::uint32_t chunks = 0;

    {
        auto opened = trf::TrfRegion::open(path, region_options());
        ASSERT_TRUE(opened.has_value());
        auto& region = **opened;

        ASSERT_TRUE(region.save_chunk(0, 0, as_span(payload_bytes(512, 1)),
            trf::chunk_flags(false, true, false)).has_value());
        ASSERT_TRUE(region.save_chunk(1, 0, as_span(payload_bytes(768, 2)),
            trf::chunk_flags(false, true, false)).has_value());
        ASSERT_TRUE(region.save_chunk(0, 0, as_span(payload_bytes(1024, 3)),
            trf::chunk_flags(false, true, false)).has_value());

        const auto removed = region.delete_chunk(1, 0);
        ASSERT_TRUE(removed.has_value());
        EXPECT_TRUE(*removed);

        ASSERT_TRUE(region.save_chunk(2, 1, as_span(payload_bytes(640, 4)),
            trf::chunk_flags(false, true, false)).has_value());

        dead = region.header().dead_bytes;
        chunks = region.header().chunk_count;
        EXPECT_EQ(chunks, 2u);
        EXPECT_GT(dead, 0u);
        region.close();
    }

    // The open walks the slots again, so a running total that drifted shows up as a
    // difference between the two numbers.
    auto reopened = trf::TrfRegion::open(path, region_options());
    ASSERT_TRUE(reopened.has_value());
    EXPECT_EQ((*reopened)->header().chunk_count, chunks);
    EXPECT_EQ((*reopened)->header().dead_bytes, dead);
}

// A column rewritten many times used to keep every older copy until the 4 GiB cap forced one
// large rewrite; a region now reclaims that space as soon as it is mostly dead.
TEST(TrfRegionTest, RewritesAFileThatIsMostlyDead) {
    TempDir dir;
    const auto path = dir.path() / "r.0.0.trf";
    auto opened = trf::TrfRegion::open(path, region_options());
    ASSERT_TRUE(opened.has_value());
    auto& region = **opened;

    // Incompressible bytes, so every save really takes its size out of the file.
    std::mt19937 random(42);
    std::vector<std::byte> payload(2 * 1024 * 1024);
    for (auto& byte : payload) {
        byte = static_cast<std::byte>(random() & 0xFFu);
    }

    for (int i = 0; i < 24; ++i) {
        payload[0] = static_cast<std::byte>(i);
        ASSERT_TRUE(region.save_chunk(0, 0, as_span(payload),
            trf::chunk_flags(false, true, false)).has_value());
    }

    // Twenty-four copies of two megabytes would leave a file of 64 MiB that only grew, and
    // every rewrite of the region bumps its generation.
    const auto final_size = fs::file_size(path);
    ASSERT_GT(final_size, 0u);
    EXPECT_LT(final_size, 64u * 1024 * 1024);
    EXPECT_GT(region.header().generation, 0u);
    EXPECT_LE(static_cast<std::uint64_t>(region.header().dead_bytes), final_size / 2);

    std::vector<std::byte> loaded;
    const auto result = region.load_chunk(0, 0, loaded);
    ASSERT_TRUE(result.has_value());
    ASSERT_TRUE(result->present);
    EXPECT_EQ(loaded, payload);
}

// The index is not part of a torn header, so a file whose header no longer decodes must still
// find its columns behind the valid footer; repairing the header must keep the count.
TEST(TrfRegionTest, ARecoveredHeaderKeepsTheIndex) {
    TempDir dir;
    const auto path = dir.path() / "r.0.0.trf";
    const auto first = payload_bytes(700, 4);
    const auto second = payload_bytes(900, 5);

    {
        auto opened = trf::TrfRegion::open(path, region_options());
        ASSERT_TRUE(opened.has_value());
        auto& region = **opened;
        ASSERT_TRUE(region.save_chunk(1, 1, as_span(first),
            trf::chunk_flags(true, true, false)).has_value());
        ASSERT_TRUE(region.save_chunk(2, 3, as_span(second),
            trf::chunk_flags(false, true, false)).has_value());
        region.close();
    }

    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(file.is_open());
        const std::array<char, 8> torn{};
        file.seekp(0);
        file.write(torn.data(), static_cast<std::streamsize>(torn.size()));
        ASSERT_TRUE(file.good());
    }

    auto reopened = trf::TrfRegion::open(path, region_options());
    ASSERT_TRUE(reopened.has_value()) << trf::to_string(reopened.error().code);
    auto& region = **reopened;
    EXPECT_EQ(region.header().chunk_count, 2u);

    std::vector<std::byte> loaded;
    ASSERT_TRUE(region.load_chunk(1, 1, loaded).has_value());
    EXPECT_EQ(loaded, first);
    ASSERT_TRUE(region.load_chunk(2, 3, loaded).has_value());
    EXPECT_EQ(loaded, second);
}

// A power cut can leave the newer index half pointing at bytes that no longer match, while
// the older generation in the other half still holds the column.
TEST(TrfRegionTest, ADamagedNewerSlotFallsBackToTheOlderGeneration) {
    TempDir dir;
    const auto path = dir.path() / "r.0.0.trf";
    const auto older = payload_bytes(600, 1);
    const auto newer = payload_bytes(600, 2);

    {
        auto opened = trf::TrfRegion::open(path, region_options());
        ASSERT_TRUE(opened.has_value());
        auto& region = **opened;
        ASSERT_TRUE(region.save_chunk(6, 7, as_span(older),
            trf::chunk_flags(false, true, false)).has_value());
        ASSERT_TRUE(region.save_chunk(6, 7, as_span(newer),
            trf::chunk_flags(false, true, false)).has_value());
        region.close();
    }

    const std::uint32_t id = trf::chunk_id(6, 7);
    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(file.is_open());

        std::array<std::byte, trf::index_entry_size> entry{};
        file.seekg(static_cast<std::streamoff>(trf::header_size) +
            static_cast<std::streamoff>(id) * static_cast<std::streamoff>(trf::index_entry_size));
        file.read(reinterpret_cast<char*>(entry.data()),
            static_cast<std::streamsize>(entry.size()));
        ASSERT_TRUE(file.good());

        const auto winner = trf::read_index_entry(entry);
        ASSERT_TRUE(winner.has_value());
        const auto damage_size = std::min<std::size_t>(64,
            static_cast<std::size_t>(winner->stored_size) - trf::record_prefix_size);
        const std::array<char, 64> damage{};
        file.seekp(static_cast<std::streamoff>(winner->record_offset) +
            static_cast<std::streamoff>(trf::record_prefix_size));
        file.write(damage.data(), static_cast<std::streamsize>(damage_size));
        ASSERT_TRUE(file.good());
    }

    auto reopened = trf::TrfRegion::open(path, region_options());
    ASSERT_TRUE(reopened.has_value()) << trf::to_string(reopened.error().code);

    std::vector<std::byte> loaded;
    const auto result = (**reopened).load_chunk(6, 7, loaded);
    ASSERT_TRUE(result.has_value()) << trf::to_string(result.error().code);
    EXPECT_TRUE(result->present);
    EXPECT_EQ(loaded, older);
}

TEST(TrfRegionTest, KeepsTheFooterIndexChecksumInStepWithTheIndex) {
    TempDir dir;
    const auto path = dir.path() / "r.0.0.trf";

    {
        auto opened = trf::TrfRegion::open(path, region_options());
        ASSERT_TRUE(opened.has_value()) << trf::to_string(opened.error().code);
        auto& region = **opened;

        for (std::int32_t i = 0; i < 40; ++i) {
            ASSERT_TRUE(region.save_chunk(i, 0, as_span(payload_bytes(64, static_cast<std::uint8_t>(i))),
                trf::chunk_flags(false, true, false)).has_value());
        }
        for (std::int32_t i = 0; i < 10; ++i) {
            ASSERT_TRUE(region.save_chunk(i, 0, as_span(payload_bytes(64, 0xEE)),
                trf::chunk_flags(false, true, false)).has_value());
        }
        for (std::int32_t i = 30; i < 35; ++i) {
            ASSERT_TRUE(region.delete_chunk(i, 0).has_value());
        }
        ASSERT_TRUE(region.flush().has_value());
    }

    std::ifstream file(path, std::ios::binary);
    ASSERT_TRUE(file.good());
    std::vector<std::byte> index_bytes(trf::index_size);
    file.seekg(static_cast<std::streamoff>(trf::header_size));
    file.read(reinterpret_cast<char*>(index_bytes.data()),
        static_cast<std::streamsize>(index_bytes.size()));
    ASSERT_TRUE(file.good());

    file.seekg(-static_cast<std::streamoff>(trf::footer_size), std::ios::end);
    std::array<std::byte, trf::footer_size> footer_bytes{};
    file.read(reinterpret_cast<char*>(footer_bytes.data()),
        static_cast<std::streamsize>(footer_bytes.size()));
    ASSERT_TRUE(file.good());

    const auto footer = trf::Footer::decode(footer_bytes);
    ASSERT_TRUE(footer.has_value());
    EXPECT_EQ(footer->index_crc32c, trf::crc32c(as_span(index_bytes)));
}

TEST(TrfRegionTest, HoldsEveryChunkInItsIndex) {
    TempDir dir;
    auto opened = trf::TrfRegion::open(dir.path() / "r.0.0.trf", region_options());
    ASSERT_TRUE(opened.has_value());
    auto& region = **opened;

    for (std::int32_t cx = 0; cx < 32; ++cx) {
        for (std::int32_t cz = 0; cz < 32; ++cz) {
            ASSERT_TRUE(region.save_chunk(cx, cz, as_span(payload_bytes(16, 0)),
                trf::chunk_flags(false, true, false)).has_value());
        }
    }
    EXPECT_EQ(region.header().chunk_count, 1024u);

    for (std::int32_t cz = 0; cz < 32; ++cz) {
        for (std::int32_t cx = 0; cx < 32; ++cx) {
            std::vector<std::byte> loaded;
            const auto result = region.load_chunk(cx, cz, loaded);
            ASSERT_TRUE(result.has_value());
            EXPECT_TRUE(result->present) << cx << "," << cz;
        }
    }
}

// A load holds the region only for reading, so several loads of one region run at the same
// time and only a save takes the region for itself. This test watches that sharing: three
// readers keep loading while one writer keeps saving, and every column a reader reports has
// to be the column that was saved.
TEST(TrfRegionTest, ReadingsStayIntactWhileAnotherThreadSaves) {
    TempDir dir;
    auto opened = trf::TrfRegion::open(dir.path() / "r.0.0.trf", region_options());
    ASSERT_TRUE(opened.has_value()) << trf::to_string(opened.error().code);
    auto& region = **opened;

    constexpr int kChunks = 64;
    constexpr int kSide = 8;
    std::vector<std::vector<std::byte>> payloads(kChunks);
    for (int i = 0; i < kChunks; ++i) {
        payloads[static_cast<std::size_t>(i)] = payload_bytes(4096, static_cast<std::uint8_t>(i + 1));
    }
    const auto save = [&](int i) {
        return region.save_chunk(i % kSide, i / kSide,
            as_span(payloads[static_cast<std::size_t>(i)]), trf::chunk_flags(true, true, false));
    };
    for (int i = 0; i < kChunks; ++i) {
        ASSERT_TRUE(save(i).has_value());
    }

    std::atomic<bool> done{ false };
    std::atomic<int> failures{ 0 };

    std::thread writer([&] {
        for (int round = 0; round < 24; ++round) {
            for (int i = 0; i < kChunks; ++i) {
                if (!save(i)) {
                    ++failures;
                }
            }
        }
        done = true;
    });

    std::vector<std::thread> readers;
    readers.reserve(3);
    for (int t = 0; t < 3; ++t) {
        readers.emplace_back([&, t] {
            std::vector<std::byte> out;
            while (!done) {
                for (int i = 0; i < kChunks; ++i) {
                    const auto loaded = region.load_chunk(i % kSide, i / kSide, out);
                    if (!loaded || !loaded->present ||
                        out != payloads[static_cast<std::size_t>(i)]) {
                        ++failures;
                    }
                }
            }
        });
    }

    writer.join();
    for (auto& reader : readers) {
        reader.join();
    }

    EXPECT_EQ(failures.load(), 0) << "a concurrent load or save lost its payload";
}

// --- §18 ChunkStore -------------------------------------------------------

TEST(TrfChunkStoreTest, PersistsChunksAcrossRegionFiles) {
    TempDir dir;
    trf::WorldIdentity identity;
    identity.seed = 7;

    trf::ChunkStore store(dir.path(), identity);
    const auto near = payload_bytes(256, 1);
    const auto far = payload_bytes(256, 2);

    ASSERT_TRUE(store.save_chunk(1, 1, as_span(near),
        trf::chunk_flags(false, true, false)).has_value());
    ASSERT_TRUE(store.save_chunk(40, 1, as_span(far),
        trf::chunk_flags(false, true, false)).has_value());

    std::vector<std::byte> loaded;
    auto result = store.load_chunk(1, 1, loaded);
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->present);
    EXPECT_EQ(loaded, near);

    result = store.load_chunk(40, 1, loaded);
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->present);
    EXPECT_EQ(loaded, far);
}

TEST(TrfChunkStoreTest, KeepsTheLeastRecentlyUsedRegionInTheCache) {
    TempDir dir;
    trf::WorldIdentity identity;
    identity.seed = 11;

    trf::ChunkStore store(dir.path(), identity);
    const auto payload = payload_bytes(256, 3);
    const std::int32_t extra = 8;
    const std::int32_t count = static_cast<std::int32_t>(trf::ChunkStore::max_open_regions) + extra;

    // Every save lands in its own region, so the cache has to evict to stay inside its
    // budget.
    for (std::int32_t i = 0; i < count; ++i) {
        ASSERT_TRUE(store.save_chunk(i * 32, 0, as_span(payload),
            trf::chunk_flags(false, true, false)).has_value()) << i;
    }
    EXPECT_EQ(store.open_region_count(), trf::ChunkStore::max_open_regions);

    // A region that was just used stays open; the oldest one made room for it.
    std::vector<std::byte> loaded;
    ASSERT_TRUE(store.load_chunk(0, 0, loaded).has_value());
    EXPECT_EQ(store.open_region_count(), trf::ChunkStore::max_open_regions);

    // An evicted region is closed with its data written, so reopening the file returns
    // every column it holds.
    for (std::int32_t i = 0; i < count; ++i) {
        auto result = store.load_chunk(i * 32, 0, loaded);
        ASSERT_TRUE(result.has_value()) << i;
        EXPECT_TRUE(result->present) << i;
        EXPECT_EQ(loaded, payload) << i;
    }

    ASSERT_TRUE(store.flush().has_value());
}

TEST(TrfChunkStoreTest, KeepsTheWorldDescriptorStable) {
    TempDir dir;

    const auto first = trf::load_or_create_world(dir.path());
    ASSERT_TRUE(first.has_value()) << trf::to_string(first.error().code);
    const auto second = trf::load_or_create_world(dir.path());
    ASSERT_TRUE(second.has_value());

    EXPECT_EQ(first->world_uuid, second->world_uuid);
    EXPECT_EQ(first->generator_id, second->generator_id);
    EXPECT_EQ(first->generator_version, second->generator_version);
}

TEST(TrfChunkStoreTest, KeepsTheSeedTheWorldWasCreatedWith) {
    TempDir dir;

    const auto first = trf::load_or_create_world(dir.path(), 424242u);
    ASSERT_TRUE(first.has_value()) << trf::to_string(first.error().code);
    EXPECT_EQ(first->seed, 424242u);

    // A later run that names another seed keeps the world's own terrain.
    const auto second = trf::load_or_create_world(dir.path(), 999u);
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(second->seed, 424242u);
}

TEST(TrfChunkStoreTest, DrawsARandomSeedForANewWorld) {
    TempDir first_dir;
    TempDir second_dir;

    const auto first = trf::load_or_create_world(first_dir.path(), std::nullopt);
    const auto second = trf::load_or_create_world(second_dir.path(), std::nullopt);
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());

    EXPECT_NE(first->seed, 0u);
    EXPECT_NE(first->seed, second->seed);
}

TEST(TrfChunkStoreTest, KeepsSeedZeroAsARealSeed) {
    TempDir dir;

    // level-seed=0 names a world, it does not ask for a random one.
    const auto created = trf::load_or_create_world(dir.path(), 0u);
    ASSERT_TRUE(created.has_value()) << trf::to_string(created.error().code);
    EXPECT_EQ(created->seed, 0u);

    const auto reopened = trf::load_or_create_world(dir.path(), std::nullopt);
    ASSERT_TRUE(reopened.has_value());
    EXPECT_EQ(reopened->seed, 0u) << "the descriptor seed was overwritten";
}

TEST(TrfFormatTest, RegionCoordinateFloorsTowardsMinusInfinity) {
    EXPECT_EQ(trf::region_coordinate(0), 0);
    EXPECT_EQ(trf::region_coordinate(31), 0);
    EXPECT_EQ(trf::region_coordinate(32), 1);
    EXPECT_EQ(trf::region_coordinate(-1), -1);
    EXPECT_EQ(trf::region_coordinate(-32), -1);
    EXPECT_EQ(trf::region_coordinate(-33), -2);
}

TEST(TrfFormatTest, ChunkIdsStayInsideTheIndex) {
    EXPECT_EQ(trf::chunk_id(0, 0), 0u);
    EXPECT_EQ(trf::chunk_id(31, 31), 1023u);
    EXPECT_EQ(trf::chunk_id(-1, -1), trf::chunk_id(31, 31));
    for (std::int32_t cx = -64; cx < 64; cx += 7) {
        for (std::int32_t cz = -64; cz < 64; cz += 5) {
            EXPECT_LT(trf::chunk_id(cx, cz), trf::index_capacity);
        }
    }
}

#ifdef _WIN32
#include <windows.h>

// A region is a fixed-size file that is mostly empty, so it has to be sparse: the old
// _chsize_s extension wrote zeros through the whole file and allocated every block of it.
TEST(TrfFileTest, RegionFilesStaySparseWhenTheyGrow) {
    TempDir dir;
    const auto path = dir.path() / "sparse.trf";

    DWORD volume_flags = 0;
    const auto root = path.root_path().wstring();
    if (!GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, &volume_flags,
            nullptr, 0)) {
        GTEST_SKIP() << "cannot query the volume holding " << path.string();
    }
    if ((volume_flags & FILE_SUPPORTS_SPARSE_FILES) == 0) {
        GTEST_SKIP() << "volume does not support sparse files";
    }

    ASSERT_TRUE(trf::TrfFile::create(path, 64ull * 1024 * 1024).has_value());

    std::uint32_t high = 0;
    const auto low = GetCompressedFileSizeW(path.wstring().c_str(),
        reinterpret_cast<LPDWORD>(&high));
    ASSERT_NE(low, INVALID_FILE_SIZE);
    const auto allocated = (static_cast<std::uint64_t>(high) << 32) | low;

    EXPECT_EQ(std::filesystem::file_size(path), 64ull * 1024 * 1024);
    EXPECT_EQ(allocated, 0u) << "the empty region allocated disk space";
}
#endif

// The interactive numbers, not an assertion: run it with TERILA_BENCH=1 after touching the
// region format or the store, because it writes and reads a 32 MiB region of its own.
TEST(TrfBench, ReadSpeed) {
    if (std::getenv("TERILA_BENCH") == nullptr) {
        GTEST_SKIP() << "set TERILA_BENCH=1 to run the region benchmark";
    }

    TempDir dir;
    const auto identity = trf::load_or_create_world(dir.path(), 42u);
    ASSERT_TRUE(identity.has_value()) << trf::to_string(identity.error().code);
    const auto region_dir = trf::default_region_directory(dir.path());

    constexpr int kSide = 32;               // a region is 32 x 32 chunks
    constexpr int kChunks = kSide * kSide;
    constexpr std::size_t kPayload = 32 * 1024;

    std::vector<std::vector<std::byte>> payloads(kChunks);
    for (int i = 0; i < kChunks; ++i) {
        payloads[static_cast<std::size_t>(i)].resize(kPayload);
        for (std::size_t b = 0; b < kPayload; ++b) {
            payloads[static_cast<std::size_t>(i)][b] =
                static_cast<std::byte>((i * 31 + static_cast<int>(b)) & 0xFF);
        }
    }

    const auto elapsed_ms = [](auto start) {
        return std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
    };
    const auto report = [&](const char* what, double ms, int reads, std::size_t bytes) {
        const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
        std::printf("TRFBENCH %-26s %8.1f ms  %7.1f us/chunk  %7.1f MB/s  (%d chunks, %.1f MiB)\n",
            what, ms, ms * 1000.0 / reads, mb / (ms / 1000.0), reads, mb);
    };

    {
        trf::ChunkStore store(region_dir, *identity);
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kChunks; ++i) {
            const auto saved = store.save_chunk(i % kSide, i / kSide,
                std::span<const std::byte>(payloads[static_cast<std::size_t>(i)]),
                trf::chunk_flags(false, true, false));
            ASSERT_TRUE(saved.has_value());
        }
        const double ms = elapsed_ms(t0);
        ASSERT_TRUE(store.flush().has_value());
        report("write (32 KiB payloads)", ms, kChunks, kPayload * kChunks);
    }

    // Let the pages written above reach the disk, so the first read measures reading and
    // not the write-back the same buffer is still waiting for.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    {
        const auto open_start = std::chrono::steady_clock::now();
        trf::ChunkStore store(region_dir, *identity);
        report("open region", elapsed_ms(open_start), 1, 0);

        std::vector<std::byte> out;
        std::size_t bytes = 0;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kChunks; ++i) {
            auto loaded = store.load_chunk(i % kSide, i / kSide, out);
            ASSERT_TRUE(loaded.has_value());
            ASSERT_TRUE(loaded->present);
            bytes += out.size();
        }
        report("read sequential (1st)", elapsed_ms(t0), kChunks, bytes);
    }

    {
        trf::ChunkStore store(region_dir, *identity);
        std::vector<std::byte> out;
        std::size_t bytes = 0;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kChunks; ++i) {
            auto loaded = store.load_chunk(i % kSide, i / kSide, out);
            ASSERT_TRUE(loaded.has_value());
            bytes += out.size();
        }
        report("read sequential (2nd)", elapsed_ms(t0), kChunks, bytes);
    }

    {
        trf::ChunkStore store(region_dir, *identity);
        std::vector<std::byte> out;
        std::mt19937 rng(12345);
        std::vector<int> order(kChunks);
        for (int i = 0; i < kChunks; ++i) {
            order[static_cast<std::size_t>(i)] = i;
        }
        std::shuffle(order.begin(), order.end(), rng);

        std::size_t bytes = 0;
        const auto t0 = std::chrono::steady_clock::now();
        for (const int i : order) {
            auto loaded = store.load_chunk(i % kSide, i / kSide, out);
            ASSERT_TRUE(loaded.has_value());
            bytes += out.size();
        }
        report("read random order", elapsed_ms(t0), kChunks, bytes);
    }

    {
        trf::ChunkStore store(region_dir, *identity);
        std::vector<std::byte> out;
        const int chunk = 5 * kSide + 7;
        constexpr int kReads = 2000;
        std::size_t bytes = 0;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kReads; ++i) {
            auto loaded = store.load_chunk(chunk % kSide, chunk / kSide, out);
            ASSERT_TRUE(loaded.has_value());
            bytes += out.size();
        }
        report("read same chunk", elapsed_ms(t0), kReads, bytes);
    }

#ifdef _WIN32
    {
        const auto path = region_dir / "r.0.0.trf";
        std::uint32_t high = 0;
        const auto low = GetCompressedFileSizeW(path.wstring().c_str(),
            reinterpret_cast<LPDWORD>(&high));
        std::printf("TRFBENCH region logical=%.2f MiB allocated=%.2f MiB\n",
            static_cast<double>(std::filesystem::file_size(path)) / (1024.0 * 1024.0),
            static_cast<double>((static_cast<std::uint64_t>(high) << 32) | low) /
                (1024.0 * 1024.0));
    }
#endif
}

// A streaming server reads one region from several workers at once, so the number to watch
// is how far one region's read path scales with threads. Run it with TERILA_BENCH=1.
TEST(TrfBench, ConcurrentReadSpeed) {
    if (std::getenv("TERILA_BENCH") == nullptr) {
        GTEST_SKIP() << "set TERILA_BENCH=1 to run the concurrent read benchmark";
    }

    TempDir dir;
    const auto identity = trf::load_or_create_world(dir.path(), 42u);
    ASSERT_TRUE(identity.has_value()) << trf::to_string(identity.error().code);
    const auto region_dir = trf::default_region_directory(dir.path());

    constexpr int kSide = 32;
    constexpr int kChunks = kSide * kSide;
    constexpr std::size_t kPayload = 32 * 1024;

    {
        trf::ChunkStore store(region_dir, *identity);
        std::vector<std::byte> payload(kPayload);
        for (int i = 0; i < kChunks; ++i) {
            for (std::size_t b = 0; b < kPayload; ++b) {
                payload[b] = static_cast<std::byte>((i * 31 + static_cast<int>(b)) & 0xFF);
            }
            ASSERT_TRUE(store.save_chunk(i % kSide, i / kSide, as_span(payload),
                trf::chunk_flags(false, true, false)).has_value());
        }
        ASSERT_TRUE(store.flush().has_value());
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // One pass over every chunk before the clock starts: a cold file would measure the disk
    // waking up instead of the read path, and the first thread count would pay that alone.
    trf::ChunkStore store(region_dir, *identity);
    std::vector<std::byte> warm;
    for (int i = 0; i < kChunks; ++i) {
        ASSERT_TRUE(store.load_chunk(i % kSide, i / kSide, warm).has_value());
    }

    constexpr int kReadsPerThread = 1024;
    constexpr int kRounds = 3;
    for (const int threads : { 1, 2, 4, 8 }) {
        std::atomic<int> failures{ 0 };
        double best_ms = 0.0;

        for (int round = 0; round < kRounds; ++round) {
            std::vector<std::thread> workers;
            workers.reserve(static_cast<std::size_t>(threads));

            const auto t0 = std::chrono::steady_clock::now();
            for (int t = 0; t < threads; ++t) {
                workers.emplace_back([&, t] {
                    std::mt19937 rng(static_cast<std::uint32_t>(1234 + t));
                    std::vector<std::byte> out;
                    for (int i = 0; i < kReadsPerThread; ++i) {
                        const auto chunk = static_cast<int>(rng() % kChunks);
                        auto loaded = store.load_chunk(chunk % kSide, chunk / kSide, out);
                        if (!loaded || !loaded->present) {
                            ++failures;
                        }
                    }
                });
            }
            for (auto& worker : workers) {
                worker.join();
            }

            const double ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t0).count();
            best_ms = best_ms == 0.0 ? ms : std::min(best_ms, ms);
        }

        const int reads = threads * kReadsPerThread;
        const double mb = static_cast<double>(kPayload) * reads / (1024.0 * 1024.0);
        char label[32]{};
        std::snprintf(label, sizeof(label), "read %d thread(s)", threads);
        std::printf("TRFBENCH %-26s %8.1f ms  %7.1f MB/s  %6.1f us/chunk  (%d chunks)\n",
            label, best_ms, mb / (best_ms / 1000.0), best_ms * 1000.0 / reads, reads);
        EXPECT_EQ(failures.load(), 0) << "a concurrent read lost its payload";
    }
}

// --- §15 codecs -----------------------------------------------------------

TEST(TrfCompressionTest, CompressibleRecordsRoundTripAsLz4) {
    TempDir dir;
    auto opened = trf::TrfRegion::open(dir.path() / "r.0.0.trf", region_options());
    ASSERT_TRUE(opened.has_value()) << trf::to_string(opened.error().code);
    auto& region = **opened;

    // A chunk payload repeats itself: section palettes and long block runs.
    std::vector<std::byte> payload(64 * 1024);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::byte>((i / 7u) & 0x07u);
    }

    ASSERT_TRUE(region.save_chunk(1, 2, as_span(payload),
        trf::chunk_flags(true, true, false)).has_value());

    std::vector<std::byte> loaded;
    const auto result = region.load_chunk(1, 2, loaded);
    ASSERT_TRUE(result.has_value()) << trf::to_string(result.error().code);
    EXPECT_EQ(result->compression, trf::compression::lz4);
    EXPECT_EQ(loaded, payload) << "the decoded bytes are the bytes that were saved";
}

TEST(TrfCompressionTest, IncompressibleRecordsStayStored) {
    TempDir dir;
    auto opened = trf::TrfRegion::open(dir.path() / "r.0.0.trf", region_options());
    ASSERT_TRUE(opened.has_value()) << trf::to_string(opened.error().code);
    auto& region = **opened;

    std::vector<std::byte> payload(8 * 1024);
    std::uint32_t state = 0x9E3779B9u;
    for (auto& byte : payload) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        byte = static_cast<std::byte>(state & 0xFFu);
    }

    ASSERT_TRUE(region.save_chunk(4, 4, as_span(payload),
        trf::chunk_flags(false, false, false)).has_value());

    std::vector<std::byte> loaded;
    const auto result = region.load_chunk(4, 4, loaded);
    ASSERT_TRUE(result.has_value()) << trf::to_string(result.error().code);
    EXPECT_EQ(result->compression, trf::compression::stored)
        << "compression must never make a record bigger";
    EXPECT_EQ(loaded, payload);
}

TEST(TrfCompressionTest, MalformedBlocksAreRejectedWithoutOverrun) {
    std::vector<std::byte> out(128, std::byte{ 0 });

    // A literal run longer than the record.
    const std::vector<std::byte> overlong = { std::byte{ 0xF0 }, std::byte{ 0xFF },
        std::byte{ 0x01 }, std::byte{ 0x41 } };
    EXPECT_FALSE(trf::lz4_decompress(overlong, out).has_value());

    // A zero match offset would read before the start of the block.
    const std::vector<std::byte> zero_offset = { std::byte{ 0x10 }, std::byte{ 0x41 },
        std::byte{ 0x00 }, std::byte{ 0x00 } };
    EXPECT_FALSE(trf::lz4_decompress(zero_offset, out).has_value());

    // A well formed block that decodes to the wrong size.
    const std::vector<std::byte> short_block = { std::byte{ 0x10 }, std::byte{ 0x41 } };
    EXPECT_FALSE(trf::lz4_decompress(short_block, out).has_value());
}

// The stream asks the index before it hands a column to a worker, so a peek has to answer
// what a load would without reading the payload.
TEST(TrfStoreTest, PeekReportsTheSlotsFlagsWithoutReadingIt) {
    TempDir dir;
    const auto world = dir.path() / "world";
    const auto identity = trf::load_or_create_world(world, 7u);
    ASSERT_TRUE(identity.has_value());
    const auto region_dir = trf::default_region_directory(world);
    std::error_code ec;
    fs::create_directories(region_dir, ec);

    trf::ChunkStore store(region_dir, *identity);
    const auto payload = payload_bytes(4096, 3);
    ASSERT_TRUE(store.save_chunk(3, -7, as_span(payload),
        trf::chunk_flags(false, true, true)).has_value());

    const auto pristine = store.peek_chunk(3, -7);
    ASSERT_TRUE(pristine.has_value());
    EXPECT_TRUE(pristine->present);
    EXPECT_FALSE(pristine->edited);
    EXPECT_TRUE(pristine->light_full);
    EXPECT_FALSE(pristine->tombstone);

    ASSERT_TRUE(store.save_chunk(3, -7, as_span(payload),
        trf::chunk_flags(true, true, true)).has_value());
    const auto edited = store.peek_chunk(3, -7);
    ASSERT_TRUE(edited.has_value());
    EXPECT_TRUE(edited->present);
    EXPECT_TRUE(edited->edited);

    const auto absent = store.peek_chunk(400, 400);
    ASSERT_TRUE(absent.has_value());
    EXPECT_FALSE(absent->present);
}

TEST(TrfProtocolTest, HeaderNamesTheCompiledProtocol) {
    EXPECT_EQ(trf::protocol_version,
        static_cast<std::uint16_t>(terila::version::protocol()));
    trf::Header header;
    EXPECT_EQ(header.protocol_version, trf::protocol_version);
}

TEST(TrfProtocolTest, ProtocolVersionIsExactPerRelease) {
#if TERILA_MC_IS(26, 3, 0)
    EXPECT_EQ(trf::protocol_version, 777);
#elif TERILA_MC_IS(26, 4, 0)
    EXPECT_EQ(trf::protocol_version, 778);
#elif TERILA_MC_IS(26, 4, 1)
    EXPECT_EQ(trf::protocol_version, 779);
#endif
}

TEST(TrfProtocolTest, HeaderRoundTripsTheProtocolField) {
    trf::Header header;
    std::array<std::byte, trf::header_size> bytes{};
    header.encode(bytes);

    const auto low = static_cast<std::uint16_t>(bytes[0x060]);
    const auto high = static_cast<std::uint16_t>(bytes[0x061]);
    EXPECT_EQ(static_cast<std::uint16_t>(low | (high << 8)), trf::protocol_version);

    const auto decoded = trf::Header::decode(bytes);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->protocol_version, trf::protocol_version);
}

TEST(TrfProtocolTest, RejectsAHeaderFromANewerProtocol) {
    trf::Header header;
    header.protocol_version = static_cast<std::uint16_t>(trf::protocol_version + 1);
    std::array<std::byte, trf::header_size> bytes{};
    header.encode(bytes);

    const auto decoded = trf::Header::decode(bytes);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code, trf::TrfErrorCode::UnsupportedFormat);
}

TEST(TrfProtocolTest, RejectsAHeaderFromAnOlderProtocol) {
    trf::Header header;
    header.protocol_version = static_cast<std::uint16_t>(trf::protocol_version - 1);
    std::array<std::byte, trf::header_size> bytes{};
    header.encode(bytes);

    const auto decoded = trf::Header::decode(bytes);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code, trf::TrfErrorCode::UnsupportedFormat);
}

TEST(TrfProtocolTest, RejectsThe26_3ProtocolOnALaterTarget) {
    if (TERILA_MC_IS(26, 3, 0)) {
        GTEST_SKIP() << "this build speaks 26.3";
    }
    trf::Header header;
    header.protocol_version = 777;
    std::array<std::byte, trf::header_size> bytes{};
    header.encode(bytes);

    const auto decoded = trf::Header::decode(bytes);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code, trf::TrfErrorCode::UnsupportedFormat);
}

TEST(TrfProtocolTest, RejectsThe26_4ProtocolOn26_4_1) {
    if (!TERILA_MC_IS(26, 4, 1)) {
        GTEST_SKIP() << "this build is not 26.4.1";
    }
    trf::Header header;
    header.protocol_version = 778;
    std::array<std::byte, trf::header_size> bytes{};
    header.encode(bytes);

    const auto decoded = trf::Header::decode(bytes);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code, trf::TrfErrorCode::UnsupportedFormat);
}

TEST(TrfProtocolTest, AcceptedHeaderLeavesEveryOtherFieldIntact) {
    trf::Header header;
    header.generator_version = 5;
    header.generator_id = 77;
    header.region_x = -4;
    header.region_z = 9;
    std::array<std::byte, trf::header_size> bytes{};
    header.encode(bytes);

    const auto decoded = trf::Header::decode(bytes);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->protocol_version, trf::protocol_version);
    EXPECT_EQ(decoded->generator_version, 5);
    EXPECT_EQ(decoded->generator_id, 77u);
    EXPECT_EQ(decoded->region_x, -4);
    EXPECT_EQ(decoded->region_z, 9);
}

TEST(TrfProtocolTest, RegionHeaderCarriesTheCompiledProtocol) {
    TempDir dir;
    auto opened = trf::TrfRegion::open(dir.path() / "r.0.0.trf", region_options());
    ASSERT_TRUE(opened.has_value()) << trf::to_string(opened.error().code);
    auto& region = **opened;
    EXPECT_EQ(region.header().protocol_version, trf::protocol_version);

    ASSERT_TRUE(region.save_chunk(0, 0, as_span(payload_bytes(128, 1)),
        trf::chunk_flags(false, true, false)).has_value());
    EXPECT_EQ(region.header().protocol_version, trf::protocol_version);
}

TEST(TrfProtocolTest, ReopenedRegionKeepsItsProtocolCheck) {
    TempDir dir;
    const auto path = dir.path() / "r.0.0.trf";
    {
        auto opened = trf::TrfRegion::open(path, region_options());
        ASSERT_TRUE(opened.has_value());
        ASSERT_TRUE((*opened)->save_chunk(0, 0, as_span(payload_bytes(64, 2)),
            trf::chunk_flags(false, true, false)).has_value());
        (*opened)->close();
    }
    auto reopened = trf::TrfRegion::open(path, region_options());
    ASSERT_TRUE(reopened.has_value()) << trf::to_string(reopened.error().code);
    EXPECT_EQ((*reopened)->header().protocol_version, trf::protocol_version);
}
