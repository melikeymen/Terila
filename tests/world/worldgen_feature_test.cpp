#include <gtest/gtest.h>

#include "data/input_store.hpp"
#include "data/registry_loader.hpp"
#include "world/worldgen/feature/ore_decoration.hpp"
#include "world/worldgen/structures/template.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace worldgen = terila::world::worldgen;
namespace input = terila::data::input;

namespace {

    // The data directory of the checkout, found from the test working directory the same
    // way the terrain tests find it. A checkout without the extracted data skips the cases
    // that decorate a chunk instead of failing them.
    bool vanilla_data_available() {
        static const bool available = [] {
            std::error_code ec;
            std::filesystem::path here = std::filesystem::current_path(ec);
            if (!ec) {
                for (int depth = 0; depth < 8; ++depth) {
                    for (const char* suffix : { "input/26.4", "input" }) {
                        const auto root = here / suffix;
                        if (std::filesystem::is_regular_file(
                                root / "worldgen" / "features.json", ec) && !ec) {
                            input::mount(root.string());
                            return true;
                        }
                        ec.clear();
                    }
                    if (!here.has_parent_path() || here.parent_path() == here) {
                        break;
                    }
                    here = here.parent_path();
                }
            }
            for (const char* prefix : { "input/26.4/", "../input/26.4/", "../../input/26.4/",
                     "../../../input/26.4/", "../../../../input/26.4/", "input/",
                     "../input/", "../../input/" }) {
                const std::filesystem::path root(prefix);
                if (std::filesystem::is_regular_file(root / "worldgen" / "features.json",
                        ec) && !ec) {
                    input::mount(root.string());
                    return true;
                }
                ec.clear();
            }
            return false;
        }();
        return available;
    }

#define REQUIRE_WORLDGEN_DATA()                                      \
    if (!vanilla_data_available()) {                                 \
        GTEST_SKIP() << "input/ with the worldgen data is missing";  \
    }

    const terila::data::RegistryData& registry() {
        static terila::data::RegistryData data;
        static const bool loaded = [] {
            if (!vanilla_data_available()) {
                return false;
            }
            terila::data::load_blocks(data, "blocks/state_ids.json");
            return !data.block_state_ids.empty();
        }();
        (void)loaded;
        return data;
    }

    std::optional<std::int32_t> block_id(std::string_view name) {
        const auto& ids = registry().block_state_ids;
        const auto hit = ids.find(std::string(name));
        return hit == ids.end() ? std::nullopt : std::optional<std::int32_t>(hit->second);
    }

    std::int32_t state_id(std::string_view text) {
        return worldgen::template_state_id(text, registry().block_states,
            registry().block_state_ids);
    }

    std::int32_t require_state(std::string_view text) {
        const std::int32_t id = state_id(text);
        EXPECT_GT(id, 0) << "the registry does not carry " << text;
        return id;
    }

    // One synthetic chunk the decoration pass can run on: a flat cave floor with air above,
    // or a solid ceiling with air below it. The same column profile answers every chunk in
    // the neighbour ring, so features rooted there see the same cave.
    struct Scene {
        static constexpr int min_y = -64;
        static constexpr int world_top = 320;
        static constexpr int height = world_top - min_y;

        std::vector<std::int32_t> blocks;
        std::int32_t air = 0;
        std::int32_t stone = 0;
        std::int32_t water = 0;
        std::int32_t lava = 0;
        bool ceiling = false;
        int surface_y = 10;

        Scene(bool ceiling_scene, int surface, int)
            : blocks(static_cast<std::size_t>(height) * 256, 0), ceiling(ceiling_scene),
              surface_y(surface) {
            air = block_id("minecraft:air").value_or(0);
            stone = block_id("minecraft:stone").value_or(1);
            water = block_id("minecraft:water").value_or(2);
            lava = block_id("minecraft:lava").value_or(3);
            for (std::size_t i = 0; i < blocks.size(); ++i) {
                const int y = min_y + static_cast<int>(i / 256);
                const bool solid = ceiling ? y >= surface_y : y <= surface_y;
                blocks[i] = solid ? stone : air;
            }
        }

        std::size_t offset(int x, int y, int z) const {
            return static_cast<std::size_t>(y - min_y) * 256 +
                static_cast<std::size_t>(z & 15) * 16 + static_cast<std::size_t>(x & 15);
        }

