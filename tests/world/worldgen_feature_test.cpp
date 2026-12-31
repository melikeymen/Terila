#include <gtest/gtest.h>

#include "data/input_store.hpp"
#include "data/registry_loader.hpp"
#include "world/worldgen/feature/ore_decoration.hpp"
#include "world/worldgen/structures/template.hpp"
#include "version/mc_version.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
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
                const std::string release = "input/" + std::string(terila::version::name());
                for (int depth = 0; depth < 8; ++depth) {
                    for (const std::string& suffix : { release, std::string("input") }) {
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
            const std::string release = "input/" + std::string(terila::version::name()) + "/";
            for (const std::string& prefix : { release, "../" + release, "../../" + release,
                     "../../../" + release, "../../../../" + release, std::string("input/"),
                     std::string("../input/"), std::string("../../input/") }) {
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

    // The exact-count snapshots were captured on the 26.4.1 vanilla data.
    // Later releases added the ice cave features and earlier ones lack them,
    // and the feature registry order feeds the decoration stream, so the same
    // seed legitimately decorates differently on other targets.
#define REQUIRE_WORLDGEN_SNAPSHOT()                                  \
    if (!TERILA_MC_IS(26, 4, 1)) {                                   \
        GTEST_SKIP() << "snapshot counts are captured on 26.4.1 data"; \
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
        std::int32_t floor_state = 0;
        bool ceiling = false;
        int surface_y = 10;
        int water_level = -1;
        int roof_y = world_top;

        // water_level floods the air above the surface up to that height, the way an ocean
        // floor sits under the sea; floor_block swaps the terrain material (dirt for the
        // disks that only replace dirt and grass).
        Scene(bool ceiling_scene, int surface, int, int water_top = -1,
            std::int32_t floor_block = 0)
            : blocks(static_cast<std::size_t>(height) * 256, 0), ceiling(ceiling_scene),
              surface_y(surface), water_level(water_top) {
            air = block_id("minecraft:air").value_or(0);
            stone = block_id("minecraft:stone").value_or(1);
            water = block_id("minecraft:water").value_or(2);
            lava = block_id("minecraft:lava").value_or(3);
            floor_state = floor_block != 0 ? floor_block : stone;
            for (std::size_t i = 0; i < blocks.size(); ++i) {
                const int y = min_y + static_cast<int>(i / 256);
                const bool solid = ceiling ? y >= surface_y : y <= surface_y;
                if (solid) {
                    blocks[i] = floor_state;
                }
                else if (!ceiling && y > surface_y && y <= water_level) {
                    blocks[i] = water;
                }
                else {
                    blocks[i] = air;
                }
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

        worldgen::DecorationView view(int biome, int cx = 0, int cz = 0) const {
            worldgen::DecorationView view;
            view.cx = cx;
            view.cz = cz;
            view.min_y = min_y;
            view.world_top = world_top;
            view.sea_level = 63;
            view.blocks = const_cast<std::vector<std::int32_t>*>(&blocks);
            view.air = air;
            view.water = water;
            view.lava = lava;
            view.solid = floor_state;
            view.biome_at = [biome](std::int32_t, int, std::int32_t) { return biome; };
            view.terrain_at = [this](std::int32_t, int y, std::int32_t) {
                if (y < min_y || y >= world_top) {
                    return -1;
                }
                if (y >= roof_y) {
                    return floor_state;
                }
                const bool solid = ceiling ? y >= surface_y : y <= surface_y;
                if (solid) {
                    return floor_state;
                }
                if (!ceiling && y > surface_y && y <= water_level) {
                    return water;
                }
                return air;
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

    std::size_t count_state(const Scene& scene, std::int32_t state);

    // Runs the decoration at the first chunk offset, spiralling out from the origin,
    // where probe shows up in the chunk. Features whose candidate count comes from the
    // fixed-seed noise field roll zero almost everywhere, so the tests that need them
    // scan the neighbourhood instead of pinning one unlucky chunk.
    bool decorate_until(Decoration& decoration, int biome, Scene& scene,
        std::int32_t probe, int& cx, int& cz) {
        for (int radius = 0; radius <= 8; ++radius) {
            for (int dz = -radius; dz <= radius; ++dz) {
                for (int dx = -radius; dx <= radius; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dz)) != radius) {
                        continue;
                    }
                    Scene trial = scene;
                    const worldgen::DecorationView view = trial.view(biome, dx, dz);
                    decoration.decoration.decorate(view, decoration.overlay);
                    if (count_state(trial, probe) > 0) {
                        scene.blocks = std::move(trial.blocks);
                        cx = dx;
                        cz = dz;
                        return true;
                    }
                }
            }
        }
        return false;
    }

    // The highest y a state reaches in the scene, for the ore band checks.
    int highest_y(const Scene& scene, std::initializer_list<std::int32_t> states) {
        int top = Scene::min_y - 1;
        for (std::size_t i = 0; i < scene.blocks.size(); ++i) {
            if (std::find(states.begin(), states.end(), scene.blocks[i]) != states.end()) {
                top = std::max(top, Scene::min_y +
                    static_cast<int>(i / 256));
            }
        }
        return top;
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

    std::size_t count_block(const Scene& scene, std::string_view block) {
        const auto found = registry().block_states.find(std::string(block));
        if (found == registry().block_states.end()) {
            return 0;
        }
        std::unordered_set<std::int32_t> ids;
        for (const auto& variant : found->second) {
            ids.insert(variant.id);
        }
        std::size_t count = 0;
        for (const std::int32_t cell : scene.blocks) {
            if (ids.find(cell) != ids.end()) {
                ++count;
            }
        }
        return count;
    }

    // A scene that should stay untouched apart from the amethyst geode now that the
    // overworld biomes grow one: every changed cell has to be a geode block or air.
    bool changed_only_by_geode(const Scene& scene, const std::vector<std::int32_t>& before) {
        static const std::unordered_set<std::int32_t> allowed = [] {
            std::unordered_set<std::int32_t> out;
            out.insert(block_id("minecraft:air").value_or(0));
            for (const char* block : { "minecraft:smooth_basalt", "minecraft:calcite",
                     "minecraft:amethyst_block", "minecraft:budding_amethyst",
                     "minecraft:small_amethyst_bud", "minecraft:medium_amethyst_bud",
                     "minecraft:large_amethyst_bud", "minecraft:amethyst_cluster" }) {
                const auto found = registry().block_states.find(std::string(block));
                if (found == registry().block_states.end()) {
                    continue;
                }
                for (const auto& variant : found->second) {
                    out.insert(variant.id);
                }
            }
            return out;
        }();
        for (std::size_t i = 0; i < scene.blocks.size(); ++i) {
            if (scene.blocks[i] != before[i] &&
                allowed.find(scene.blocks[i]) == allowed.end()) {
                return false;
            }
        }
        return true;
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
    REQUIRE_WORLDGEN_SNAPSHOT();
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
    EXPECT_EQ(ground, 54u);
    EXPECT_EQ(grass, 27u);
    EXPECT_EQ(carpet, 13u);
    EXPECT_EQ(bushes, 2u);
    EXPECT_EQ(tall, 2u);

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
    REQUIRE_WORLDGEN_SNAPSHOT();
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
    EXPECT_EQ(placed, 14u);
    EXPECT_EQ(count_state(scene, lower), 5u);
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

TEST(OreDecorationTest, StoneCarriesTheOverworldOreVeins) {
    REQUIRE_WORLDGEN_DATA();
    REQUIRE_WORLDGEN_SNAPSHOT();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    // The surface sits at 300 so every overworld ore band, up to the coal and iron veins
    // that climb past the sea, still finds stone to replace.
    Scene scene(false, 300, plains);
    decorate(decoration, scene, plains);

    const std::int32_t coal = require_state("minecraft:coal_ore");
    const std::int32_t iron = require_state("minecraft:iron_ore");
    const std::int32_t diamond = require_state("minecraft:diamond_ore");
    const std::int32_t redstone = require_state("minecraft:redstone_ore");
    const std::int32_t lapis = require_state("minecraft:lapis_ore");
    const std::int32_t copper = require_state("minecraft:copper_ore");
    const std::int32_t gold = require_state("minecraft:gold_ore");
    const std::size_t coal_n = count_state(scene, coal);
    const std::size_t iron_n = count_state(scene, iron);
    const std::size_t diamond_n = count_state(scene, diamond);
    const std::size_t redstone_n = count_state(scene, redstone);
    const std::size_t lapis_n = count_state(scene, lapis);
    const std::size_t copper_n = count_state(scene, copper);
    const std::size_t gold_n = count_state(scene, gold);
    EXPECT_GT(coal_n, 0u);
    EXPECT_GT(iron_n, 0u);
    EXPECT_GT(diamond_n, 0u);
    EXPECT_GT(redstone_n, 0u);
    EXPECT_GT(lapis_n, 0u);
    EXPECT_GT(copper_n, 0u);
    EXPECT_GT(gold_n, 0u);
    // Every ore block replaced stone: nothing was written into the air above the surface.
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 301; y < Scene::world_top; ++y) {
                const std::int32_t state = scene.at(x, y, z);
                EXPECT_NE(state, coal);
                EXPECT_NE(state, iron);
                EXPECT_NE(state, diamond);
                EXPECT_NE(state, redstone);
                EXPECT_NE(state, lapis);
                EXPECT_NE(state, copper);
                EXPECT_NE(state, gold);
            }
        }
    }
    // The exact counts pin the vein walks and the air-exposure discards to the feature
    // stream, the same way the patch counts do.
    EXPECT_EQ(coal_n, 979u);
    EXPECT_EQ(iron_n, 551u);
    EXPECT_EQ(diamond_n, 27u);
    EXPECT_EQ(redstone_n, 35u);
    EXPECT_EQ(lapis_n, 29u);
    EXPECT_EQ(copper_n, 147u);
    EXPECT_EQ(gold_n, 19u);

    // The deep ores never climb out of their bands: diamond tops out near y=16, redstone
    // near 15, lapis near 64 and copper near 112 in the vanilla placement data, and a
    // vein only reaches a few blocks past its origin. These bounds sit far above that so
    // a height_range that stopped working would have to be very wrong to stay hidden.
    const std::int32_t deep_diamond = require_state("minecraft:deepslate_diamond_ore");
    const std::int32_t deep_lapis = require_state("minecraft:deepslate_lapis_ore");
    const std::int32_t deep_copper = require_state("minecraft:deepslate_copper_ore");
    EXPECT_LE(highest_y(scene, { diamond, deep_diamond }), 128) << "diamond band";
    EXPECT_LE(highest_y(scene, { redstone,
        require_state("minecraft:deepslate_redstone_ore") }), 128) << "redstone band";
    EXPECT_LE(highest_y(scene, { lapis, deep_lapis }), 192) << "lapis band";
    EXPECT_LE(highest_y(scene, { copper, deep_copper }), 224) << "copper band";

    Decoration replay = make_decoration(12345);
    Scene again(false, 300, plains);
    decorate(replay, again, plains);
    EXPECT_EQ(again.blocks, scene.blocks);
}

TEST(WaterFeatureTest, KelpColumnsRiseThroughTheWater) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int ocean = decoration.decoration.biome_id("minecraft:ocean");
    ASSERT_GE(ocean, 0);
    // Kelp density comes from a fixed-seed noise field, so chunk (0,0) rolls zero
    // candidates; walk the nearby chunks until one grows kelp.
    const std::int32_t kelp_plant = require_state("minecraft:kelp_plant");
    Scene scene(false, 30, ocean, 63);
    int kelp_cx = 0;
    int kelp_cz = 0;
    ASSERT_TRUE(decorate_until(decoration, ocean, scene, kelp_plant, kelp_cx, kelp_cz))
        << "no chunk within 8 grew kelp";
    std::unordered_set<std::int32_t> kelp_tips;
    for (int age = 20; age <= 23; ++age) {
        kelp_tips.insert(require_state("minecraft:kelp[age=" + std::to_string(age) + "]"));
    }
    const std::size_t plants = count_state(scene, kelp_plant);
    std::size_t tips = 0;
    for (const std::int32_t tip : kelp_tips) {
        tips += count_state(scene, tip);
    }
    EXPECT_GT(plants, 0u);
    EXPECT_GT(tips, 0u);

    // A kelp column starts on the ocean floor and grows up while its cells stay under
    // water; the cell above the column top is always water the placement scan approved.
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            int top = -1;
            for (int y = 31; y <= 63; ++y) {
                const std::int32_t state = scene.at(x, y, z);
                if (state == kelp_plant || kelp_tips.count(state) != 0) {
                    if (top >= 0) {
                        // Contiguous: a gap means the column was trimmed mid-write.
                        EXPECT_EQ(y, top + 1) << "kelp gap at " << x << "," << y << "," << z;
                    }
                    top = y;
                }
            }
            if (top >= 0) {
                EXPECT_EQ(scene.at(x, top + 1, z), scene.water)
                    << "kelp top at " << x << "," << top << "," << z;
            }
        }
    }

    Decoration replay = make_decoration(12345);
    Scene again(false, 30, ocean, 63);
    const worldgen::DecorationView view = again.view(ocean, kelp_cx, kelp_cz);
    replay.decoration.decorate(view, replay.overlay);
    EXPECT_EQ(again.blocks, scene.blocks);
}

TEST(WaterFeatureTest, SeagrassVariantsStayUnderwater) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int ocean = decoration.decoration.biome_id("minecraft:ocean");
    ASSERT_GE(ocean, 0);
    Scene scene(false, 30, ocean, 63);
    decorate(decoration, scene, ocean);

    const std::int32_t short_grass = require_state("minecraft:seagrass");
    const std::int32_t tall_lower = require_state("minecraft:tall_seagrass[half=lower]");
    const std::int32_t tall_upper = require_state("minecraft:tall_seagrass[half=upper]");
    const std::size_t short_n = count_state(scene, short_grass);
    const std::size_t lower_n = count_state(scene, tall_lower);
    const std::size_t upper_n = count_state(scene, tall_upper);
    EXPECT_GT(short_n + lower_n, 0u);
    EXPECT_EQ(lower_n, upper_n) << "every tall seagrass lower half has its upper half";

    // The heightmap puts every seagrass on the ocean floor, one block into the water. The
    // ore pass may have replaced the surface block with gravel or dirt first, so the
    // support check is "solid ground", not one specific block; each upper half sits on
    // its lower half.
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 30; y < 40; ++y) {
                const std::int32_t state = scene.at(x, y, z);
                if (state == short_grass || state == tall_lower) {
                    const std::int32_t below = scene.at(x, y - 1, z);
                    EXPECT_NE(below, scene.air) << "seagrass at " << x << "," << y << "," << z;
                    EXPECT_NE(below, scene.water);
                    EXPECT_NE(below, scene.lava);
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
}

TEST(WaterFeatureTest, DisksPaintTheOceanFloor) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int ocean = decoration.decoration.biome_id("minecraft:ocean");
    ASSERT_GE(ocean, 0);
    // The ocean floor is dirt here: the gravel, sand and clay disks all replace it. The
    // clay disk places one disk per chunk, so a single chunk can miss it; walk a small set
    // of chunks and add up what every one paints.
    const std::int32_t dirt = require_state("minecraft:dirt");
    const std::int32_t clay = require_state("minecraft:clay");
    const std::int32_t gravel = require_state("minecraft:gravel");
    const std::int32_t sand = require_state("minecraft:sand");
    const std::int32_t sandstone = require_state("minecraft:sandstone");
    std::size_t clay_n = 0;
    std::size_t gravel_n = 0;
    std::size_t sand_n = 0;
    for (int radius = 0; radius <= 2 && clay_n == 0; ++radius) {
        for (int dz = -radius; dz <= radius; ++dz) {
            for (int dx = -radius; dx <= radius; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != radius) {
                    continue;
                }
                Scene scene(false, 30, ocean, 63, dirt);
                const worldgen::DecorationView view = scene.view(ocean, dx, dz);
                decoration.decoration.decorate(view, decoration.overlay);
                const std::size_t chunk_clay = count_state(scene, clay);
                clay_n += chunk_clay;
                gravel_n += count_state(scene, gravel);
                sand_n += count_state(scene, sand) + count_state(scene, sandstone);
                // A disk only rewrites cells that matched its target, and the only dirt
                // sits under the water line, so every painted cell stays at or below the
                // floor and water stands above the whole patch.
                for (int x = 0; x < 16; ++x) {
                    for (int z = 0; z < 16; ++z) {
                        for (int y = 31; y <= 34; ++y) {
                            const std::int32_t state = scene.at(x, y, z);
                            EXPECT_NE(state, clay);
                            EXPECT_NE(state, gravel);
                            EXPECT_NE(state, sand);
                            EXPECT_NE(state, sandstone);
                        }
                    }
                }
                if (chunk_clay != 0) {
                    break;
                }
            }
            if (clay_n != 0) {
                break;
            }
        }
    }
    EXPECT_GT(clay_n, 0u);
    EXPECT_GT(gravel_n, 0u);
    EXPECT_GT(sand_n, 0u);
}

