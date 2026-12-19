// Times whole chunk generation on a fixed set of chunk positions, so a change to the
// worldgen pass can be compared with the numbers it started from (docs/worldgen.md §5.3).
//
//   worldgen_bench [--input DIR] [--chunks N] [--rounds N] [--seed N] [--dimension NAME]
//                 [--square N]
//
// Every round generates the same positions in the same order, and the report carries the
// median of the rounds, because one run on a shared machine says nothing. The default
// positions are far apart, so each one pays for its own margins; `--square N` generates an
// N by N block of neighbouring chunks instead, the order the game streams them in.

#include "data/input_store.hpp"
#include "data/registry_loader.hpp"
#include "world/block_world.hpp"
#include "world/chunk.hpp"
#include "world/world_generator.hpp"
#include "world/worldgen/dimension.hpp"
#include "world/worldgen/structures/template.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

    using Clock = std::chrono::steady_clock;
    using terila::world::worldgen::DimensionKind;

    struct Options {
        std::string input = "input";
        std::string dimension = "overworld";
        int chunks = 32;
        int rounds = 5;
        int square = 0;
        std::uint32_t seed = 1337u;
    };

    bool parse(int argc, char** argv, Options& out) {
        for (int i = 1; i < argc; ++i) {
            const std::string_view flag = argv[i];
            const auto next = [&](std::string& into) {
                if (i + 1 >= argc) return false;
                into = argv[++i];
                return true;
            };
            const auto next_int = [&](int& into) {
                if (i + 1 >= argc) return false;
                into = std::atoi(argv[++i]);
                return true;
            };
            if (flag == "--input") {
                if (!next(out.input)) return false;
            }
            else if (flag == "--dimension") {
                if (!next(out.dimension)) return false;
            }
            else if (flag == "--chunks") {
                if (!next_int(out.chunks)) return false;
            }
            else if (flag == "--rounds") {
                if (!next_int(out.rounds)) return false;
            }
            else if (flag == "--square") {
                if (!next_int(out.square)) return false;
                if (out.square > 0) {
                    out.chunks = out.square * out.square;
                }
            }
            else if (flag == "--seed") {
                int seed = 0;
                if (!next_int(seed)) return false;
                out.seed = static_cast<std::uint32_t>(seed);
            }
            else {
                std::fprintf(stderr, "unknown argument: %s\n", argv[i]);
                return false;
            }
        }
        return out.chunks > 0 && out.rounds > 0;
    }

    std::optional<DimensionKind> dimension_of(std::string_view name) {
        if (name == "overworld") return DimensionKind::Overworld;
        if (name == "nether") return DimensionKind::Nether;
        if (name == "end") return DimensionKind::End;
        return std::nullopt;
    }

    struct Timing {
        double median_ms = 0.0;
        double mean_ms = 0.0;
        double min_ms = 0.0;
    };

    Timing summarise(std::vector<double> rounds) {
        Timing timing;
        if (rounds.empty()) return timing;
        std::sort(rounds.begin(), rounds.end());
        timing.min_ms = rounds.front();
        timing.median_ms = rounds[rounds.size() / 2];
        double sum = 0.0;
        for (const double value : rounds) sum += value;
        timing.mean_ms = sum / static_cast<double>(rounds.size());
        return timing;
    }

} // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parse(argc, argv, options)) {
        std::fprintf(stderr, "usage: %s [--input DIR] [--chunks N] [--rounds N] "
            "[--seed N] [--dimension overworld|nether|end] [--square N]\n", argv[0]);
        return 2;
    }

    const auto kind = dimension_of(options.dimension);
    if (!kind) {
        std::fprintf(stderr, "unknown dimension: %s\n", options.dimension.c_str());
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

    const auto state_text = [&data](std::string_view text) {
        return terila::world::worldgen::template_state_id(text, data.block_states,
            data.block_state_ids);
    };
    const auto type = terila::world::worldgen::dimension_type_of(*kind);
    terila::world::WorldGenerator generator;
    if (!generator.init(terila::world::WorldType::Terrain, type.min_y, type.height / 16,
        options.seed, block_id, biome_id, state_text, *kind)) {
        std::fprintf(stderr, "generator init failed for input '%s'\n", options.input.c_str());
        return 2;
    }

    // The chunk positions are fixed, so every round pays for the same terrain; the stride
    // keeps them apart so one column cache entry cannot answer the next chunk. A square keeps
    // them together instead, which is what a client streaming its view distance asks for.
    std::vector<std::pair<std::int32_t, std::int32_t>> positions;
    positions.reserve(static_cast<std::size_t>(options.chunks));
    for (int index = 0; index < options.chunks; ++index) {
        if (options.square > 0) {
            positions.emplace_back(index % options.square - 2, index / options.square - 2);
        }
        else {
            positions.emplace_back(index * 7 - 11, index * 5 - 9);
        }
    }

    std::uint64_t state_sum = 0;
    const auto run_round = [&] {
        for (const auto& [cx, cz] : positions) {
            const terila::world::Chunk chunk = generator.generate(cx, cz);
            state_sum += chunk.sections.size();
        }
    };

    run_round(); // warm the thread caches and the lazy loaders

    std::vector<double> rounds;
    rounds.reserve(static_cast<std::size_t>(options.rounds));
    for (int round = 0; round < options.rounds; ++round) {
        const auto start = Clock::now();
        run_round();
        const auto stop = Clock::now();
        rounds.push_back(std::chrono::duration<double, std::milli>(stop - start).count());
    }

    const Timing timing = summarise(rounds);
    const double per_chunk = timing.median_ms / static_cast<double>(options.chunks);

    std::printf("\nworldgen bench: %s, seed %u, %d chunks, %d rounds\n\n",
        options.dimension.c_str(), options.seed, options.chunks, options.rounds);
    std::printf("| case | work | median | mean | min | per chunk |\n");
    std::printf("| --- | --- | --- | --- | --- | --- |\n");
    std::printf("| chunk generation | %d chunks | %.3f ms | %.3f ms | %.3f ms | %.4f ms |\n",
        options.chunks, timing.median_ms, timing.mean_ms, timing.min_ms, per_chunk);
    std::printf("\n(sink %llu, so the rounds cannot be optimised away)\n",
        static_cast<unsigned long long>(state_sum));
    return 0;
}