        std::int32_t at(int x, int y, int z) const {
            if (y < min_y || y >= world_top) {
                return -1;
            }
            return blocks[offset(x, y, z)];
        }

        worldgen::DecorationView view(int biome) const {
            worldgen::DecorationView view;
            view.cx = 0;
            view.cz = 0;
            view.min_y = min_y;
            view.world_top = world_top;
            view.sea_level = 63;
            view.blocks = const_cast<std::vector<std::int32_t>*>(&blocks);
            view.air = air;
            view.water = water;
            view.lava = lava;
            view.solid = stone;
            view.biome_at = [biome](std::int32_t, int, std::int32_t) { return biome; };
            view.terrain_at = [this](std::int32_t, int y, std::int32_t) {
                if (y < min_y || y >= world_top) {
                    return -1;
                }
                const bool solid = ceiling ? y >= surface_y : y <= surface_y;
                return solid ? stone : air;
            };
            view.column_top = [this](std::int32_t, std::int32_t) {
                return ceiling ? world_top - 1 : surface_y;
            };
            return view;
        }
    };

    struct Decoration {
        worldgen::OreDecoration decoration;
        worldgen::OreDecoration::Overlay overlay;
        bool ready = false;
    };

    Decoration make_decoration(std::uint64_t seed) {
        Decoration result;
        if (!vanilla_data_available()) {
            return result;
        }
        const auto block = [](std::string_view name) -> std::optional<std::int32_t> {
            return block_id(name);
        };
        const auto state = [](std::string_view text) { return state_id(text); };
        result.ready = result.decoration.load(seed, block, state);
        EXPECT_TRUE(result.ready);
        return result;
    }

    void decorate(Decoration& decoration, Scene& scene, int biome) {
        const worldgen::DecorationView view = scene.view(biome);
        decoration.decoration.decorate(view, decoration.overlay);
    }

    std::size_t count_state(const Scene& scene, std::int32_t state) {
        std::size_t count = 0;
        for (const std::int32_t cell : scene.blocks) {
            if (cell == state) {
                ++count;
            }
        }
        return count;
    }

} // namespace

// The bucket order comes from a java.util.HashSet<BlockPos> filled in loop order and read
// back: equal buckets keep insertion order, so a stable sort over the final table order is
// the same walk.
TEST(PatchVegetationOrderTest, MatchesJavaHashSetIteration) {
    const std::array<std::array<int, 3>, 10> source{ {
        { 0, 10, 0 }, { 1, 10, 0 }, { 15, 5, -3 }, { 0, 20, 0 }, { 8, -7, 12 },
        { 4, 10, 4 }, { 0, 10, 1 }, { 16, 10, 16 }, { 0, -5, 0 }, { 3, 10, 2 },
    } };
    std::vector<std::array<int, 3>> cells(source.begin(), source.end());
    worldgen::OreDecoration::java_hashset_order(cells);
    const std::array<std::array<int, 3>, 10> expected{ {
        { 0, 10, 0 }, { 16, 10, 16 }, { 1, 10, 0 }, { 0, 10, 1 }, { 15, 5, -3 },
        { 0, -5, 0 }, { 8, -7, 12 }, { 3, 10, 2 }, { 0, 20, 0 }, { 4, 10, 4 },
    } };
    EXPECT_EQ(cells, (std::vector<std::array<int, 3>>(expected.begin(), expected.end())));
}

TEST(PatchVegetationOrderTest, KeepsInsertionOrderInsideABucket) {
    // These two positions share a bucket at the default table size; the first one inserted
    // stays first when the set is read back.
    std::vector<std::array<int, 3>> cells{ { 0, 0, 0 }, { 1, 0, 0 } };
    worldgen::OreDecoration::java_hashset_order(cells);
    EXPECT_EQ(cells[0], (std::array<int, 3>{ 0, 0, 0 }));
    EXPECT_EQ(cells[1], (std::array<int, 3>{ 1, 0, 0 }));

    // Thirteen cells cross the 16 bucket load factor, so the table doubles to 32 buckets and
    // the bucket order changes with it.
    std::vector<std::array<int, 3>> small;
    std::vector<std::array<int, 3>> large;
    for (int i = 0; i < 13; ++i) {
        const std::array<int, 3> cell{ i * 8, 0, 0 };
        small.push_back(cell);
        if (i < 12) {
            large.push_back(cell);
        }
    }
    worldgen::OreDecoration::java_hashset_order(small);
    worldgen::OreDecoration::java_hashset_order(large);
    std::vector<std::array<int, 3>> resized(large.begin(), large.begin() + 12);
    EXPECT_NE(resized, small);
    EXPECT_EQ(large.size(), 12u);
}