TEST(NetherOreTest, NetherrackCarriesTheNetherOreVeins) {
    REQUIRE_WORLDGEN_DATA();
    REQUIRE_WORLDGEN_SNAPSHOT();
    Decoration decoration = make_decoration(12345);
    const int wastes = decoration.decoration.biome_id("minecraft:nether_wastes");
    ASSERT_GE(wastes, 0);
    const std::int32_t netherrack = require_state("minecraft:netherrack");
    Scene scene(false, 300, wastes, -1, netherrack);
    decorate(decoration, scene, wastes);

    const std::int32_t magma = require_state("minecraft:magma_block");
    const std::int32_t gravel = require_state("minecraft:gravel");
    const std::int32_t blackstone = require_state("minecraft:blackstone");
    const std::int32_t gold = require_state("minecraft:nether_gold_ore");
    const std::int32_t quartz = require_state("minecraft:nether_quartz_ore");
    const std::size_t magma_n = count_state(scene, magma);
    const std::size_t gravel_n = count_state(scene, gravel);
    const std::size_t blackstone_n = count_state(scene, blackstone);
    const std::size_t gold_n = count_state(scene, gold);
    const std::size_t quartz_n = count_state(scene, quartz);
    EXPECT_GT(magma_n, 0u);
    EXPECT_GT(gravel_n, 0u);
    EXPECT_GT(blackstone_n, 0u);
    EXPECT_GT(gold_n, 0u);
    EXPECT_GT(quartz_n, 0u);
    // No overworld ore leaked into the nether: every one of them targets the stone tags,
    // which netherrack is not a member of.
    EXPECT_EQ(count_state(scene, require_state("minecraft:coal_ore")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:diamond_ore")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:iron_ore")), 0u);
    EXPECT_EQ(magma_n, 383u);
    EXPECT_EQ(gravel_n, 237u);
    EXPECT_EQ(blackstone_n, 218u);
    EXPECT_EQ(gold_n, 87u);
    EXPECT_EQ(quartz_n, 218u);

    Decoration replay = make_decoration(12345);
    Scene again(false, 300, wastes, -1, netherrack);
    decorate(replay, again, wastes);
    EXPECT_EQ(again.blocks, scene.blocks);
}

TEST(WaterFeatureTest, WarmOceanGrowsWarmKelpAndSeagrass) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int warm = decoration.decoration.biome_id("minecraft:lukewarm_ocean");
    ASSERT_GE(warm, 0);
    Scene scene(false, 30, warm, 63);
    const std::int32_t kelp_plant = require_state("minecraft:kelp_plant");
    int kelp_cx = 0;
    int kelp_cz = 0;
    ASSERT_TRUE(decorate_until(decoration, warm, scene, kelp_plant, kelp_cx, kelp_cz))
        << "no chunk within 8 grew kelp";

    const std::int32_t seagrass = require_state("minecraft:seagrass");
    const std::int32_t tall_lower = require_state("minecraft:tall_seagrass[half=lower]");
    const std::int32_t tall_upper = require_state("minecraft:tall_seagrass[half=upper]");
    EXPECT_GT(count_state(scene, seagrass) +
        count_state(scene, tall_lower), 0u);
    EXPECT_EQ(count_state(scene, tall_lower), count_state(scene, tall_upper));

    Decoration replay = make_decoration(12345);
    Scene again(false, 30, warm, 63);
    const worldgen::DecorationView view = again.view(warm, kelp_cx, kelp_cz);
    replay.decoration.decorate(view, replay.overlay);
    EXPECT_EQ(again.blocks, scene.blocks);
}

TEST(WaterFeatureTest, DeepOceanGrowsMostlyTallSeagrass) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int deep = decoration.decoration.biome_id("minecraft:deep_ocean");
    ASSERT_GE(deep, 0);
    Scene scene(false, 30, deep, 63);
    decorate(decoration, scene, deep);

    const std::int32_t short_grass = require_state("minecraft:seagrass");
    const std::int32_t tall_lower = require_state("minecraft:tall_seagrass[half=lower]");
    const std::int32_t tall_upper = require_state("minecraft:tall_seagrass[half=upper]");
    const std::size_t short_n = count_state(scene, short_grass);
    const std::size_t lower_n = count_state(scene, tall_lower);
    const std::size_t upper_n = count_state(scene, tall_upper);
    EXPECT_GT(lower_n, 0u);
    EXPECT_EQ(lower_n, upper_n);
    // seagrass_tall weights the tall plant 80 to 20, so a full chunk of candidates
    // cannot come out mostly short.
    EXPECT_GT(lower_n, short_n) << "deep water should favour the tall seagrass";
}

TEST(WaterFeatureTest, RiverGrowsItsSeagrassMix) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int river = decoration.decoration.biome_id("minecraft:river");
    ASSERT_GE(river, 0);
    Scene scene(false, 30, river, 63);
    decorate(decoration, scene, river);

    const std::int32_t short_grass = require_state("minecraft:seagrass");
    const std::int32_t tall_lower = require_state("minecraft:tall_seagrass[half=lower]");
    const std::int32_t tall_upper = require_state("minecraft:tall_seagrass[half=upper]");
    EXPECT_GT(count_state(scene, short_grass) + count_state(scene, tall_lower), 0u);
    EXPECT_EQ(count_state(scene, tall_lower), count_state(scene, tall_upper));
}

TEST(WaterFeatureTest, SwampGrowsItsSeagrassMix) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int swamp = decoration.decoration.biome_id("minecraft:swamp");
    ASSERT_GE(swamp, 0);
    Scene scene(false, 30, swamp, 63);
    decorate(decoration, scene, swamp);

    const std::int32_t short_grass = require_state("minecraft:seagrass");
    const std::int32_t tall_lower = require_state("minecraft:tall_seagrass[half=lower]");
    const std::int32_t tall_upper = require_state("minecraft:tall_seagrass[half=upper]");
    EXPECT_GT(count_state(scene, short_grass) + count_state(scene, tall_lower), 0u);
    EXPECT_EQ(count_state(scene, tall_lower), count_state(scene, tall_upper));
}

TEST(OreDecorationTest, DeepslateCarriesTheDeepOreVariants) {
    REQUIRE_WORLDGEN_DATA();
    REQUIRE_WORLDGEN_SNAPSHOT();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    // Below y=0 the terrain is deepslate; the deep ore bands still reach diamond, redstone,
    // lapis, copper, gold and iron there.
    const std::int32_t deepslate = require_state("minecraft:deepslate");
    Scene scene(false, 0, plains, -1, deepslate);
    decorate(decoration, scene, plains);

    const std::array<const char*, 6> deep_names{ {
        "minecraft:deepslate_diamond_ore", "minecraft:deepslate_redstone_ore",
        "minecraft:deepslate_lapis_ore", "minecraft:deepslate_copper_ore",
        "minecraft:deepslate_gold_ore", "minecraft:deepslate_iron_ore",
    } };
    for (const char* name : deep_names) {
        EXPECT_GT(count_state(scene, require_state(name)), 0u) << name;
    }
    // The stone target tag does not include deepslate, so the stone variants never appear
    // in a deepslate column.
    EXPECT_EQ(count_state(scene, require_state("minecraft:diamond_ore")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:redstone_ore")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:gold_ore")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:iron_ore")), 0u);
    // No ore was written into the air above the floor.
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 1; y < Scene::world_top; ++y) {
                EXPECT_EQ(scene.at(x, y, z), scene.air)
                    << "ore above the floor at " << x << "," << y << "," << z;
            }
        }
    }

    Decoration replay = make_decoration(12345);
    Scene again(false, 0, plains, -1, deepslate);
    decorate(replay, again, plains);
    EXPECT_EQ(again.blocks, scene.blocks);
}

TEST(OreDecorationTest, BadlandsAddsTheExtraGoldVeins) {
    REQUIRE_WORLDGEN_DATA();
    Decoration plains_decoration = make_decoration(12345);
    Decoration badlands_decoration = make_decoration(12345);
    const int plains = plains_decoration.decoration.biome_id("minecraft:plains");
    const int badlands = badlands_decoration.decoration.biome_id("minecraft:badlands");
    ASSERT_GE(plains, 0);
    ASSERT_GE(badlands, 0);
    Scene plains_scene(false, 300, plains);
    Scene badlands_scene(false, 300, badlands);
    decorate(plains_decoration, plains_scene, plains);
    decorate(badlands_decoration, badlands_scene, badlands);

    const std::int32_t gold = require_state("minecraft:gold_ore");
    const std::size_t plains_gold = count_state(plains_scene, gold);
    const std::size_t badlands_gold = count_state(badlands_scene, gold);
    EXPECT_GT(plains_gold, 0u);
    // The badlands biome list carries ore_gold_extra on top of the shared gold features.
    EXPECT_GT(badlands_gold, plains_gold);
}

TEST(OreDecorationTest, NetherOresStayInTheNether) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    // The nether band reaches up to y=128, so a stone column ending at y=200 crosses the
    // whole band; the nether features must still stay silent because plains does not list
    // them.
    Scene scene(false, 200, plains);
    decorate(decoration, scene, plains);

    EXPECT_EQ(count_state(scene, require_state("minecraft:nether_gold_ore")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:nether_quartz_ore")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:magma_block")), 0u);
    EXPECT_GT(count_state(scene, require_state("minecraft:iron_ore")), 0u);
}

