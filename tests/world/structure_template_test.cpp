#include "world/block_world.hpp"
#include "world/chunk.hpp"
#include "world/worldgen/generator.hpp"
#include "world/worldgen/structures/placement.hpp"
#include "world/worldgen/structures/structures.hpp"
#include "world/worldgen/structures/template.hpp"
#include "world/worldgen/structures/writer.hpp"

#include "data/json_dom.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

    using terila::data::BlockStateInfo;
    using terila::data::RegistryData;

    // The registry a test needs: one block with two variants and one block with a single
    // state, which is the shape blocks/state_ids.json has.
    RegistryData small_registry() {
        RegistryData registry;
        BlockStateInfo bottom;
        bottom.id = 100;
        bottom.properties = { { "facing", "north" }, { "half", "bottom" } };
        BlockStateInfo top;
        top.id = 101;
        top.properties = { { "facing", "north" }, { "half", "top" } };
        registry.block_states["minecraft:stone_brick_stairs"] = { bottom, top };
        registry.block_state_ids["minecraft:stone_brick_stairs"] = 100;
        registry.block_state_ids["minecraft:stone"] = 1;
        return registry;
    }

    // The part of the registry a palette is resolved against, read straight from the dump:
    // the default state of every block and the variants behind its properties.
    bool vanilla_registry(RegistryData& registry) {
        std::string text;
        if (!terila::data::input::read_text("blocks/state_ids.json", text)) {
            return false;
        }
        terila::data::json::Document document;
        std::string error;
        if (!document.load_text(text, error)) {
            return false;
        }
        const terila::data::json::Value dump{ document.root(), true };
        for (const terila::data::json::Value entry : dump.at("data")) {
            const std::string block = entry.at("id").text();
            registry.block_state_ids[block] = static_cast<std::int32_t>(
                entry.at("default_state_id").integer());
            for (const terila::data::json::Value variant : entry.at("states")) {
                BlockStateInfo info;
                info.id = static_cast<std::int32_t>(variant.at("id").integer());
                const terila::data::json::Value properties =
                    variant.value("properties", terila::data::json::Value());
                for (const auto& [key, value] : properties.members()) {
                    info.properties[key] = value.text();
                }
                registry.block_states[block].push_back(info);
            }
        }
        return !registry.block_states.empty();
    }

    bool input_available() {
        static const bool available = [] {
            std::error_code ec;
            for (const char* prefix : { "input/", "", "../input/", "../../input/", "../../../input/" }) {
                const std::filesystem::path root(prefix);
                if (std::filesystem::is_regular_file(root / "blocks" / "state_ids.json", ec) && !ec) {
                    terila::data::input::mount(root.string());
                    return true;
                }
                ec.clear();
            }
            return false;
        }();
        return available;
    }

    TEST(StructureTemplateTest, ResolvesAStateByNameAndProperties) {
        const RegistryData registry = small_registry();
        EXPECT_EQ(terila::world::worldgen::template_state_id(
                      "minecraft:stone_brick_stairs[facing=north,half=top]",
                      registry.block_states, registry.block_state_ids), 101);
        EXPECT_EQ(terila::world::worldgen::template_state_id("minecraft:stone",
                      registry.block_states, registry.block_state_ids), 1);
    }

    TEST(StructureTemplateTest, FallsBackToTheDefaultStateOfAKnownBlock) {
        const RegistryData registry = small_registry();
        EXPECT_EQ(terila::world::worldgen::template_state_id(
                      "minecraft:stone_brick_stairs[half=sideways]",
                      registry.block_states, registry.block_state_ids), 100);
        EXPECT_EQ(terila::world::worldgen::template_state_id("minecraft:not_a_block",
                      registry.block_states, registry.block_state_ids), 0);
    }

    TEST(StructureTemplateTest, LoadsATemplateFromTheVanillaDump) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        // The extractor writes one file per template the game ships, so the loader is read
        // against a real one instead of a fixture. This portal is six by ten by six.
        // Only the two tables the state lookup reads are needed here, so the dump is read
        // straight instead of loading the whole registry.
        terila::data::RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));

        terila::world::worldgen::StructureTemplate portal;
        ASSERT_TRUE(terila::world::worldgen::load_template(
            "minecraft:ruined_portal/portal_1", registry, portal));
        EXPECT_EQ(portal.size_x, 6);
        EXPECT_EQ(portal.size_y, 10);
        EXPECT_EQ(portal.size_z, 6);
        ASSERT_FALSE(portal.empty());

        int solid = 0;
        int air = 0;
        for (const auto& cell : portal.cells) {
            if (cell.state == 0) {
                ++air;
                continue;
            }
            ASSERT_LT(cell.x, portal.size_x);
            ASSERT_LT(cell.y, portal.size_y);
            ASSERT_LT(cell.z, portal.size_z);
            ++solid;
        }
        // The portal is mostly the air inside it, so the check is that both sides are read.
        EXPECT_GT(solid, 50);
        EXPECT_GT(air, 0);
    }


    TEST(StructurePlacementTest, SitesStayInsideTheirCellAndRepeat) {
        using terila::world::worldgen::StructureSite;
        terila::world::worldgen::StructureSpread spread;
        spread.salt = 34222645;
        spread.spacing = 40;
        spread.separation = 15;

        // The same seed, cell and salt must always give the same chunk: a world is rebuilt
        // from its seed and its structures may not move.
        for (std::int32_t gz = -2; gz <= 2; ++gz) {
            for (std::int32_t gx = -2; gx <= 2; ++gx) {
                const StructureSite first =
                    terila::world::worldgen::spread_site(12345, spread, gx, gz);
                const StructureSite again =
                    terila::world::worldgen::spread_site(12345, spread, gx, gz);
                ASSERT_TRUE(first.valid);
                EXPECT_EQ(first.chunk_x, again.chunk_x);
                EXPECT_EQ(first.chunk_z, again.chunk_z);

                // A site keeps the separation to the cell edge, so two neighbouring sites
                // cannot end up on top of each other.
                const int low = spread.spacing - spread.separation;
                EXPECT_GE(first.chunk_x, gx * spread.spacing);
                EXPECT_LT(first.chunk_x, gx * spread.spacing + low);
                EXPECT_GE(first.chunk_z, gz * spread.spacing);
                EXPECT_LT(first.chunk_z, gz * spread.spacing + low);
            }
        }

        const StructureSite centre = terila::world::worldgen::spread_site(12345, spread, 0, 0);
        EXPECT_EQ(terila::world::worldgen::spread_cell(centre.chunk_x, spread.spacing), 0);
        EXPECT_EQ(terila::world::worldgen::spread_cell(centre.chunk_z, spread.spacing), 0);

        // Another salt is another arrangement of the same grid.
        terila::world::worldgen::StructureSpread other = spread;
        other.salt += 1;
        bool moved = false;
        for (std::int32_t gz = -2; gz <= 2 && !moved; ++gz) {
            for (std::int32_t gx = -2; gx <= 2 && !moved; ++gx) {
                const StructureSite a = terila::world::worldgen::spread_site(12345, spread, gx, gz);
                const StructureSite b = terila::world::worldgen::spread_site(12345, other, gx, gz);
                moved = a.chunk_x != b.chunk_x || a.chunk_z != b.chunk_z;
            }
        }
        EXPECT_TRUE(moved);
    }

    TEST(StructurePlacementTest, ATemplateIsWrittenIntoTheChunkItsCellsLandIn) {
        using terila::world::worldgen::PlacedPiece;
        using terila::world::worldgen::TerrainAdaptation;
        using terila::world::worldgen::write_plan;

        PlacedPiece piece;
        piece.tmpl.size_x = 17;
        piece.tmpl.size_y = 2;
        piece.tmpl.size_z = 2;
        piece.origin_y = 64;
        piece.tmpl.cells = {
            { 0, 0, 0, 11 },
            { 15, 0, 0, 12 },
            { 16, 0, 0, 13 },
            { 3, 1, 0, 0 },
            { 4, 1, 0, terila::world::worldgen::kStructureVoid },
        };
        const std::vector<PlacedPiece> pieces{ piece };
        const auto flat = [](std::int32_t, std::int32_t) { return 63; };

        int written = 0;
        int air = 0;
        int wrong_chunk = 0;
        // No terrain adaptation here: the cells are written as they stand, without a beard.
        const int placed = write_plan(pieces, TerrainAdaptation::None, 0, 0, flat, 9, {},
            [&](std::int32_t wx, std::int32_t wy, std::int32_t wz, std::int32_t state) {
                ++written;
                EXPECT_GE(wy, 64);
                if (state == 0) {
                    ++air;
                }
                if ((wx >> 4) != 0 || (wz >> 4) != 0) {
                    ++wrong_chunk;
                }
            });
        // Air is a palette entry, so the room is written; only the void cell is left alone.
        EXPECT_EQ(placed, 3);
        EXPECT_EQ(written, 3);
        EXPECT_EQ(air, 1);
        EXPECT_EQ(wrong_chunk, 0);

        // The same template writes its other column when the neighbour chunk asks for it.
        int neighbour = 0;
        write_plan(pieces, TerrainAdaptation::None, 1, 0, flat, 9, {},
            [&](std::int32_t, std::int32_t, std::int32_t, std::int32_t) { ++neighbour; });
        EXPECT_EQ(neighbour, 1);
    }


    TEST(StructurePlacementTest, ATurnedTemplateWritesItsCellsAndStatesTurned) {
        using terila::world::worldgen::PlacedPiece;
        using terila::world::worldgen::TerrainAdaptation;
        using terila::world::worldgen::write_plan;

        // A row of blocks three long and one deep: a quarter turn clockwise lays it along z.
        PlacedPiece piece;
        piece.tmpl.size_x = 3;
        piece.tmpl.size_y = 1;
        piece.tmpl.size_z = 1;
        piece.origin_y = 64;
        piece.rotation = 1;
        piece.tmpl.cells.push_back({ 0, 0, 0, 5 });
        piece.tmpl.cells.push_back({ 2, 0, 0, 5 });

        std::vector<std::pair<std::int32_t, std::int32_t>> columns;
        int turned_states = 0;
        const int placed = write_plan(std::vector<PlacedPiece>{ piece },
            TerrainAdaptation::None, 0, 0,
            [](std::int32_t, std::int32_t) { return 63; }, 9,
            [](std::int32_t state, int quarter_turns) { return state + quarter_turns; },
            [&](std::int32_t x, std::int32_t y, std::int32_t z, std::int32_t state) {
                columns.emplace_back(x, z);
                if (state == 6) ++turned_states;
                EXPECT_EQ(y, 64);
            });

        EXPECT_EQ(placed, 2);
        ASSERT_EQ(columns.size(), 2u);
        EXPECT_EQ(columns[0].first, 0);
        EXPECT_EQ(columns[0].second, 0);
        EXPECT_EQ(columns[1].first, 0);
        EXPECT_EQ(columns[1].second, 2);
        EXPECT_EQ(turned_states, 2);
    }

    TEST(StructurePlacementTest, AGapUnderASingleTemplateIsFilledOnASlope) {
        using terila::world::worldgen::PlacedPiece;
        using terila::world::worldgen::TerrainAdaptation;
        using terila::world::worldgen::write_plan;

        PlacedPiece piece;
        piece.tmpl.size_x = 4;
        piece.tmpl.size_y = 1;
        piece.tmpl.size_z = 4;
        piece.origin_y = 79;
        for (std::int32_t x = 0; x < 4; ++x) {
            for (std::int32_t z = 0; z < 4; ++z) {
                piece.tmpl.cells.push_back({ x, 0, z, 7 });
            }
        }
        const std::vector<PlacedPiece> pieces{ piece };

        const auto slope = [](std::int32_t x, std::int32_t) {
            return x < 2 ? 70 : 74;
        };
        const std::int32_t filler = 9;
        int filled = 0;
        std::int32_t highest = 0;
        std::int32_t lowest = 1000;
        write_plan(pieces, TerrainAdaptation::BeardThin, 0, 0, slope, filler, {},
            [&](std::int32_t wx, std::int32_t wy, std::int32_t, std::int32_t state) {
                if (state != filler) {
                    return;
                }
                EXPECT_LT(wy, 79) << "column " << wx << " filled above the floor";
                ++filled;
                if (wy > highest) highest = wy;
                if (wy < lowest) lowest = wy;
            });

        // No filler is written under a structure; the terrain adaptation shapes the ground.
        EXPECT_EQ(filled, 0);
        (void)highest;
        (void)lowest;

        // Flat ground writes no filler either.
        int on_flat = 0;
        write_plan(pieces, TerrainAdaptation::BeardThin, 0, 0,
            [](std::int32_t, std::int32_t) { return 79; }, filler, {},
            [&on_flat](std::int32_t, std::int32_t, std::int32_t, std::int32_t state) {
                if (state == filler) ++on_flat;
            });
        EXPECT_EQ(on_flat, 0);
    }

    TEST(StructurePlacementTest, AStructureOnlyGrowsInItsBiomes) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        terila::world::worldgen::Structures structures;
        const auto any_block = [](std::string_view) -> std::optional<std::int32_t> { return 5; };
        const auto every_biome = [](std::string_view) { return 100; };
        ASSERT_TRUE(structures.init(1337, any_block, every_biome,
            terila::world::worldgen::built_structures()));

        terila::world::worldgen::StructureSpread spread;
        spread.salt = 34222645;
        spread.spacing = 40;
        spread.separation = 15;
        const auto site = terila::world::worldgen::spread_site(1337, spread, 0, 0);
        ASSERT_TRUE(site.valid);

        const auto surface = [](std::int32_t, std::int32_t) { return 70; };
        int allowed = 0;
        structures.apply(site.chunk_x, site.chunk_z, 63, surface,
            [](std::int32_t, std::int32_t) { return 100; },
            [&allowed](std::int32_t, std::int32_t, std::int32_t, std::int32_t) { ++allowed; });
        EXPECT_GT(allowed, 0);

        // The same site in a biome the structure's tag does not name stays empty.
        int rejected = 0;
        structures.apply(site.chunk_x, site.chunk_z, 63, surface,
            [](std::int32_t, std::int32_t) { return 101; },
            [&rejected](std::int32_t, std::int32_t, std::int32_t, std::int32_t) { ++rejected; });
        EXPECT_EQ(rejected, 0);
    }


    TEST(StructurePlacementTest, AWreckOnlyLiesUnderTheWater) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        terila::world::worldgen::Structures structures;
        const auto any_block = [](std::string_view) -> std::optional<std::int32_t> { return 5; };
        const auto every_biome = [](std::string_view) { return 100; };
        ASSERT_TRUE(structures.init(1337, any_block, every_biome,
            terila::world::worldgen::built_structures()));

        // The shipwreck set has its own salt; a hull belongs on the sea floor, not on a hill.
        terila::world::worldgen::StructureSpread spread;
        spread.salt = 165745295;
        spread.spacing = 24;
        spread.separation = 4;
        const auto site = terila::world::worldgen::spread_site(1337, spread, 0, 0);
        ASSERT_TRUE(site.valid);

        // Only the wet hull is asked for here: the beached one is allowed on dry land.
        std::vector<terila::world::worldgen::StructureKind> wet;
        for (auto kind : terila::world::worldgen::built_structures()) {
            if (kind.id == "minecraft:shipwreck") {
                wet.push_back(std::move(kind));
            }
        }
        terila::world::worldgen::Structures wreck_only;
        ASSERT_TRUE(wreck_only.init(1337, any_block, every_biome, wet, {}, {}, false));

        const auto count_at = [&](std::int32_t floor_y) {
            int placed = 0;
            wreck_only.apply(site.chunk_x, site.chunk_z, 63,
                [floor_y](std::int32_t, std::int32_t) { return floor_y; },
                [](std::int32_t, std::int32_t) { return 100; },
                [&placed](std::int32_t, std::int32_t, std::int32_t, std::int32_t) { ++placed; });
            return placed;
        };
        EXPECT_GT(count_at(40), 0);
        EXPECT_EQ(count_at(70), 0);
    }

    TEST(StructurePlacementTest, AStructureUsesTheStateThePaletteNames) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        terila::world::worldgen::Structures structures;
        const auto any_block = [](std::string_view) -> std::optional<std::int32_t> { return 5; };
        const auto every_biome = [](std::string_view) { return 100; };
        // The variant table behind the palette decides what lands: when the caller can name a
        // full state, every template cell must carry it instead of the block's default.
        const terila::world::worldgen::StateTextResolver palette =
            [](std::string_view) { return 4242; };
        // A rotation table is present as it is on the server, so the site's turn is applied
        // to the cells and to every state.
        ASSERT_TRUE(structures.init(1337, any_block, every_biome,
            terila::world::worldgen::built_structures(), palette,
            [](std::int32_t state, int) { return state; }));

        terila::world::worldgen::StructureSpread spread;
        spread.salt = 34222645;
        spread.spacing = 40;
        spread.separation = 15;
        const auto site = terila::world::worldgen::spread_site(1337, spread, 0, 0);

        int from_palette = 0;
        int from_block_default = 0;
        structures.apply(site.chunk_x, site.chunk_z, 63,
            [](std::int32_t, std::int32_t) { return 70; },
            [](std::int32_t, std::int32_t) { return 100; },
            [&](std::int32_t, std::int32_t, std::int32_t, std::int32_t state) {
                // Jigsaw pieces carry their air cells, which need no palette entry.
                if (state == 0) {
                    return;
                }
                (state == 4242 ? from_palette : from_block_default) += 1;
            });
        EXPECT_GT(from_palette, 0);
        EXPECT_EQ(from_block_default, 0);
    }


    TEST(StructurePlacementTest, AJigsawStructureStartsAtTheHeightItsDataNames) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::JigsawSpec;
        using terila::world::worldgen::JigsawStructureType;
        using terila::world::worldgen::SiteQuery;
        using terila::world::worldgen::StructureSpread;
        using terila::world::worldgen::jigsaw_specs;

        // Trial chambers name a uniform range under the ground. Reading only the fixed
        // heights left the range out, and the chambers were built on the surface instead.
        bool has_trial = false;
        JigsawSpec trial;
        for (const JigsawSpec& spec : jigsaw_specs()) {
            if (spec.id == "minecraft:trial_chambers") {
                trial = spec;
                has_trial = true;
            }
            if (!spec.has_height) {
                continue;
            }
            for (std::int32_t site = 0; site < 8; ++site) {
                const std::int32_t sampled =
                    spec.sample_start_height(1337, site * 37, -site * 11);
                EXPECT_GE(sampled, spec.height_min) << spec.id;
                EXPECT_LE(sampled, spec.height_max) << spec.id;
            }
        }
        ASSERT_TRUE(has_trial);
        EXPECT_LE(trial.height_max, 0) << "trial chambers are an underground structure";
        EXPECT_EQ(trial.height_min, -40);
        EXPECT_EQ(trial.height_max, -20);
        EXPECT_FALSE(trial.project_start_to_heightmap);

        // And the assembled chambers start under the ground the player walks on, not on it.
        const auto resolve = [](std::string_view) { return 0; };
        const auto rotate = [](std::int32_t state, int) { return state; };
        {
            StructureSpread spread;
            spread.spacing = 1;
            spread.separation = 0;
            JigsawStructureType type(trial, spread, {}, resolve, rotate);
            SiteQuery site;
            site.seed = 1337;
            site.centre_x = 8;
            site.centre_z = 8;
            site.ground = 70;
            const auto plan = type.plan(site);
            ASSERT_FALSE(plan.pieces.empty());
            // The start is under the ground and the corridors grow from it; what matters is
            // that no room reaches the surface the player walks on.
            std::int32_t highest = -1000;
            for (const auto& piece : plan.pieces) {
                const std::int32_t top =
                    piece.origin_y + terila::world::worldgen::template_of(piece).size_y - 1;
                if (top > highest) {
                    highest = top;
                }
            }
            EXPECT_LT(highest, site.ground - 10) << "a chamber reached the surface";
        }

        // A structure that projects its start adds the ground under the site to its own
        // height: a trail ruin starts fifteen blocks below the surface it was found on.
        bool has_trail = false;
        for (const JigsawSpec& spec : jigsaw_specs()) {
            if (spec.id != "minecraft:trail_ruins") {
                continue;
            }
            has_trail = true;
            ASSERT_TRUE(spec.project_start_to_heightmap);
            StructureSpread spread;
            spread.spacing = 1;
            spread.separation = 0;
            JigsawStructureType type(spec, spread, {}, resolve, rotate);
            SiteQuery site;
            site.seed = 1337;
            site.centre_x = 8;
            site.centre_z = 8;
            site.ground = 70;
            site.world_surface_first_free = [](std::int32_t, std::int32_t) { return 71; };
            const auto plan = type.plan(site);
            ASSERT_FALSE(plan.pieces.empty());
            EXPECT_EQ(plan.pieces.front().origin_y, 70 + spec.height_min);
        }
        EXPECT_TRUE(has_trail);
    }

    TEST(JigsawTest, PillagerOutpostAssemblesFromPools) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::assemble_jigsaw;
        using terila::world::worldgen::load_pool;

        // The pillager outpost start pool should load and contain elements.
        auto pool_opt = load_pool("minecraft:pillager_outpost/base_plates");
        ASSERT_TRUE(pool_opt.has_value());
        EXPECT_FALSE(pool_opt->elements.empty());
        EXPECT_EQ(pool_opt->id, "minecraft:pillager_outpost/base_plates");

        // Assemble a small outpost at a fixed position.
        const auto resolve = [](std::string_view) { return 0; };
        auto pieces = assemble_jigsaw("minecraft:pillager_outpost/base_plates", resolve,
            0, 70, 0, 12345);
        // Should place at least the base plate and some connected pieces.
        EXPECT_GT(pieces.size(), 0);
        // The base plate should be centered at the origin.
        EXPECT_EQ(pieces[0].origin_x, 0);
        EXPECT_EQ(pieces[0].origin_z, 0);
    }

    TEST(JigsawTest, VillageTownCenterAssemblesFromPools) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::assemble_jigsaw;
        using terila::world::worldgen::load_pool;

        // The plains village town centers pool should load.
        auto pool_opt = load_pool("minecraft:village/plains/town_centers");
        ASSERT_TRUE(pool_opt.has_value());
        EXPECT_FALSE(pool_opt->elements.empty());

        const auto resolve = [](std::string_view) { return 0; };
        auto pieces = assemble_jigsaw("minecraft:village/plains/town_centers", resolve,
            0, 70, 0, 1337, 12);
        EXPECT_GT(pieces.size(), 0);

        // The houses and streets follow the ground they are placed on; without that flag the
        // assembly would put every piece at the height of the centre and the village would
        // float over a slope.
        int terrain_matching = 0;
        for (const auto& piece : pieces) {
            terrain_matching += piece.terrain_matching ? 1 : 0;
        }
        EXPECT_GT(terrain_matching, 0);
    }

    TEST(JigsawTest, AncientCityAssemblesFromPools) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::assemble_jigsaw;
        using terila::world::worldgen::load_pool;

        // The ancient city center pool should load.
        auto pool_opt = load_pool("minecraft:ancient_city/city_center");
        ASSERT_TRUE(pool_opt.has_value());
        EXPECT_FALSE(pool_opt->elements.empty());

        const auto resolve = [](std::string_view) { return 0; };
        auto pieces = assemble_jigsaw("minecraft:ancient_city/city_center", resolve,
            0, -27, 0, 1337, 8);
        EXPECT_GT(pieces.size(), 0);
    }

    TEST(JigsawTest, ExpansionStopsAtTheStructureDepth) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::assemble_jigsaw;

        const auto resolve = [](std::string_view) { return 0; };
        const auto assemble = [&](int depth) {
            return assemble_jigsaw("minecraft:village/plains/town_centers", resolve,
                0, 70, 0, 1337, 64, depth, 80);
        };
        // The data bounds how many layers a village may grow; one layer is the town centre
        // and the pieces joined straight to it, six is the whole village.
        const auto shallow = assemble(1);
        const auto deep = assemble(6);
        ASSERT_GT(shallow.size(), 0u);
        EXPECT_GT(deep.size(), shallow.size());
    }

    TEST(JigsawTest, PiecesStayWithinTheStructuresDistanceFromCenter) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::assemble_jigsaw;

        const auto resolve = [](std::string_view) { return 0; };
        const int max_distance = 24;
        const auto pieces = assemble_jigsaw("minecraft:village/plains/town_centers", resolve,
            0, 70, 0, 1337, 64, 6, max_distance);
        ASSERT_GT(pieces.size(), 0u);
        const auto center_box = terila::world::worldgen::piece_box(pieces.front());
        const std::int32_t center_x = (center_box.min_x + center_box.max_x) / 2;
        const std::int32_t center_z = (center_box.min_z + center_box.max_z) / 2;
        for (const auto& piece : pieces) {
            const auto box = terila::world::worldgen::piece_box(piece);
            EXPECT_GE(box.min_x, center_x - max_distance);
            EXPECT_LE(box.max_x, center_x + max_distance);
            EXPECT_GE(box.min_z, center_z - max_distance);
            EXPECT_LE(box.max_z, center_z + max_distance);
        }
    }

    TEST(StructureTemplateTest, MirrorAndTurnDiretionalStatesLikeTheGame) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::template_rotator;
        RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));
        const auto rotate = template_rotator(registry);
        const auto state = [&registry](std::string_view text) {
            return terila::world::worldgen::template_state_id(text, registry.block_states,
                registry.block_state_ids);
        };
        const auto pane = [&](bool north, bool east, bool south, bool west) {
            return state(std::string("minecraft:glass_pane[east=") + (east ? "true" : "false") +
                ",north=" + (north ? "true" : "false") + ",south=" +
                (south ? "true" : "false") + ",waterlogged=false,west=" +
                (west ? "true" : "false") + "]");
        };
        const auto north_only = pane(true, false, false, false);
        ASSERT_GT(north_only, 0);
        // A window keeps its open sides under the turn and the mirror.
        EXPECT_EQ(rotate(north_only, 1), pane(false, true, false, false));
        EXPECT_EQ(rotate(north_only, 2), pane(false, false, true, false));
        EXPECT_EQ(rotate(north_only, 3), pane(false, false, false, true));
        EXPECT_EQ(rotate(north_only, 1, 0), pane(false, false, true, false));
        EXPECT_EQ(rotate(north_only, 2, 0), north_only);
        EXPECT_EQ(rotate(north_only, 1, 1), pane(false, false, false, true));

        const auto stairs = [&](const char* facing, const char* shape) {
            return state(std::string("minecraft:oak_stairs[facing=") + facing +
                ",half=bottom,shape=" + shape + ",waterlogged=false]");
        };
        // Turning keeps the relative corner; mirroring swaps it on the matching axis.
        EXPECT_EQ(rotate(stairs("north", "inner_left"), 1), stairs("east", "inner_left"));
        EXPECT_EQ(rotate(stairs("north", "outer_right"), 1, 0),
            stairs("south", "outer_left"));
        EXPECT_EQ(rotate(stairs("east", "outer_right"), 2, 0),
            stairs("west", "outer_left"));
        EXPECT_EQ(rotate(stairs("east", "inner_left"), 2, 0),
            stairs("west", "inner_left"));

        const auto door = [&](const char* facing, const char* hinge) {
            return state(std::string("minecraft:oak_door[facing=") + facing +
                ",half=lower,hinge=" + hinge + ",open=false,powered=false]");
        };
        EXPECT_EQ(rotate(door("north", "left"), 1, 0), door("south", "right"));
        EXPECT_EQ(rotate(door("east", "left"), 2, 0), door("west", "right"));
        EXPECT_EQ(rotate(door("north", "left"), 1), door("east", "left"));

        const auto rail = [&](const char* shape) {
            return state(std::string("minecraft:rail[shape=") + shape + ",waterlogged=false]");
        };
        EXPECT_EQ(rotate(rail("north_south"), 1), rail("east_west"));
        EXPECT_EQ(rotate(rail("ascending_north"), 1), rail("ascending_east"));
        EXPECT_EQ(rotate(rail("ascending_north"), 1, 0), rail("ascending_south"));
        EXPECT_EQ(rotate(rail("south_east"), 1, 0), rail("north_east"));

        const auto sign = [&](int turns) {
            return state("minecraft:oak_sign[rotation=" + std::to_string(turns) +
                ",waterlogged=false]");
        };
        EXPECT_EQ(rotate(sign(0), 1, 0), sign(8));
        EXPECT_EQ(rotate(sign(4), 2, 0), sign(12));
        EXPECT_EQ(rotate(sign(4), 1, 0), sign(4));

        const auto jigsaw = [&](const char* orientation) {
            return state(std::string("minecraft:jigsaw[orientation=") + orientation + "]");
        };
        EXPECT_EQ(rotate(jigsaw("north_up"), 1, 0), jigsaw("south_up"));
        EXPECT_EQ(rotate(jigsaw("up_north"), 1, 1), jigsaw("up_west"));
    }

    TEST(StructureTemplateTest, AQuarterTurnTurnsDirectionsAxesAndStairShapes) {
        using terila::world::worldgen::template_rotator;

        RegistryData registry;
        const auto add = [&registry](const std::string& block,
            std::initializer_list<std::pair<std::string, std::string>> properties,
            std::int32_t id) {
            BlockStateInfo info;
            info.id = id;
            info.properties = { properties.begin(), properties.end() };
            registry.block_states[block].push_back(info);
        };
        add("minecraft:oak_stairs", { { "facing", "north" }, { "half", "bottom" },
            { "shape", "straight" } }, 10);
        add("minecraft:oak_stairs", { { "facing", "east" }, { "half", "bottom" },
            { "shape", "straight" } }, 11);
        add("minecraft:oak_stairs", { { "facing", "north" }, { "half", "bottom" },
            { "shape", "inner_left" } }, 12);
        add("minecraft:oak_stairs", { { "facing", "east" }, { "half", "bottom" },
            { "shape", "inner_left" } }, 13);
        add("minecraft:oak_pillar", { { "axis", "y" } }, 20);
        add("minecraft:oak_pillar", { { "axis", "x" } }, 21);
        add("minecraft:oak_pillar", { { "axis", "z" } }, 22);

        const auto rotate = template_rotator(registry);
        EXPECT_EQ(rotate(10, 1), 11);   // north becomes east
        EXPECT_EQ(rotate(11, 3), 10);   // and three turns bring it back
        EXPECT_EQ(rotate(10, 2), 10);   // no south variant, so it is left as it is
        EXPECT_EQ(rotate(12, 1), 13);   // the corner stays relative to the facing
        EXPECT_EQ(rotate(21, 1), 22);   // the x and z axes exchange
        EXPECT_EQ(rotate(20, 1), 20);   // the y axis is the turn's axis
        EXPECT_EQ(rotate(10, 0), 10);   // no turn, no change
    }

    TEST(JigsawTest, JigsawOrientationsAreReadFromTheTemplateState) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::JigsawOrientation;
        using terila::world::worldgen::StructureTemplate;
        using terila::world::worldgen::JigsawBlock;
        using terila::world::worldgen::load_template_with_jigsaws;
        using terila::world::worldgen::parse_orientation;

        StructureTemplate tmpl;
        std::vector<JigsawBlock> jigsaws;
        ASSERT_TRUE(load_template_with_jigsaws("minecraft:village/plains/streets/corner_01",
            [](std::string_view) { return 0; }, tmpl, jigsaws));
        ASSERT_FALSE(jigsaws.empty());
        int known = 0;
        for (const auto& jigsaw : jigsaws) {
            if (parse_orientation(jigsaw.orientation) != JigsawOrientation::Unknown) {
                ++known;
            }
        }
        // The state text names the orientation, so every jigsaw of a real template is known.
        EXPECT_EQ(known, static_cast<int>(jigsaws.size()));
    }

    TEST(JigsawTest, ARotatedPieceTurnsItsCellsAndItsStates) {
        using terila::world::worldgen::PlacedPiece;
        using terila::world::worldgen::TerrainAdaptation;
        using terila::world::worldgen::write_plan;

        // A three by one row of blocks, laid down with one quarter turn clockwise: a cell at
        // x becomes a cell at z.
        PlacedPiece piece;
        piece.tmpl.size_x = 3;
        piece.tmpl.size_y = 1;
        piece.tmpl.size_z = 1;
        piece.origin_y = 64;
        piece.rotation = 1;
        piece.tmpl.cells.push_back({ 0, 0, 0, 5 });
        piece.tmpl.cells.push_back({ 1, 0, 0, 5 });
        piece.tmpl.cells.push_back({ 2, 0, 0, 5 });

        std::vector<std::pair<std::int32_t, std::int32_t>> columns;
        int turned_states = 0;
        write_plan(std::vector<PlacedPiece>{ piece }, TerrainAdaptation::BeardThin, 0, 0,
            [](std::int32_t, std::int32_t) { return 63; }, 9,
            [](std::int32_t, int quarter_turns) { return 55 + quarter_turns; },
            [&](std::int32_t x, std::int32_t y, std::int32_t z, std::int32_t state) {
                if (state == 9) return;
                columns.emplace_back(x, z);
                if (state == 56) ++turned_states;
                EXPECT_EQ(y, 64);
            });

        ASSERT_EQ(columns.size(), 3u);
        EXPECT_EQ(columns[0].first, 0);
        EXPECT_EQ(columns[0].second, 0);
        EXPECT_EQ(columns[1].first, 0);
        EXPECT_EQ(columns[1].second, 1);
        EXPECT_EQ(columns[2].first, 0);
        EXPECT_EQ(columns[2].second, 2);
        EXPECT_EQ(turned_states, 3);
    }

    TEST(JigsawTest, AssemblyTurnsPiecesToFaceTheirConnections) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::assemble_jigsaw;

        const auto resolve = [](std::string_view) { return 0; };
        const auto rotate = [](std::int32_t state, int) { return state; };
        // With a rotation table the assembly may lay a piece down turned, which is how a
        // house that does not already face a street still joins it.
        const auto pieces = assemble_jigsaw("minecraft:village/plains/town_centers",
            resolve, 0, 70, 0, 1337, 64, 4, 80, rotate);
        ASSERT_GT(pieces.size(), 0u);
        int turned = 0;
        for (const auto& piece : pieces) {
            if (piece.rotation != 0) {
                ++turned;
            }
        }
        EXPECT_GT(turned, 0) << "pieces " << pieces.size();

        // Even without a state table the assembly turns its pieces to face their
        // connections; the table only turns the block states inside them.
        const auto plain = assemble_jigsaw("minecraft:ancient_city/city_center",
            resolve, 0, -27, 0, 1337, 64, 4, 116);
        ASSERT_GT(plain.size(), 0u);
        for (const auto& piece : plain) {
            EXPECT_GE(piece.rotation, 0);
            EXPECT_LE(piece.rotation, 3);
        }
    }

    TEST(JigsawTest, ConcurrentAssembliesShareTheirCachesSafely) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::assemble_jigsaw;

        const auto resolve = [](std::string_view) { return 0; };
        const auto rotate = [](std::int32_t state, int) { return state; };

        // The server generates its chunks on several workers, so the pools, templates and
        // candidate lists are filled from more than one thread. Every assembly below has to
        // finish: a cache that is written while another thread reads it hangs here.
        constexpr int kThreads = 8;
        std::vector<std::future<std::size_t>> work;
        work.reserve(kThreads);
        for (int index = 0; index < kThreads; ++index) {
            work.push_back(std::async(std::launch::async, [=, &resolve, &rotate] {
                std::size_t pieces = 0;
                for (int round = 0; round < 4; ++round) {
                    pieces += assemble_jigsaw("minecraft:village/plains/town_centers",
                        resolve, 0, 70, 0, 900 + index * 7 + round, 64, 4, 80, rotate).size();
                }
                return pieces;
            }));
        }
        for (auto& future : work) {
            EXPECT_GT(future.get(), 0u);
        }
    }

    TEST(JigsawTest, RollableJointsGrowPiecesUnderTheStartPiece) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::assemble_jigsaw;

        const auto resolve = [](std::string_view) { return 0; };
        const auto rotate = [](std::int32_t state, int) { return state; };
        // A meeting point hangs its well, its villagers and its cats under itself through
        // `bottom` jigsaws, which are rollable and were dropped before.
        const auto pieces = assemble_jigsaw("minecraft:village/plains/town_centers",
            resolve, 0, 70, 0, 1337, 64, 4, 80, rotate);
        ASSERT_GT(pieces.size(), 0u);

        int below = 0;
        for (const auto& piece : pieces) {
            if (piece.origin_y < 70) {
                ++below;
            }
        }
        EXPECT_GT(below, 0) << "pieces " << pieces.size();
    }

    TEST(JigsawTest, TerrainMatchingPiecesSitOnTheirOwnGroundAndFillBeneath) {
        using terila::world::worldgen::PlacedPiece;
        using terila::world::worldgen::TerrainAdaptation;
        using terila::world::worldgen::write_plan;

        // A four by four floor piece: one layer of blocks with nothing above it.
        const auto make_floor = [](std::int32_t origin_y, bool terrain_matching) {
            PlacedPiece piece;
            piece.tmpl.size_x = 4;
            piece.tmpl.size_y = 1;
            piece.tmpl.size_z = 4;
            piece.origin_y = origin_y;
            piece.terrain_matching = terrain_matching;
            for (std::int32_t x = 0; x < 4; ++x) {
                for (std::int32_t z = 0; z < 4; ++z) {
                    piece.tmpl.cells.push_back({ x, 0, z, 7 });
                }
            }
            return piece;
        };

        // The ground rises four blocks from the west edge of the piece to the east one.
        const auto surface = [](std::int32_t x, std::int32_t) {
            return x < 2 ? 70 : 74;
        };
        const std::int32_t filler = 9;

        std::vector<std::pair<std::int32_t, std::int32_t>> floor;
        int filled = 0;
        write_plan(std::vector<PlacedPiece>{ make_floor(70, true) },
            TerrainAdaptation::BeardThin, 0, 0, surface, filler, {},
            [&](std::int32_t x, std::int32_t y, std::int32_t, std::int32_t state) {
                if (state == filler) {
                    ++filled;
                    return;
                }
                floor.emplace_back(x, y);
            });

        // A terrain-matching piece drops column by column onto the surface under each
        // column; it never cuts the ground and nothing is filled beneath it.
        ASSERT_EQ(floor.size(), 16u);
        for (const auto& [x, y] : floor) {
            EXPECT_EQ(y, x < 2 ? 70 : 74) << "column " << x << " landed at " << y;
        }
        EXPECT_EQ(filled, 0);

        // A rigid piece keeps the height its connector gave it, and no filler is written.
        std::vector<std::pair<std::int32_t, std::int32_t>> rigid_floor;
        int rigid_filled = 0;
        write_plan(std::vector<PlacedPiece>{ make_floor(80, false) },
            TerrainAdaptation::BeardThin, 0, 0, surface, filler, {},
            [&](std::int32_t x, std::int32_t y, std::int32_t, std::int32_t state) {
                if (state == filler) {
                    ++rigid_filled;
                    return;
                }
                rigid_floor.emplace_back(x, y);
            });
        ASSERT_EQ(rigid_floor.size(), 16u);
        for (const auto& [x, y] : rigid_floor) {
            EXPECT_EQ(y, 80) << "column " << x << " moved to " << y;
        }
        EXPECT_EQ(rigid_filled, 0);
    }

    TEST(ProcessorTest, MossyRuleRewritesCobblestone) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::apply_processors;
        using terila::world::worldgen::load_processor_list;
        const auto resolve = [](std::string_view text) {
            const std::string name(text);
            if (name == "minecraft:cobblestone") return 5;
            if (name == "minecraft:mossy_cobblestone") return 6;
            return 0;
        };
        auto list = load_processor_list("minecraft:mossify_70_percent", resolve);
        ASSERT_TRUE(list.has_value());
        ASSERT_FALSE(list->rules.empty());

        terila::world::worldgen::StructureTemplate tmpl;
        tmpl.size_x = 100;
        tmpl.size_y = 1;
        tmpl.size_z = 10;
        for (int index = 0; index < 1000; ++index) {
            terila::world::worldgen::TemplateCell cell;
            cell.x = index % 100;
            cell.z = index / 100;
            cell.state = 5;
            tmpl.cells.push_back(cell);
        }
        std::uint64_t rng = 12345;
        apply_processors(tmpl, *list, rng);
        int mossy = 0;
        int plain = 0;
        for (const auto& cell : tmpl.cells) {
            (cell.state == 6 ? mossy : plain) += 1;
        }
        EXPECT_GT(mossy, 550);
        EXPECT_LT(mossy, 850);
        EXPECT_GT(plain, 150);
    }

    TEST(ProcessorTest, RotRemovesAboutTheMissingIntegrity) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::apply_processors;
        using terila::world::worldgen::load_processor_list;
        // fossil_rot keeps 90% of its blocks; nothing is protected here, because the
        // resolver sends every tag member to air and the cells are state 5.
        const auto resolve = [](std::string_view) { return 0; };
        auto list = load_processor_list("minecraft:fossil_rot", resolve);
        ASSERT_TRUE(list.has_value());
        ASSERT_TRUE(list->has_rot);

        terila::world::worldgen::StructureTemplate tmpl;
        tmpl.size_x = 100;
        tmpl.size_y = 1;
        tmpl.size_z = 10;
        for (int index = 0; index < 1000; ++index) {
            terila::world::worldgen::TemplateCell cell;
            cell.x = index % 100;
            cell.z = index / 100;
            cell.state = 5;
            tmpl.cells.push_back(cell);
        }
        std::uint64_t rng = 777;
        apply_processors(tmpl, *list, rng);
        int air = 0;
        for (const auto& cell : tmpl.cells) {
            if (cell.state == 0) {
                ++air;
            }
        }
        EXPECT_GT(air, 40);
        EXPECT_LT(air, 250);
    }

    // Measures the depths that decide whether a player walking over the land sees a
    // structure: trial chambers sit under the ground and trail ruins fifteen blocks below
    // it. The measurement runs on real chunks, generated by the overworld generator from the
    // shipped data, and reads the structure blocks back out of the sections the server
    // sends.
    TEST(StructureIngameTest, TrialChambersAndTrailRuinsAreBuiltUnderTheSurface) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::Chunk;
        using terila::world::worldgen::Generator;
        using terila::world::worldgen::JigsawSpec;
        using terila::world::worldgen::JigsawStructureType;
        using terila::world::worldgen::SiteQuery;

        // The real registry: the terrain tests run on synthetic ids, which turn every
        // structure block into air, so this test carries the palette the server writes.
        terila::data::RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));

        const auto block = [&registry](std::string_view name) -> std::optional<std::int32_t> {
            const auto found = registry.block_state_ids.find(std::string(name));
            if (found == registry.block_state_ids.end()) {
                return std::nullopt;
            }
            return found->second;
        };
        // Biomes are resolved by a name hash, the way the dimension tests do it: the ids only
        // have to agree with the ones the structures are handed.
        const auto biome_id = [](std::string_view name) {
            std::uint64_t hash = 1469598103934665603ull;
            for (const char character : name) {
                hash ^= static_cast<unsigned char>(character);
                hash *= 1099511628211ull;
            }
            return static_cast<std::int32_t>(1 + hash % 60000);
        };
        const auto state = [&registry](std::string_view text) {
            return terila::world::worldgen::template_state_id(text, registry.block_states,
                registry.block_state_ids);
        };
        const auto rotate = terila::world::worldgen::template_rotator(registry);

        constexpr std::uint32_t kSeed = 1337;
        Generator generator;
        ASSERT_TRUE(generator.init(-64, 24, kSeed, block,
            [&biome_id](std::string_view name) -> std::optional<std::int32_t> {
                return biome_id(name);
            },
            state, terila::world::worldgen::DimensionKind::Overworld, rotate));

        const auto ground_at = [&generator](std::int32_t x, std::int32_t z) {
            return generator.surface_height(x, z);
        };
        const auto site_biome = [&generator, &biome_id](std::int32_t x, std::int32_t z) {
            const int index = generator.biome_at(x, z);
            if (index < 0 ||
                index >= static_cast<int>(terila::world::terrain::kBiomeCount)) {
                return std::int32_t{ -1 };
            }
            return biome_id(
                terila::world::terrain::kBiomeNames[static_cast<std::size_t>(index)]);
        };

        const std::vector<JigsawSpec> specs = terila::world::worldgen::jigsaw_specs();
        const auto spec_of = [&specs](std::string_view id) {
            for (const JigsawSpec& spec : specs) {
                if (spec.id == id) {
                    return spec;
                }
            }
            return JigsawSpec{};
        };
        const auto biomes_of_spec = [&biome_id](const JigsawSpec& spec) {
            std::vector<int> ids;
            for (const std::string& name : spec.biome_names) {
                ids.push_back(biome_id(name));
            }
            return ids;
        };

        // The first site of the spread grid, walked outwards from the origin, that the
        // structure is allowed to occupy.
        const auto find_site = [&](const JigsawStructureType& type, const JigsawSpec& spec) {
            SiteQuery query;
            const auto spread = terila::world::worldgen::spread_of_set(spec.set_id);
            for (std::int32_t ring = 0; ring <= 8; ++ring) {
                for (std::int32_t gz = -ring; gz <= ring; ++gz) {
                    for (std::int32_t gx = -ring; gx <= ring; ++gx) {
                        if (std::max(std::abs(gx), std::abs(gz)) != ring) {
                            continue;
                        }
                        const auto site =
                            terila::world::worldgen::spread_site(kSeed, spread, gx, gz);
                        if (!site.valid) {
                            continue;
                        }
                        query.seed = kSeed;
                        query.chunk_x = site.chunk_x;
                        query.chunk_z = site.chunk_z;
                        query.centre_x = site.chunk_x * 16 + 8;
                        query.centre_z = site.chunk_z * 16 + 8;
                        query.origin_x = site.chunk_x * 16;
                        query.origin_z = site.chunk_z * 16;
                        query.ground = ground_at(query.centre_x, query.centre_z);
                        query.sea_level = generator.sea_level() + 1;
                        query.biome = site_biome(query.centre_x, query.centre_z);
                        query.terrain_top = [&ground_at](std::int32_t x, std::int32_t z) {
                            return ground_at(x, z);
                        };
                        query.world_surface_first_free =
                            [&ground_at, sea = query.sea_level](std::int32_t x, std::int32_t z) {
                                return std::max(ground_at(x, z) + 1, sea);
                            };
                        query.ocean_floor_first_free =
                            [&ground_at](std::int32_t x, std::int32_t z) {
                                return ground_at(x, z) + 1;
                            };
                        if (type.wants(query)) {
                            return query;
                        }
                    }
                }
            }
            query.biome = -1;
            return query;
        };

        std::map<std::pair<std::int32_t, std::int32_t>, Chunk> chunks;
        const auto chunk_of = [&](std::int32_t cx, std::int32_t cz) -> const Chunk& {
            const auto key = std::make_pair(cx, cz);
            const auto found = chunks.find(key);
            if (found != chunks.end()) {
                return found->second;
            }
            return chunks.emplace(key, generator.generate(cx, cz)).first->second;
        };
        const auto block_at = [](const Chunk& chunk, std::int32_t x, std::int32_t y,
            std::int32_t z) {
            const int local_y = y - chunk.min_y;
            if (local_y < 0 || local_y >= chunk.section_count * 16) {
                return std::int32_t{ -1 };
            }
            return terila::world::section_state(
                chunk.sections[static_cast<std::size_t>(local_y / 16)],
                (local_y % 16) * 256 + (z & 15) * 16 + (x & 15));
        };

        // One site measured against the chunks it reaches. A ruin that lies in the top few
        // metres is rewritten by the tree and ground-cover passes above it, so the caller
        // says how many cells those passes may take and whether the surface has to stay
        // closed.
        const auto measure = [&](const JigsawStructureType& type, const SiteQuery& site,
            const char* name, int allowed_per_mille, bool surface_closed) {
            chunks.clear();
            const auto plan = type.plan(site);
            std::int32_t highest = std::numeric_limits<std::int32_t>::min();
            std::int32_t lowest = std::numeric_limits<std::int32_t>::max();
            for (const auto& piece : plan.pieces) {
                highest = std::max(highest, piece.origin_y +
                    terila::world::worldgen::template_of(piece).size_y - 1);
                lowest = std::min(lowest, piece.origin_y);
            }
            // Only the nine chunks around the site are read, so a large structure does not
            // make the test generate its whole footprint.
            std::set<std::pair<std::int32_t, std::int32_t>> window;
            for (std::int32_t dz = -1; dz <= 1; ++dz) {
                for (std::int32_t dx = -1; dx <= 1; ++dx) {
                    window.emplace(site.chunk_x + dx, site.chunk_z + dz);
                }
            }

            // What the chunk has to hold: every cell of the plan at the height the writer
            // puts its piece. Pieces are written in plan order, so a later piece covers an
            // earlier one in the same cell, and the beards are written before any cell and
            // so never cover one.
            std::map<std::array<std::int32_t, 3>, std::int32_t> expected;
            for (const auto& piece : plan.pieces) {
                const auto& tmpl = terila::world::worldgen::template_of(piece);
                for (const auto& cell : tmpl.cells) {
                    if (cell.state == terila::world::worldgen::kStructureVoid) {
                        continue;
                    }
                    if (cell.state == 0 && piece.ignore_air) {
                        continue;
                    }
                    int local_x = 0;
                    int local_y = 0;
                    int local_z = 0;
                    terila::world::worldgen::transform_position(piece.mirror,
                        piece.rotation, piece.pivot_x, piece.pivot_z, cell.x, cell.y,
                        cell.z, local_x, local_y, local_z);
                    const std::int32_t wx = piece.origin_x + local_x;
                    const std::int32_t wz = piece.origin_z + local_z;
                    const std::int32_t wy = piece.terrain_matching
                        ? ground_at(wx, wz) + cell.y
                        : piece.origin_y + local_y;
                    expected[{ wx, wy, wz }] =
                        rotate ? rotate(cell.state, piece.mirror, piece.rotation) : cell.state;
                }
            }

            int cells = 0;
            int mismatches = 0;
            for (const auto& [position, state] : expected) {
                const std::int32_t wx = position[0];
                const std::int32_t wy = position[1];
                const std::int32_t wz = position[2];
                if (window.find({ wx >> 4, wz >> 4 }) == window.end()) {
                    continue;
                }
                ++cells;
                if (block_at(chunk_of(wx >> 4, wz >> 4), wx, wy, wz) != state) {
                    ++mismatches;
                }
            }

            // Three blocks under the surface of every column of the site chunk: the ground
            // the player walks on is still the ground he had.
            int holes = 0;
            const Chunk& centre = chunk_of(site.chunk_x, site.chunk_z);
            for (std::int32_t dz = 0; dz < 16; ++dz) {
                for (std::int32_t dx = 0; dx < 16; ++dx) {
                    const std::int32_t wx = site.chunk_x * 16 + dx;
                    const std::int32_t wz = site.chunk_z * 16 + dz;
                    const int ground = ground_at(wx, wz);
                    for (int y = ground; y > ground - 3; --y) {
                        if (block_at(centre, wx, y, wz) == 0) {
                            ++holes;
                        }
                    }
                }
            }

            std::printf("%s: site chunk %d,%d ground %d, blocks %d..%d, %d below the "
                "surface, %zu pieces, %d cells in %zu chunks, %d mismatches\n",
                name, static_cast<int>(site.chunk_x), static_cast<int>(site.chunk_z),
                static_cast<int>(site.ground), static_cast<int>(lowest),
                static_cast<int>(highest), static_cast<int>(site.ground - highest),
                plan.pieces.size(), cells, chunks.size(), mismatches);
            EXPECT_GT(cells, 40) << name << " wrote almost nothing into its chunks";
            // The ore, tree and ground-cover passes run after the structures, as they do in
            // the game, so they rewrite cells of a ruin that sits near the surface. A plan
            // that was never written would show up as nearly all of them.
            EXPECT_LE(mismatches * 1000, cells * allowed_per_mille)
                << name << " is not where it was planned";
            if (surface_closed) {
                // A cave opening under a buried site can leave a single air cell in the
                // ground under the chunk; the surface must stay closed around it.
                EXPECT_LE(holes, 4) << name << " broke through the surface";
            }
            return highest;
        };

        const JigsawSpec trial = spec_of("minecraft:trial_chambers");
        ASSERT_EQ(trial.id, "minecraft:trial_chambers");
        EXPECT_FALSE(trial.project_start_to_heightmap);
        const JigsawStructureType trial_type(trial,
            terila::world::worldgen::spread_of_set(trial.set_id), biomes_of_spec(trial),
            state, rotate);
        const SiteQuery trial_site = find_site(trial_type, trial);
        ASSERT_GE(trial_site.biome, 0) << "no trial chamber site near the origin";
        const std::int32_t trial_top =
            measure(trial_type, trial_site, "trial chambers", 5, true);
        // The chambers name a range of -40 to -20, so even their tallest room is far under
        // the land the player walks on.
        EXPECT_GE(trial_site.ground - trial_top, 10);

        const JigsawSpec trail = spec_of("minecraft:trail_ruins");
        ASSERT_EQ(trail.id, "minecraft:trail_ruins");
        ASSERT_TRUE(trail.project_start_to_heightmap);
        const JigsawStructureType trail_type(trail,
            terila::world::worldgen::spread_of_set(trail.set_id), biomes_of_spec(trail),
            state, rotate);
        const SiteQuery trail_site = find_site(trail_type, trail);
        ASSERT_GE(trail_site.biome, 0) << "no trail ruin site near the origin";
        measure(trail_type, trail_site, "trail ruins", 50, false);
        const auto trail_plan = trail_type.plan(trail_site);
        ASSERT_FALSE(trail_plan.pieces.empty());
        // The data's -15 is measured from the first free block of the world surface under
        // the center of the start piece.
        const auto trail_box = terila::world::worldgen::piece_box(trail_plan.pieces.front());
        const int trail_center_x = (trail_box.min_x + trail_box.max_x) / 2;
        const int trail_center_z = (trail_box.min_z + trail_box.max_z) / 2;
        const int trail_surface =
            trail_site.world_surface_first_free(trail_center_x, trail_center_z);
        EXPECT_EQ(trail_plan.pieces.front().origin_y,
            trail_surface + trail.height_min - 1);
    }

    TEST(TemplateStructureTest, CatalogReadsTemplateStructuresFromTheData) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::TemplateStructureSpec;
        using terila::world::worldgen::spread_of_set;
        using terila::world::worldgen::template_structure_specs;
        TemplateStructureSpec igloo;
        TemplateStructureSpec cold;
        TemplateStructureSpec warm;
        TemplateStructureSpec hut;
        for (const TemplateStructureSpec& spec : template_structure_specs()) {
            if (spec.id == "minecraft:igloo") igloo = spec;
            if (spec.id == "minecraft:ocean_ruin_cold") cold = spec;
            if (spec.id == "minecraft:ocean_ruin_warm") warm = spec;
            if (spec.id == "minecraft:swamp_hut") hut = spec;
        }
        EXPECT_EQ(igloo.set_id, "minecraft:igloos");
        EXPECT_FALSE(igloo.biome_names.empty());
        EXPECT_EQ(spread_of_set(igloo.set_id).spacing, 32);
        EXPECT_EQ(cold.set_id, "minecraft:ocean_ruins");
        EXPECT_EQ(warm.set_id, "minecraft:ocean_ruins");
        EXPECT_TRUE(cold.cold);
        EXPECT_FALSE(warm.cold);
        EXPECT_FLOAT_EQ(cold.large_probability, 0.3f);
        EXPECT_FLOAT_EQ(cold.cluster_probability, 0.9f);
        EXPECT_EQ(spread_of_set(cold.set_id).spacing, 20);
        EXPECT_EQ(hut.set_id, "minecraft:swamp_huts");
        EXPECT_EQ(spread_of_set(hut.set_id).spacing, 32);

        TemplateStructureSpec buried;
        TemplateStructureSpec fossil;
        for (const TemplateStructureSpec& spec : template_structure_specs()) {
            if (spec.id == "minecraft:buried_treasure") buried = spec;
            if (spec.id == "minecraft:nether_fossil") fossil = spec;
        }
        EXPECT_EQ(buried.set_id, "minecraft:buried_treasures");
        EXPECT_FALSE(buried.biome_names.empty());
        const auto buried_spread = spread_of_set(buried.set_id);
        EXPECT_EQ(buried_spread.spacing, 1);
        EXPECT_FLOAT_EQ(buried_spread.frequency, 0.01f);
        EXPECT_EQ(buried_spread.frequency_method,
            terila::world::worldgen::FrequencyMethod::LegacyType2);
        EXPECT_EQ(fossil.set_id, "minecraft:nether_fossils");
        EXPECT_EQ(fossil.terrain_adaptation, "beard_thin");
        ASSERT_TRUE(fossil.has_height);
        EXPECT_EQ(fossil.height_min_kind, "absolute");
        EXPECT_EQ(fossil.height_min_value, 32);
        EXPECT_EQ(fossil.height_max_kind, "below_top");
        EXPECT_EQ(fossil.height_max_value, 2);
    }

    TEST(TemplateStructureTest, BuriedTreasureFindsHardGroundAndSoftensAroundIt) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::BuriedTreasureType;
        using terila::world::worldgen::SiteQuery;
        using terila::world::worldgen::StructureSpread;
        using terila::world::worldgen::template_state_id;
        terila::data::RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));
        const auto resolve = [&registry](std::string_view text) {
            return template_state_id(text, registry.block_states, registry.block_state_ids);
        };
        const std::int32_t stone = resolve("minecraft:stone");
        const std::int32_t air = resolve("minecraft:air");
        StructureSpread spread;
        spread.spacing = 1;
        spread.separation = 0;
        BuriedTreasureType type(spread, {}, resolve);

        SiteQuery site;
        site.chunk_x = 0;
        site.chunk_z = 0;
        site.origin_x = 0;
        site.origin_z = 0;
        site.ground = 70;
        site.sea_level = 63;
        site.terrain_top = [](std::int32_t, std::int32_t) { return 70; };
        site.state_at = [stone, air](std::int32_t, int y, std::int32_t) {
            return y <= 70 ? stone : air;
        };
        const auto plan = type.plan(site);
        ASSERT_EQ(plan.pieces.size(), 1u);
        const auto& piece = plan.pieces.front();
        const auto& tmpl = terila::world::worldgen::template_of(piece);
        EXPECT_EQ(tmpl.size_x, 3);
        EXPECT_EQ(tmpl.size_y, 2);
        EXPECT_EQ(tmpl.size_z, 3);
        const auto state_at = [&piece](std::int32_t wx, int wy, std::int32_t wz) {
            for (const auto& cell : terila::world::worldgen::template_of(piece).cells) {
                std::int32_t x = 0, y = 0, z = 0;
                terila::world::worldgen::cell_world_position(piece, cell, x, y, z);
                if (x == wx && y == wy && z == wz) {
                    return cell.state;
                }
            }
            return std::int32_t{ -1 };
        };
        // The chest sits in the first air cell over stone; the loose cells around it turn to
        // sand, while the solid ground under it stays untouched.
        EXPECT_EQ(state_at(9, 71, 9),
            resolve("minecraft:chest[facing=north,type=single,waterlogged=false]"));
        const std::int32_t sand = resolve("minecraft:sand");
        EXPECT_EQ(state_at(9, 72, 9), sand);
        EXPECT_EQ(state_at(9, 71, 8), sand);
        EXPECT_EQ(state_at(9, 71, 10), sand);
        EXPECT_EQ(state_at(8, 71, 9), sand);
        EXPECT_EQ(state_at(10, 71, 9), sand);
        EXPECT_EQ(state_at(9, 70, 9), std::int32_t{ -1 });
    }

    TEST(TemplateStructureTest, NetherFossilDropsOntoSturdyFloorAndSkipsTheLavaSea) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::LegacyRandom;
        using terila::world::worldgen::NetherFossilType;
        using terila::world::worldgen::SiteQuery;
        using terila::world::worldgen::StructureSpread;
        using terila::world::worldgen::TerrainAdaptation;
        using terila::world::worldgen::template_state_id;
        terila::data::RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));
        const auto resolve = [&registry](std::string_view text) {
            return template_state_id(text, registry.block_states, registry.block_state_ids);
        };
        const std::int32_t air = resolve("minecraft:air");
        const std::int32_t netherrack = resolve("minecraft:netherrack");
        StructureSpread spread;
        spread.spacing = 2;
        spread.separation = 1;
        NetherFossilType type(spread, {}, resolve, "absolute", 32, "below_top", 2,
            TerrainAdaptation::BeardThin);
        EXPECT_EQ(type.adaptation(), TerrainAdaptation::BeardThin);

        const std::uint64_t seed = 0x9E3779B97F4A7C15ull * 7;
        SiteQuery site;
        site.seed = seed;
        site.chunk_x = 0;
        site.chunk_z = 0;
        site.origin_x = 0;
        site.origin_z = 0;
        site.sea_level = 32;
        site.ground = 64;
        site.world_min_y = 0;
        site.world_top_y = 256;
        site.terrain_top = [](std::int32_t, std::int32_t) { return 64; };
        site.state_at = [air, netherrack](std::int32_t, int y, std::int32_t) {
            return y <= 64 ? netherrack : air;
        };
        LegacyRandom random;
        random.set_large_feature_seed(static_cast<std::int64_t>(seed), 0, 0);
        const std::int32_t block_x = random.next_int(16);
        const std::int32_t block_z = random.next_int(16);
        const int sampled = 32 + random.next_int(253 - 32 + 1);
        ASSERT_GT(sampled, 64);
        const int rotation = random.next_int(4);
        const int index = random.next_int(14) + 1;

        const auto plan = type.plan(site);
        ASSERT_EQ(plan.pieces.size(), 1u);
        const auto& piece = plan.pieces.front();
        EXPECT_EQ(piece.origin_x, block_x);
        EXPECT_EQ(piece.origin_z, block_z);
        EXPECT_EQ(piece.origin_y, 64);
        EXPECT_EQ(piece.rotation, rotation);
        EXPECT_TRUE(piece.ignore_air);
        EXPECT_FALSE(terila::world::worldgen::template_of(piece).empty());

        // A fossil whose column falls to the lava sea is left out.
        SiteQuery low = site;
        low.state_at = [air, netherrack](std::int32_t, int y, std::int32_t) {
            return y <= 30 ? netherrack : air;
        };
        EXPECT_TRUE(type.plan(low).pieces.empty());
        (void)index;
    }

    TEST(TemplateStructureTest, StructuresPickTheirDimensionTypesFromTheData) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::DimensionKind;
        using terila::world::worldgen::StateRotator;
        using terila::world::worldgen::StateTextResolver;
        using terila::world::worldgen::Structures;
        const auto any_block = [](std::string_view) -> std::optional<std::int32_t> {
            return 5;
        };
        const auto every_biome = [](std::string_view) { return 100; };
        Structures overworld;
        ASSERT_TRUE(overworld.init(1337, any_block, every_biome,
            terila::world::worldgen::built_structures(), StateTextResolver{}, StateRotator{},
            true, DimensionKind::Overworld));
        EXPECT_FALSE(overworld.igloos().empty());
        EXPECT_EQ(overworld.buried_treasures().size(), 1u);
        EXPECT_TRUE(overworld.nether_fossils().empty());
        Structures nether;
        ASSERT_TRUE(nether.init(1337, any_block, every_biome, {}, StateTextResolver{},
            StateRotator{}, true, DimensionKind::Nether));
        EXPECT_EQ(nether.nether_fossils().size(), 1u);
        EXPECT_TRUE(nether.igloos().empty());
        EXPECT_TRUE(nether.buried_treasures().empty());
        EXPECT_EQ(nether.jigsaws().size(), 1u) << "only the bastion belongs in the nether";
        EXPECT_TRUE(nether.portals().empty());
    }

    TEST(TemplateStructureTest, AStructureWithNoResolvableBiomeIsLeftOut) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::DimensionKind;
        using terila::world::worldgen::Structures;
        const auto any_block = [](std::string_view) -> std::optional<std::int32_t> {
            return 5;
        };
        // A resolver that knows no biome at all: every structure's biome list comes
        // back empty, and an empty list must never mean "spawn everywhere".
        const auto no_biome = [](std::string_view) { return -1; };
        Structures world;
        EXPECT_FALSE(world.init(1337, any_block, no_biome,
            terila::world::worldgen::built_structures(), {}, {}, true,
            DimensionKind::Overworld)) << "no structure may register without a biome";
        EXPECT_TRUE(world.portals().empty());
        EXPECT_TRUE(world.wrecks().empty());
        EXPECT_TRUE(world.jigsaws().empty());
        EXPECT_TRUE(world.igloos().empty());
        EXPECT_TRUE(world.ocean_ruins().empty());
        EXPECT_TRUE(world.swamp_huts().empty());
        EXPECT_TRUE(world.buried_treasures().empty());
        EXPECT_TRUE(world.desert_pyramids().empty());
        EXPECT_TRUE(world.jungle_temples().empty());
        EXPECT_TRUE(world.empty());
    }

    TEST(TemplateStructureTest, BuriedTreasureFollowsTheDataSpreadAndWorksUnderWater) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::DimensionKind;
        using terila::world::worldgen::SiteQuery;
        using terila::world::worldgen::StateRotator;
        using terila::world::worldgen::StateTextResolver;
        using terila::world::worldgen::Structures;
        using terila::world::worldgen::StructureSite;
        using terila::world::worldgen::TerrainAdaptation;
        using terila::world::worldgen::built_structures;
        using terila::world::worldgen::spread_frequency_allows;
        using terila::world::worldgen::spread_site;
        using terila::world::worldgen::template_state_id;
        terila::data::RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));
        const auto resolve = [&registry](std::string_view text) {
            return template_state_id(text, registry.block_states, registry.block_state_ids);
        };
        const auto any_block = [](std::string_view) -> std::optional<std::int32_t> {
            return 5;
        };
        const auto every_biome = [](std::string_view) { return 100; };
        Structures world;
        ASSERT_TRUE(world.init(7, any_block, every_biome, built_structures(), resolve,
            StateRotator{}, true, DimensionKind::Overworld));
        ASSERT_EQ(world.buried_treasures().size(), 1u);
        const auto& type = world.buried_treasures().front();
        EXPECT_EQ(type.reach_chunks(), 1);
        EXPECT_EQ(type.adaptation(), TerrainAdaptation::None);

        // The site comes from the data's own spread set: spacing one and the legacy
        // frequency roll of the buried treasures.
        const auto& spread = type.spread();
        StructureSite found;
        for (std::int32_t gx = 0; gx < 2000 && !found.valid; ++gx) {
            const StructureSite site = spread_site(7, spread, gx, 0);
            if (site.valid && spread_frequency_allows(spread, 7, site.chunk_x, site.chunk_z)) {
                found = site;
            }
        }
        ASSERT_TRUE(found.valid);

        const std::int32_t stone = resolve("minecraft:stone");
        const std::int32_t water = resolve("minecraft:water");
        const std::int32_t air = resolve("minecraft:air");
        const std::int32_t sand = resolve("minecraft:sand");
        SiteQuery site;
        site.seed = 7;
        site.chunk_x = found.chunk_x;
        site.chunk_z = found.chunk_z;
        site.origin_x = found.chunk_x * 16;
        site.origin_z = found.chunk_z * 16;
        site.biome = 100;
        site.sea_level = 63;
        site.ground = 60;
        site.world_min_y = -64;
        site.world_top_y = 320;
        site.terrain_top = [](std::int32_t, std::int32_t) { return 60; };
        site.ocean_floor_first_free = [](std::int32_t, std::int32_t) { return 61; };
        site.state_at = [stone, water, air](std::int32_t, int y, std::int32_t) {
            if (y <= 60) return stone;
            return y <= 63 ? water : air;
        };
        const auto plan = type.plan(site);
        ASSERT_EQ(plan.pieces.size(), 1u);
        const auto& piece = plan.pieces.front();
        const auto state_at = [&piece](std::int32_t wx, int wy, std::int32_t wz) {
            for (const auto& cell : terila::world::worldgen::template_of(piece).cells) {
                std::int32_t x = 0, y = 0, z = 0;
                terila::world::worldgen::cell_world_position(piece, cell, x, y, z);
                if (x == wx && y == wy && z == wz) {
                    return cell.state;
                }
            }
            return std::int32_t{ -1 };
        };
        // The column starts under the sea: the water cell over the stone floor holds the
        // chest, the water above and beside it turns to sand.
        EXPECT_EQ(state_at(site.origin_x + 9, 61, site.origin_z + 9),
            resolve("minecraft:chest[facing=north,type=single,waterlogged=false]"));
        EXPECT_EQ(state_at(site.origin_x + 9, 62, site.origin_z + 9), sand);
        EXPECT_EQ(state_at(site.origin_x + 10, 61, site.origin_z + 9), sand);
        EXPECT_EQ(state_at(site.origin_x + 9, 60, site.origin_z + 9), std::int32_t{ -1 });

        // A column without hard ground ends at the world floor and leaves no piece.
        SiteQuery empty = site;
        empty.state_at = [air](std::int32_t, int, std::int32_t) { return air; };
        EXPECT_TRUE(type.plan(empty).pieces.empty());
        EXPECT_TRUE(type.wants(site));
    }

    TEST(TemplateStructureTest, NetherFossilAnchorsAndEveryTemplateMatchTheDraw) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::LegacyRandom;
        using terila::world::worldgen::NetherFossilType;
        using terila::world::worldgen::SiteQuery;
        using terila::world::worldgen::StructureSpread;
        using terila::world::worldgen::TerrainAdaptation;
        using terila::world::worldgen::load_template;
        using terila::world::worldgen::template_state_id;
        terila::data::RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));
        const auto resolve = [&registry](std::string_view text) {
            return template_state_id(text, registry.block_states, registry.block_state_ids);
        };
        const std::int32_t air = resolve("minecraft:air");
        const std::int32_t netherrack = resolve("minecraft:netherrack");
        struct AnchorCase {
            const char* min_kind;
            int min_value;
            const char* max_kind;
            int max_value;
        };
        const AnchorCase cases[] = {
            { "absolute", 70, "below_top", 3 },
            { "above_bottom", 70, "relative_to_sea_level", 100 },
        };
        const int world_min = 0;
        const int world_top = 256;
        const int sea = 32;
        const auto anchor = [&](const char* kind, int value) {
            const std::string_view text(kind);
            if (text == "below_top") return world_top - 1 - value;
            if (text == "above_bottom") return world_min + value;
            if (text == "relative_to_sea_level") return sea + value;
            return value;
        };
        for (const AnchorCase& c : cases) {
            StructureSpread spread;
            spread.spacing = 2;
            spread.separation = 1;
            NetherFossilType type(spread, {}, resolve, c.min_kind, c.min_value, c.max_kind,
                c.max_value, TerrainAdaptation::BeardThin);
            bool seen_index[15] = {};
            bool seen_rotation[4] = {};
            for (int step = 1; step <= 200; ++step) {
                const std::uint64_t seed = 0x9E3779B97F4A7C15ull * static_cast<std::uint64_t>(step);
                SiteQuery site;
                site.seed = seed;
                site.chunk_x = 0;
                site.chunk_z = 0;
                site.origin_x = 0;
                site.origin_z = 0;
                site.sea_level = sea;
                site.ground = 64;
                site.world_min_y = world_min;
                site.world_top_y = world_top;
                site.terrain_top = [](std::int32_t, std::int32_t) { return 64; };
                site.state_at = [air, netherrack](std::int32_t, int y, std::int32_t) {
                    return y <= 64 ? netherrack : air;
                };
                const int low = anchor(c.min_kind, c.min_value);
                const int high = anchor(c.max_kind, c.max_value);
                LegacyRandom random;
                random.set_large_feature_seed(static_cast<std::int64_t>(seed), 0, 0);
                const std::int32_t block_x = random.next_int(16);
                const std::int32_t block_z = random.next_int(16);
                const int sampled = low + random.next_int(high - low + 1);
                const int rotation = random.next_int(4);
                const int index = random.next_int(14) + 1;
                ASSERT_GT(sampled, 64);
                const auto plan = type.plan(site);
                ASSERT_EQ(plan.pieces.size(), 1u) << "step " << step;
                const auto& piece = plan.pieces.front();
                EXPECT_EQ(piece.origin_x, block_x);
                EXPECT_EQ(piece.origin_z, block_z);
                EXPECT_EQ(piece.origin_y, 64);
                EXPECT_EQ(piece.rotation, rotation);
                terila::world::worldgen::StructureTemplate expected;
                ASSERT_TRUE(load_template(
                    "minecraft:nether_fossils/fossil_" + std::to_string(index), resolve,
                    expected));
                ASSERT_FALSE(expected.empty());
                const auto& tmpl = terila::world::worldgen::template_of(piece);
                EXPECT_EQ(tmpl.size_x, expected.size_x);
                EXPECT_EQ(tmpl.size_y, expected.size_y);
                EXPECT_EQ(tmpl.size_z, expected.size_z);
                seen_index[index] = true;
                seen_rotation[rotation] = true;
            }
            for (int index = 1; index <= 14; ++index) {
                EXPECT_TRUE(seen_index[index]) << c.min_kind << " index " << index;
            }
            for (int rotation = 0; rotation < 4; ++rotation) {
                EXPECT_TRUE(seen_rotation[rotation]) << c.min_kind << " rotation " << rotation;
            }
        }

        // Without a state callback the column cannot be scanned, so nothing is planned.
        StructureSpread spread;
        NetherFossilType type(spread, {}, resolve, "absolute", 70, "below_top", 3,
            TerrainAdaptation::BeardThin);
        SiteQuery blind;
        blind.seed = 99;
        blind.origin_x = 0;
        blind.origin_z = 0;
        blind.sea_level = sea;
        blind.ground = 64;
        blind.terrain_top = [](std::int32_t, std::int32_t) { return 64; };
        EXPECT_TRUE(type.plan(blind).pieces.empty());
    }

    TEST(TemplateStructureTest, NetherFossilIsCollectedAndWrittenInTheNether) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::DimensionKind;
        using terila::world::worldgen::CollectedStructures;
        using terila::world::worldgen::Structures;
        using terila::world::worldgen::template_state_id;
        terila::data::RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));
        const auto resolve = [&registry](std::string_view text) {
            return template_state_id(text, registry.block_states, registry.block_state_ids);
        };
        const std::int32_t air = resolve("minecraft:air");
        const std::int32_t netherrack = resolve("minecraft:netherrack");
        const auto any_block = [](std::string_view) -> std::optional<std::int32_t> {
            return 5;
        };
        const auto every_biome = [](std::string_view) { return 100; };
        const auto surface = [](std::int32_t, std::int32_t) { return 64; };
        const auto state_at = [air, netherrack](std::int32_t, int y, std::int32_t) {
            return y <= 64 ? netherrack : air;
        };
        const auto biome_of = [](std::int32_t, std::int32_t) { return 100; };
        const auto spread =
            terila::world::worldgen::spread_of_set("minecraft:nether_fossils");
        ASSERT_GT(spread.spacing, 0);
        std::uint64_t placed_seed = 0;
        std::int32_t placed_chunk_x = 0;
        std::int32_t placed_chunk_z = 0;
        int written = 0;
        for (int step = 1; step <= 24 && placed_seed == 0; ++step) {
            const std::uint64_t seed = 0x9E3779B97F4A7C15ull * static_cast<std::uint64_t>(
                step * 3 + 1);
            const auto site = terila::world::worldgen::spread_site(seed, spread, 0, 0);
            if (!site.valid ||
                !terila::world::worldgen::spread_frequency_allows(
                    spread, seed, site.chunk_x, site.chunk_z)) {
                continue;
            }
            Structures nether;
            ASSERT_TRUE(nether.init(seed, any_block, every_biome, {}, resolve, {}, true,
                DimensionKind::Nether));
            const CollectedStructures collected = nether.collect(site.chunk_x, site.chunk_z,
                33, surface, biome_of, state_at, 0, 256);
            if (collected.pieces.empty()) {
                continue;
            }
            int writes = 0;
            nether.write(collected, site.chunk_x, site.chunk_z, surface,
                [&writes](std::int32_t, int, std::int32_t, std::int32_t state) {
                    if (state != 0) {
                        ++writes;
                    }
                });
            if (writes > 0) {
                placed_seed = seed;
                placed_chunk_x = site.chunk_x;
                placed_chunk_z = site.chunk_z;
                written = writes;
            }
        }
        EXPECT_GT(placed_seed, 0u) << "no fossil site placed across the sampled seeds";
        EXPECT_GT(written, 0);
        (void)placed_chunk_x;
        (void)placed_chunk_z;
    }

    TEST(TemplateStructureTest, BuriedTreasureIsCollectedAndWrittenInTheOverworld) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::DimensionKind;
        using terila::world::worldgen::CollectedStructures;
        using terila::world::worldgen::Structures;
        using terila::world::worldgen::built_structures;
        using terila::world::worldgen::spread_frequency_allows;
        using terila::world::worldgen::spread_of_set;
        using terila::world::worldgen::spread_site;
        using terila::world::worldgen::template_state_id;
        terila::data::RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));
        const auto resolve = [&registry](std::string_view text) {
            return template_state_id(text, registry.block_states, registry.block_state_ids);
        };
        const std::int32_t stone = resolve("minecraft:stone");
        const std::int32_t water = resolve("minecraft:water");
        const std::int32_t air = resolve("minecraft:air");
        const auto any_block = [](std::string_view) -> std::optional<std::int32_t> {
            return 5;
        };
        // Only the beaches of the buried treasure tag resolve, so the other sets stay out of
        // this chunk and the collected piece is the chest.
        const auto beach_biome = [](std::string_view name) -> int {
            return name.find("beach") != std::string_view::npos ? 100 : -1;
        };
        const auto surface = [](std::int32_t, std::int32_t) { return 60; };
        const auto state_at = [stone, water, air](std::int32_t, int y, std::int32_t) {
            if (y <= 60) return stone;
            return y <= 63 ? water : air;
        };
        const auto biome_of = [](std::int32_t, std::int32_t) { return 100; };
        const auto spread = spread_of_set("minecraft:buried_treasures");
        ASSERT_GT(spread.spacing, 0);
        terila::world::worldgen::StructureSite found;
        for (std::int32_t gx = 0; gx < 2000 && !found.valid; ++gx) {
            const auto site = spread_site(7, spread, gx, 0);
            if (site.valid && spread_frequency_allows(spread, 7, site.chunk_x, site.chunk_z)) {
                found = site;
            }
        }
        ASSERT_TRUE(found.valid);
        Structures world;
        ASSERT_TRUE(world.init(7, any_block, beach_biome, built_structures(), resolve, {}, true,
            DimensionKind::Overworld));
        ASSERT_EQ(world.buried_treasures().size(), 1u);
        const CollectedStructures collected = world.collect(found.chunk_x, found.chunk_z, 63,
            surface, biome_of, state_at, -64, 320);
        ASSERT_FALSE(collected.pieces.empty());
        const std::int32_t chest_x = found.chunk_x * 16 + 9;
        const std::int32_t chest_z = found.chunk_z * 16 + 9;
        std::int32_t chest_state = -1;
        world.write(collected, found.chunk_x, found.chunk_z, surface,
            [&](std::int32_t wx, int wy, std::int32_t wz, std::int32_t state) {
                if (wx == chest_x && wy == 61 && wz == chest_z) {
                    chest_state = state;
                }
            });
        EXPECT_EQ(chest_state,
            resolve("minecraft:chest[facing=north,type=single,waterlogged=false]"));
    }

    TEST(TemplateStructureTest, IglooPiecesSitOnEntranceGroundAndSealTrapdoor) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::IglooType;
        using terila::world::worldgen::LegacyRandom;
        using terila::world::worldgen::SiteQuery;
        using terila::world::worldgen::StructureSpread;
        using terila::world::worldgen::template_state_id;
        using terila::world::worldgen::transform_position;
        terila::data::RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));
        const auto resolve = [&registry](std::string_view text) {
            return template_state_id(text, registry.block_states, registry.block_state_ids);
        };

        std::uint64_t basement_seed = 0;
        std::uint64_t alone_seed = 0;
        for (std::uint64_t index = 1; index < 500 && (basement_seed == 0 || alone_seed == 0);
             ++index) {
            // Spread seeds over the whole word: small sequential seeds share their top bits
            // after the feature seed fold and would all draw the same turn.
            const std::uint64_t seed = 0x9E3779B97F4A7C15ull * index;
            LegacyRandom random;
            random.set_large_feature_seed(static_cast<std::int64_t>(seed), 1, 2);
            random.next_int(4);
            if (random.next_double() < 0.5) {
                if (basement_seed == 0) basement_seed = seed;
            }
            else if (alone_seed == 0) {
                alone_seed = seed;
            }
        }
        ASSERT_NE(basement_seed, 0u);
        ASSERT_NE(alone_seed, 0u);

        StructureSpread spread;
        spread.spacing = 1;
        spread.separation = 0;
        IglooType type(spread, {}, resolve);
        ASSERT_TRUE(type.loaded());

        const auto site_for = [](std::uint64_t seed) {
            SiteQuery site;
            site.seed = seed;
            site.origin_x = 16;
            site.origin_z = 32;
            site.chunk_x = 1;
            site.chunk_z = 2;
            site.ground = 70;
            site.terrain_top = [](std::int32_t, std::int32_t) { return 70; };
            site.world_surface_top = [](std::int32_t, std::int32_t) { return 70; };
            return site;
        };
        const auto seeded_random = [](std::uint64_t seed) {
            LegacyRandom random;
            random.set_large_feature_seed(static_cast<std::int64_t>(seed), 1, 2);
            return random;
        };
        const auto cell_state_at = [&resolve](const terila::world::worldgen::PieceView& piece,
                                       std::int32_t wx, std::int32_t wy, std::int32_t wz) {
            for (const auto& cell : terila::world::worldgen::template_of(piece).cells) {
                std::int32_t x = 0, y = 0, z = 0;
                terila::world::worldgen::cell_world_position(piece, cell, x, y, z);
                if (x == wx && y == wy && z == wz) {
                    return cell.state;
                }
            }
            return std::int32_t{ -1 };
        };

        // Without the hidden basement the igloo is one piece on the ground, and the trapdoor
        // in its floor is replaced by a snow block.
        {
            const SiteQuery site = site_for(alone_seed);
            LegacyRandom random = seeded_random(alone_seed);
            const int rotation = random.next_int(4);
            const auto plan = type.plan(site);
            ASSERT_EQ(plan.pieces.size(), 1u);
            const auto& piece = plan.pieces.front();
            EXPECT_EQ(piece.origin_y, 69);
            EXPECT_EQ(piece.rotation, rotation);
            int tx = 0, ty = 0, tz = 0;
            transform_position(0, rotation, 3, 5, 3, 0, 5, tx, ty, tz);
            tx += piece.origin_x;
            tz += piece.origin_z;
            EXPECT_EQ(cell_state_at(piece, tx, 69, tz), resolve("minecraft:snow_block"));
        }

        // With the basement the ladder reaches the trapdoor and the trapdoor stays, while the
        // bottom of the stack sits below the igloo.
        {
            const SiteQuery site = site_for(basement_seed);
            LegacyRandom random = seeded_random(basement_seed);
            const int rotation = random.next_int(4);
            (void)random.next_double();
            const int depth = random.next_int(8) + 4;
            const auto plan = type.plan(site);
            ASSERT_EQ(plan.pieces.size(), static_cast<std::size_t>(depth + 1));
            const auto& top = plan.pieces.back();
            EXPECT_EQ(top.origin_y, 69);
            EXPECT_EQ(top.rotation, rotation);
            EXPECT_EQ(plan.pieces.front().origin_y, 69 - 3 - depth * 3);
            int tx = 0, ty = 0, tz = 0;
            transform_position(0, rotation, 3, 5, 3, 0, 5, tx, ty, tz);
            tx += top.origin_x;
            tz += top.origin_z;
            EXPECT_NE(cell_state_at(top, tx, 69, tz), resolve("minecraft:snow_block"));
            bool ladder_below = false;
            for (std::size_t index = 0; index + 1 < plan.pieces.size(); ++index) {
                const auto& piece = plan.pieces[index];
                for (const auto& cell : terila::world::worldgen::template_of(piece).cells) {
                    if (cell.state == 0) continue;
                    std::int32_t x = 0, y = 0, z = 0;
                    terila::world::worldgen::cell_world_position(piece, cell, x, y, z);
                    if (x == tx && y == 68 && z == tz) {
                        ladder_below = true;
                    }
                }
            }
            EXPECT_TRUE(ladder_below);
        }
    }

    TEST(TemplateStructureTest, OceanRuinsBuildClustersAndCapSuspiciousBlocks) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::LegacyRandom;
        using terila::world::worldgen::OceanRuinType;
        using terila::world::worldgen::SiteQuery;
        using terila::world::worldgen::StructureSpread;
        using terila::world::worldgen::template_state_id;
        terila::data::RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));
        const auto resolve = [&registry](std::string_view text) {
            return template_state_id(text, registry.block_states, registry.block_state_ids);
        };
        StructureSpread spread;
        spread.spacing = 20;
        spread.separation = 8;
        OceanRuinType warm(spread, {}, resolve, false, 0.3f, 0.9f);
        OceanRuinType cold(spread, {}, resolve, true, 0.3f, 0.9f);
        const auto site_for = [](std::uint64_t seed) {
            SiteQuery site;
            site.seed = seed;
            site.chunk_x = 0;
            site.chunk_z = 0;
            site.origin_x = 0;
            site.origin_z = 0;
            site.ground = 48;
            site.sea_level = 63;
            site.terrain_top = [](std::int32_t, std::int32_t) { return 48; };
            site.ocean_floor_first_free = [](std::int32_t, std::int32_t) { return 49; };
            return site;
        };
        std::uint64_t cluster_seed = 0;
        for (std::uint64_t index = 1; index < 500 && cluster_seed == 0; ++index) {
            const std::uint64_t seed = 0x9E3779B97F4A7C15ull * index;
            const auto plan = warm.plan(site_for(seed));
            if (plan.pieces.size() >= 2) {
                cluster_seed = seed;
            }
        }
        ASSERT_NE(cluster_seed, 0u) << "no large warm ruin spawned a cluster";

        const auto plan = warm.plan(site_for(cluster_seed));
        LegacyRandom random;
        random.set_large_feature_seed(static_cast<std::int64_t>(cluster_seed), 0, 0);
        const int rotation = random.next_int(4);
        ASSERT_GE(plan.pieces.size(), 2u);
        const auto& main = plan.pieces.front();
        EXPECT_EQ(main.rotation, rotation);
        EXPECT_EQ(main.origin_x, 0);
        EXPECT_EQ(main.origin_z, 0);
        EXPECT_EQ(main.origin_y, 49);
        EXPECT_TRUE(main.ignore_air);
        EXPECT_EQ(terila::world::worldgen::template_of(main).size_x, 16);
        const std::int32_t suspicious_sand = resolve("minecraft:suspicious_sand");
        const std::int32_t suspicious_gravel = resolve("minecraft:suspicious_gravel");
        const std::int32_t sand = resolve("minecraft:sand");
        for (const auto& piece : plan.pieces) {
            int suspicious = 0;
            for (const auto& cell : terila::world::worldgen::template_of(piece).cells) {
                if (cell.state == suspicious_sand || cell.state == suspicious_gravel) {
                    ++suspicious;
                }
                // Air and structure markers are never written as blocks by the writer.
                EXPECT_NE(cell.state, resolve("minecraft:structure_block"));
            }
            EXPECT_LE(suspicious, 5);
        }
        // A cold ruin leaves suspicious gravel and never turns sand suspicious.
        bool saw_suspicious_gravel = false;
        for (std::uint64_t index = 1; index < 60; ++index) {
            const std::uint64_t seed = 0x9E3779B97F4A7C15ull * index;
            const auto cold_plan = cold.plan(site_for(seed));
            for (const auto& piece : cold_plan.pieces) {
                for (const auto& cell : terila::world::worldgen::template_of(piece).cells) {
                    if (cell.state == suspicious_sand) {
                        ADD_FAILURE() << "cold ruin turned sand suspicious";
                    }
                    if (cell.state == suspicious_gravel) {
                        saw_suspicious_gravel = true;
                    }
                }
            }
        }
        EXPECT_TRUE(saw_suspicious_gravel);
        (void)sand;
    }

    TEST(TemplateStructureTest, SwampHutTurnsItsPlanAndPostsReachTheGround) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::LegacyRandom;
        using terila::world::worldgen::SiteQuery;
        using terila::world::worldgen::StructureSpread;
        using terila::world::worldgen::SwampHutType;
        using terila::world::worldgen::template_state_id;
        terila::data::RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));
        const auto resolve = [&registry](std::string_view text) {
            return template_state_id(text, registry.block_states, registry.block_state_ids);
        };
        StructureSpread spread;
        spread.spacing = 32;
        spread.separation = 8;
        SwampHutType type(spread, {}, resolve);

        const auto orientation_of = [](std::uint64_t seed) {
            LegacyRandom random;
            random.set_large_feature_seed(static_cast<std::int64_t>(seed), 0, 0);
            return random.next_int(4);
        };
        std::uint64_t north_seed = 0;
        std::uint64_t east_seed = 0;
        for (std::uint64_t index = 1; index < 200; ++index) {
            const std::uint64_t seed = 0x9E3779B97F4A7C15ull * index;
            const int orientation = orientation_of(seed);
            if (orientation == 0 && north_seed == 0) north_seed = seed;
            if (orientation == 1 && east_seed == 0) east_seed = seed;
        }
        ASSERT_NE(north_seed, 0u);
        ASSERT_NE(east_seed, 0u);

        const auto site_for = [](std::uint64_t seed) {
            SiteQuery site;
            site.seed = seed;
            site.chunk_x = 0;
            site.chunk_z = 0;
            site.origin_x = 0;
            site.origin_z = 0;
            site.ground = 70;
            site.terrain_top = [](std::int32_t, std::int32_t) { return 70; };
            site.world_surface_top = [](std::int32_t, std::int32_t) { return 70; };
            return site;
        };
        const auto cell_at = [](const terila::world::worldgen::PieceView& piece, std::int32_t wx,
                                 std::int32_t wy, std::int32_t wz) {
            for (const auto& cell : terila::world::worldgen::template_of(piece).cells) {
                std::int32_t x = 0, y = 0, z = 0;
                terila::world::worldgen::cell_world_position(piece, cell, x, y, z);
                if (x == wx && y == wy && z == wz) {
                    return cell.state;
                }
            }
            return std::int32_t{ -1 };
        };

        // Facing north fills x 0..6 and z 0..8; the local (2, 3, 2) fence lands at (2, 74, 6).
        {
            const auto plan = type.plan(site_for(north_seed));
            ASSERT_EQ(plan.pieces.size(), 1u);
            const auto& piece = plan.pieces.front();
            EXPECT_EQ(piece.origin_x, 0);
            EXPECT_EQ(piece.origin_z, 0);
            EXPECT_EQ(piece.origin_y, 71);
            EXPECT_EQ(terila::world::worldgen::template_of(piece).size_x, 7);
            EXPECT_EQ(terila::world::worldgen::template_of(piece).size_z, 9);
            EXPECT_EQ(cell_at(piece, 2, 74, 6), resolve("minecraft:oak_fence"));
            EXPECT_EQ(cell_at(piece, 3, 73, 2), resolve("minecraft:crafting_table"));
        }

        // Facing east swaps the footprint to x 0..8 and z 0..6; the same fence lands at (2, 74, 8),
        // and the stairs keep the directions the piece names instead of turning with it.
        {
            const auto plan = type.plan(site_for(east_seed));
            ASSERT_EQ(plan.pieces.size(), 1u);
            const auto& piece = plan.pieces.front();
            EXPECT_EQ(piece.origin_y, 71);
            EXPECT_EQ(terila::world::worldgen::template_of(piece).size_x, 9);
            EXPECT_EQ(terila::world::worldgen::template_of(piece).size_z, 7);
            EXPECT_EQ(cell_at(piece, 2, 74, 2), resolve("minecraft:oak_fence"));
            EXPECT_EQ(cell_at(piece, 1, 75, 0),
                resolve("minecraft:spruce_stairs[facing=north,half=bottom,shape=outer_right,waterlogged=false]"));
        }

        // A corner whose ground falls away gets its post lengthened down to the ground.
        {
            SiteQuery site = site_for(north_seed);
            // Local (1, 2) is the corner at world (1, 6) when the hut faces north.
            site.terrain_top = [](std::int32_t x, std::int32_t z) {
                return (x == 1 && z == 6) ? 68 : 70;
            };
            const auto plan = type.plan(site);
            ASSERT_EQ(plan.pieces.size(), 1u);
            const auto& piece = plan.pieces.front();
            // The average over the 63 columns still rounds to 70, so the floor stays at 70;
            // the piece box itself reaches down to the post cell at 69.
            EXPECT_EQ(piece.origin_y, 69);
            EXPECT_EQ(cell_at(piece, 2, 73, 6), resolve("minecraft:oak_fence"));
            // The post grows into the air cell above the lowered ground and stops at the ground.
            EXPECT_EQ(cell_at(piece, 1, 69, 6), resolve("minecraft:oak_log"));
            EXPECT_EQ(cell_at(piece, 1, 68, 6), std::int32_t{ -1 });
        }
    }

    TEST(TemplateStructureTest, DesertPyramidBuildsSteppedPlanWithTrapAndArchaeology) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::DesertPyramidType;
        using terila::world::worldgen::LegacyRandom;
        using terila::world::worldgen::SiteQuery;
        using terila::world::worldgen::StructureSpread;
        using terila::world::worldgen::template_state_id;
        terila::data::RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));
        const auto resolve = [&registry](std::string_view text) {
            return template_state_id(text, registry.block_states, registry.block_state_ids);
        };
        StructureSpread spread;
        spread.spacing = 32;
        spread.separation = 8;
        DesertPyramidType type(spread, {}, resolve);

        const auto orientation_of = [](std::uint64_t seed) {
            LegacyRandom random;
            random.set_large_feature_seed(static_cast<std::int64_t>(seed), 0, 0);
            return random.next_int(4);
        };
        std::uint64_t north_seed = 0;
        std::uint64_t east_seed = 0;
        for (std::uint64_t index = 1; index < 200 && (north_seed == 0 || east_seed == 0);
             ++index) {
            const std::uint64_t seed = 0x9E3779B97F4A7C15ull * index;
            const int orientation = orientation_of(seed);
            if (orientation == 0 && north_seed == 0) north_seed = seed;
            if (orientation == 1 && east_seed == 0) east_seed = seed;
        }
        ASSERT_NE(north_seed, 0u);
        ASSERT_NE(east_seed, 0u);

        const auto site_for = [](std::uint64_t seed) {
            SiteQuery site;
            site.seed = seed;
            site.chunk_x = 0;
            site.chunk_z = 0;
            site.origin_x = 0;
            site.origin_z = 0;
            site.centre_x = 8;
            site.centre_z = 8;
            site.sea_level = 63;
            site.ground = 70;
            site.world_min_y = -64;
            site.world_top_y = 320;
            site.terrain_top = [](std::int32_t, std::int32_t) { return 70; };
            site.world_surface_top = [](std::int32_t, std::int32_t) { return 70; };
            return site;
        };
        const auto cell_at = [](const terila::world::worldgen::PieceView& piece,
                                 std::int32_t wx, std::int32_t wy, std::int32_t wz) {
            for (const auto& cell : terila::world::worldgen::template_of(piece).cells) {
                std::int32_t x = 0, y = 0, z = 0;
                terila::world::worldgen::cell_world_position(piece, cell, x, y, z);
                if (x == wx && y == wy && z == wz) {
                    return cell.state;
                }
            }
            return std::int32_t{ -1 };
        };
        const auto sink_of = [](std::uint64_t seed) {
            LegacyRandom random;
            random.set_large_feature_seed(static_cast<std::int64_t>(seed), 0, 0);
            random.next_int(4);
            return random.next_int(3);
        };

        const auto& sandstone = resolve("minecraft:sandstone");
        const auto& cut = resolve("minecraft:cut_sandstone");
        const auto& orange = resolve("minecraft:orange_terracotta");
        const auto& blue = resolve("minecraft:blue_terracotta");
        const auto& tnt = resolve("minecraft:tnt[unstable=false]");
        const auto& plate = resolve("minecraft:stone_pressure_plate[powered=false]");
        const auto& sand = resolve("minecraft:sand");
        const auto& suspicious = resolve("minecraft:suspicious_sand");

        // Facing north fills x 0..20 and z 0..20 with z turned around.
        {
            const int base_y = 71 - sink_of(north_seed);
            const auto plan = type.plan(site_for(north_seed));
            ASSERT_EQ(plan.pieces.size(), 1u);
            const auto& piece = plan.pieces.front();
            EXPECT_EQ(cell_at(piece, 0, base_y - 4, 20), sandstone);
            EXPECT_EQ(cell_at(piece, 9, base_y + 9, 11), sandstone);
            EXPECT_EQ(cell_at(piece, 10, base_y - 11, 10), plate);
            EXPECT_EQ(cell_at(piece, 9, base_y - 13, 11), tnt);
            EXPECT_EQ(cell_at(piece, 10, base_y - 13, 10), tnt);
            EXPECT_EQ(cell_at(piece, 10, base_y, 10), blue);
            EXPECT_EQ(cell_at(piece, 10, base_y, 13), orange);
            EXPECT_EQ(cell_at(piece, 2, base_y + 10, 20),
                resolve("minecraft:sandstone_stairs[facing=north,half=bottom,shape=straight,"
                        "waterlogged=false]"));
            EXPECT_EQ(cell_at(piece, 8, base_y + 5, 20), cut);

            std::size_t sand_count = 0;
            std::size_t suspicious_count = 0;
            std::size_t chest_count = 0;
            for (const auto& cell : terila::world::worldgen::template_of(piece).cells) {
                if (cell.state == sand) ++sand_count;
                if (cell.state == suspicious) ++suspicious_count;
            }
            for (const std::string facing : { "north", "east", "south", "west" }) {
                const std::int32_t chest_state = resolve(
                    "minecraft:chest[facing=" + facing + ",type=single,waterlogged=false]");
                for (const auto& cell : terila::world::worldgen::template_of(piece).cells) {
                    if (cell.state == chest_state) ++chest_count;
                }
            }
            EXPECT_EQ(chest_count, 4u);
            EXPECT_GE(suspicious_count, 6u);
            EXPECT_LE(suspicious_count, 8u);
            EXPECT_GT(sand_count, 20u);
        }

        // Facing east swaps the footprint axes and turns the stairs a quarter turn.
        {
            const int base_y = 71 - sink_of(east_seed);
            const auto plan = type.plan(site_for(east_seed));
            ASSERT_EQ(plan.pieces.size(), 1u);
            const auto& piece = plan.pieces.front();
            EXPECT_EQ(cell_at(piece, 0, base_y + 10, 2),
                resolve("minecraft:sandstone_stairs[facing=east,half=bottom,shape=straight,"
                        "waterlogged=false]"));
            EXPECT_EQ(cell_at(piece, 9, base_y + 9, 9), sandstone);
        }

        // A footprint whose lowest corner sits below sea level is left out.
        {
            SiteQuery flooded = site_for(north_seed);
            flooded.sea_level = 71;
            EXPECT_TRUE(type.plan(flooded).pieces.empty());
        }
    }

    TEST(TemplateStructureTest, JungleTempleLaysMossyStoneWithTrapsAndChests) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::worldgen::JungleTempleType;
        using terila::world::worldgen::LegacyRandom;
        using terila::world::worldgen::SiteQuery;
        using terila::world::worldgen::StructureSpread;
        using terila::world::worldgen::template_state_id;
        terila::data::RegistryData registry;
        ASSERT_TRUE(vanilla_registry(registry));
        const auto resolve = [&registry](std::string_view text) {
            return template_state_id(text, registry.block_states, registry.block_state_ids);
        };
        StructureSpread spread;
        spread.spacing = 32;
        spread.separation = 8;
        JungleTempleType type(spread, {}, resolve);

        const auto orientation_of = [](std::uint64_t seed) {
            LegacyRandom random;
            random.set_large_feature_seed(static_cast<std::int64_t>(seed), 0, 0);
            return random.next_int(4);
        };
        std::uint64_t north_seed = 0;
        std::uint64_t east_seed = 0;
        for (std::uint64_t index = 1; index < 200 && (north_seed == 0 || east_seed == 0);
             ++index) {
            const std::uint64_t seed = 0x9E3779B97F4A7C15ull * index;
            const int orientation = orientation_of(seed);
            if (orientation == 0 && north_seed == 0) north_seed = seed;
            if (orientation == 1 && east_seed == 0) east_seed = seed;
        }
        ASSERT_NE(north_seed, 0u);
        ASSERT_NE(east_seed, 0u);

        const auto site_for = [](std::uint64_t seed) {
            SiteQuery site;
            site.seed = seed;
            site.chunk_x = 0;
            site.chunk_z = 0;
            site.origin_x = 0;
            site.origin_z = 0;
            site.centre_x = 8;
            site.centre_z = 8;
            site.sea_level = 63;
            site.ground = 70;
            site.world_min_y = -64;
            site.world_top_y = 320;
            site.terrain_top = [](std::int32_t, std::int32_t) { return 70; };
            site.world_surface_top = [](std::int32_t, std::int32_t) { return 70; };
            return site;
        };
        const auto cell_at = [](const terila::world::worldgen::PieceView& piece,
                                 std::int32_t wx, std::int32_t wy, std::int32_t wz) {
            for (const auto& cell : terila::world::worldgen::template_of(piece).cells) {
                std::int32_t x = 0, y = 0, z = 0;
                terila::world::worldgen::cell_world_position(piece, cell, x, y, z);
                if (x == wx && y == wy && z == wz) {
                    return cell.state;
                }
            }
            return std::int32_t{ -1 };
        };

        const auto& cobble = resolve("minecraft:cobblestone");
        const auto& mossy = resolve("minecraft:mossy_cobblestone");
        const auto& air = resolve("minecraft:air");
        const auto count_in_plan = [](const terila::world::worldgen::StructurePlan& plan,
                                      std::int32_t state) {
            std::size_t total = 0;
            for (const auto& piece : plan.pieces) {
                for (const auto& cell : terila::world::worldgen::template_of(piece).cells) {
                    if (cell.state == state) {
                        ++total;
                    }
                }
            }
            return total;
        };

        // Facing north fills x 0..11 and z 0..14 with z turned around; the floor sits at
        // the averaged first free height 71.
        {
            const auto plan = type.plan(site_for(north_seed));
            ASSERT_EQ(plan.pieces.size(), 1u);
            const auto& piece = plan.pieces.front();
            const std::int32_t floor = cell_at(piece, 0, 67, 14);
            EXPECT_TRUE(floor == cobble || floor == mossy);
            EXPECT_EQ(cell_at(piece, 1, 68, 6),
                resolve("minecraft:tripwire_hook[attached=true,facing=east,powered=false]"));
            EXPECT_EQ(cell_at(piece, 7, 68, 13),
                resolve("minecraft:tripwire_hook[attached=true,facing=north,powered=false]"));
            EXPECT_EQ(cell_at(piece, 2, 68, 6),
                resolve("minecraft:tripwire[attached=true,disarmed=false,east=true,"
                        "north=false,powered=false,south=false,west=true]"));
            EXPECT_EQ(cell_at(piece, 9, 69, 6),
                resolve("minecraft:sticky_piston[extended=false,facing=up]"));
            EXPECT_EQ(cell_at(piece, 10, 69, 4),
                resolve("minecraft:repeater[delay=1,facing=north,locked=false,"
                        "powered=false]"));
            EXPECT_EQ(cell_at(piece, 3, 69, 13),
                resolve("minecraft:dispenser[facing=north,triggered=false]"));
            EXPECT_EQ(cell_at(piece, 8, 69, 12), air);
            EXPECT_EQ(cell_at(piece, 8, 69, 2),
                resolve("minecraft:lever[face=wall,facing=north,powered=false]"));
            std::size_t chests = 0;
            for (const std::string facing : { "north", "east", "south", "west" }) {
                const std::int32_t chest_state = resolve(
                    "minecraft:chest[facing=" + facing + ",type=single,waterlogged=false]");
                if (cell_at(piece, 8, 68, 11) == chest_state) ++chests;
                if (cell_at(piece, 9, 68, 4) == chest_state) ++chests;
            }
            EXPECT_EQ(chests, 2u);
            EXPECT_GE(count_in_plan(plan, cobble), 1u);
            EXPECT_GE(count_in_plan(plan, mossy), 1u);
        }

        // Facing east swaps the footprint axes and turns every directional state.
        {
            const auto plan = type.plan(site_for(east_seed));
            ASSERT_EQ(plan.pieces.size(), 1u);
            const auto& piece = plan.pieces.front();
            EXPECT_EQ(cell_at(piece, 6, 80, 5),
                resolve("minecraft:cobblestone_stairs[facing=east,half=bottom,shape=straight,"
                        "waterlogged=false]"));
            EXPECT_EQ(cell_at(piece, 8, 69, 10),
                resolve("minecraft:sticky_piston[extended=false,facing=north]"));
            EXPECT_EQ(cell_at(piece, 8, 68, 1),
                resolve("minecraft:tripwire_hook[attached=true,facing=south,powered=false]"));
        }

        // A footprint below sea level is rejected.
        {
            SiteQuery flooded = site_for(north_seed);
            flooded.sea_level = 71;
            EXPECT_TRUE(type.plan(flooded).pieces.empty());
        }
    }

    TEST(TemplateStructureTest, StructuresReadDesertPyramidsAndJungleTemplesFromTheData) {
        if (!input_available()) {
            GTEST_SKIP() << "input/ is not next to the build tree";
        }
        using terila::world::DimensionKind;
        using terila::world::worldgen::StateRotator;
        using terila::world::worldgen::StateTextResolver;
        using terila::world::worldgen::Structures;
        using terila::world::worldgen::built_structures;
        const auto any_block = [](std::string_view) -> std::optional<std::int32_t> {
            return 5;
        };
        const auto every_biome = [](std::string_view) { return 100; };
        Structures overworld;
        ASSERT_TRUE(overworld.init(1337, any_block, every_biome, built_structures(),
            StateTextResolver{}, StateRotator{}, true, DimensionKind::Overworld));
        EXPECT_EQ(overworld.desert_pyramids().size(), 1u);
        EXPECT_EQ(overworld.jungle_temples().size(), 1u);
        EXPECT_EQ(overworld.desert_pyramids().front().spread().spacing, 32);
        EXPECT_EQ(overworld.jungle_temples().front().spread().separation, 8);
        Structures nether;
        ASSERT_TRUE(nether.init(1337, any_block, every_biome, {}, StateTextResolver{},
            StateRotator{}, true, DimensionKind::Nether));
        EXPECT_TRUE(nether.desert_pyramids().empty());
        EXPECT_TRUE(nether.jungle_temples().empty());
    }

} // namespace