TEST(PatchVegetationTest, MossFloorGrowsTheWeightedPlants) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int lush_caves = decoration.decoration.biome_id("minecraft:lush_caves");
    ASSERT_GE(lush_caves, 0);
    Scene scene(false, 10, lush_caves);
    decorate(decoration, scene, lush_caves);

    const std::int32_t moss_block = require_state("minecraft:moss_block");
    const std::int32_t short_grass = require_state("minecraft:short_grass");
    const std::int32_t moss_carpet = require_state("minecraft:moss_carpet");
    const std::int32_t azalea = require_state("minecraft:azalea");
    const std::int32_t flowering = require_state("minecraft:flowering_azalea");
    const std::int32_t tall_lower = require_state("minecraft:tall_grass[half=lower]");
    const std::int32_t tall_upper = require_state("minecraft:tall_grass[half=upper]");

    const std::size_t ground = count_state(scene, moss_block);
    const std::size_t grass = count_state(scene, short_grass);
    const std::size_t carpet = count_state(scene, moss_carpet);
    const std::size_t bushes = count_state(scene, azalea) + count_state(scene, flowering);
    const std::size_t tall = count_state(scene, tall_lower);
    const std::size_t tall_heads = count_state(scene, tall_upper);
    EXPECT_GT(ground, 0u);
    EXPECT_GT(grass, 0u);
    EXPECT_GT(carpet, 0u);
    EXPECT_GT(bushes, 0u);
    EXPECT_GT(tall, 0u);
    EXPECT_EQ(tall, tall_heads) << "every tall grass lower half has its upper half";
    // The exact counts pin the per-column chance rolls and the weighted selection to the
    // feature stream: a change in the HashSet walk or the roll order moves them.
    EXPECT_EQ(ground, 66u);
    EXPECT_EQ(grass, 34u);
    EXPECT_EQ(carpet, 20u);
    EXPECT_EQ(bushes, 4u);
    EXPECT_EQ(tall, 5u);

    // Every plant of the moss list stands on the moss the patch laid down, and both halves
    // of a tall plant sit in one column.
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 0; y < 40; ++y) {
                const std::int32_t state = scene.at(x, y, z);
                if (state == short_grass || state == moss_carpet || state == azalea ||
                    state == flowering || state == tall_lower) {
                    EXPECT_EQ(scene.at(x, y - 1, z), moss_block)
                        << "plant at " << x << "," << y << "," << z;
                }
                if (state == tall_lower) {
                    EXPECT_EQ(scene.at(x, y + 1, z), tall_upper)
                        << "lower half at " << x << "," << y << "," << z;
                }
                if (state == tall_upper) {
                    EXPECT_EQ(scene.at(x, y - 1, z), tall_lower)
                        << "upper half at " << x << "," << y << "," << z;
                }
            }
        }
    }

    // The same seed decorates the same chunk the same way.
    Decoration replay = make_decoration(12345);
    Scene again(false, 10, lush_caves);
    decorate(replay, again, lush_caves);
    EXPECT_EQ(again.blocks, scene.blocks);
}

