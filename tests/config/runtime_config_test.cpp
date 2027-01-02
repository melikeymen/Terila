#include "config/runtime_config.hpp"
#include "network/network_config.hpp"
#include "world/light_config.hpp"
#include "world/worldgen/cache_config.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

    namespace fs = std::filesystem;

    class RuntimeConfigTest : public ::testing::Test {
    protected:
        void SetUp() override {
            std::error_code ec;
            directory_ = fs::temp_directory_path(ec) / "terila-runtime-config-test";
            fs::remove_all(directory_, ec);
        }

        void TearDown() override {
            std::error_code ec;
            fs::remove_all(directory_, ec);
        }

        fs::path directory_;
    };

    TEST_F(RuntimeConfigTest, CreatesTheDirectoryAndTheFile) {
        terila::config::RuntimeConfig defaults;
        fs::path written;
        ASSERT_TRUE(terila::config::ensure_runtime_config(directory_, defaults, &written));
        EXPECT_TRUE(fs::is_directory(directory_));
        EXPECT_EQ(written.string(),
            (directory_ / terila::config::kRuntimeConfigFile).string());
        EXPECT_TRUE(fs::exists(written));
    }

    TEST_F(RuntimeConfigTest, NeverRewritesAnExistingFile) {
        terila::config::RuntimeConfig defaults;
        ASSERT_TRUE(terila::config::ensure_runtime_config(directory_, defaults));

        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path, std::ios::trunc);
            out << "[memory]\nmax-megabytes=512\n";
        }

        fs::path written;
        ASSERT_TRUE(terila::config::ensure_runtime_config(directory_, defaults, &written));
        EXPECT_TRUE(written.empty());

        terila::config::RuntimeConfig loaded;
        terila::config::load_runtime_config(loaded, path);
        EXPECT_EQ(loaded.max_memory_mb, 512u);
    }

    TEST_F(RuntimeConfigTest, ReadsSectionsAndKeys) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "# comment\n"
                   "[memory]\nmax-megabytes=4096\nmin-megabytes=512\n"
                   "[threads]\nmax=6\nmin=1\n";
        }

        terila::config::RuntimeConfig loaded;
        EXPECT_TRUE(terila::config::load_runtime_config(loaded, path));
        EXPECT_EQ(loaded.max_memory_mb, 4096u);
        EXPECT_EQ(loaded.min_memory_mb, 512u);
        EXPECT_EQ(loaded.max_threads, 6u);
        EXPECT_EQ(loaded.min_threads, 1u);
        EXPECT_EQ(loaded.usable_memory_mb(), 4096u - 512u);
    }

    TEST_F(RuntimeConfigTest, OutOfRangeValuesFallBack) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "[memory]\nmax-megabytes=1\nmin-megabytes=999999\n"
                   "[threads]\nmax=0\nmin=99\n";
        }

        terila::config::RuntimeConfig loaded;
        terila::config::load_runtime_config(loaded, path);
        EXPECT_GE(loaded.max_memory_mb, terila::config::detail::kMinMemoryMb);
        EXPECT_LT(loaded.min_memory_mb, loaded.max_memory_mb);
        EXPECT_GE(loaded.max_threads, 1u);
        EXPECT_LE(loaded.min_threads, loaded.max_threads);
    }

    TEST_F(RuntimeConfigTest, WorkerThreadsStayBetweenTheBounds) {
        terila::config::RuntimeConfig config;
        config.min_threads = 2;
        config.max_threads = 3;
        const auto count = config.worker_threads();
        EXPECT_GE(count, 2u);
        EXPECT_LE(count, 3u);
    }

    TEST_F(RuntimeConfigTest, CacheGrowsWithTheBudget) {
        terila::config::RuntimeConfig small;
        small.max_memory_mb = 512;
        small.min_memory_mb = 256;

        terila::config::RuntimeConfig large;
        large.max_memory_mb = 4096;
        large.min_memory_mb = 256;

        EXPECT_LE(terila::config::chunk_cache_capacity(small, 24),
            terila::config::chunk_cache_capacity(large, 24));
        EXPECT_GE(terila::config::chunk_cache_capacity(large, 24), 128u);
    }

    TEST_F(RuntimeConfigTest, MissingFileLeavesTheDefaults) {
        terila::config::RuntimeConfig loaded;
        loaded.max_memory_mb = 1234;
        EXPECT_FALSE(terila::config::load_runtime_config(loaded,
            directory_ / "does-not-exist.config"));
        EXPECT_EQ(loaded.max_memory_mb, 1234u);
    }

} // namespace

