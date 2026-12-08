// A repeatable baseline for the loops the integer vector layer is aimed at.
//
//   terila_bench [--input DIR] [--columns N] [--samples N] [--rounds N] [--backend NAME]
//
// Every case builds its input once, warms the loop up, then times the same work several
// times and reports the median, because a single run on a shared machine says nothing. The
// columns come from the real generator with the checked-in data, so the numbers cover the
// work a streaming server actually does: noise and caves, the surface pass, the settle scan,
// the section palettes, the light arrays and the packet encoding of the result.
//
// Exit status is 0 when every case ran, 2 when the data or the generator could not be set up.

#include "data/input_store.hpp"
#include "data/registry_loader.hpp"
#include "protocol/play.hpp"
#include "world/block_world.hpp"
#include "world/chunk.hpp"
#include "world/chunk_decoder.hpp"
#include "world/chunk_encoder.hpp"
#include "world/light_engine.hpp"
#include "world/simd.hpp"
#include "world/terrain_noise.hpp"
#include "world/worldgen/chunk_sections.hpp"
#include "world/world_generator.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

    using Clock = std::chrono::steady_clock;

    struct Options {
        std::string input = "input";
        int columns = 8;
        int samples = 1 << 20;
        int rounds = 7;
        std::string backend;
    };

    struct Case {
        std::string name;
        std::string unit;
        int items = 0;
        std::function<void()> run;
    };

    struct Timing {
        double median_ms = 0.0;
        double mean_ms = 0.0;
        double min_ms = 0.0;
        double per_item_ms = 0.0;
    };

    double milliseconds(Clock::duration span) {
        return std::chrono::duration<double, std::milli>(span).count();
    }

    Timing measure(const Case& test, int rounds) {
        test.run();
        std::vector<double> runs;
        runs.reserve(static_cast<std::size_t>(rounds));
        for (int round = 0; round < rounds; ++round) {
            const auto start = Clock::now();
            test.run();
            runs.push_back(milliseconds(Clock::now() - start));
        }

        std::sort(runs.begin(), runs.end());
        Timing timing;
        timing.median_ms = runs[runs.size() / 2];
        timing.min_ms = runs.front();
        double total = 0.0;
        for (const double run : runs) {
            total += run;
        }
        timing.mean_ms = total / static_cast<double>(runs.size());
        timing.per_item_ms = test.items > 0
            ? timing.median_ms / static_cast<double>(test.items)
            : timing.median_ms;
        return timing;
    }

    // The machine, so a number in the table can be compared with the machine it came from.
    std::string machine_info() {
        std::string cpu = "unknown cpu";
        if (const char* identifier = std::getenv("PROCESSOR_IDENTIFIER")) {
            cpu = identifier;
        }

        std::string os = "unknown os";
#if defined(_WIN32)
        os = "windows";
#elif defined(__linux__)
        os = "linux";
#elif defined(__APPLE__)
        os = "macos";
#endif

        std::string compiler = "unknown compiler";
#if defined(_MSC_VER)
        compiler = "msvc " + std::to_string(_MSC_VER);
#elif defined(__clang__)
        compiler = std::string("clang ") + __clang_version__;
#elif defined(__GNUC__)
        compiler = "gcc " + std::to_string(__GNUC__) + "." + std::to_string(__GNUC_MINOR__);
#endif

#if defined(TERILA_BENCH_BUILD)
        const std::string build = TERILA_BENCH_BUILD;
#elif defined(NDEBUG)
        const std::string build = "release";
#else
        const std::string build = "debug";
#endif

        const auto backend = terila::world::simd::backend();
        std::string text = cpu + "\n";
        text += "  os: " + os + ", compiler: " + compiler + ", build: " + build + "\n";
        text += "  vector set: " + std::string(terila::world::simd::backend_name(backend)) +
            " (" + std::to_string(terila::world::simd::lane_count(backend)) + " lanes)";
        return text;
    }

    std::optional<Options> parse(int argc, char** argv) {
        Options options;
        for (int i = 1; i < argc; ++i) {
            const std::string_view flag = argv[i];
            const auto value = [&](std::string& out) {
                if (i + 1 >= argc) {
                    return false;
                }
                out = argv[++i];
                return true;
                };
            if (flag == "--input") {
                if (!value(options.input)) return std::nullopt;
            }
            else if (flag == "--columns") {
                std::string text;
                if (!value(text)) return std::nullopt;
                options.columns = std::max(1, std::atoi(text.c_str()));
            }
            else if (flag == "--samples") {
                std::string text;
                if (!value(text)) return std::nullopt;
                options.samples = std::max(1024, std::atoi(text.c_str()));
            }
            else if (flag == "--rounds") {
                std::string text;
                if (!value(text)) return std::nullopt;
                options.rounds = std::max(1, std::atoi(text.c_str()));
            }
            else if (flag == "--backend") {
                if (!value(options.backend)) return std::nullopt;
            }
            else if (flag == "--help" || flag == "-h") {
                return std::nullopt;
            }
            else {
                std::fprintf(stderr, "unknown argument: %s\n", argv[i]);
                return std::nullopt;
            }
        }
        return options;
    }

    bool select_backend(std::string_view name) {
        if (name.empty()) {
            return true;
        }
        using terila::world::simd::Backend;
        Backend wanted = Backend::Scalar;
        if (name == "scalar") wanted = Backend::Scalar;
        else if (name == "sse2") wanted = Backend::Sse2;
        else if (name == "avx2") wanted = Backend::Avx2;
        else if (name == "avx512") wanted = Backend::Avx512;
        else {
            std::fprintf(stderr, "unknown backend: %s\n", std::string(name).c_str());
            return false;
        }
        if (!terila::world::simd::available(wanted)) {
            std::fprintf(stderr, "backend %s is not built for this machine\n",
                std::string(name).c_str());
            return false;
        }
        return terila::world::simd::pin_backend(wanted);
    }

    void print_table(const std::vector<std::pair<Case, Timing>>& results) {
        std::printf("\n| case | work | median | mean | min | per item |\n");
        std::printf("| --- | --- | --- | --- | --- | --- |\n");
        for (const auto& [test, timing] : results) {
            std::printf("| %s | %d %s | %.3f ms | %.3f ms | %.3f ms | %.4f ms |\n",
                test.name.c_str(), test.items, test.unit.c_str(), timing.median_ms,
                timing.mean_ms, timing.min_ms, timing.per_item_ms);
        }
    }

} // namespace