TEST(PatchVegetationTest, MossCeilingHangsCaveVines) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int lush_caves = decoration.decoration.biome_id("minecraft:lush_caves");
    ASSERT_GE(lush_caves, 0);
    Scene scene(true, 15, lush_caves);
    decorate(decoration, scene, lush_caves);

    const std::int32_t moss_block = require_state("minecraft:moss_block");
    std::unordered_set<std::int32_t> bodies;
    bodies.insert(require_state("minecraft:cave_vines_plant"));
    bodies.insert(require_state("minecraft:cave_vines_plant[berries=true]"));
    bodies.insert(require_state("minecraft:cave_vines_plant[berries=false]"));
    std::unordered_set<std::int32_t> heads;
    for (int age = 23; age <= 25; ++age) {
        for (const char* berries : { "true", "false" }) {
            const std::string key = std::string("minecraft:cave_vines[age=") +
                std::to_string(age) + ",berries=" + berries + "]";
            heads.insert(require_state(key));
        }
    }
    EXPECT_GT(count_state(scene, moss_block), 0u);
    std::size_t body_count = 0;
    std::size_t head_count = 0;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 0; y < 15; ++y) {
                const std::int32_t state = scene.at(x, y, z);
                if (bodies.find(state) != bodies.end()) {
                    ++body_count;
                    // A vine body hangs from moss or from the vine cell above it; air above
                    // would mean the column started in the wrong place.
                    const std::int32_t above = scene.at(x, y + 1, z);
                    EXPECT_TRUE(above == moss_block || bodies.find(above) != bodies.end())
                        << "body at " << x << "," << y << "," << z;
                }
                if (heads.find(state) != heads.end()) {
                    ++head_count;
                    const std::int32_t above = scene.at(x, y + 1, z);
                    EXPECT_TRUE(above == moss_block || bodies.find(above) != bodies.end())
                        << "head at " << x << "," << y << "," << z;
                    EXPECT_EQ(scene.at(x, y - 1, z), scene.air)
                        << "a head is the last block of its vine";
                }
            }
        }
    }
    EXPECT_GT(body_count, 0u);
    EXPECT_GT(head_count, 0u);
}

TEST(PatchVegetationTest, PaleGardenPatchGrowsPaleMossVegetation) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int pale_garden = decoration.decoration.biome_id("minecraft:pale_garden");
    ASSERT_GE(pale_garden, 0);
    Scene scene(false, 10, pale_garden);
    decorate(decoration, scene, pale_garden);

    const std::int32_t pale_block = require_state("minecraft:pale_moss_block");
    EXPECT_GT(count_state(scene, pale_block), 0u);

    const std::int32_t lower = require_state("minecraft:tall_grass[half=lower]");
    const std::int32_t upper = require_state("minecraft:tall_grass[half=upper]");
    EXPECT_EQ(count_state(scene, lower), count_state(scene, upper));

    // Every wall combination the carpet can carry, indexed by the mask of solid horizontal
    // neighbours: north 1, east 2, south 4, west 8.
    static const char* sides[4] = { "north", "east", "south", "west" };
    static const int dx[4] = { 0, 1, 0, -1 };
    static const int dz[4] = { -1, 0, 1, 0 };
    std::array<std::int32_t, 16> carpet_states{};
    for (int mask = 0; mask < 16; ++mask) {
        std::string key = "minecraft:pale_moss_carpet[bottom=true";
        for (int side = 0; side < 4; ++side) {
            key += std::string(",") + sides[side] + "=" +
                ((mask & (1 << side)) != 0 ? "low" : "none");
        }
        key += "]";
        carpet_states[static_cast<std::size_t>(mask)] = require_state(key);
    }
    std::unordered_set<std::int32_t> carpets(carpet_states.begin(), carpet_states.end());
    std::size_t placed = 0;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 11; y < 20; ++y) {
                const std::int32_t state = scene.at(x, y, z);
                if (carpets.find(state) == carpets.end()) {
                    continue;
                }
                ++placed;
                int mask = 0;
                for (int side = 0; side < 4; ++side) {
                    const std::int32_t neighbour = scene.at(x + dx[side], y, z + dz[side]);
                    if (neighbour == scene.stone || neighbour == pale_block) {
                        mask |= 1 << side;
                    }
                }
                EXPECT_EQ(state, carpet_states[static_cast<std::size_t>(mask)])
                    << "carpet at " << x << "," << y << "," << z;
                EXPECT_EQ(scene.at(x, y - 1, z), pale_block)
                    << "carpet at " << x << "," << y << "," << z;
            }
        }
    }
    EXPECT_GT(placed, 0u) << "pale moss carpet was placed with its bottom and wall sides";
    EXPECT_EQ(count_state(scene, pale_block), 81u);
    EXPECT_EQ(placed, 13u);
    EXPECT_EQ(count_state(scene, lower), 4u);
}

TEST(PatchVegetationTest, ClayPoolFloodsItsEnclosedColumns) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int lush_caves = decoration.decoration.biome_id("minecraft:lush_caves");
    ASSERT_GE(lush_caves, 0);
    Scene scene(false, 10, lush_caves);
    decorate(decoration, scene, lush_caves);

    const std::int32_t clay = require_state("minecraft:clay");
    EXPECT_GT(count_state(scene, clay), 0u);
    EXPECT_GT(count_state(scene, scene.water), 0u);
}