namespace {

    TEST_F(RuntimeConfigTest, ReadsTheWorldgenBackend) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "[worldgen]\nbackend=gpu\n";
        }

        terila::config::RuntimeConfig loaded;
        EXPECT_TRUE(terila::config::load_runtime_config(loaded, path));
        EXPECT_EQ(loaded.worldgen_backend, terila::config::WorldgenBackend::Gpu);
    }

    TEST_F(RuntimeConfigTest, KeepsTheCpuBackendForAnUnknownName) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "[worldgen]\nbackend=quantum\n";
        }

        terila::config::RuntimeConfig loaded;
        terila::config::load_runtime_config(loaded, path);
        EXPECT_EQ(loaded.worldgen_backend, terila::config::WorldgenBackend::Cpu);
    }

    TEST_F(RuntimeConfigTest, WritesAndReadsTheDefaultBackend) {
        fs::path written;
        ASSERT_TRUE(terila::config::ensure_runtime_config(directory_, {}, &written));
        const std::string text = terila::config::default_runtime_config_text({});
        EXPECT_NE(text.find("[worldgen]"), std::string::npos);
        EXPECT_NE(text.find("backend=cpu"), std::string::npos);
        EXPECT_NE(text.find("[cache]"), std::string::npos);
        EXPECT_NE(text.find("compression=lz4"), std::string::npos);
        EXPECT_NE(text.find("[worldgen.cache]"), std::string::npos);
        EXPECT_NE(text.find("surface-height-slots=131072"), std::string::npos);
        EXPECT_NE(text.find("block-sample-slots=262144"), std::string::npos);

        terila::config::RuntimeConfig loaded;
        ASSERT_TRUE(terila::config::load_runtime_config(loaded, written));
        EXPECT_EQ(loaded.worldgen_backend, terila::config::WorldgenBackend::Cpu);
        EXPECT_EQ(loaded.cache_compression, terila::config::CacheCompression::Lz4);
    }

    TEST_F(RuntimeConfigTest, ReadsCacheCompressionAndSizes) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "[cache]\n"
                   "compression=none\n"
                   "max-megabytes=128\n"
                   "columns=700\n";
        }

        terila::config::RuntimeConfig loaded;
        EXPECT_TRUE(terila::config::load_runtime_config(loaded, path));
        EXPECT_EQ(loaded.cache_compression, terila::config::CacheCompression::None);
        EXPECT_EQ(loaded.cache_max_mb, 128u);
        EXPECT_EQ(loaded.cache_columns, 700u);
        EXPECT_EQ(terila::config::chunk_cache_max_bytes(loaded), 128u * 1024 * 1024);
        EXPECT_EQ(terila::config::chunk_cache_capacity(loaded, 24), 700u);
    }

    TEST_F(RuntimeConfigTest, UnknownCacheCompressionKeepsTheDefault) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "[cache]\ncompression=zip\n";
        }

        terila::config::RuntimeConfig loaded;
        terila::config::load_runtime_config(loaded, path);
        EXPECT_EQ(loaded.cache_compression, terila::config::CacheCompression::Lz4);
    }

    TEST_F(RuntimeConfigTest, ReadsWorldgenCacheSizes) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "[worldgen.cache]\n"
                   "surface-height-slots=262144\n"
                   "raw-biome-slots=4096\n"
                   "block-biome-slots=4096\n"
                   "carver-biome-slots=512\n"
                   "column-sets=1024\n"
                   "ore-biome-quarter=4\n"
                   "ore-height-slots=2048\n"
                   "retain-margin=32\n"
                   "block-sample-slots=131072\n"
                   "cell-slots=8192\n";
        }

        terila::config::RuntimeConfig loaded;
        EXPECT_TRUE(terila::config::load_runtime_config(loaded, path));
        const auto& wc = loaded.worldgen_cache;
        EXPECT_EQ(wc.surface_height_slots, 262144u);
        EXPECT_EQ(wc.raw_biome_slots, 4096u);
        EXPECT_EQ(wc.block_biome_slots, 4096u);
        EXPECT_EQ(wc.carver_biome_slots, 512u);
        EXPECT_EQ(wc.column_sets, 1024u);
        EXPECT_EQ(wc.ore_biome_quarter, 4u);
        EXPECT_EQ(wc.ore_height_slots, 2048u);
        EXPECT_EQ(wc.retain_margin, 32u);
        EXPECT_EQ(wc.block_sample_slots, 131072u);
        EXPECT_EQ(wc.cell_slots, 8192u);

        terila::world::worldgen::CacheConfig caches;
        terila::config::apply_worldgen_cache(loaded, caches);
        EXPECT_EQ(caches.surface_height_slots, 262144u);
        EXPECT_EQ(caches.column_sets, 1024u);
        EXPECT_EQ(caches.cell_slots, 8192u);
    }

    TEST_F(RuntimeConfigTest, WorldgenCacheSizesRoundToPowersOfTwo) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "[worldgen.cache]\n"
                   "surface-height-slots=3000\n"
                   "column-sets=100\n"
                   "ore-biome-quarter=99\n"
                   "retain-margin=2\n";
        }

        terila::config::RuntimeConfig loaded;
        EXPECT_TRUE(terila::config::load_runtime_config(loaded, path));
        const auto& wc = loaded.worldgen_cache;
        EXPECT_EQ(wc.surface_height_slots, 4096u);
        EXPECT_EQ(wc.column_sets, 128u);
        EXPECT_EQ(wc.ore_biome_quarter, 16u);
        EXPECT_EQ(wc.retain_margin, 8u);
    }

    TEST_F(RuntimeConfigTest, ReadsExtendedWorldgenCacheSizes) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "[worldgen.cache]\n"
                   "grid-slots=64\n"
                   "mask-slots=4\n"
                   "terrain-slots=256\n"
                   "climate-slots=8192\n"
                   "depth-column-slots=1024\n"
                   "structure-plan-slots=512\n"
                   "density-column-slots=2048\n"
                   "dense-lattices=8\n";
        }

        terila::config::RuntimeConfig loaded;
        EXPECT_TRUE(terila::config::load_runtime_config(loaded, path));
        const auto& wc = loaded.worldgen_cache;
        EXPECT_EQ(wc.grid_slots, 64u);
        EXPECT_EQ(wc.mask_slots, 4u);
        EXPECT_EQ(wc.terrain_slots, 256u);
        EXPECT_EQ(wc.climate_slots, 8192u);
        EXPECT_EQ(wc.depth_column_slots, 1024u);
        EXPECT_EQ(wc.structure_plan_slots, 512u);
        EXPECT_EQ(wc.density_column_slots, 2048u);
        EXPECT_EQ(wc.dense_lattices, 8u);

        terila::world::worldgen::CacheConfig caches;
        terila::config::apply_worldgen_cache(loaded, caches);
        EXPECT_EQ(caches.grid_slots, 64u);
        EXPECT_EQ(caches.climate_slots, 8192u);
        EXPECT_EQ(caches.dense_lattices, 8u);
    }

    TEST_F(RuntimeConfigTest, ExtendedWorldgenCacheSizesRoundToPowersOfTwo) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "[worldgen.cache]\n"
                   "grid-slots=50\n"
                   "climate-slots=3000\n"
                   "structure-plan-slots=100\n"
                   "dense-lattices=3\n";
        }

        terila::config::RuntimeConfig loaded;
        EXPECT_TRUE(terila::config::load_runtime_config(loaded, path));
        const auto& wc = loaded.worldgen_cache;
        EXPECT_EQ(wc.grid_slots, 64u);
        EXPECT_EQ(wc.climate_slots, 4096u);
        EXPECT_EQ(wc.structure_plan_slots, 128u);
        EXPECT_EQ(wc.dense_lattices, 4u);
    }

    TEST_F(RuntimeConfigTest, ReadsLightCacheSizes) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "[light]\n"
                   "rule-memo-slots=8192\n"
                   "property-memo-slots=256\n";
        }

        terila::config::RuntimeConfig loaded;
        EXPECT_TRUE(terila::config::load_runtime_config(loaded, path));
        EXPECT_EQ(loaded.light_cache.rule_memo_slots, 8192u);
        EXPECT_EQ(loaded.light_cache.property_memo_slots, 256u);

        terila::world::LightCacheConfig caches;
        terila::config::apply_light_cache(loaded, caches);
        EXPECT_EQ(caches.rule_memo_slots, 8192u);
        EXPECT_EQ(caches.property_memo_slots, 256u);
    }

    TEST_F(RuntimeConfigTest, LightCacheSizesRoundToPowersOfTwo) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "[light]\n"
                   "rule-memo-slots=3000\n"
                   "property-memo-slots=50\n";
        }

        terila::config::RuntimeConfig loaded;
        EXPECT_TRUE(terila::config::load_runtime_config(loaded, path));
        EXPECT_EQ(loaded.light_cache.rule_memo_slots, 4096u);
        EXPECT_EQ(loaded.light_cache.property_memo_slots, 64u);
    }

    TEST_F(RuntimeConfigTest, WritesTheDefaultLightSection) {
        const std::string text = terila::config::default_runtime_config_text({});
        EXPECT_NE(text.find("[light]"), std::string::npos);
        EXPECT_NE(text.find("rule-memo-slots=4096"), std::string::npos);
        EXPECT_NE(text.find("property-memo-slots=128"), std::string::npos);
    }

    TEST_F(RuntimeConfigTest, ReadsNetworkConfig) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "[network]\n"
                   "max-read-bytes=1048576\n"
                   "chunks-per-batch=16\n"
                   "chunk-group-bytes=131072\n"
                   "max-write-queue=4\n"
                   "max-write-pool=32\n"
                   "max-pending-saves=256\n";
        }

        terila::config::RuntimeConfig loaded;
        EXPECT_TRUE(terila::config::load_runtime_config(loaded, path));
        EXPECT_EQ(loaded.network.max_read_bytes, 1048576u);
        EXPECT_EQ(loaded.network.chunks_per_batch, 16u);
        EXPECT_EQ(loaded.network.chunk_group_bytes, 131072u);
        EXPECT_EQ(loaded.network.max_write_queue, 4u);
        EXPECT_EQ(loaded.network.max_write_pool, 32u);
        EXPECT_EQ(loaded.network.max_pending_saves, 256u);

        terila::network::NetworkConfig target;
        terila::config::apply_network_config(loaded, target);
        EXPECT_EQ(target.chunks_per_batch, 16u);
        EXPECT_EQ(target.max_pending_saves, 256u);
    }

    TEST_F(RuntimeConfigTest, NetworkConfigClampsOutOfRangeValues) {
        fs::create_directories(directory_);
        const auto path = directory_ / terila::config::kRuntimeConfigFile;
        {
            std::ofstream out(path);
            out << "[network]\n"
                   "max-read-bytes=1\n"
                   "chunks-per-batch=999\n"
                   "chunk-group-bytes=1\n"
                   "max-write-queue=0\n"
                   "max-write-pool=9999\n"
                   "max-pending-saves=1\n";
        }

        terila::config::RuntimeConfig loaded;
        terila::config::load_runtime_config(loaded, path);
        const auto& net = loaded.network;
        EXPECT_EQ(net.max_read_bytes, terila::config::detail::kMinReadBytes);
        EXPECT_EQ(net.chunks_per_batch, terila::config::detail::kMaxChunksPerBatch);
        EXPECT_EQ(net.chunk_group_bytes, terila::config::detail::kMinChunkGroupBytes);
        EXPECT_EQ(net.max_write_queue, 1u);
        EXPECT_EQ(net.max_write_pool, terila::config::detail::kMaxWritePoolLimit);
        EXPECT_EQ(net.max_pending_saves, terila::config::detail::kMinPendingSaves);
    }

    TEST_F(RuntimeConfigTest, WritesTheDefaultNetworkSection) {
        const std::string text = terila::config::default_runtime_config_text({});
        EXPECT_NE(text.find("[network]"), std::string::npos);
        EXPECT_NE(text.find("chunks-per-batch=8"), std::string::npos);
        EXPECT_NE(text.find("max-pending-saves=512"), std::string::npos);
    }

    TEST_F(RuntimeConfigTest, CacheCompressionAllowsMoreColumnsInTheSameBudget) {
        terila::config::RuntimeConfig plain;
        plain.cache_compression = terila::config::CacheCompression::None;
        terila::config::RuntimeConfig compressed;
        compressed.cache_compression = terila::config::CacheCompression::Lz4;
        EXPECT_LT(terila::config::chunk_cache_capacity(plain, 24),
            terila::config::chunk_cache_capacity(compressed, 24));
    }

} // namespace