int main(int argc, char** argv) {
    const auto parsed = parse(argc, argv);
    if (!parsed) {
        std::fprintf(stderr,
            "usage: %s [--input DIR] [--columns N] [--samples N] [--rounds N] "
            "[--backend scalar|sse2|avx2|avx512]\n", argv[0]);
        return 2;
    }
    Options options = *parsed;
    if (!select_backend(options.backend)) {
        return 2;
    }

    terila::data::input::mount(options.input);

    terila::data::RegistryData data;
    terila::data::load_blocks(data, "blocks/state_ids.json");
    terila::data::load_biome_ids(data.biome_ids, "worldgen/biomes.json");
    terila::data::DimensionInfo dimension;
    terila::data::load_dimensions(dimension, "worldgen/dimensions.json");

    const auto block_id = [&data](std::string_view name) -> std::optional<std::int32_t> {
        const auto hit = data.block_state_ids.find(std::string(name));
        return hit == data.block_state_ids.end() ? std::nullopt
            : std::optional<std::int32_t>(hit->second);
        };
    const auto biome_id = [&data](std::string_view name) -> std::optional<std::int32_t> {
        const auto hit = data.biome_ids.find(std::string(name));
        return hit == data.biome_ids.end() ? std::nullopt
            : std::optional<std::int32_t>(hit->second);
        };

    const int section_count = dimension.height / 16;
    terila::world::WorldGenerator generator;
    if (!generator.init(terila::world::WorldType::Terrain, dimension.min_y, section_count,
        1337u, block_id, biome_id)) {
        std::fprintf(stderr, "generator init failed for input '%s'\n", options.input.c_str());
        return 2;
    }

    const std::int32_t air = block_id("minecraft:air").value_or(0);
    const std::int32_t water = block_id("minecraft:water").value_or(air);
    const std::int32_t stone = block_id("minecraft:stone").value_or(air + 1);

    // The columns every case works on, generated once so the timing measures the loops and
    // not the setup.
    std::vector<terila::world::Chunk> columns;
    columns.reserve(static_cast<std::size_t>(options.columns));
    for (int index = 0; index < options.columns; ++index) {
        columns.push_back(generator.generate(index * 4, index * 3));
    }

    // A block array shaped like a generated column: stone below the surface, air above, and a
    // few water pockets, so the palette and the settle scan have something to find.
    std::vector<std::int32_t> blocks(static_cast<std::size_t>(section_count) * 4096, air);
    for (int y = 0; y < section_count * 16; ++y) {
        const std::int32_t state = y < 64 ? stone : (y < 72 ? water : air);
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                blocks[static_cast<std::size_t>(y) * 256 + static_cast<std::size_t>(z) * 16 +
                    static_cast<std::size_t>(x)] = state;
            }
        }
    }

    const auto biome_at = [](std::int32_t, std::int32_t, std::int32_t) { return 1; };
    terila::world::Chunk section_target;
    section_target.min_y = dimension.min_y;
    section_target.section_count = section_count;

    const int height = section_count * 16;

    // The light properties of the three states the bench works with: air lets the sky down,
    // stone stops it, water dims it. Everything else keeps the default, a solid block.
    terila::world::LightRules light_rules;
    light_rules.set(air, terila::world::LightBlock{ 0, 0, true });
    light_rules.set(stone, terila::world::LightBlock{ 0, 15, false });
    light_rules.set(water, terila::world::LightBlock{ 0, 1, false });

    // The state of a position, with the halo wrapped onto the same chunk: the neighbouring
    // columns are not generated here and a bench only needs the engine's own cost.
    const auto state_in = [](const terila::world::Chunk& chunk, int x, int y, int z) {
        const int local_y = y - chunk.min_y;
        if (local_y < 0 || local_y >= chunk.section_count * 16) {
            return std::int32_t{ 0 };
        }
        const auto section = static_cast<std::size_t>(local_y / 16);
        if (section >= chunk.sections.size()) {
            return std::int32_t{ 0 };
        }
        const int lx = ((x % 16) + 16) % 16;
        const int lz = ((z % 16) + 16) % 16;
        return terila::world::section_state(chunk.sections[section],
            (local_y % 16) * 256 + lz * 16 + lx);
        };

    // The encoded packet body of every column, for the decode case.
    std::vector<std::vector<std::uint8_t>> encoded;
    encoded.reserve(columns.size());
    for (const auto& chunk : columns) {
        encoded.push_back(terila::world::encode::encode(chunk));
    }

    terila::world::terrain::detail::OctaveNoise noise;
    noise.init(1337u, 4, 0.01f);
    double noise_sink = 0.0;

    std::vector<std::pair<Case, Timing>> results;
    results.reserve(8);

    const auto record = [&](Case test) {
        const Timing timing = measure(test, options.rounds);
        results.emplace_back(std::move(test), timing);
        };

    record(Case{
        "column generation", "columns", options.columns,
        [&] {
            for (int index = 0; index < options.columns; ++index) {
                const auto chunk = generator.generate(-index * 4, index * 7);
                (void)chunk;
            }
        } });

    record(Case{
        "section packing", "sections", section_count * options.columns,
        [&] {
            for (int index = 0; index < options.columns; ++index) {
                terila::world::worldgen::write_sections(section_target, blocks,
                    index * 16, index * 16, dimension.min_y, section_count, air, water,
                    biome_at);
            }
        } });

    // The whole light pass on a fresh copy of each column: the flood fill, the row kernels
    // and the nibble packing that follows it.
    std::vector<terila::world::Chunk> lit = columns;
    record(Case{
        "light engine (compute + packing)", "chunks", options.columns,
        [&] {
            for (auto& chunk : lit) {
                const auto sky_top = [](std::int32_t, std::int32_t) {
                    return std::int32_t{ 80 };
                    };
                const auto sample = [&chunk, &state_in](int x, int y, int z) {
                    return state_in(chunk, x, y, z);
                    };
                terila::world::LightEngine::compute(chunk, light_rules, sky_top, sample);
            }
        } });

    record(Case{
        "heightmap settle scan", "columns", 16 * options.columns,
        [&] {
            for (int index = 0; index < 16 * options.columns; ++index) {
                std::uint32_t settled = 0;
                for (int y = height - 1; y >= 0 && settled != 0xFFFFu; --y) {
                    const std::int32_t* row = blocks.data() +
                        static_cast<std::size_t>(y) * 256;
                    const std::uint32_t fresh =
                        terila::world::simd::non_equal_mask(row, 16, air) & ~settled;
                    if (fresh == 0) {
                        continue;
                    }
                    settled |= fresh;
                }
            }
        } });

    record(Case{
        "noise sampler", "samples", options.samples,
        [&] {
            for (int index = 0; index < options.samples; ++index) {
                const float x = static_cast<float>(index % 1024) * 0.25f;
                const float z = static_cast<float>(index / 1024) * 0.25f;
                noise_sink += noise.sample(x, 0.5f, z);
            }
        } });

    record(Case{
        "chunk packet encode", "chunks", options.columns,
        [&] {
            for (const auto& chunk : columns) {
                const auto bytes = terila::world::encode::encode(chunk);
                (void)bytes;
            }
        } });

    // Framing the encoded payload as the packet the client receives, which is the last step
    // of the network-facing path.
    std::vector<std::uint8_t> packet;
    record(Case{
        "chunk packet write", "chunks", options.columns,
        [&] {
            for (const auto& bytes : encoded) {
                packet.clear();
                terila::protocol::write_chunk_data(packet, bytes);
            }
        } });

    std::vector<terila::world::Chunk> decoded;
    decoded.reserve(encoded.size());
    record(Case{
        "chunk decode", "chunks", options.columns,
        [&] {
            decoded.clear();
            for (const auto& bytes : encoded) {
                auto chunk = terila::world::decode::decode(bytes.data(), bytes.size(),
                    section_count);
                if (chunk) {
                    decoded.push_back(std::move(*chunk));
                }
            }
        } });

    std::printf("bench: %d columns, %d sections, %d noise samples, %d rounds\n",
        options.columns, section_count, options.samples, options.rounds);
    std::printf("%s\n", machine_info().c_str());
    if (options.backend.empty()) {
        std::printf("  backend: dispatched at runtime\n");
    }
    else {
        std::printf("  backend: pinned to %s\n", options.backend.c_str());
    }
    print_table(results);

    // The compiler must not be able to throw the noise work away.
    if (noise_sink == 12345.678) {
        std::printf("noise sink: %f\n", noise_sink);
    }
    std::printf("decoded %zu of %zu chunks\n", decoded.size(), encoded.size());
    return decoded.size() == encoded.size() ? 0 : 1;
}
