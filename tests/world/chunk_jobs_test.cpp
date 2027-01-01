#include <gtest/gtest.h>

#include "world/chunk_jobs.hpp"
#include "world/trf/trf_store.hpp"
#include "world/world_context.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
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

    // The edited-column path generates a baseline on the worker, so the shared generator
    // has to be ready. A flat world needs no input/ data, which keeps this test runnable
    // on a checkout that does not carry the extracted release.
    void ensure_flat_world() {
        auto& generator = world::WorldContext::shared().generator(
            world::DimensionKind::Overworld);
        if (generator.ready()) {
            return;
        }
        const auto block = [](std::string_view name) -> std::optional<std::int32_t> {
            if (name == "minecraft:air")         return 0;
            if (name == "minecraft:bedrock")     return 7;
            if (name == "minecraft:dirt")        return 1;
            if (name == "minecraft:grass_block") return 2;
            return std::nullopt;
        };
        const auto biome = [](std::string_view name) -> std::optional<std::int32_t> {
            return name == "minecraft:plains" ? std::optional<std::int32_t>{ 1 }
                : std::nullopt;
        };
        EXPECT_TRUE(generator.init(world::WorldType::Flat, -64, 24, 42, block, biome));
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

TEST(ChunkJobsTest, AnEditedColumnCarriesItsStoredBytesForTheIoThread) {
    ensure_flat_world();
    TempDir dir;
    trf::WorldIdentity identity;
    identity.seed = 13;
    trf::ChunkStore store(dir.path(), identity);

    const auto payload = payload_bytes(384);
    ASSERT_TRUE(store.save_chunk(1, 2, std::span<const std::byte>(payload),
        trf::chunk_flags(true, true, true)).has_value());

    auto& jobs = world::ChunkJobs::shared();
    auto pending = jobs.prepare_column(world::DimensionKind::Overworld, &store, 1, 2, false);
    const auto prepared = pending.get();

    // An edited column is not the generator's answer: regenerating it would stream a
    // pristine chunk over the player's changes. The worker hands the stored bytes and
    // the generated baseline to the io thread, which decodes, diffs and relights —
    // instead of reading the region a second time.
    EXPECT_TRUE(prepared.store_checked);
    EXPECT_EQ(prepared.stored, payload);
    EXPECT_TRUE(prepared.stored_edited);
    EXPECT_TRUE(prepared.stored_light_full);
    EXPECT_TRUE(prepared.encoded.empty());
    EXPECT_NE(prepared.source, world::ColumnSource::Stored);
    EXPECT_FALSE(prepared.chunk.sections.empty());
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
