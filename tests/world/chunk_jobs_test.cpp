#include <gtest/gtest.h>

#include "world/chunk_jobs.hpp"
#include "world/trf/trf_store.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace {

    namespace fs = std::filesystem;
    namespace trf = terila::world::trf;
    namespace world = terila::world;

    class TempDir {
    public:
        TempDir() {
            static std::atomic<std::uint64_t> counter{ 0 };
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            path_ = fs::temp_directory_path() / ("terila_jobs_" + std::to_string(stamp) + "_" +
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

    std::vector<std::byte> payload_bytes(std::size_t size) {
        std::vector<std::byte> bytes(size);
        for (std::size_t i = 0; i < size; ++i) {
            bytes[i] = static_cast<std::byte>((i * 31u + 7u) & 0xFFu);
        }
        return bytes;
    }

    std::vector<std::uint8_t> wire_bytes(const std::vector<std::byte>& bytes) {
        std::vector<std::uint8_t> out(bytes.size());
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            out[i] = std::to_integer<std::uint8_t>(bytes[i]);
        }
        return out;
    }

} // namespace

TEST(ChunkJobsTest, AStoredColumnComesBackWithoutGeneratingIt) {
    TempDir dir;
    trf::WorldIdentity identity;
    identity.seed = 7;
    trf::ChunkStore store(dir.path(), identity);

    const auto payload = payload_bytes(512);
    ASSERT_TRUE(store.save_chunk(3, -4, std::span<const std::byte>(payload),
        trf::chunk_flags(false, true, true)).has_value());

    auto& jobs = world::ChunkJobs::shared();
    auto pending = jobs.prepare_column(world::DimensionKind::Overworld, &store, 3, -4, false);
    const auto prepared = pending.get();

    EXPECT_EQ(prepared.source, world::ColumnSource::Stored);
    EXPECT_TRUE(prepared.store_checked);
    // Streaming a stored column must not generate it: an empty column is the proof that the
    // worker answered from the region instead of spending the seed on it.
    EXPECT_TRUE(prepared.chunk.sections.empty());
    EXPECT_EQ(prepared.encoded, wire_bytes(payload));
}

TEST(ChunkJobsTest, TheRegionIsReadOnAWorkerThread) {
    TempDir dir;
    trf::WorldIdentity identity;
    identity.seed = 11;
    trf::ChunkStore store(dir.path(), identity);

    const auto payload = payload_bytes(256);
    ASSERT_TRUE(store.save_chunk(-2, 5, std::span<const std::byte>(payload),
        trf::chunk_flags(false, true, true)).has_value());

    // The callback runs on the worker the moment the task finishes, so the thread it names
    // is the thread that also did the region read.
    std::thread::id answered{};
    auto& jobs = world::ChunkJobs::shared();
    auto pending = jobs.prepare_column(world::DimensionKind::Overworld, &store, -2, 5, false,
        [&answered] { answered = std::this_thread::get_id(); });
    const auto prepared = pending.get();

    ASSERT_EQ(prepared.source, world::ColumnSource::Stored);
    EXPECT_NE(answered, std::thread::id{});
    EXPECT_NE(answered, std::this_thread::get_id());
}
