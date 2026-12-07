#include <gtest/gtest.h>

#include "world/trf/persist_writer.hpp"
#include "world/trf/trf_store.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace {

    namespace fs = std::filesystem;
    namespace trf = terila::world::trf;

    class TempDir {
    public:
        TempDir() {
            static std::atomic<std::uint64_t> counter{ 0 };
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            path_ = fs::temp_directory_path() / ("terila_persist_" + std::to_string(stamp) +
                "_" + std::to_string(counter++));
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

    std::shared_ptr<const std::vector<std::uint8_t>> payload(std::uint8_t salt,
        std::size_t size = 64) {
        auto bytes = std::make_shared<std::vector<std::uint8_t>>(size);
        for (std::size_t i = 0; i < size; ++i) {
            (*bytes)[i] = static_cast<std::uint8_t>((i * 17u + salt) & 0xFFu);
        }
        return bytes;
    }

    std::vector<std::uint8_t> read_back(trf::ChunkStore& store, std::int32_t cx,
        std::int32_t cz) {
        std::vector<std::byte> stored;
        const auto loaded = store.load_chunk(cx, cz, stored);
        if (!loaded || !loaded->present) {
            return {};
        }
        std::vector<std::uint8_t> out(stored.size());
        for (std::size_t i = 0; i < stored.size(); ++i) {
            out[i] = std::to_integer<std::uint8_t>(stored[i]);
        }
        return out;
    }

} // namespace

TEST(PersistWriterTest, WritesWhatWasQueuedOnceItIsDrained) {
    TempDir dir;
    trf::WorldIdentity identity;
    identity.seed = 5;
    trf::ChunkStore store(dir.path(), identity);

    auto& writer = trf::PersistWriter::shared();
    const auto first = payload(1);
    const auto second = payload(2);
    const auto first_sequence = writer.enqueue(&store, 1, 2, trf::chunk_flags(false, true, true),
        first, false);
    const auto second_sequence = writer.enqueue(&store, 3, 4, trf::chunk_flags(false, true, true),
        second, false);

    writer.drain();

    EXPECT_GE(writer.completed(), second_sequence);
    EXPECT_GT(second_sequence, first_sequence);
    EXPECT_FALSE(writer.pending(first_sequence));
    EXPECT_EQ(read_back(store, 1, 2), *first);
    EXPECT_EQ(read_back(store, 3, 4), *second);
}

TEST(PersistWriterTest, TheLastCopyOfAColumnIsTheOneThatLands) {
    TempDir dir;
    trf::WorldIdentity identity;
    identity.seed = 9;
    trf::ChunkStore store(dir.path(), identity);

    auto& writer = trf::PersistWriter::shared();
    const auto older = payload(10);
    const auto newer = payload(20);
    writer.enqueue(&store, 0, 0, trf::chunk_flags(false, true, true), older, false);
    writer.enqueue(&store, 0, 0, trf::chunk_flags(true, true, true), newer, true);

    writer.drain();

    EXPECT_EQ(read_back(store, 0, 0), *newer);
}

TEST(PersistWriterTest, ExplorationGivesWayBeforeAnEditDoes) {
    TempDir dir;
    trf::WorldIdentity identity;
    identity.seed = 11;
    trf::ChunkStore store(dir.path(), identity);

    auto& writer = trf::PersistWriter::shared();
    const auto before = writer.dropped();
    const auto bytes = payload(30, 8);

    // More columns than the queue holds, all of them untouched: the writer keeps the newest
    // ones and the rest are dropped instead of growing the queue without a bound.
    for (int i = 0; i < 700; ++i) {
        writer.enqueue(&store, i, 0, trf::chunk_flags(false, true, true), bytes, false);
    }
    writer.drain();

    EXPECT_GT(writer.dropped(), before);
    // The last column is always written: a dropped entry is never newer than a queued one.
    EXPECT_EQ(read_back(store, 699, 0), *bytes);
}