TEST(WaterFeatureTest, ColdOceanGrowsKelpFromTheFloor) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int cold = decoration.decoration.biome_id("minecraft:cold_ocean");
    ASSERT_GE(cold, 0);
    const std::int32_t kelp_plant = require_state("minecraft:kelp_plant");
    Scene scene(false, 10, cold, 63);
    int kelp_cx = 0;
    int kelp_cz = 0;
    ASSERT_TRUE(decorate_until(decoration, cold, scene, kelp_plant, kelp_cx, kelp_cz))
        << "no chunk within 8 grew kelp";

    std::unordered_set<std::int32_t> tips;
    for (int age = 20; age <= 23; ++age) {
        tips.insert(require_state("minecraft:kelp[age=" + std::to_string(age) + "]"));
    }
    std::size_t tip_count = 0;
    for (const std::int32_t tip : tips) {
        tip_count += count_state(scene, tip);
    }
    EXPECT_GT(count_state(scene, kelp_plant), 0u);
    EXPECT_GT(tip_count, 0u);

    // A cold kelp column starts at the floor and stays contiguous up to its tip; a tip is
    // followed by water, never by more kelp.
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            int top = -1;
            for (int y = 11; y <= 63; ++y) {
                const std::int32_t state = scene.at(x, y, z);
                if (state == kelp_plant || tips.count(state) != 0) {
                    if (top >= 0) {
                        EXPECT_EQ(y, top + 1) << "kelp gap at " << x << "," << y << "," << z;
                    }
                    top = y;
                }
            }
            if (top >= 0) {
                EXPECT_EQ(scene.at(x, top + 1, z), scene.water)
                    << "kelp top at " << x << "," << top << "," << z;
            }
        }
    }
}

TEST(WaterFeatureTest, DryBiomeGrowsNoUnderwaterPlants) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    Scene scene(false, 30, plains, 63);
    decorate(decoration, scene, plains);

    EXPECT_EQ(count_state(scene, require_state("minecraft:kelp_plant")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:kelp")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:seagrass")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:tall_seagrass[half=lower]")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:tall_seagrass[half=upper]")), 0u);
}

TEST(PatchVegetationTest, MossPatchStaysInLushCaves) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    Scene scene(false, 10, plains);
    decorate(decoration, scene, plains);

    EXPECT_EQ(count_state(scene, require_state("minecraft:moss_block")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:moss_carpet")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:pale_moss_block")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:cave_vines_plant")), 0u);
}

TEST(EndDimensionTest, EndBiomesLeaveTheTerrainUntouched) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const std::array<const char*, 5> names{ {
        "minecraft:the_end", "minecraft:end_highlands", "minecraft:end_midlands",
        "minecraft:end_barrens", "minecraft:small_end_islands",
    } };
    for (const char* name : names) {
        const int biome = decoration.decoration.biome_id(name);
        ASSERT_GE(biome, 0) << name;
        // The only end features this pass knows about are none of the ore, disk, patch or
        // water plant kinds, so the decoration must not change a single cell there.
        Scene scene(false, 100, biome);
        const std::vector<std::int32_t> before = scene.blocks;
        decorate(decoration, scene, biome);
        EXPECT_EQ(scene.blocks, before) << name;
    }
}

TEST(TemplateStateTest, DefaultStateMatchesTheBareName) {
    REQUIRE_WORLDGEN_DATA();
    EXPECT_EQ(state_id("minecraft:oak_log"), state_id("minecraft:oak_log[axis=y]"));
    EXPECT_GT(state_id("minecraft:oak_log"), 0);
}

TEST(TemplateStateTest, PropertyOrderDoesNotChangeTheAnswer) {
    REQUIRE_WORLDGEN_DATA();
    const std::int32_t forward = require_state(
        "minecraft:oak_stairs[facing=east,half=bottom,shape=straight,waterlogged=false]");
    const std::int32_t reversed = state_id(
        "minecraft:oak_stairs[waterlogged=false,shape=straight,half=bottom,facing=east]");
    EXPECT_EQ(reversed, forward);
}

TEST(TemplateStateTest, UnknownBlockAnswersZeroAndUnknownPropertyFallsBack) {
    REQUIRE_WORLDGEN_DATA();
    EXPECT_EQ(state_id("minecraft:not_a_real_block"), 0);
    // A property list that matches no variant answers with the block default state.
    EXPECT_EQ(state_id("minecraft:oak_log[axis=sideways]"), state_id("minecraft:oak_log"));
    EXPECT_EQ(state_id("minecraft:stone[bogus=1]"), state_id("minecraft:stone"));
    EXPECT_EQ(state_id("minecraft:oak_log[axis=y,foo=bar]"), state_id("minecraft:oak_log"));
}

TEST(PatchVegetationOrderTest, HandlesEmptyAndSingleCells) {
    std::vector<std::array<int, 3>> empty;
    worldgen::OreDecoration::java_hashset_order(empty);
    EXPECT_TRUE(empty.empty());
    std::vector<std::array<int, 3>> single{ { -7, 40, 19 } };
    worldgen::OreDecoration::java_hashset_order(single);
    ASSERT_EQ(single.size(), 1u);
    EXPECT_EQ(single[0], (std::array<int, 3>{ -7, 40, 19 }));
}

TEST(PatchVegetationOrderTest, KeepsEveryCellOnceForALargeSet) {
    // Forty cells grow the table through more than two resize steps: every cell must
    // survive and none may repeat.
    std::vector<std::array<int, 3>> cells;
    for (int i = 0; i < 40; ++i) {
        cells.push_back({ (i * 13) % 97 - 48, (i * 7) % 41 - 20, (i * 29) % 89 - 44 });
    }
    const std::vector<std::array<int, 3>> original = cells;
    worldgen::OreDecoration::java_hashset_order(cells);
    ASSERT_EQ(cells.size(), original.size());
    EXPECT_NE(cells, original);
    std::vector<std::array<int, 3>> before = original;
    std::vector<std::array<int, 3>> after = cells;
    std::sort(before.begin(), before.end());
    std::sort(after.begin(), after.end());
    EXPECT_EQ(after, before);
}

TEST(OreDecorationTest, NetherrackIgnoresOverworldOres) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    // Every overworld ore targets the stone tags, so a netherrack column keeps every cell.
    const std::int32_t netherrack = require_state("minecraft:netherrack");
    Scene scene(false, 300, plains, -1, netherrack);
    const std::vector<std::int32_t> before = scene.blocks;
    decorate(decoration, scene, plains);
    EXPECT_TRUE(changed_only_by_geode(scene, before));
}

TEST(OreDecorationTest, StoneBlobsReplaceStone) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    Scene scene(false, 300, plains);
    decorate(decoration, scene, plains);

    // The stone ore list carries the dirt, gravel, granite, diorite, andesite and tuff
    // veins next to the metal ores, and all of them target the same stone tag.
    for (const char* name : { "minecraft:dirt", "minecraft:gravel", "minecraft:granite",
             "minecraft:diorite", "minecraft:andesite", "minecraft:tuff" }) {
        const std::int32_t state = require_state(name);
        EXPECT_GT(count_state(scene, state), 0u) << name;
        EXPECT_LE(highest_y(scene, { state }), 300) << name;
    }
}

TEST(OreDecorationTest, LushCavesAddsClayOre) {
    REQUIRE_WORLDGEN_DATA();
    Decoration lush_decoration = make_decoration(12345);
    Decoration plains_decoration = make_decoration(12345);
    const int lush_caves = lush_decoration.decoration.biome_id("minecraft:lush_caves");
    const int plains = plains_decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(lush_caves, 0);
    ASSERT_GE(plains, 0);
    Scene lush_scene(false, 300, lush_caves);
    Scene plains_scene(false, 300, plains);
    decorate(lush_decoration, lush_scene, lush_caves);
    decorate(plains_decoration, plains_scene, plains);

    const std::int32_t clay = require_state("minecraft:clay");
    EXPECT_GT(count_state(lush_scene, clay), 0u);
    EXPECT_EQ(count_state(plains_scene, clay), 0u);
}

TEST(OreDecorationTest, ReusingTheDecorationKeepsTheChunkStable) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    Scene first(false, 300, plains);
    Scene second(false, 300, plains);
    decorate(decoration, first, plains);
    decorate(decoration, second, plains);
    EXPECT_EQ(second.blocks, first.blocks);
}

TEST(OreDecorationTest, DifferentSeedsMoveTheVeins) {
    REQUIRE_WORLDGEN_DATA();
    Decoration first_decoration = make_decoration(12345);
    Decoration second_decoration = make_decoration(54321);
    const int plains = first_decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    Scene first(false, 300, plains);
    Scene second(false, 300, plains);
    decorate(first_decoration, first, plains);
    decorate(second_decoration, second, plains);
    EXPECT_NE(first.blocks, second.blocks);
}

TEST(WaterFeatureTest, DryOceanFloorGrowsNoSeaPlantsOrDisks) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int ocean = decoration.decoration.biome_id("minecraft:ocean");
    ASSERT_GE(ocean, 0);
    // Without water the water filter of the disks and sea plants rejects every candidate.
    const std::int32_t dirt = require_state("minecraft:dirt");
    Scene scene(false, 30, ocean, -1, dirt);
    const std::vector<std::int32_t> before = scene.blocks;
    decorate(decoration, scene, ocean);
    EXPECT_EQ(count_state(scene, require_state("minecraft:kelp_plant")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:kelp")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:seagrass")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:tall_seagrass[half=lower]")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:clay")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:gravel")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:sand")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:sandstone")), 0u);
    EXPECT_TRUE(changed_only_by_geode(scene, before));
}

TEST(WaterFeatureTest, DiskSandProviderPaintsSandstoneUnderAirPockets) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int ocean = decoration.decoration.biome_id("minecraft:ocean");
    ASSERT_GE(ocean, 0);
    const std::int32_t dirt = require_state("minecraft:dirt");
    const std::int32_t sand = require_state("minecraft:sand");
    const std::int32_t sandstone = require_state("minecraft:sandstone");
    // The floor crust stays dirt, but the layer right below it is a cave layer of air, so
    // the sand disk's rule_based provider must pick sandstone for every cell it paints.
    Scene scene(false, 30, ocean, 63, dirt);
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            scene.blocks[scene.offset(x, 29, z)] = scene.air;
        }
    }
    decorate(decoration, scene, ocean);
    EXPECT_GT(count_state(scene, sandstone), 0u);
    EXPECT_EQ(count_state(scene, sand), 0u);
}

TEST(WaterFeatureTest, DisksIgnoreTheWrongFloor) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int ocean = decoration.decoration.biome_id("minecraft:ocean");
    ASSERT_GE(ocean, 0);
    // Every ocean disk targets dirt, grass or clay, so a netherrack floor takes none of
    // them; the stone-tag ore veins skip netherrack as well.
    const std::int32_t netherrack = require_state("minecraft:netherrack");
    Scene scene(false, 30, ocean, 63, netherrack);
    decorate(decoration, scene, ocean);
    EXPECT_EQ(count_state(scene, require_state("minecraft:clay")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:gravel")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:sand")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:sandstone")), 0u);
}

TEST(WaterFeatureTest, ShallowWaterGrowsOnlyShortSeagrass) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int ocean = decoration.decoration.biome_id("minecraft:ocean");
    ASSERT_GE(ocean, 0);
    // One block of water covers the floor: the tall branch's inner filter wants water
    // above the plant, so only the short plant can stand here.
    Scene scene(false, 30, ocean, 31);
    decorate(decoration, scene, ocean);
    const std::int32_t short_grass = require_state("minecraft:seagrass");
    const std::int32_t tall_lower = require_state("minecraft:tall_seagrass[half=lower]");
    const std::int32_t tall_upper = require_state("minecraft:tall_seagrass[half=upper]");
    EXPECT_GT(count_state(scene, short_grass), 0u);
    EXPECT_EQ(count_state(scene, tall_lower), 0u);
    EXPECT_EQ(count_state(scene, tall_upper), 0u);
    EXPECT_EQ(highest_y(scene, { short_grass }), 31);
}

TEST(WaterFeatureTest, OceanKelpColumnsAreRootedOnTheFloor) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int ocean = decoration.decoration.biome_id("minecraft:ocean");
    ASSERT_GE(ocean, 0);
    const std::int32_t kelp_plant = require_state("minecraft:kelp_plant");
    Scene scene(false, 30, ocean, 63);
    int kelp_cx = 0;
    int kelp_cz = 0;
    ASSERT_TRUE(decorate_until(decoration, ocean, scene, kelp_plant, kelp_cx, kelp_cz))
        << "no chunk within 8 grew kelp";

    std::unordered_set<std::int32_t> kelp_states{ kelp_plant };
    for (int age = 20; age <= 23; ++age) {
        kelp_states.insert(require_state("minecraft:kelp[age=" + std::to_string(age) + "]"));
    }
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            int bottom = -1;
            for (int y = 0; y < 64; ++y) {
                if (kelp_states.count(scene.at(x, y, z)) != 0) {
                    bottom = y;
                    break;
                }
            }
            if (bottom < 0) {
                continue;
            }
            // The lowest kelp cell of a column sits on solid ground: not air, not water, not
            // another kelp cell. A disk may have painted the floor gravel or sand first.
            const std::int32_t below = scene.at(x, bottom - 1, z);
            EXPECT_NE(below, scene.air) << "kelp bottom at " << x << "," << bottom << "," << z;
            EXPECT_NE(below, scene.water) << "kelp bottom at " << x << "," << bottom << "," << z;
            EXPECT_NE(below, scene.lava) << "kelp bottom at " << x << "," << bottom << "," << z;
            EXPECT_EQ(kelp_states.count(below), 0u)
                << "kelp bottom at " << x << "," << bottom << "," << z;
        }
    }
}

TEST(PatchVegetationTest, LushCavePatchSkipsBedrockFloor) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int lush_caves = decoration.decoration.biome_id("minecraft:lush_caves");
    ASSERT_GE(lush_caves, 0);
    // Bedrock is in none of the stone, ore or patch replacement tags.
    const std::int32_t bedrock = require_state("minecraft:bedrock");
    Scene scene(false, 10, lush_caves, -1, bedrock);
    const std::vector<std::int32_t> before = scene.blocks;
    decorate(decoration, scene, lush_caves);
    EXPECT_EQ(scene.blocks, before);
}

