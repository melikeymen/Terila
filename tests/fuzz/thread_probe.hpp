#pragma once

// The multithreaded surface of the server, for the TSan target. Every other fuzzer runs on
// one thread and can never see a data race; this probe starts real threads over the shared
// pieces the server runs in parallel:
//
//   - the chunk pool (ChunkJobs) generating and encoding columns on its workers,
//   - the world generator shared by several threads that generate at the same time,
//   - the region store and its writer thread, read by workers while they write,
//   - the logger, with the writer thread paused and resumed under a burst,
//   - the spawn scan, which starts its own threads for the columns it walks.
//
// The input chooses the scenarios (one bit each), the worker count and the coordinates, so
// libFuzzer learns which mixes are interesting. Every scenario is bounded: a run is a few
// chunk generations at most, because this target stresses threads rather than exec count.

#include "data/input_store.hpp"
#include "log/logger.hpp"
#include "world/chunk_jobs.hpp"
#include "world/column_build.hpp"
#include "world/world_context.hpp"
#include "world/world_generator.hpp"
#include "world/worldgen/dimension.hpp"
#include "world/trf/persist_writer.hpp"
#include "world/trf/trf_store.hpp"
#include "version/mc_version.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace terila::test {

    namespace thread_detail {

        namespace fs = std::filesystem;
        namespace trf = terila::world::trf;
        namespace world = terila::world;
        using world::worldgen::DimensionKind;

        // Synthetic ids so the generator never depends on the registry dump's order; the
        // same shape dimension_generator_test uses.
        inline std::int32_t id_of(std::string_view name) {
            if (name == "minecraft:air") {
                return 0;
            }
            std::uint64_t hash = 1469598103934665603ull;
            for (const char character : name) {
                hash ^= static_cast<unsigned char>(character);
                hash *= 1099511628211ull;
            }
            return static_cast<std::int32_t>(1 + hash % 60000);
        }

        inline std::optional<std::int32_t> block_id(std::string_view name) { return id_of(name); }
        inline std::optional<std::int32_t> biome_id(std::string_view name) { return id_of(name); }

        inline bool mount_input() {
            static const bool available = [] {
                std::error_code ec;
                const std::string release = "input/" + std::string(terila::version::name()) + "/";
                for (const std::string& prefix : { release, std::string("input/26.3/"),
                         std::string("input/26.4/"), std::string("input/"),
                         std::string("../input/26.3/"), std::string("../../input/26.3/"),
                         std::string("../../../input/26.3/"), std::string("../../../../input/26.3/") }) {
                    const fs::path root(prefix);
                    if (fs::is_regular_file(root / "blocks" / "state_ids.json", ec) && !ec) {
                        terila::data::input::mount(root.string());
                        return true;
                    }
                    ec.clear();
                }
                return false;
            }();
            return available;
        }

        struct Environment {
            world::WorldGenerator* generator = nullptr;
            fs::path directory;
            std::unique_ptr<trf::ChunkStore> store;
            bool terrain = false;

            Environment() {
                // Quiet logger: the probe turns the level up only for its own burst.
                terila::log::Config quiet;
                quiet.min_level = terila::log::Level::Fatal;
                quiet.color_enabled = false;
                quiet.timestamp = terila::log::TimestampFormat::None;
                quiet.exit_enabled = false;
                terila::log::init(quiet);

                world::WorldGenerator& shared = world::WorldContext::shared().generator(
                    DimensionKind::Overworld);
                generator = &shared;
                const world::worldgen::DimensionType type =
                    world::worldgen::dimension_type_of(DimensionKind::Overworld);
                if (mount_input()) {
                    terrain = shared.init(world::WorldType::Terrain, type.min_y,
                        type.height / 16, 12345, block_id, biome_id, {}, DimensionKind::Overworld);
                }
                if (!terrain) {
                    // No input directory (a checkout without the data files): the flat world
                    // still builds chunks and walks the pipeline, without the noise fields.
                    const auto flat_blocks = [](std::string_view name) -> std::optional<std::int32_t> {
                        if (name == "minecraft:air") return 0;
                        if (name == "minecraft:bedrock") return 7;
                        if (name == "minecraft:stone") return 1;
                        if (name == "minecraft:dirt") return 13;
                        if (name == "minecraft:grass_block") return 42;
                        return std::nullopt;
                    };
                    const auto flat_biomes = [](std::string_view name) -> std::optional<std::int32_t> {
                        if (name == "minecraft:plains") return 3;
                        return std::nullopt;
                    };
                    (void)shared.init(world::WorldType::Flat, -64, 24, 12345, flat_blocks,
                        flat_biomes);
                }

                const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
                directory = fs::temp_directory_path() / ("terila_fuzz_threads_" +
                    std::to_string(stamp));
                std::error_code ec;
                fs::create_directories(directory, ec);
                trf::WorldIdentity identity;
                identity.seed = 7;
                store = std::make_unique<trf::ChunkStore>(directory, identity);
            }

            ~Environment() {
                // Nothing may still point at the store when it goes away.
                trf::PersistWriter::shared().drain();
                std::error_code ec;
                fs::remove_all(directory, ec);
            }
        };

        // One environment for the whole process: the generator and the logger are process
        // state, and building them per input would drown the race hunt in setup cost.
        inline Environment& environment() {
            static Environment env;
            return env;
        }

        inline std::shared_ptr<const std::vector<std::uint8_t>> payload_of(
            const std::uint8_t* data, std::size_t size, std::uint8_t salt) {
            const std::size_t length = 1 + ((size + salt) % 2048);
            auto bytes = std::make_shared<std::vector<std::uint8_t>>(length);
            for (std::size_t i = 0; i < length; ++i) {
                (*bytes)[i] = static_cast<std::uint8_t>(
                    (i < size ? data[i] : i * 31u) + salt);
            }
            return bytes;
        }

        // The chunk pool: workers generate and encode columns while the caller waits.
        inline void chunk_pool(const std::uint8_t* data, std::size_t size, unsigned workers,
            std::int32_t cx, std::int32_t cz) {
            auto& jobs = world::ChunkJobs::shared();
            std::atomic<int> done{ 0 };
            const auto wake = [&done] { done.fetch_add(1, std::memory_order_relaxed); };
            std::vector<std::future<world::PreparedChunk>> pending;
            pending.reserve(workers);
            for (unsigned i = 0; i < workers; ++i) {
                const std::int32_t dx = static_cast<std::int32_t>(i % 2);
                const std::int32_t dz = static_cast<std::int32_t>(i / 2);
                pending.push_back(jobs.prepare(DimensionKind::Overworld,
                    cx + dx * 3, cz + dz * 3, wake));
            }
            for (auto& job : pending) {
                (void)job.get();
            }
            (void)data;
            (void)size;
        }

        // The edited-column build: generate, apply the snapshot, relight and encode, all on
        // a worker while the overlay is read.
        inline void edited_build(const std::uint8_t* data, std::size_t size, unsigned workers,
            std::int32_t cx, std::int32_t cz) {
            Environment& env = environment();
            if (env.generator == nullptr) {
                return;
            }
            auto& jobs = world::ChunkJobs::shared();
            std::vector<std::future<world::PreparedChunk>> pending;
            pending.reserve(workers);
            for (unsigned i = 0; i < workers; ++i) {
                world::ColumnEdits edits;
                edits.version = 1 + i;
                const std::size_t count = 1 + ((size + i) % 8);
                for (std::size_t cell = 0; cell < count; ++cell) {
                    const int x = static_cast<int>((cell < size ? data[cell] : cell) & 15);
                    const int z = static_cast<int>((cell + 3 < size ? data[cell + 3] : cell) & 15);
                    const int y = static_cast<int>((cell + 7 < size ? data[cell + 7] : cell));
                    edits.cells.emplace_back(world::BlockPos{ cx * 16 + x, -64 + y, cz * 16 + z },
                        1 + static_cast<std::int32_t>(cell));
                }
                pending.push_back(jobs.prepare_edited(DimensionKind::Overworld, env.generator,
                    cx, cz, std::move(edits), 0));
            }
            for (auto& job : pending) {
                (void)job.get();
            }
        }

        // The shared generator walked by several threads at once: every thread generates its
        // own column and the first two also ask for the same one.
        inline void direct_generate(unsigned workers, std::int32_t cx, std::int32_t cz) {
            Environment& env = environment();
            if (env.generator == nullptr) {
                return;
            }
            world::WorldGenerator* generator = env.generator;
            std::vector<std::thread> threads;
            threads.reserve(workers);
            for (unsigned i = 0; i < workers; ++i) {
                threads.emplace_back([generator, i, cx, cz] {
                    const std::int32_t x = i < 2 ? cx : cx + static_cast<std::int32_t>(i);
                    const std::int32_t z = cz;
                    const world::Chunk chunk = generator->generate(x, z);
                    (void)chunk.sections.size();
                });
            }
            for (auto& thread : threads) {
                thread.join();
            }
        }

        // The region: workers read columns while the writer thread saves the same and other
        // columns, and the caller watches pending/completed.
        inline void region(const std::uint8_t* data, std::size_t size, unsigned workers,
            std::int32_t cx, std::int32_t cz) {
            Environment& env = environment();
            if (env.store == nullptr) {
                return;
            }
            auto& writer = trf::PersistWriter::shared();
            auto& store = *env.store;
            const auto bytes = payload_of(data, size, static_cast<std::uint8_t>(cx ^ cz));
            std::uint64_t last_sequence = 0;
            for (unsigned i = 0; i < workers; ++i) {
                const std::int32_t x = cx + static_cast<std::int32_t>(i % 2);
                const std::int32_t z = cz + static_cast<std::int32_t>(i / 2);
                last_sequence = writer.enqueue(&store, x, z, trf::chunk_flags(
                    i & 1u, true, true), payload_of(data, size, static_cast<std::uint8_t>(i)),
                    i == 0);
            }
            std::vector<std::thread> threads;
            threads.reserve(workers);
            for (unsigned i = 0; i < workers; ++i) {
                threads.emplace_back([&store, i, cx, cz, &writer, last_sequence] {
                    for (int round = 0; round < 4; ++round) {
                        std::vector<std::byte> out;
                        const std::int32_t x = cx + static_cast<std::int32_t>((i + round) % 3);
                        const std::int32_t z = cz + static_cast<std::int32_t>((i + round) % 2);
                        (void)store.load_chunk(x, z, out);
                        (void)writer.pending(last_sequence);
                        (void)writer.completed();
                    }
                });
            }
            for (auto& thread : threads) {
                thread.join();
            }
            writer.drain();
            (void)writer.depth();
            (void)writer.dropped();
            (void)bytes;
            (void)store.flush();
        }

        // The logger with its writer thread paused and resumed under a small burst.
        inline void logger_burst(unsigned workers) {
            terila::log::set_level(terila::log::Level::Info);
            terila::log::detail::set_writer_paused(true);
            std::vector<std::thread> threads;
            threads.reserve(workers);
            for (unsigned i = 0; i < workers; ++i) {
                threads.emplace_back([i] {
                    for (int line = 0; line < 2; ++line) {
                        terila::log::write(terila::log::Level::Info,
                            terila::log::Scope::Chunk, "worldgen fuzz line");
                    }
                    (void)i;
                });
            }
            terila::log::detail::set_writer_paused(false);
            for (auto& thread : threads) {
                thread.join();
            }
            (void)terila::log::detail::pending_entries();
            (void)terila::log::detail::dropped_entries();
            terila::log::set_level(terila::log::Level::Fatal);
        }

        // The spawn scan starts its own threads for the columns it walks.
        inline void spawn_scan(int radius) {
            Environment& env = environment();
            if (env.generator == nullptr) {
                return;
            }
            const world::WorldGenerator::SpawnPoint spawn =
                env.generator->spawn_point(8, 8, radius, 16);
            (void)spawn;
        }

    } // namespace thread_detail

    inline void probe_threads(const std::uint8_t* data, std::size_t size) {
        if (data == nullptr || size == 0) {
            return;
        }
        using namespace thread_detail;
        environment();
        const auto byte = [data, size](std::size_t index) -> std::uint8_t {
            return index < size ? data[index] : 0;
        };
        const std::uint8_t mask = byte(0);
        const unsigned workers = 2u + (byte(1) % 3u);
        const std::int32_t cx = static_cast<std::int8_t>(byte(2));
        const std::int32_t cz = static_cast<std::int8_t>(byte(3));
        const int radius = 32 + static_cast<int>(byte(4) % 4u) * 32;

        if ((mask & 1u) != 0) {
            chunk_pool(data, size, workers, cx, cz);
        }
        if ((mask & 2u) != 0) {
            direct_generate(workers, cx, cz);
        }
        if ((mask & 4u) != 0) {
            edited_build(data, size, workers, cx, cz);
        }
        if ((mask & 8u) != 0) {
            region(data, size, workers, cx, cz);
        }
        if ((mask & 16u) != 0) {
            logger_burst(workers);
        }
        if ((mask & 32u) != 0) {
            spawn_scan(radius);
        }
    }

} // namespace terila::test