TEST(PatchVegetationTest, PaleMossPatchSkipsBedrockFloor) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int pale_garden = decoration.decoration.biome_id("minecraft:pale_garden");
    ASSERT_GE(pale_garden, 0);
    const std::int32_t bedrock = require_state("minecraft:bedrock");
    Scene scene(false, 10, pale_garden, -1, bedrock);
    const std::vector<std::int32_t> before = scene.blocks;
    decorate(decoration, scene, pale_garden);
    EXPECT_EQ(scene.blocks, before);
}

TEST(PatchVegetationTest, CaveVinesHangInContiguousChains) {
    REQUIRE_WORLDGEN_DATA();
    REQUIRE_WORLDGEN_SNAPSHOT();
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
    std::size_t body_count = 0;
    std::size_t head_count = 0;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 0; y < 15; ++y) {
                const std::int32_t state = scene.at(x, y, z);
                // Every cell of a vine chain touches the moss ceiling above it through more
                // vine cells: a body or head never starts in mid air.
                if (bodies.count(state) != 0) {
                    ++body_count;
                    const std::int32_t above = scene.at(x, y + 1, z);
                    EXPECT_TRUE(above == moss_block || bodies.count(above) != 0)
                        << "body at " << x << "," << y << "," << z;
                }
                if (heads.count(state) != 0) {
                    ++head_count;
                    const std::int32_t above = scene.at(x, y + 1, z);
                    EXPECT_TRUE(above == moss_block || bodies.count(above) != 0)
                        << "head at " << x << "," << y << "," << z;
                    EXPECT_EQ(scene.at(x, y - 1, z), scene.air)
                        << "head at " << x << "," << y << "," << z;
                }
            }
        }
    }
    // The pinned counts tie the vine heights, the body weights and the head age range to
    // the patch feature stream.
    EXPECT_EQ(body_count, 200u);
    EXPECT_EQ(head_count, 20u);
}

TEST(PatchVegetationTest, ClayPoolWaterIsEnclosedByClay) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int lush_caves = decoration.decoration.biome_id("minecraft:lush_caves");
    ASSERT_GE(lush_caves, 0);
    Scene scene(false, 10, lush_caves);
    decorate(decoration, scene, lush_caves);

    const std::int32_t clay = require_state("minecraft:clay");
    std::size_t water_cells = 0;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 0; y < 20; ++y) {
                if (scene.at(x, y, z) != scene.water) {
                    continue;
                }
                ++water_cells;
                // The pool only floods surface cells whose floor and four sides are sturdy,
                // so every water cell sits directly on clay and touches no air.
                EXPECT_EQ(scene.at(x, y - 1, z), clay) << "water at " << x << "," << y << "," << z;
                EXPECT_NE(scene.at(x + 1, y, z), scene.air) << x << "," << y << "," << z;
                EXPECT_NE(scene.at(x - 1, y, z), scene.air) << x << "," << y << "," << z;
                EXPECT_NE(scene.at(x, y, z + 1), scene.air) << x << "," << y << "," << z;
                EXPECT_NE(scene.at(x, y, z - 1), scene.air) << x << "," << y << "," << z;
            }
        }
    }
    EXPECT_GT(water_cells, 0u);
}
TEST(TemplatePathTest, StripsTheMinecraftNamespace) {
    EXPECT_EQ(worldgen::template_path("minecraft:oak_tree"),
        "structures/templates/minecraft/oak_tree.json");
    EXPECT_EQ(worldgen::template_path("oak_tree"),
        "structures/templates/minecraft/oak_tree.json");
    EXPECT_EQ(worldgen::template_path("minecraft:foo/bar"),
        "structures/templates/minecraft/foo/bar.json");
}

TEST(TemplateStateTest, UnknownNamespaceOrEmptyTextAnswersZero) {
    REQUIRE_WORLDGEN_DATA();
    EXPECT_EQ(state_id(""), 0);
    EXPECT_EQ(state_id("oak_log"), 0) << "the registry keys carry the namespace";
    EXPECT_EQ(state_id("minecraft:not_a_real_block[facing=north]"), 0);
}

TEST(TemplateStateTest, IncompletePropertyListFallsBackToTheDefault) {
    REQUIRE_WORLDGEN_DATA();
    // An unclosed or empty bracket list has no pairs, and a partial list misses the
    // properties of every variant; both fall back to the block default state.
    EXPECT_EQ(state_id("minecraft:oak_log["), state_id("minecraft:oak_log"));
    EXPECT_EQ(state_id("minecraft:oak_log[]"), state_id("minecraft:oak_log"));
    EXPECT_EQ(state_id("minecraft:oak_stairs[facing=east]"), state_id("minecraft:oak_stairs"));
}

TEST(OreDecorationTest, UnknownBiomeAnswersMinusOne) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    EXPECT_EQ(decoration.decoration.biome_id("minecraft:not_a_biome"), -1);
    EXPECT_GE(decoration.decoration.biome_id("minecraft:plains"), 0);
}

TEST(OreDecorationTest, UnloadedDecorationLeavesTheChunkAlone) {
    worldgen::OreDecoration decoration;
    EXPECT_FALSE(decoration.loaded());
    const std::int32_t stone = block_id("minecraft:stone").value_or(1);
    Scene scene(false, 300, 0, -1, stone);
    const std::vector<std::int32_t> before = scene.blocks;
    worldgen::OreDecoration::Overlay overlay;
    const worldgen::DecorationView view = scene.view(0);
    decoration.decorate(view, overlay);
    EXPECT_EQ(scene.blocks, before);
    EXPECT_TRUE(overlay.empty());
}

TEST(OreDecorationTest, NullChunkIsIgnored) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    worldgen::OreDecoration::Overlay overlay;
    worldgen::DecorationView view;
    decoration.decoration.decorate(view, overlay);
    EXPECT_TRUE(overlay.empty());
}

TEST(OreDecorationTest, SameSeedAndChunkReplayTheSameBlocks) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    Scene first(false, 300, plains);
    Scene second(false, 300, plains);
    const worldgen::DecorationView first_view = first.view(plains, 3, -2);
    const worldgen::DecorationView second_view = second.view(plains, 3, -2);
    decoration.decoration.decorate(first_view, decoration.overlay);
    decoration.decoration.decorate(second_view, decoration.overlay);
    EXPECT_EQ(second.blocks, first.blocks);
}

TEST(OreDecorationTest, ChunkPositionChangesTheVeins) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    Scene origin(false, 300, plains);
    Scene offset(false, 300, plains);
    const worldgen::DecorationView origin_view = origin.view(plains, 0, 0);
    const worldgen::DecorationView offset_view = offset.view(plains, 3, -2);
    decoration.decoration.decorate(origin_view, decoration.overlay);
    decoration.decoration.decorate(offset_view, decoration.overlay);
    EXPECT_NE(offset.blocks, origin.blocks);
}

TEST(OreDecorationTest, MeadowAddsEmeraldOre) {
    REQUIRE_WORLDGEN_DATA();
    Decoration meadow_decoration = make_decoration(12345);
    Decoration plains_decoration = make_decoration(12345);
    const int meadow = meadow_decoration.decoration.biome_id("minecraft:meadow");
    const int plains = plains_decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(meadow, 0);
    ASSERT_GE(plains, 0);
    Scene meadow_scene(false, 300, meadow);
    Scene plains_scene(false, 300, plains);
    decorate(meadow_decoration, meadow_scene, meadow);
    decorate(plains_decoration, plains_scene, plains);

    const std::int32_t emerald = require_state("minecraft:emerald_ore");
    EXPECT_GT(count_state(meadow_scene, emerald), 0u);
    EXPECT_EQ(count_state(plains_scene, emerald), 0u);
    // Emerald veins are size 3, so the mountain biome carries only a few blocks.
    EXPECT_LE(highest_y(meadow_scene, { emerald }), 300);
}

TEST(OreDecorationTest, MeadowDeepslateCarriesDeepslateEmeralds) {
    REQUIRE_WORLDGEN_DATA();
    Decoration meadow_decoration = make_decoration(12345);
    Decoration plains_decoration = make_decoration(12345);
    const int meadow = meadow_decoration.decoration.biome_id("minecraft:meadow");
    const int plains = plains_decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(meadow, 0);
    ASSERT_GE(plains, 0);
    // The emerald height range is a trapezoid centred high in the world, so a deepslate
    // column has to reach up into the mountain band to meet the veins.
    const std::int32_t deepslate = require_state("minecraft:deepslate");
    Scene meadow_scene(false, 300, meadow, -1, deepslate);
    Scene plains_scene(false, 300, plains, -1, deepslate);
    decorate(meadow_decoration, meadow_scene, meadow);
    decorate(plains_decoration, plains_scene, plains);

    const std::int32_t deep_emerald = require_state("minecraft:deepslate_emerald_ore");
    EXPECT_GT(count_state(meadow_scene, deep_emerald), 0u);
    EXPECT_EQ(count_state(plains_scene, deep_emerald), 0u);
}

TEST(NetherOreTest, SoulSandValleyAddsSoulSandVeins) {
    REQUIRE_WORLDGEN_DATA();
    Decoration valley_decoration = make_decoration(12345);
    Decoration wastes_decoration = make_decoration(12345);
    const int valley = valley_decoration.decoration.biome_id("minecraft:soul_sand_valley");
    const int wastes = wastes_decoration.decoration.biome_id("minecraft:nether_wastes");
    ASSERT_GE(valley, 0);
    ASSERT_GE(wastes, 0);
    const std::int32_t netherrack = require_state("minecraft:netherrack");
    Scene valley_scene(false, 300, valley, -1, netherrack);
    Scene wastes_scene(false, 300, wastes, -1, netherrack);
    decorate(valley_decoration, valley_scene, valley);
    decorate(wastes_decoration, wastes_scene, wastes);

    const std::int32_t soul_sand = require_state("minecraft:soul_sand");
    const std::int32_t quartz = require_state("minecraft:nether_quartz_ore");
    EXPECT_GT(count_state(valley_scene, soul_sand), 0u);
    EXPECT_EQ(count_state(wastes_scene, soul_sand), 0u);
    EXPECT_GT(count_state(valley_scene, quartz), 0u);
    EXPECT_GT(count_state(wastes_scene, quartz), 0u);
}

TEST(WaterFeatureTest, IceSpikesFreezesTheGroundWithPackedIce) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int ice_spikes = decoration.decoration.biome_id("minecraft:ice_spikes");
    ASSERT_GE(ice_spikes, 0);
    const std::int32_t snow_block = require_state("minecraft:snow_block");
    const std::int32_t packed_ice = require_state("minecraft:packed_ice");
    Scene scene(false, 30, ice_spikes, -1, snow_block);
    decorate(decoration, scene, ice_spikes);
    EXPECT_GT(count_state(scene, packed_ice), 0u);
    // The ice patch has half height 1 and sits on the snow surface, while the spikes
    // rise well above it.
    int surface_ice = 0;
    int spire_ice = 0;
    for (int y = scene.min_y; y < scene.world_top; ++y) {
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                if (scene.blocks[scene.offset(x, y, z)] != packed_ice) {
                    continue;
                }
                if (y <= 30) {
                    ++surface_ice;
                }
                else {
                    ++spire_ice;
                }
            }
        }
    }
    EXPECT_GT(surface_ice, 0);
    EXPECT_GT(spire_ice, 0);
    // The other ice-spike disks target dirt and grass, so they leave the snow alone.
    EXPECT_EQ(count_state(scene, require_state("minecraft:gravel")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:sand")), 0u);
}

TEST(WaterFeatureTest, IcePatchSkipsABiomeWithoutIt) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    const std::int32_t snow_block = require_state("minecraft:snow_block");
    const std::int32_t packed_ice = require_state("minecraft:packed_ice");
    Scene scene(false, 30, plains, -1, snow_block);
    const std::vector<std::int32_t> before = scene.blocks;
    decorate(decoration, scene, plains);
    EXPECT_EQ(count_state(scene, packed_ice), 0u);
    EXPECT_TRUE(changed_only_by_geode(scene, before));
}

TEST(WaterFeatureTest, IcePatchLeavesDirtAlone) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int ice_spikes = decoration.decoration.biome_id("minecraft:ice_spikes");
    ASSERT_GE(ice_spikes, 0);
    // The ice patch filter requires the placement block to be snow; on dirt the disk
    // never runs, even though the other ice-spike disks still paint the dirt floor.
    const std::int32_t dirt = require_state("minecraft:dirt");
    const std::int32_t snow = require_state("minecraft:snow[layers=1]");
    Scene scene(false, 30, ice_spikes, -1, dirt);
    std::vector<std::int32_t> expected = scene.blocks;
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            expected[scene.offset(x, 31, z)] = snow;
        }
    }
    decorate(decoration, scene, ice_spikes);
    EXPECT_EQ(count_state(scene, require_state("minecraft:packed_ice")), 0u);
    // The ocean disks also want water above the floor, so the dirt stays and only the
    // freeze layer leaves its snow on top.
    EXPECT_TRUE(changed_only_by_geode(scene, expected));
}

TEST(WaterFeatureTest, MangroveGrassDiskMakesGrassOnDryMud) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int mangrove = decoration.decoration.biome_id("minecraft:mangrove_swamp");
    ASSERT_GE(mangrove, 0);
    const std::int32_t mud = require_state("minecraft:mud");
    const std::int32_t grass = require_state("minecraft:grass_block");
    const std::int32_t dirt = require_state("minecraft:dirt");
    Scene scene(false, 30, mangrove, -1, mud);
    decorate(decoration, scene, mangrove);
    // With air above the disc the rule provider picks grass; the cells below the top
    // still have solid ground above them, so those fall back to dirt.
    EXPECT_GT(count_state(scene, grass), 0u);
    EXPECT_GT(count_state(scene, dirt), 0u);
    EXPECT_LE(highest_y(scene, { grass }), 30);
}

TEST(WaterFeatureTest, MangroveGrassDiskFallsBackToDirtUnderWater) {
    REQUIRE_WORLDGEN_DATA();
    REQUIRE_WORLDGEN_SNAPSHOT();
    Decoration decoration = make_decoration(12345);
    const int mangrove = decoration.decoration.biome_id("minecraft:mangrove_swamp");
    ASSERT_GE(mangrove, 0);
    const std::int32_t mud = require_state("minecraft:mud");
    const std::int32_t grass = require_state("minecraft:grass_block");
    const std::int32_t dirt = require_state("minecraft:dirt");
    Scene scene(false, 30, mangrove, 63, mud);
    decorate(decoration, scene, mangrove);
    // The rule provider asks for air above the cell; water above sends every cell to
    // the dirt fallback.
    EXPECT_EQ(count_state(scene, grass), 0u);
    EXPECT_GT(count_state(scene, dirt), 0u);
}

TEST(WaterFeatureTest, MudFloorOutsideMangroveIsUntouched) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    // The plains disks target dirt and grass, and the ore veins target stone tags; mud
    // is in none of them and the grass disk only exists in the mangrove swamp.
    const std::int32_t mud = require_state("minecraft:mud");
    Scene scene(false, 30, plains, 63, mud);
    const std::vector<std::int32_t> before = scene.blocks;
    decorate(decoration, scene, plains);
    EXPECT_TRUE(changed_only_by_geode(scene, before));
}

TEST(WaterFeatureTest, WarmOceanGrowsSeagrassButNoKelp) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int warm = decoration.decoration.biome_id("minecraft:warm_ocean");
    ASSERT_GE(warm, 0);
    const std::int32_t kelp_plant = require_state("minecraft:kelp_plant");
    std::unordered_set<std::int32_t> kelp_states{ kelp_plant };
    for (int age = 20; age <= 23; ++age) {
        kelp_states.insert(require_state("minecraft:kelp[age=" + std::to_string(age) + "]"));
    }
    const std::int32_t short_grass = require_state("minecraft:seagrass");
    const std::int32_t tall_lower = require_state("minecraft:tall_seagrass[half=lower]");
    const std::int32_t tall_upper = require_state("minecraft:tall_seagrass[half=upper]");
    std::size_t kelp = 0;
    std::size_t seagrass = 0;
    for (int dz = -2; dz <= 2; ++dz) {
        for (int dx = -2; dx <= 2; ++dx) {
            Scene scene(false, 30, warm, 63);
            const worldgen::DecorationView view = scene.view(warm, dx, dz);
            decoration.decoration.decorate(view, decoration.overlay);
            for (const std::int32_t state : kelp_states) {
                kelp += count_state(scene, state);
            }
            seagrass += count_state(scene, short_grass) + count_state(scene, tall_lower);
            EXPECT_EQ(count_state(scene, tall_lower), count_state(scene, tall_upper));
        }
    }
    // Warm water has no kelp feature in the 26.4 biome list, only seagrass.
    EXPECT_EQ(kelp, 0u);
    EXPECT_GT(seagrass, 0u);
}

TEST(WaterFeatureTest, FrozenOceanGrowsNoSeaPlants) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int frozen = decoration.decoration.biome_id("minecraft:frozen_ocean");
    ASSERT_GE(frozen, 0);
    const std::int32_t dirt = require_state("minecraft:dirt");
    const std::int32_t kelp_plant = require_state("minecraft:kelp_plant");
    const std::int32_t short_grass = require_state("minecraft:seagrass");
    const std::int32_t tall_lower = require_state("minecraft:tall_seagrass[half=lower]");
    std::size_t floor_paint = 0;
    for (int dz = -2; dz <= 2; ++dz) {
        for (int dx = -2; dx <= 2; ++dx) {
            Scene scene(false, 30, frozen, 63, dirt);
            const worldgen::DecorationView view = scene.view(frozen, dx, dz);
            decoration.decoration.decorate(view, decoration.overlay);
            EXPECT_EQ(count_state(scene, kelp_plant), 0u);
            EXPECT_EQ(count_state(scene, short_grass), 0u);
            EXPECT_EQ(count_state(scene, tall_lower), 0u);
            floor_paint += count_state(scene, require_state("minecraft:gravel")) +
                count_state(scene, require_state("minecraft:sand")) +
                count_state(scene, require_state("minecraft:sandstone"));
        }
    }
    // The frozen ocean still runs the sand and gravel disks.
    EXPECT_GT(floor_paint, 0u);
}

TEST(WaterFeatureTest, DeepColdOceanGrowsColdKelpAndSeagrass) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int deep_cold = decoration.decoration.biome_id("minecraft:deep_cold_ocean");
    ASSERT_GE(deep_cold, 0);
    const std::int32_t kelp_plant = require_state("minecraft:kelp_plant");
    Scene scene(false, 30, deep_cold, 63);
    int kelp_cx = 0;
    int kelp_cz = 0;
    ASSERT_TRUE(decorate_until(decoration, deep_cold, scene, kelp_plant, kelp_cx, kelp_cz))
        << "no chunk within 8 grew kelp";
    const std::int32_t tall_lower = require_state("minecraft:tall_seagrass[half=lower]");
    const std::int32_t tall_upper = require_state("minecraft:tall_seagrass[half=upper]");
    EXPECT_GT(count_state(scene, kelp_plant), 0u);
    EXPECT_GT(count_state(scene, tall_lower), 0u);
    EXPECT_EQ(count_state(scene, tall_lower), count_state(scene, tall_upper));
}

TEST(WaterFeatureTest, DeepLukewarmOceanGrowsWarmKelp) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int deep_warm = decoration.decoration.biome_id("minecraft:deep_lukewarm_ocean");
    ASSERT_GE(deep_warm, 0);
    const std::int32_t kelp_plant = require_state("minecraft:kelp_plant");
    Scene scene(false, 30, deep_warm, 63);
    int kelp_cx = 0;
    int kelp_cz = 0;
    ASSERT_TRUE(decorate_until(decoration, deep_warm, scene, kelp_plant, kelp_cx, kelp_cz))
        << "no chunk within 8 grew kelp";
    std::unordered_set<std::int32_t> tips;
    for (int age = 20; age <= 23; ++age) {
        tips.insert(require_state("minecraft:kelp[age=" + std::to_string(age) + "]"));
    }
    std::size_t tip_count = 0;
    for (const std::int32_t tip : tips) {
        tip_count += count_state(scene, tip);
    }
    EXPECT_GT(count_state(scene, kelp_plant), 0u);
    EXPECT_GT(tip_count, 0u);
}

TEST(WaterFeatureTest, ShallowOceanGrowsNoKelp) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int ocean = decoration.decoration.biome_id("minecraft:ocean");
    ASSERT_GE(ocean, 0);
    // One block of water covers the floor; the kelp placement filter wants water both
    // at the start cell and one cell above it.
    const std::int32_t kelp_plant = require_state("minecraft:kelp_plant");
    Scene shallow(false, 30, ocean, 31);
    int kelp_cx = 0;
    int kelp_cz = 0;
    EXPECT_FALSE(decorate_until(decoration, ocean, shallow, kelp_plant, kelp_cx, kelp_cz))
        << "kelp grew in one block of water";
    Scene scene(false, 30, ocean, 31);
    decorate(decoration, scene, ocean);
    EXPECT_EQ(count_state(scene, kelp_plant), 0u);
    EXPECT_GT(count_state(scene, require_state("minecraft:seagrass")), 0u);
}

TEST(PatchVegetationTest, LushFloorGrowsNoCaveVines) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int lush_caves = decoration.decoration.biome_id("minecraft:lush_caves");
    ASSERT_GE(lush_caves, 0);
    Scene scene(false, 10, lush_caves);
    decorate(decoration, scene, lush_caves);

    const std::int32_t moss_block = require_state("minecraft:moss_block");
    EXPECT_GT(count_state(scene, moss_block), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:cave_vines_plant")), 0u);
    for (int age = 23; age <= 25; ++age) {
        for (const char* berries : { "true", "false" }) {
            const std::string key = std::string("minecraft:cave_vines[age=") +
                std::to_string(age) + ",berries=" + berries + "]";
            EXPECT_EQ(count_state(scene, require_state(key)), 0u);
        }
    }
    // The floor moss patch has depth 1: every moss block sits on the floor top.
    for (std::size_t i = 0; i < scene.blocks.size(); ++i) {
        if (scene.blocks[i] == moss_block) {
            EXPECT_EQ(Scene::min_y + static_cast<int>(i / 256), 10);
        }
    }
}

TEST(PatchVegetationTest, LushCeilingGrowsNoFloorPlants) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int lush_caves = decoration.decoration.biome_id("minecraft:lush_caves");
    ASSERT_GE(lush_caves, 0);
    Scene scene(true, 15, lush_caves);
    decorate(decoration, scene, lush_caves);

    EXPECT_GT(count_state(scene, require_state("minecraft:moss_block")), 0u);
    std::size_t bodies = count_state(scene, require_state("minecraft:cave_vines_plant"));
    bodies += count_state(scene, require_state("minecraft:cave_vines_plant[berries=true]"));
    bodies += count_state(scene, require_state("minecraft:cave_vines_plant[berries=false]"));
    EXPECT_GT(bodies, 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:short_grass")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:moss_carpet")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:azalea")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:flowering_azalea")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:tall_grass[half=lower]")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:tall_grass[half=upper]")), 0u);
}

TEST(PatchVegetationTest, PaleGardenLeavesLushPlantsOut) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int pale_garden = decoration.decoration.biome_id("minecraft:pale_garden");
    ASSERT_GE(pale_garden, 0);
    Scene scene(false, 10, pale_garden);
    decorate(decoration, scene, pale_garden);

    EXPECT_GT(count_state(scene, require_state("minecraft:pale_moss_block")), 0u);
    // The pale list carries short grass, tall grass and the pale carpet; the lush moss
    // block, the cave vines and the azaleas stay out of the pale garden.
    EXPECT_GT(count_state(scene, require_state("minecraft:short_grass")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:moss_block")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:cave_vines_plant")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:azalea")), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:flowering_azalea")), 0u);
}

TEST(PatchVegetationTest, LushCavesClayPatchSpreadsBelowTheFloor) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int lush_caves = decoration.decoration.biome_id("minecraft:lush_caves");
    ASSERT_GE(lush_caves, 0);
    Scene scene(false, 10, lush_caves);
    decorate(decoration, scene, lush_caves);

    const std::int32_t clay = require_state("minecraft:clay");
    std::size_t below = 0;
    std::size_t above = 0;
    for (std::size_t i = 0; i < scene.blocks.size(); ++i) {
        if (scene.blocks[i] != clay) {
            continue;
        }
        const int y = Scene::min_y + static_cast<int>(i / 256);
        if (y < 10) {
            ++below;
        }
        else if (y > 10) {
            ++above;
        }
    }
    // The clay patch has depth 3 plus the extra bottom chance, so it reaches under the
    // floor; the pool water only floods the surface cell, never above it.
    EXPECT_GT(below, 0u);
    EXPECT_EQ(above, 0u);
    EXPECT_GT(count_state(scene, scene.water), 0u);
}
TEST(TemplateRotatorTest, TurnsStairsFacingAndKeepsTheCorner) {
    REQUIRE_WORLDGEN_DATA();
    const auto rotate = worldgen::template_rotator(registry());
    const auto stairs = [](const char* facing, const char* shape) {
        return require_state(std::string("minecraft:oak_stairs[facing=") + facing +
            ",half=bottom,shape=" + shape + ",waterlogged=false]");
    };
    const std::int32_t north = stairs("north", "straight");
    const std::int32_t east = stairs("east", "straight");
    const std::int32_t south = stairs("south", "straight");
    const std::int32_t west = stairs("west", "straight");
    EXPECT_EQ(rotate(north, 1), east);
    EXPECT_EQ(rotate(north, 2), south);
    EXPECT_EQ(rotate(north, 3), west);
    EXPECT_EQ(rotate(east, 3), north);
    EXPECT_EQ(rotate(stairs("north", "inner_left"), 1), stairs("east", "inner_left"));
}

TEST(TemplateRotatorTest, TurnsSignRotationInQuarterSteps) {
    REQUIRE_WORLDGEN_DATA();
    const auto rotate = worldgen::template_rotator(registry());
    const auto sign = [](int rotation) {
        return require_state("minecraft:oak_sign[rotation=" + std::to_string(rotation) +
            ",waterlogged=false]");
    };
    // A sign stores sixteenths of a turn, so a quarter turn adds four.
    EXPECT_EQ(rotate(sign(0), 1), sign(4));
    EXPECT_EQ(rotate(sign(4), 2), sign(12));
    EXPECT_EQ(rotate(sign(12), 1), sign(0));
    EXPECT_EQ(rotate(sign(14), 1), sign(2));
}

TEST(TemplateRotatorTest, TurnsBothFacesOfAJigsawOrientation) {
    REQUIRE_WORLDGEN_DATA();
    const auto rotate = worldgen::template_rotator(registry());
    const auto orientation = [](const char* value) {
        return require_state(std::string("minecraft:jigsaw[orientation=") + value + "]");
    };
    // north_up has the turning half first; up_north has it second and keeps its vertical
    // front face.
    EXPECT_EQ(rotate(orientation("north_up"), 1), orientation("east_up"));
    EXPECT_EQ(rotate(orientation("north_up"), 2), orientation("south_up"));
    EXPECT_EQ(rotate(orientation("up_north"), 1), orientation("up_east"));
    EXPECT_EQ(rotate(orientation("up_east"), 2), orientation("up_west"));
    EXPECT_EQ(rotate(orientation("down_west"), 1), orientation("down_north"));
}

TEST(TemplateRotatorTest, KeepsZeroAndUnknownStates) {
    REQUIRE_WORLDGEN_DATA();
    const auto rotate = worldgen::template_rotator(registry());
    const std::int32_t stone = require_state("minecraft:stone");
    EXPECT_EQ(rotate(stone, 0), stone);
    EXPECT_EQ(rotate(stone, 1), stone);
    EXPECT_EQ(rotate(0, 1), 0);
    EXPECT_EQ(rotate(-1, 2), -1);
    const std::int32_t axis_x = require_state("minecraft:oak_log[axis=x]");
    const std::int32_t axis_z = require_state("minecraft:oak_log[axis=z]");
    const std::int32_t axis_y = require_state("minecraft:oak_log[axis=y]");
    EXPECT_EQ(rotate(axis_x, 1), axis_z);
    EXPECT_EQ(rotate(axis_z, 1), axis_x);
    EXPECT_EQ(rotate(axis_y, 1), axis_y);
    EXPECT_EQ(rotate(axis_x, 2), axis_x);
}

TEST(OreDecorationTest, OreBandsStayBelowTheirUpperLimits) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    Scene scene(false, 300, plains);
    decorate(decoration, scene, plains);

    // Diamond and redstone end at y=16 and y=15, lapis at y=64 and gold at y=32; a vein
    // reaches a little past its origin, so these bounds leave room for the vein body.
    const std::int32_t diamond = require_state("minecraft:diamond_ore");
    const std::int32_t deep_diamond = require_state("minecraft:deepslate_diamond_ore");
    const std::int32_t redstone = require_state("minecraft:redstone_ore");
    const std::int32_t deep_redstone = require_state("minecraft:deepslate_redstone_ore");
    const std::int32_t lapis = require_state("minecraft:lapis_ore");
    const std::int32_t deep_lapis = require_state("minecraft:deepslate_lapis_ore");
    const std::int32_t gold = require_state("minecraft:gold_ore");
    EXPECT_LE(highest_y(scene, { diamond, deep_diamond }), 32) << "diamond band";
    EXPECT_LE(highest_y(scene, { redstone, deep_redstone }), 32) << "redstone band";
    EXPECT_LE(highest_y(scene, { lapis, deep_lapis }), 80) << "lapis band";
    EXPECT_LE(highest_y(scene, { gold }), 48) << "gold band";
}

TEST(OreDecorationTest, OverlayCoversEveryChangedCell) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    Scene scene(false, 300, plains);
    const std::vector<std::int32_t> before = scene.blocks;
    decorate(decoration, scene, plains);

    ASSERT_GT(decoration.overlay.size(), 0u);
    std::size_t changed = 0;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = Scene::min_y; y < Scene::world_top; ++y) {
                const std::uint64_t key =
                    (static_cast<std::uint64_t>(x & 15) << 24) |
                    ((static_cast<std::uint64_t>(y + 1024) & 0x3FFull) << 12) |
                    static_cast<std::uint64_t>(z & 15);
                const auto hit = decoration.overlay.find(key);
                if (hit != decoration.overlay.end()) {
                    EXPECT_EQ(hit->second, scene.at(x, y, z))
                        << "overlay at " << x << "," << y << "," << z;
                }
                if (scene.at(x, y, z) != before[scene.offset(x, y, z)]) {
                    ++changed;
                    EXPECT_NE(hit, decoration.overlay.end())
                        << "changed cell missing from the overlay at " << x << "," << y
                        << "," << z;
                }
            }
        }
    }
    EXPECT_GT(changed, 0u);
    EXPECT_GE(decoration.overlay.size(), changed);
}

TEST(OreDecorationTest, DeepslateCarriesTheBaseStoneBlobs) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    // The dirt, gravel, tuff and stone blobs target base_stone_overworld, which includes
    // deepslate; the metal ores have their own deepslate targets.
    const std::int32_t deepslate = require_state("minecraft:deepslate");
    Scene scene(false, 100, plains, -1, deepslate);
    decorate(decoration, scene, plains);

    for (const char* name : { "minecraft:dirt", "minecraft:gravel", "minecraft:tuff",
             "minecraft:granite", "minecraft:diorite", "minecraft:andesite" }) {
        EXPECT_GT(count_state(scene, require_state(name)), 0u) << name;
    }
}

TEST(OreDecorationTest, DripstoneCavesAddLargeCopperVeins) {
    REQUIRE_WORLDGEN_DATA();
    Decoration dripstone_decoration = make_decoration(12345);
    Decoration plains_decoration = make_decoration(12345);
    const int dripstone = dripstone_decoration.decoration.biome_id("minecraft:dripstone_caves");
    const int plains = plains_decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(dripstone, 0);
    ASSERT_GE(plains, 0);
    Scene dripstone_scene(false, 300, dripstone);
    Scene plains_scene(false, 300, plains);
    decorate(dripstone_decoration, dripstone_scene, dripstone);
    decorate(plains_decoration, plains_scene, plains);

    const std::int32_t copper = require_state("minecraft:copper_ore");
    EXPECT_GT(count_state(dripstone_scene, copper), 0u);
    // The dripstone caves list swaps the normal copper veins for the large ones.
    EXPECT_GT(count_state(dripstone_scene, copper), count_state(plains_scene, copper));
}

TEST(WaterFeatureTest, LukewarmOceanGrowsSeagrassAndKelp) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int lukewarm = decoration.decoration.biome_id("minecraft:lukewarm_ocean");
    ASSERT_GE(lukewarm, 0);
    const std::int32_t kelp_plant = require_state("minecraft:kelp_plant");
    Scene scene(false, 30, lukewarm, 63);
    int kelp_cx = 0;
    int kelp_cz = 0;
    ASSERT_TRUE(decorate_until(decoration, lukewarm, scene, kelp_plant, kelp_cx, kelp_cz))
        << "no chunk within 8 grew kelp";
    std::size_t tips = 0;
    for (int age = 20; age <= 23; ++age) {
        tips += count_state(scene, require_state(
            "minecraft:kelp[age=" + std::to_string(age) + "]"));
    }
    EXPECT_GT(count_state(scene, kelp_plant), 0u);
    EXPECT_GT(tips, 0u);
    const std::int32_t short_grass = require_state("minecraft:seagrass");
    const std::int32_t tall_lower = require_state("minecraft:tall_seagrass[half=lower]");
    const std::int32_t tall_upper = require_state("minecraft:tall_seagrass[half=upper]");
    EXPECT_GT(count_state(scene, short_grass) + count_state(scene, tall_lower), 0u);
    EXPECT_EQ(count_state(scene, tall_lower), count_state(scene, tall_upper));
}

TEST(WaterFeatureTest, DeepOceanGrowsKelp) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int deep = decoration.decoration.biome_id("minecraft:deep_ocean");
    ASSERT_GE(deep, 0);
    const std::int32_t kelp_plant = require_state("minecraft:kelp_plant");
    Scene scene(false, 30, deep, 63);
    int kelp_cx = 0;
    int kelp_cz = 0;
    ASSERT_TRUE(decorate_until(decoration, deep, scene, kelp_plant, kelp_cx, kelp_cz))
        << "no chunk within 8 grew kelp";
    std::size_t tips = 0;
    for (int age = 20; age <= 23; ++age) {
        tips += count_state(scene, require_state(
            "minecraft:kelp[age=" + std::to_string(age) + "]"));
    }
    EXPECT_GT(count_state(scene, kelp_plant), 0u);
    EXPECT_GT(tips, 0u);
}

TEST(WaterFeatureTest, GravelDiskPaintsColdOceanFloor) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int cold = decoration.decoration.biome_id("minecraft:cold_ocean");
    ASSERT_GE(cold, 0);
    // A dirt floor is outside the ore tags, so every gravel cell comes from the disk.
    const std::int32_t dirt = require_state("minecraft:dirt");
    Scene scene(false, 30, cold, 63, dirt);
    decorate(decoration, scene, cold);

    const std::int32_t gravel = require_state("minecraft:gravel");
    EXPECT_GT(count_state(scene, gravel), 0u);
    for (std::size_t i = 0; i < scene.blocks.size(); ++i) {
        if (scene.blocks[i] == gravel) {
            EXPECT_LE(Scene::min_y + static_cast<int>(i / 256), 30);
        }
    }
    Decoration replay = make_decoration(12345);
    Scene again(false, 30, cold, 63, dirt);
    decorate(replay, again, cold);
    EXPECT_EQ(again.blocks, scene.blocks);
}

TEST(WaterFeatureTest, ClayDiskNeedsWaterOverIt) {
    REQUIRE_WORLDGEN_DATA();
    Decoration dry_decoration = make_decoration(12345);
    Decoration wet_decoration = make_decoration(12345);
    const int cold = dry_decoration.decoration.biome_id("minecraft:cold_ocean");
    ASSERT_GE(cold, 0);
    ASSERT_GE(wet_decoration.decoration.biome_id("minecraft:cold_ocean"), 0);
    const std::int32_t dirt = require_state("minecraft:dirt");
    const std::int32_t clay = require_state("minecraft:clay");
    // The clay disk is placed once per chunk and can miss a chunk, so scan a small set of
    // chunks for it.
    std::size_t wet_clay = 0;
    std::size_t dry_clay = 0;
    for (int dz = -2; dz <= 2; ++dz) {
        for (int dx = -2; dx <= 2; ++dx) {
            Scene wet(false, 30, cold, 63, dirt);
            const worldgen::DecorationView wet_view = wet.view(cold, dx, dz);
            wet_decoration.decoration.decorate(wet_view, wet_decoration.overlay);
            wet_clay += count_state(wet, clay);
            Scene dry(false, 30, cold, -1, dirt);
            const worldgen::DecorationView dry_view = dry.view(cold, dx, dz);
            dry_decoration.decoration.decorate(dry_view, dry_decoration.overlay);
            dry_clay += count_state(dry, clay);
        }
    }
    EXPECT_GT(wet_clay, 0u);
    EXPECT_EQ(dry_clay, 0u);
}

TEST(WaterFeatureTest, IcePatchSkipsGroundUnderWater) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int ice_spikes = decoration.decoration.biome_id("minecraft:ice_spikes");
    ASSERT_GE(ice_spikes, 0);
    // The motion-blocking heightmap sees the water surface, so the offset reads water and
    // the snow_block filter rejects it.
    const std::int32_t snow_block = require_state("minecraft:snow_block");
    Scene scene(false, 10, ice_spikes, 20, snow_block);
    decorate(decoration, scene, ice_spikes);
    EXPECT_EQ(count_state(scene, require_state("minecraft:packed_ice")), 0u);
}

TEST(WaterFeatureTest, IcePatchLeavesStoneFloorAlone) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int ice_spikes = decoration.decoration.biome_id("minecraft:ice_spikes");
    ASSERT_GE(ice_spikes, 0);
    Scene scene(false, 10, ice_spikes);
    decorate(decoration, scene, ice_spikes);
    EXPECT_EQ(count_state(scene, require_state("minecraft:packed_ice")), 0u);
}

TEST(WaterFeatureTest, MangroveGrassDiskLeavesGrassFloorAlone) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int mangrove = decoration.decoration.biome_id("minecraft:mangrove_swamp");
    ASSERT_GE(mangrove, 0);
    // disk_grass targets dirt and mud only; a dry grass floor is outside every other
    // water feature of the biome as well.
    const std::int32_t grass = require_state("minecraft:grass_block[snowy=false]");
    Scene scene(false, 10, mangrove, -1, grass);
    const std::vector<std::int32_t> before = scene.blocks;
    decorate(decoration, scene, mangrove);
    EXPECT_TRUE(changed_only_by_geode(scene, before));
}

TEST(PatchVegetationTest, LushCavesLeaveObsidianFloorAlone) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int lush_caves = decoration.decoration.biome_id("minecraft:lush_caves");
    ASSERT_GE(lush_caves, 0);
    // Obsidian is in neither the ore tags nor the patch replacement tags.
    const std::int32_t obsidian = require_state("minecraft:obsidian");
    Scene scene(false, 10, lush_caves, -1, obsidian);
    const std::vector<std::int32_t> before = scene.blocks;
    decorate(decoration, scene, lush_caves);
    EXPECT_TRUE(changed_only_by_geode(scene, before));
}

TEST(PatchVegetationTest, CaveVinesCarryBothBerryStates) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int lush_caves = decoration.decoration.biome_id("minecraft:lush_caves");
    ASSERT_GE(lush_caves, 0);
    Scene scene(true, 15, lush_caves);
    decorate(decoration, scene, lush_caves);

    const std::size_t with_berries =
        count_state(scene, require_state("minecraft:cave_vines_plant[berries=true]"));
    const std::size_t without_berries =
        count_state(scene, require_state("minecraft:cave_vines_plant[berries=false]"));
    EXPECT_GT(with_berries, 0u);
    EXPECT_GT(without_berries, 0u);
}

TEST(NetherFeatureTest, BasaltDeltasGrowBlobsAndAncientDebris) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int basalt_deltas = decoration.decoration.biome_id("minecraft:basalt_deltas");
    ASSERT_GE(basalt_deltas, 0);
    const std::int32_t netherrack = require_state("minecraft:netherrack");
    Scene scene(false, 100, basalt_deltas, -1, netherrack);
    decorate(decoration, scene, basalt_deltas);

    EXPECT_GT(count_state(scene, require_state("minecraft:basalt")), 0u);
    EXPECT_GT(count_state(scene, require_state("minecraft:blackstone")), 0u);
    EXPECT_GT(count_state(scene, require_state("minecraft:ancient_debris")), 0u);
    // The blobs only replace netherrack; no replacement lands in the air above the floor.
    std::size_t high_debris = 0;
    for (std::size_t i = 0; i < scene.blocks.size(); ++i) {
        if (scene.blocks[i] == require_state("minecraft:ancient_debris") &&
            Scene::min_y + static_cast<int>(i / 256) > 100) {
            ++high_debris;
        }
    }
    EXPECT_EQ(high_debris, 0u);
}

TEST(NetherFeatureTest, GlowstoneSpreadsUnderTheNetherRoof) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int soul = decoration.decoration.biome_id("minecraft:soul_sand_valley");
    ASSERT_GE(soul, 0);
    const std::int32_t netherrack = require_state("minecraft:netherrack");
    const std::int32_t glowstone = require_state("minecraft:glowstone");
    Scene scene(true, 10, soul, -1, netherrack);
    int cx = 0;
    int cz = 0;
    ASSERT_TRUE(decorate_until(decoration, soul, scene, glowstone, cx, cz))
        << "no chunk within 8 grew glowstone";
    EXPECT_GT(count_state(scene, glowstone), 0u);
}

TEST(OverworldFeatureTest, WaterSpringFillsRockPockets) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    const std::int32_t air = block_id("minecraft:air").value_or(0);
    const std::int32_t stone = require_state("minecraft:stone");
    const std::int32_t water = require_state("minecraft:water");
    Scene scene(false, 10, plains);
    // A rock field with small one-block pockets: every pocket has four rock faces and
    // exactly one open neighbour, the layout the spring feature asks for.
    for (int y = Scene::min_y; y < 196; ++y) {
        const int mod_y = ((y % 3) + 3) % 3;
        for (int z = 0; z < 16; ++z) {
            const int mod_z = ((z % 3) + 3) % 3;
            for (int x = 0; x < 16; ++x) {
                const int mod_x = ((x % 3) + 3) % 3;
                const bool pocket = mod_y == 1 && mod_z == 0 &&
                    (mod_x == 0 || mod_x == 1);
                scene.blocks[scene.offset(x, y, z)] = pocket ? air : stone;
            }
        }
    }
    int cx = 0;
    int cz = 0;
    ASSERT_TRUE(decorate_until(decoration, plains, scene, water, cx, cz))
        << "no chunk within 8 placed a spring";
    EXPECT_GT(count_state(scene, water), 0u);
}

TEST(OverworldFeatureTest, MonsterRoomBuildsWallsAndSpawnerInACave) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int jungle = decoration.decoration.biome_id("minecraft:jungle");
    ASSERT_GE(jungle, 0);
    const std::int32_t air = block_id("minecraft:air").value_or(0);
    const std::int32_t stone = require_state("minecraft:stone");
    const std::int32_t spawner = require_state("minecraft:spawner");
    Scene scene(false, 300, jungle);
    // A rock field with thin two-high tunnels along x every few levels and columns; a
    // room anchor whose box crosses a tunnel sees one opening per crossed wall, which is
    // the one to five holes the room feature requires.
    for (int y = Scene::min_y; y < Scene::world_top; ++y) {
        const int mod_y = ((y % 6) + 6) % 6;
        for (int z = 0; z < 16; ++z) {
            const int mod_z = ((z % 8) + 8) % 8;
            for (int x = 0; x < 16; ++x) {
                const bool tunnel = (mod_y == 4 || mod_y == 5) && mod_z == 2;
                scene.blocks[scene.offset(x, y, z)] = tunnel ? air : stone;
            }
        }
    }
    decorate(decoration, scene, jungle);
    EXPECT_GT(count_state(scene, spawner), 0u);
    EXPECT_GT(count_state(scene, require_state("minecraft:cobblestone")), 0u);
    EXPECT_GT(count_state(scene, require_state("minecraft:mossy_cobblestone")), 0u);
}

TEST(OverworldFeatureTest, UnderwaterMagmaHidesMagmaUnderTheFloor) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int deep = decoration.decoration.biome_id("minecraft:deep_ocean");
    ASSERT_GE(deep, 0);
    const std::int32_t stone = require_state("minecraft:stone");
    const std::int32_t water = require_state("minecraft:water");
    const std::int32_t magma = require_state("minecraft:magma_block");
    // A stone roof above a pond of water above a stone floor: the ocean floor heightmap
    // sees the roof, so the anchors land in the water and the scan walks down to the floor.
    Scene scene(false, 15, deep, 19);
    scene.roof_y = 20;
    for (int y = 20; y < Scene::world_top; ++y) {
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                scene.blocks[scene.offset(x, y, z)] = stone;
            }
        }
    }
    int cx = 0;
    int cz = 0;
    ASSERT_TRUE(decorate_until(decoration, deep, scene, magma, cx, cz))
        << "no chunk within 8 placed underwater magma";
    EXPECT_GT(count_state(scene, magma), 0u);
    for (std::size_t i = 0; i < scene.blocks.size(); ++i) {
        if (scene.blocks[i] == magma) {
            const int y = Scene::min_y + static_cast<int>(i / 256);
            EXPECT_LE(y, 15);
        }
    }
    (void)water;
}

TEST(OverworldFeatureTest, JungleHangsVinesUnderTheCeiling) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int jungle = decoration.decoration.biome_id("minecraft:jungle");
    ASSERT_GE(jungle, 0);
    const std::int32_t vine_up = require_state(
        "minecraft:vine[east=false,north=false,south=false,up=true,west=false]");
    Scene scene(true, 70, jungle);
    int cx = 0;
    int cz = 0;
    ASSERT_TRUE(decorate_until(decoration, jungle, scene, vine_up, cx, cz))
        << "no chunk within 8 grew a vine";
    EXPECT_GT(count_state(scene, vine_up), 0u);
}

TEST(OverworldFeatureTest, ForestRockRestsOnTaigaGround) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int taiga = decoration.decoration.biome_id("minecraft:old_growth_pine_taiga");
    ASSERT_GE(taiga, 0);
    const std::int32_t stone = require_state("minecraft:stone");
    const std::int32_t mossy = require_state("minecraft:mossy_cobblestone");
    Scene scene(false, 10, taiga, -1, stone);
    decorate(decoration, scene, taiga);
    EXPECT_GT(count_state(scene, mossy), 0u);
    EXPECT_LE(highest_y(scene, { mossy }), 16);
}

TEST(OverworldFeatureTest, BlueIceGrowsAroundPackedIceInFrozenOcean) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int frozen = decoration.decoration.biome_id("minecraft:frozen_ocean");
    ASSERT_GE(frozen, 0);
    const std::int32_t packed = require_state("minecraft:packed_ice");
    const std::int32_t blue = require_state("minecraft:blue_ice");
    Scene scene(false, 10, frozen, 63);
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            scene.blocks[scene.offset(x, 62, z)] = packed;
        }
    }
    int cx = 0;
    int cz = 0;
    ASSERT_TRUE(decorate_until(decoration, frozen, scene, blue, cx, cz))
        << "no chunk within 8 grew blue ice";
    EXPECT_GT(count_state(scene, blue), 0u);
}

TEST(OverworldFeatureTest, LavaLakeCarvesUndergroundPocket) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int plains = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(plains, 0);
    const std::int32_t lava = require_state("minecraft:lava");
    const std::int32_t cave_air = require_state("minecraft:cave_air");
    Scene scene(false, 100, plains);
    int cx = 0;
    int cz = 0;
    ASSERT_TRUE(decorate_until(decoration, plains, scene, lava, cx, cz))
        << "no chunk within 8 placed a lava lake";
    EXPECT_GT(count_state(scene, lava), 0u);
    EXPECT_GT(count_state(scene, cave_air), 0u);
}

TEST(OverworldFeatureTest, PointedDripstoneGrowsFromCaveFloor) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:dripstone_caves");
    ASSERT_GE(biome, 0);
    const std::int32_t stone = require_state("minecraft:stone");
    const std::int32_t tip_up = require_state(
        "minecraft:pointed_dripstone[thickness=tip,vertical_direction=up,waterlogged=false]");
    Scene scene(false, 10, biome, -1, stone);
    int cx = 0;
    int cz = 0;
    ASSERT_TRUE(decorate_until(decoration, biome, scene, tip_up, cx, cz))
        << "no chunk within 8 grew a pointed dripstone";
    EXPECT_GT(count_state(scene, tip_up), 0u);
    EXPECT_GT(count_block(scene, "minecraft:dripstone_block"), 0u);
}

TEST(OverworldFeatureTest, IceCaveOreSequencePlacesCoalOre) {
    REQUIRE_WORLDGEN_DATA();
    REQUIRE_WORLDGEN_SNAPSHOT();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:ice_caves");
    ASSERT_GE(biome, 0);
    const std::int32_t stone = require_state("minecraft:stone");
    const std::int32_t coal_ore = require_state("minecraft:coal_ore");
    Scene scene(false, 200, biome, -1, stone);
    int cx = 0;
    int cz = 0;
    ASSERT_TRUE(decorate_until(decoration, biome, scene, coal_ore, cx, cz))
        << "no chunk within 8 placed ice cave coal ore";
    EXPECT_GT(count_state(scene, coal_ore), 0u);
}

TEST(OverworldFeatureTest, SulfurPoolSequenceCarvesWaterAndPlacesPotentSulfur) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:sulfur_caves");
    ASSERT_GE(biome, 0);
    const std::int32_t sulfur = require_state("minecraft:sulfur");
    const std::int32_t potent = require_state(
        "minecraft:potent_sulfur[potent_sulfur_state=wet]");
    Scene scene(false, 10, biome, -1, sulfur);
    int cx = 0;
    int cz = 0;
    ASSERT_TRUE(decorate_until(decoration, biome, scene, potent, cx, cz))
        << "no chunk within 8 grew a sulfur pool";
    EXPECT_GT(count_state(scene, potent), 0u);
    EXPECT_GT(count_block(scene, "minecraft:water"), 0u);
}

TEST(OverworldFeatureTest, DesertFossilPlacesBoneBlocks) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:desert");
    ASSERT_GE(biome, 0);
    const std::int32_t stone = require_state("minecraft:stone");
    const std::int32_t bone = require_state("minecraft:bone_block[axis=y]");
    Scene scene(false, 63, biome, -1, stone);
    int cx = 0;
    int cz = 0;
    ASSERT_TRUE(decorate_until(decoration, biome, scene, bone, cx, cz))
        << "no chunk within 8 placed a fossil";
    EXPECT_GT(count_block(scene, "minecraft:bone_block"), 0u);
}

TEST(OverworldFeatureTest, IcicleClusterGrowsFromPackedIceCeiling) {
    REQUIRE_WORLDGEN_DATA();
    REQUIRE_WORLDGEN_SNAPSHOT();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:ice_caves");
    ASSERT_GE(biome, 0);
    const std::int32_t packed = require_state("minecraft:packed_ice");
    Scene scene(true, 70, biome);
    for (int y = 70; y < Scene::world_top; ++y) {
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                scene.blocks[scene.offset(x, y, z)] = packed;
            }
        }
    }
    bool found = false;
    for (int radius = 0; radius <= 3 && !found; ++radius) {
        for (int dz = -radius; dz <= radius && !found; ++dz) {
            for (int dx = -radius; dx <= radius && !found; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != radius) {
                    continue;
                }
                Scene trial = scene;
                const worldgen::DecorationView view = trial.view(biome, dx, dz);
                decoration.decoration.decorate(view, decoration.overlay);
                if (count_block(trial, "minecraft:icicle") > 0) {
                    scene.blocks = std::move(trial.blocks);
                    found = true;
                }
            }
        }
    }
    ASSERT_TRUE(found) << "no chunk within 3 grew an icicle cluster";
    EXPECT_GT(count_block(scene, "minecraft:icicle"), 0u);
}

TEST(OverworldFeatureTest, LargeDripstoneFillsCaveWithDripstone) {
    REQUIRE_WORLDGEN_DATA();
    REQUIRE_WORLDGEN_SNAPSHOT();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:dripstone_caves");
    ASSERT_GE(biome, 0);
    const std::int32_t stone = require_state("minecraft:stone");
    const std::int32_t dripstone = require_state("minecraft:dripstone_block");
    Scene scene(false, 10, biome, -1, stone);
    for (int y = 40; y <= 79; ++y) {
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                scene.blocks[scene.offset(x, y, z)] = stone;
            }
        }
    }
    const auto cavity_has_dripstone = [&](const Scene& trial) {
        for (int y = 11; y <= 39; ++y) {
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    if (trial.blocks[trial.offset(x, y, z)] == dripstone) {
                        return true;
                    }
                }
            }
        }
        return false;
    };
    bool found = false;
    for (int radius = 0; radius <= 3 && !found; ++radius) {
        for (int dz = -radius; dz <= radius && !found; ++dz) {
            for (int dx = -radius; dx <= radius && !found; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != radius) {
                    continue;
                }
                Scene trial = scene;
                const worldgen::DecorationView view = trial.view(biome, dx, dz);
                decoration.decoration.decorate(view, decoration.overlay);
                if (cavity_has_dripstone(trial)) {
                    scene.blocks = std::move(trial.blocks);
                    found = true;
                }
            }
        }
    }
    ASSERT_TRUE(found) << "no chunk within 3 grew a large dripstone";
}

TEST(WaterFeatureTest, IcebergRisesAboveTheSeaSurface) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int frozen_ocean = decoration.decoration.biome_id("minecraft:frozen_ocean");
    ASSERT_GE(frozen_ocean, 0);
    const std::int32_t packed_ice = require_state("minecraft:packed_ice");
    const std::int32_t stone = require_state("minecraft:stone");
    Scene scene(false, 10, frozen_ocean, 63, stone);
    const auto has_iceberg = [&](const Scene& trial) {
        for (int y = 64; y < trial.world_top; ++y) {
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    if (trial.blocks[trial.offset(x, y, z)] == packed_ice) {
                        return true;
                    }
                }
            }
        }
        return false;
    };
    bool found = false;
    for (int radius = 0; radius <= 3 && !found; ++radius) {
        for (int dz = -radius; dz <= radius && !found; ++dz) {
            for (int dx = -radius; dx <= radius && !found; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != radius) {
                    continue;
                }
                Scene trial = scene;
                const worldgen::DecorationView view = trial.view(frozen_ocean, dx, dz);
                decoration.decoration.decorate(view, decoration.overlay);
                if (has_iceberg(trial)) {
                    scene.blocks = std::move(trial.blocks);
                    found = true;
                }
            }
        }
    }
    ASSERT_TRUE(found) << "no chunk within 3 grew an iceberg";
}

TEST(OverworldFeatureTest, CrevasseCutsBrittleIceIntoStone) {
    REQUIRE_WORLDGEN_DATA();
    REQUIRE_WORLDGEN_SNAPSHOT();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:ice_caves");
    ASSERT_GE(biome, 0);
    const std::int32_t stone = require_state("minecraft:stone");
    const std::int32_t brittle_ice = require_state("minecraft:brittle_ice");
    const std::int32_t water = require_state("minecraft:water[level=0]");
    Scene scene(false, 10, biome, -1, stone);
    const auto has_crevasse = [&](const Scene& trial) {
        bool top_ice = false;
        bool filled = false;
        for (int y = trial.min_y; y < trial.world_top; ++y) {
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    const std::int32_t state = trial.blocks[trial.offset(x, y, z)];
                    if (state == brittle_ice) {
                        top_ice = true;
                    }
                    else if (state == water) {
                        filled = true;
                    }
                }
            }
        }
        return top_ice && filled;
    };
    bool found = false;
    for (int radius = 0; radius <= 3 && !found; ++radius) {
        for (int dz = -radius; dz <= radius && !found; ++dz) {
            for (int dx = -radius; dx <= radius && !found; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != radius) {
                    continue;
                }
                Scene trial = scene;
                const worldgen::DecorationView view = trial.view(biome, dx, dz);
                decoration.decoration.decorate(view, decoration.overlay);
                if (has_crevasse(trial)) {
                    scene.blocks = std::move(trial.blocks);
                    found = true;
                }
            }
        }
    }
    ASSERT_TRUE(found) << "no chunk within 3 cut a crevasse";
}

TEST(OverworldFeatureTest, FreezeTopLayerSnowsColdGroundAndMarksItSnowy) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:snowy_plains");
    ASSERT_GE(biome, 0);
    const std::int32_t grass = require_state("minecraft:grass_block[snowy=false]");
    const std::int32_t snowy_grass = require_state("minecraft:grass_block[snowy=true]");
    const std::int32_t snow = require_state("minecraft:snow[layers=1]");
    Scene scene(false, 10, biome, -1, grass);
    decorate(decoration, scene, biome);
    EXPECT_GT(count_state(scene, snow), 0u);
    EXPECT_GT(count_state(scene, snowy_grass), 0u);
    bool grass_snowy = false;
    for (int z = 0; z < 16 && !grass_snowy; ++z) {
        for (int x = 0; x < 16 && !grass_snowy; ++x) {
            if (scene.at(x, 11, z) == snow && scene.at(x, 10, z) == snowy_grass) {
                grass_snowy = true;
            }
        }
    }
    EXPECT_TRUE(grass_snowy);
}

TEST(OverworldFeatureTest, FreezeTopLayerPutsIceOnExposedWater) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:frozen_river");
    ASSERT_GE(biome, 0);
    const std::int32_t stone = require_state("minecraft:stone");
    const std::int32_t ice = require_state("minecraft:ice");
    Scene scene(false, 10, biome, 11, stone);
    decorate(decoration, scene, biome);
    EXPECT_GT(count_state(scene, ice), 0u);
    bool iced = false;
    for (int z = 0; z < 16 && !iced; ++z) {
        for (int x = 0; x < 16 && !iced; ++x) {
            if (scene.at(x, 11, z) == ice && scene.at(x, 12, z) == scene.air) {
                iced = true;
            }
        }
    }
    EXPECT_TRUE(iced);
}

TEST(OverworldFeatureTest, DeltaFillsClosedPocketsWithLavaAndMagmaRim) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:basalt_deltas");
    ASSERT_GE(biome, 0);
    const std::int32_t stone = require_state("minecraft:stone");
    const std::int32_t lava = require_state("minecraft:lava");
    const std::int32_t magma = require_state("minecraft:magma_block");
    Scene scene(false, 10, biome, -1, stone);
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const bool hole = (z % 2 == 0) && (x % 2 == 0);
            scene.blocks[scene.offset(x, 11, z)] = hole ? scene.air : stone;
        }
    }
    int cx = 0;
    int cz = 0;
    ASSERT_TRUE(decorate_until(decoration, biome, scene, lava, cx, cz));
    EXPECT_GT(count_state(scene, lava), 0u);
    EXPECT_GT(count_state(scene, magma), 0u);
    bool at_ground = true;
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const std::int32_t here = scene.at(x, 11, z);
            if ((here == lava || here == magma) && scene.at(x, 12, z) != scene.air) {
                at_ground = false;
            }
        }
    }
    EXPECT_TRUE(at_ground);
}

TEST(NetherFeatureTest, HugeFungusGrowsStemHatAndWeepingVines) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:crimson_forest");
    ASSERT_GE(biome, 0);
    const std::int32_t nylium = require_state("minecraft:crimson_nylium");
    const std::int32_t stem = require_state("minecraft:crimson_stem");
    const std::int32_t wart = require_state("minecraft:nether_wart_block");
    const std::int32_t shroomlight = require_state("minecraft:shroomlight");
    const std::int32_t vine_plant = require_state("minecraft:weeping_vines_plant");
    Scene scene(false, 10, biome, -1, nylium);
    int cx = 0;
    int cz = 0;
    ASSERT_TRUE(decorate_until(decoration, biome, scene, vine_plant, cx, cz))
        << "no chunk within 8 hung weeping vines";
    EXPECT_GT(count_state(scene, stem), 0u);
    EXPECT_GT(count_state(scene, wart), 0u);
    EXPECT_GT(count_state(scene, shroomlight), 0u);
    std::size_t vines = count_state(scene, vine_plant);
    for (int age = 23; age <= 25; ++age) {
        vines += count_state(scene,
            require_state("minecraft:weeping_vines[age=" + std::to_string(age) + "]"));
    }
    EXPECT_GT(vines, 0u);
    bool anchored = false;
    for (int z = 0; z < 16 && !anchored; ++z) {
        for (int x = 0; x < 16 && !anchored; ++x) {
            if (scene.at(x, 11, z) == stem && scene.at(x, 10, z) == nylium) {
                anchored = true;
            }
        }
    }
    EXPECT_TRUE(anchored);
}

TEST(NetherFeatureTest, CrimsonForestGrowsWeepingVineOverlay) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:crimson_forest");
    ASSERT_GE(biome, 0);
    const std::int32_t netherrack = require_state("minecraft:netherrack");
    const std::int32_t wart = require_state("minecraft:nether_wart_block");
    const std::int32_t vine_plant = require_state("minecraft:weeping_vines_plant");
    const std::int32_t stem = require_state("minecraft:crimson_stem");
    Scene base(true, 10, biome, -1, netherrack);
    bool grew = false;
    bool anchored = false;
    for (int radius = 0; radius <= 8 && !(grew && anchored); ++radius) {
        for (int dz = -radius; dz <= radius && !(grew && anchored); ++dz) {
            for (int dx = -radius; dx <= radius && !(grew && anchored); ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != radius) {
                    continue;
                }
                Scene trial = base;
                const worldgen::DecorationView view = trial.view(biome, dx, dz);
                decoration.decoration.decorate(view, decoration.overlay);
                if (count_state(trial, stem) != 0 || count_state(trial, vine_plant) == 0) {
                    continue;
                }
                grew = true;
                for (int z = 0; z < 16 && !anchored; ++z) {
                    for (int x = 0; x < 16 && !anchored; ++x) {
                        for (int y = Scene::min_y; y < 10 && !anchored; ++y) {
                            const std::int32_t above = trial.at(x, y + 1, z);
                            if (trial.at(x, y, z) == vine_plant &&
                                (above == wart || above == netherrack)) {
                                anchored = true;
                            }
                        }
                    }
                }
            }
        }
    }
    EXPECT_TRUE(grew) << "no chunk without stems grew weeping vines";
    EXPECT_TRUE(anchored) << "no weeping vine hung below rock or a wart block";
}

TEST(NetherFeatureTest, WarpedFungusGrowsWithoutWeepingVines) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:warped_forest");
    ASSERT_GE(biome, 0);
    const std::int32_t nylium = require_state("minecraft:warped_nylium");
    const std::int32_t stem = require_state("minecraft:warped_stem");
    const std::int32_t wart = require_state("minecraft:warped_wart_block");
    Scene scene(false, 10, biome, -1, nylium);
    int cx = 0;
    int cz = 0;
    ASSERT_TRUE(decorate_until(decoration, biome, scene, stem, cx, cz))
        << "no chunk within 8 grew a warped stem";
    EXPECT_GT(count_state(scene, stem), 0u);
    EXPECT_GT(count_state(scene, wart), 0u);
    EXPECT_EQ(count_state(scene, require_state("minecraft:weeping_vines_plant")), 0u);
}

TEST(OverworldFeatureTest, GeodeGrowsShellLayersAndCavity) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:plains");
    ASSERT_GE(biome, 0);
    const std::int32_t smooth_basalt = require_state("minecraft:smooth_basalt");
    const std::int32_t calcite = require_state("minecraft:calcite");
    const std::int32_t amethyst = require_state("minecraft:amethyst_block");
    const std::int32_t budding = require_state("minecraft:budding_amethyst");
    Scene scene(false, 10, biome);
    bool found = false;
    for (int radius = 0; radius <= 6 && !found; ++radius) {
        for (int dz = -radius; dz <= radius && !found; ++dz) {
            for (int dx = -radius; dx <= radius && !found; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != radius) {
                    continue;
                }
                Scene trial = scene;
                const worldgen::DecorationView view = trial.view(biome, dx, dz);
                decoration.decoration.decorate(view, decoration.overlay);
                if (count_state(trial, smooth_basalt) == 0 ||
                    count_state(trial, calcite) == 0 ||
                    count_state(trial, amethyst) == 0 ||
                    count_state(trial, budding) == 0) {
                    continue;
                }
                for (int y = Scene::min_y; y < 10 && !found; ++y) {
                    for (int z = 0; z < 16 && !found; ++z) {
                        for (int x = 0; x < 16 && !found; ++x) {
                            if (trial.at(x, y, z) == trial.air) {
                                found = true;
                            }
                        }
                    }
                }
                if (found) {
                    scene.blocks = std::move(trial.blocks);
                }
            }
        }
    }
    ASSERT_TRUE(found) << "no chunk within 6 held a complete geode";
    EXPECT_GT(count_state(scene, smooth_basalt), 0u);
    EXPECT_GT(count_state(scene, calcite), 0u);
    EXPECT_GT(count_state(scene, amethyst), 0u);
    EXPECT_GT(count_state(scene, budding), 0u);
}

TEST(OverworldFeatureTest, MushroomIslandGrowsHugeMushrooms) {
    REQUIRE_WORLDGEN_DATA();
    Decoration decoration = make_decoration(12345);
    const int biome = decoration.decoration.biome_id("minecraft:mushroom_fields");
    ASSERT_GE(biome, 0);
    const std::int32_t mycelium = require_state("minecraft:mycelium");
    const std::int32_t stem = require_state(
        "minecraft:mushroom_stem[down=false,east=true,north=true,south=true,up=false,west=true]");
    Scene base(false, 10, biome, -1, mycelium);
    bool red = false;
    bool brown = false;
    bool anchored = false;
    for (int radius = 0; radius <= 8 && !(red && brown); ++radius) {
        for (int dz = -radius; dz <= radius && !(red && brown); ++dz) {
            for (int dx = -radius; dx <= radius && !(red && brown); ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != radius) {
                    continue;
                }
                Scene trial = base;
                const worldgen::DecorationView view = trial.view(biome, dx, dz);
                decoration.decoration.decorate(view, decoration.overlay);
                if (count_state(trial, stem) == 0) {
                    continue;
                }
                red = red || count_block(trial, "minecraft:red_mushroom_block") > 0;
                brown = brown || count_block(trial, "minecraft:brown_mushroom_block") > 0;
                for (int z = 0; z < 16 && !anchored; ++z) {
                    for (int x = 0; x < 16 && !anchored; ++x) {
                        if (trial.at(x, 11, z) == stem && trial.at(x, 10, z) == mycelium) {
                            anchored = true;
                        }
                    }
                }
            }
        }
    }
    EXPECT_TRUE(red) << "no chunk within 8 grew a red giant";
    EXPECT_TRUE(brown) << "no chunk within 8 grew a brown giant";
    EXPECT_TRUE(anchored) << "no giant stem stood on the mycelium floor";
}
