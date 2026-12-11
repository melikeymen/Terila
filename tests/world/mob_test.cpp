#include <gtest/gtest.h>

#include "entity/boat.hpp"
#include "entity/entity_table.hpp"
#include "entity/experience_bottle.hpp"
#include "entity/item_drop.hpp"
#include "entity/mob.hpp"
#include "entity/population.hpp"
#include "world/world_clock.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace entity = terila::entity;
namespace data = terila::entity::data;
namespace world = terila::world;

// The mob table is read from input/ now, so a checkout without it has no mobs to test.
#define SKIP_WITHOUT_MOB_DATA() \
    if (data::mobs().empty()) GTEST_SKIP() << "input/ is not next to the build tree"

namespace {

    // Flat ground at y=64 with no water anywhere.
    void make_manager(entity::MobManager& mobs) {
        mobs.set_ground_resolver([](double, double) { return 64.0; });
        mobs.set_water_resolver([](double, double) { return false; });
    }

    entity::SpawnWorld flat_world(int biome,
        entity::SpawnBlock ground = entity::SpawnBlock::Soil, bool water = false) {
        entity::SpawnWorld world_view;
        world_view.biome_index = [biome](std::int32_t, std::int32_t) { return biome; };
        world_view.surface_y = [](std::int32_t, std::int32_t) { return 64; };
        world_view.is_water = [water](std::int32_t, std::int32_t) { return water; };
        world_view.block_light = [](std::int32_t, std::int32_t, std::int32_t) { return 0; };
        world_view.sky_light = [](std::int32_t, std::int32_t, std::int32_t) { return 15; };
        world_view.block_kind = [ground, water](std::int32_t, std::int32_t y, std::int32_t) {
            if (water) {
                return y <= 64 ? entity::SpawnBlock::Water : entity::SpawnBlock::Air;
            }
            if (y < 63) return entity::SpawnBlock::Solid;
            if (y == 63) return ground;
            return entity::SpawnBlock::Air;
            };
        return world_view;
    }

    // Fills a flat plains world around a five by five grid of players, one tick at a time,
    // with nothing but the difficulty, the world's age and the moon to tell the runs apart.
    void run_the_cycle(entity::MobManager& mobs, entity::Difficulty difficulty,
        std::int64_t game_time, float moon) {
        entity::Population spawner;
        spawner.set_world(flat_world(world::terrain::kPlains));
        spawner.set_difficulty(difficulty);
        spawner.set_game_time(game_time);
        spawner.set_moon_brightness(moon);

        std::vector<entity::PlayerPos> players;
        for (int i = 0; i < 5; ++i) {
            for (int j = 0; j < 5; ++j) {
                entity::PlayerPos player;
                player.x = static_cast<double>(i) * 64.0;
                player.y = 64.0;
                player.z = static_cast<double>(j) * 64.0;
                player.id = static_cast<std::int32_t>(players.size()) + 1;
                players.push_back(player);
            }
        }

        std::uint32_t rng = 0x51A5E5u;
        for (int tick = 0; tick < 300; ++tick) {
            spawner.tick(mobs, players, true, rng);
        }
    }

    std::size_t count_monsters(const entity::MobManager& mobs, bool armoured_only) {
        return static_cast<std::size_t>(std::count_if(mobs.mobs().begin(), mobs.mobs().end(),
            [armoured_only](const entity::Mob& mob) {
                if (mob.category() != data::MobCategory::Monster) {
                    return false;
                }
                return !armoured_only || (mob.spec != nullptr && mob.armor > mob.spec->armor);
            }));
    }

} // namespace

// A catalog built from two small files takes every number from them: the size and category
// from the entity file, the attributes, goals and food from the trait file.
TEST(MobDataTest, TheCatalogIsBuiltFromTheFiles) {

    const std::string_view entities = R"({
        "data": [ { "id": "minecraft:zombie", "width": 7.5, "height": 9.5,
                    "category": "creature" } ] })";
    const std::string_view traits = R"({
        "goals": [ { "kind": "MeleeAttackGoal", "priority": 2, "speed": 1.0,
                     "target": "Player" } ],
        "food": [],
        "data": [ { "id": "minecraft:zombie", "max_health": 41.0, "movement_speed": 0.31,
                    "attack_damage": 9.0, "follow_range": 12.0, "armor": 5.0,
                    "placement": "InWater", "light": "Bright",
                    "goal_begin": 0, "goal_count": 1, "food_begin": 0, "food_count": 0 } ] })";

    data::MobCatalog catalog;
    const auto loaded = data::apply_mob_data(entities, traits, catalog);
    EXPECT_TRUE(loaded.error.empty()) << loaded.error;
    ASSERT_EQ(catalog.mobs.size(), 1u);
    ASSERT_EQ(catalog.goals.size(), 1u);

    const auto& zombie = catalog.mobs.front();
    EXPECT_EQ(zombie.id, "minecraft:zombie");
    EXPECT_FLOAT_EQ(zombie.width, 7.5f);
    EXPECT_FLOAT_EQ(zombie.height, 9.5f);
    EXPECT_FLOAT_EQ(zombie.max_health, 41.0f);
    EXPECT_FLOAT_EQ(zombie.attack_damage, 9.0f);
    EXPECT_FLOAT_EQ(zombie.armor, 5.0f);
    EXPECT_EQ(zombie.category, data::MobCategory::Creature);
    EXPECT_EQ(zombie.placement, data::SpawnPlacement::InWater);
    EXPECT_EQ(zombie.light, data::SpawnLight::Bright);
    EXPECT_EQ(catalog.goals.front().kind, "MeleeAttackGoal");
    EXPECT_EQ(catalog.goals.front().target, "Player");
}

// The spawn lists come from the biome file, grouped by the category the spawner asks for.
TEST(MobDataTest, BiomeSpawnsAreBuiltFromTheBiomeFile) {

    const std::string_view biomes = R"({
        "data": [ { "id": "minecraft:plains", "data": { "attributes": {
            "minecraft:gameplay/natural_mob_spawns": { "argument": { "spawns_by_category": {
                "creature": [ { "type": "minecraft:cow", "weight": 8,
                                 "count": { "min_inclusive": 2, "max_inclusive": 3 } } ],
                "monster": [ { "type": "minecraft:zombie", "weight": 95,
                                "count": 4 } ] } } } } } } ] })";

    data::MobCatalog catalog;
    ASSERT_EQ(data::apply_biome_spawns(biomes, catalog), 1u);
    ASSERT_EQ(catalog.biome_lists.size(), 1u);
    ASSERT_EQ(catalog.biome_spawns.size(), 2u);

    const auto& list = catalog.biome_lists.front();
    EXPECT_EQ(list.id, "minecraft:plains");
    EXPECT_EQ(list.count, 2u);
    EXPECT_EQ(catalog.biome_spawns[list.begin].category, "creature");
    EXPECT_EQ(catalog.biome_spawns[list.begin].type, "minecraft:cow");
    EXPECT_EQ(catalog.biome_spawns[list.begin].min_count, 2u);
    EXPECT_EQ(catalog.biome_spawns[list.begin].max_count, 3u);
    EXPECT_EQ(catalog.biome_spawns[list.begin + 1].category, "monster");
    EXPECT_EQ(catalog.biome_spawns[list.begin + 1].min_count, 4u);
    EXPECT_EQ(catalog.biome_spawns[list.begin + 1].max_count, 4u);
}

TEST(MobDataTest, AttributesComeFromTheGameData) {
    SKIP_WITHOUT_MOB_DATA();

    EXPECT_GT(data::mobs().size(), 80u);
    EXPECT_GT(data::goals().size(), 400u);

    const auto* cow = data::find_mob("minecraft:cow");
    ASSERT_NE(cow, nullptr);
    EXPECT_FLOAT_EQ(cow->max_health, 10.0f);
    EXPECT_FLOAT_EQ(cow->movement_speed, 0.2f);
    EXPECT_EQ(cow->category, data::MobCategory::Creature);

    const auto* zombie = data::find_mob_by_name("zombie");
    ASSERT_NE(zombie, nullptr);
    EXPECT_EQ(std::string(zombie->id), "minecraft:zombie");
    EXPECT_FLOAT_EQ(zombie->max_health, 20.0f);
    EXPECT_FLOAT_EQ(zombie->attack_damage, 3.0f);
    EXPECT_FLOAT_EQ(zombie->follow_range, 35.0f);
    EXPECT_FLOAT_EQ(zombie->armor, 2.0f);
    EXPECT_EQ(zombie->category, data::MobCategory::Monster);

    EXPECT_EQ(data::find_mob("minecraft:not_a_mob"), nullptr);
}

TEST(MobDataTest, GoalsAreRegisteredWithVanillaPriorities) {
    SKIP_WITHOUT_MOB_DATA();

    const auto* zombie = data::find_mob("minecraft:zombie");
    ASSERT_NE(zombie, nullptr);
    ASSERT_GT(zombie->goal_count, 0);

    bool melee = false;
    int previous = -1;
    for (int i = 0; i < zombie->goal_count; ++i) {
        const auto& goal = data::goals()[zombie->goal_begin + i];
        if (goal.kind == "MeleeAttackGoal" || goal.kind == "ZombieAttackGoal") {
            melee = true;
        }
        EXPECT_GE(goal.priority, previous) << "goals are stored in priority order";
        previous = goal.priority;
    }
    EXPECT_TRUE(melee) << "a zombie walks up to its target";
}

TEST(BiomeSpawnTest, ListsAreTheGamesOwnSpawns) {
    SKIP_WITHOUT_MOB_DATA();

    const auto* plains = data::find_biome_spawns("minecraft:plains");
    ASSERT_NE(plains, nullptr);
    EXPECT_GT(plains->count, 0);
    EXPECT_EQ(data::find_biome_spawns("minecraft:not_a_biome"), nullptr);

    bool cow = false;
    bool zombie = false;
    for (int i = 0; i < plains->count; ++i) {
        const auto& entry = data::biome_spawns()[plains->begin + i];
        EXPECT_GT(entry.weight, 0);
        EXPECT_GE(entry.max_count, entry.min_count);
        if (entry.type == "minecraft:cow") cow = true;
        if (entry.type == "minecraft:zombie") zombie = true;
    }
    EXPECT_TRUE(cow);
    EXPECT_TRUE(zombie);
    EXPECT_EQ(entity::Population::max_instances(data::MobCategory::Creature), 10);
    EXPECT_EQ(entity::Population::max_instances(data::MobCategory::Monster), 70);
    EXPECT_EQ(entity::Population::max_instances(data::MobCategory::WaterAmbient), 20);
    EXPECT_EQ(entity::Population::max_instances(data::MobCategory::WaterCreature), 5);
    EXPECT_EQ(entity::Population::max_instances(data::MobCategory::Misc), -1);
}

TEST(MobTest, SpawnUsesTheSpecAndStandsOnTheGround) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 10.0, 20.0));
    EXPECT_FALSE(mobs.spawn("minecraft:not_a_mob", 0.0, 0.0));

    ASSERT_EQ(mobs.mobs().size(), 1u);
    const auto& cow = mobs.mobs().front();
    EXPECT_EQ(cow.type_name, "minecraft:cow");
    EXPECT_DOUBLE_EQ(cow.health, 10.0);
    EXPECT_DOUBLE_EQ(cow.y, 64.0);
    EXPECT_TRUE(cow.on_ground);
}

TEST(MobTest, TheSpecialMultiplierDecidesWhatAMonsterSpawnsWearing) {
    SKIP_WITHOUT_MOB_DATA();

    // Zombies come with two armour points of their own; anything above that was handed to
    // them at spawn. Four effective difficulty is where the special multiplier reaches one,
    // and below two it is zero, so nothing is ever geared there.
    const auto armoured = [](float effective) {
        entity::MobManager mobs;
        make_manager(mobs);
        const entity::ThreatLevel level{ entity::Difficulty::Hard, effective };
        for (int i = 0; i < 500; ++i) {
            mobs.spawn_at("minecraft:zombie", static_cast<double>(i), 64.0, 0.0, false,
                false, level);
        }
        int count = 0;
        int worst = 0;
        for (const auto& mob : mobs.mobs()) {
            const auto points = static_cast<int>(mob.armor - mob.spec->armor);
            if (points > 0) {
                ++count;
                worst = std::max(worst, points);
            }
        }
        EXPECT_LE(worst, 15) << "a full diamond set is the most a spawn carries";
        return count;
    };

    EXPECT_EQ(armoured(1.5f), 0) << "a fresh normal world arms nobody";
    // Fifteen percent of five hundred is seventy five; the bounds are wide enough that only
    // a change to the rule moves them.
    EXPECT_GT(armoured(4.0f), 40);
    EXPECT_LT(armoured(4.0f), 110);
}

TEST(MobTest, AMobWalksWhereItIsLooking) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 0.0, 0.0));

    // Entity.getInputVector turns yaw 0 into +Z, 90 into -X and 180 into -Z. A mob that
    // walks in the direction it reports has to move along that vector every single tick.
    for (int tick = 0; tick < 240; ++tick) {
        const auto before = mobs.mobs().front();
        mobs.tick({});
        const auto& cow = mobs.mobs().front();
        const double dx = cow.x - before.x;
        const double dz = cow.z - before.z;
        if (std::abs(dx) + std::abs(dz) < 1e-9) {
            continue;
        }
        constexpr double kPi = 3.14159265358979323846;
        const double radians = static_cast<double>(cow.yaw) * kPi / 180.0;
        const double facing_x = -std::sin(radians);
        const double facing_z = std::cos(radians);
        const double length = std::sqrt(dx * dx + dz * dz);
        const double dot = (dx / length) * facing_x + (dz / length) * facing_z;
        EXPECT_GT(dot, 0.999) << "the mob walks along its yaw, not away from it";
    }
}

TEST(MobTest, AStrollingMobWalksAndStaysOnTheGround) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 0.0, 0.0));
    const double start_x = mobs.mobs().front().x;
    const double start_z = mobs.mobs().front().z;

    for (int tick = 0; tick < 400; ++tick) {
        mobs.tick({});
    }

    const auto& cow = mobs.mobs().front();
    const double moved = std::sqrt((cow.x - start_x) * (cow.x - start_x) +
        (cow.z - start_z) * (cow.z - start_z));
    EXPECT_GT(moved, 1.0) << "a cow wanders";
    EXPECT_DOUBLE_EQ(cow.y, 64.0) << "gravity keeps it on the surface";
    EXPECT_LE(moved, 400.0 * 0.2 + 1.0) << "and never faster than its movement speed";
}

TEST(MobTest, AMonsterChasesAPlayerInRange) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:zombie", 0.0, 0.0));

    const std::vector<entity::PlayerPos> players = { {0.0, 64.0, 12.0, 7} };
    const double start = std::abs(mobs.mobs().front().z - 12.0);
    for (int tick = 0; tick < 200; ++tick) {
        mobs.tick(players);
    }

    const auto& zombie = mobs.mobs().front();
    const double now = std::sqrt(zombie.x * zombie.x + (zombie.z - 12.0) * (zombie.z - 12.0));
    EXPECT_LT(now, start) << "the zombie closes the distance";
    EXPECT_EQ(zombie.goal, entity::GoalKind::Melee) << "and it does so with the melee goal";
}

TEST(MobTest, AMeleeHitReachesThePlayerItLandedOn) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:zombie", 0.0, 0.0));

    const std::vector<entity::PlayerPos> players = { {0.0, 64.0, 1.0, 42} };
    bool landed = false;
    for (int tick = 0; tick < 60 && !landed; ++tick) {
        mobs.tick(players);
        for (const auto& hit : mobs.hits()) {
            EXPECT_EQ(hit.player, 42) << "the hit names the player it landed on";
            EXPECT_DOUBLE_EQ(hit.damage, 3.0) << "a zombie hits for 3";
            EXPECT_FALSE(hit.ranged);
            EXPECT_EQ(hit.attacker, "minecraft:zombie");
            landed = true;
        }
    }
    EXPECT_TRUE(landed) << "a zombie standing next to a player hits it";

    // Creative players are not a target's worth of damage.
    entity::PlayerPos creative = players.front();
    creative.creative = true;
    bool hit_creative = false;
    for (int tick = 0; tick < 60; ++tick) {
        mobs.tick({ creative });
        hit_creative = hit_creative || !mobs.hits().empty();
    }
    EXPECT_FALSE(hit_creative);
}

TEST(MobTest, ADistantPlayerIsIgnored) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:zombie", 0.0, 0.0));
 
    // Far enough to be outside the zombie's follow range, near enough to stay inside the
    // 128 block despawn radius: past that the mob leaves the world on the first tick and
    // there is no goal left to read.
    const std::vector<entity::PlayerPos> players = { {0.0, 64.0, 60.0, 7} };
    for (int tick = 0; tick < 120; ++tick) {
        mobs.tick(players);
    }
    ASSERT_FALSE(mobs.mobs().empty())
        << "the zombie died or despawned during the 120 ticks";
    EXPECT_NE(mobs.mobs().front().goal, entity::GoalKind::Melee)
        << "35 blocks of follow range is the zombie's limit";
}
TEST(MobTest, AFedMobFallsInLoveAndTwoOfThemMakeABaby) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 0.0, 0.0));
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 4.0, 0.0));
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 40.0, 0.0));

    const std::int32_t first = mobs.mobs()[0].id;
    const std::int32_t second = mobs.mobs()[1].id;
    EXPECT_FALSE(mobs.feed(first, "minecraft:stone")) << "a cow does not eat stone";
    EXPECT_TRUE(mobs.feed(first, "minecraft:wheat"));
    EXPECT_TRUE(mobs.feed(second, "minecraft:wheat"));
    EXPECT_FALSE(mobs.feed(first, "minecraft:wheat")) << "already in love";

    for (int tick = 0; tick < 200; ++tick) {
        mobs.tick({});
    }

    ASSERT_EQ(mobs.mobs().size(), 4u) << "a third cow was born";
    const auto& baby = *std::find_if(mobs.mobs().begin(), mobs.mobs().end(),
        [](const entity::Mob& mob) { return mob.baby; });
    EXPECT_EQ(baby.type_name, "minecraft:cow");
    EXPECT_LT(baby.scale(), 1.0);
    for (const auto& mob : mobs.mobs()) {
        if (mob.id == first || mob.id == second) {
            EXPECT_FALSE(mob.in_love()) << "the parents left love behind";
        }
    }
}

// A birth is decided while the mob list is being walked, so the child has to arrive after
// that walk: spawning during it would move the storage the walk is reading.
TEST(MobTest, ABirthLeavesItsParentsWhereTheyWere) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 0.0, 0.0));
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 1.0, 0.0));
    const std::int32_t first = mobs.mobs()[0].id;
    const std::int32_t second = mobs.mobs()[1].id;
    ASSERT_TRUE(mobs.feed(first, "minecraft:wheat"));
    ASSERT_TRUE(mobs.feed(second, "minecraft:wheat"));

    mobs.tick({});

    ASSERT_EQ(mobs.mobs().size(), 3u);
    EXPECT_EQ(mobs.mobs()[0].id, first);
    EXPECT_EQ(mobs.mobs()[1].id, second);
    EXPECT_FALSE(mobs.mobs()[0].in_love());
    EXPECT_FALSE(mobs.mobs()[1].in_love());
    EXPECT_TRUE(mobs.mobs()[2].baby);
    EXPECT_EQ(mobs.mobs()[2].type_name, "minecraft:cow");
}

TEST(MobTest, ABabyGrowsUpAndFollowsAnAdult) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 0.0, 0.0));
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 6.0, 0.0, true));

    const auto& baby = mobs.mobs()[1];
    ASSERT_TRUE(baby.baby);
    EXPECT_EQ(baby.goal, entity::GoalKind::Unsupported) << "nothing runs before the first tick";

    // FollowParentGoal looks for the closest adult within eight blocks, so the baby starts
    // well inside that range and closes the rest of the gap.
    const auto gap = [&mobs] {
        const auto& young = mobs.mobs()[1];
        const auto& adult = mobs.mobs()[0];
        return std::sqrt((young.x - adult.x) * (young.x - adult.x) +
            (young.z - adult.z) * (young.z - adult.z));
    };
    const double start = gap();
    for (int tick = 0; tick < 60; ++tick) {
        mobs.tick({});
    }
    EXPECT_EQ(mobs.mobs()[1].goal, entity::GoalKind::FollowParent);
    EXPECT_LT(gap(), start) << "FollowParent closes the gap";

    // Ten feedings take a tenth of the childhood each, so it is an adult afterwards.
    for (int feeding = 0; feeding < 100; ++feeding) {
        mobs.feed(mobs.mobs()[1].id, "minecraft:wheat");
    }
    EXPECT_FALSE(mobs.mobs()[1].baby);
}

TEST(MobTest, APlayerHoldingFoodTemptsTheMob) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 0.0, 0.0));

    entity::PlayerPos player;
    player.z = 6.0;
    player.id = 7;
    player.held_item = "minecraft:wheat";

    for (int tick = 0; tick < 80; ++tick) {
        mobs.tick({ player });
    }
    const auto& cow = mobs.mobs().front();
    EXPECT_EQ(cow.goal, entity::GoalKind::Tempt);
    EXPECT_LT(std::abs(cow.z - 6.0), 2.0) << "the cow walks up to the wheat";

    // A player holding nothing is not tempting.
    entity::PlayerPos empty;
    empty.z = 6.0;
    empty.id = 7;
    for (int tick = 0; tick < 40; ++tick) {
        mobs.tick({ empty });
    }
    EXPECT_NE(mobs.mobs().front().goal, entity::GoalKind::Tempt);
}

TEST(WorldClockTest, TheDayCycleDecidesWhenItIsNight) {
    SKIP_WITHOUT_MOB_DATA();

    terila::world::WorldClock clock;
    clock.set_time_of_day(1000);
    EXPECT_FALSE(clock.night()) << "morning";

    clock.set_time_of_day(terila::world::WorldClock::kNoon);
    EXPECT_FALSE(clock.night());

    clock.set_time_of_day(13000);
    EXPECT_TRUE(clock.night()) << "dusk is dark enough for monsters";

    clock.set_time_of_day(18000);
    EXPECT_TRUE(clock.night());

    clock.set_time_of_day(23000);
    EXPECT_FALSE(clock.night()) << "sunrise";

    clock.set_time_of_day(0);
    clock.tick(24000);
    EXPECT_EQ(clock.time_of_day, 0) << "a full day wraps around";
    EXPECT_EQ(clock.game_time, 24000);
}

TEST(WorldClockTest, TheMoonBrightnessFollowsThePhase) {
    SKIP_WITHOUT_MOB_DATA();

    terila::world::WorldClock clock;
    // Day zero is a full moon, and every day steps a quarter of the way to a new one.
    EXPECT_EQ(clock.moon_phase(), 0);
    EXPECT_FLOAT_EQ(clock.moon_brightness(), 1.0f);

    clock.set_game_time(terila::world::WorldClock::kDayLength * 4);
    EXPECT_EQ(clock.moon_phase(), 4);
    EXPECT_FLOAT_EQ(clock.moon_brightness(), 0.0f) << "a new moon gives nothing back";

    clock.set_game_time(terila::world::WorldClock::kDayLength * 6);
    EXPECT_EQ(clock.moon_phase(), 6);
    EXPECT_FLOAT_EQ(clock.moon_brightness(), 0.5f) << "the way back is the same way in";

    clock.set_game_time(terila::world::WorldClock::kDayLength * 8);
    EXPECT_EQ(clock.moon_phase(), 0) << "the cycle starts over after eight days";
    EXPECT_FLOAT_EQ(clock.moon_brightness(), 1.0f);
}

TEST(MobTest, ArmorSoaksPartOfTheHitAndDeathRemovesTheMob) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:zombie", 0.0, 0.0));

    const std::int32_t id = mobs.mobs().front().id;
    ASSERT_TRUE(mobs.damage(id, 4, 0.0f));
    // Armour 2 takes 0.4 points off a 4 damage hit: 4 * (1 - 0.4/25).
    EXPECT_NEAR(mobs.mobs().front().health, 20.0 - 4.0 * (1.0 - 0.4 / 25.0), 0.001);

    ASSERT_TRUE(mobs.damage(id, 100, 0.0f));
    EXPECT_TRUE(mobs.mobs().front().dead);
    EXPECT_DOUBLE_EQ(mobs.mobs().front().health, 0.0);

    for (int tick = 0; tick < 25; ++tick) {
        mobs.tick({});
    }
    EXPECT_TRUE(mobs.mobs().empty()) << "a dead mob leaves after its death animation";
}

TEST(PopulationTest, TheInitialPopulationHonoursTheCategoryCaps) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);

    entity::Population spawner;
    spawner.set_world(flat_world(world::terrain::kPlains));
    spawner.set_difficulty(entity::Difficulty::Normal);

    // The disc is centred on the player and nothing lands inside its reach, the same rule the
    // cycle keeps, so the world does not greet a joining player with a cow on their head.
    const std::vector<entity::PlayerPos> players = { { 0.0, 64.0, 0.0, 1 } };
    std::uint32_t rng = 0x1234567u;
    const std::size_t spawned = spawner.initial(mobs, players, 48.0, rng, false);
    EXPECT_GT(spawned, 0u);
    for (const auto& mob : mobs.mobs()) {
        const double dx = mob.x - players.front().x;
        const double dy = mob.y - players.front().y;
        const double dz = mob.z - players.front().z;
        EXPECT_GT(dx * dx + dy * dy + dz * dz, 24.0 * 24.0)
            << "the starting pass keeps the player's reach clear";
    }

    std::size_t creatures = 0;
    std::size_t monsters = 0;
    for (const auto& mob : mobs.mobs()) {
        ASSERT_NE(mob.spec, nullptr);
        EXPECT_FALSE(mob.persistent) << "a natural mob is not a kept mob";
        if (mob.category() == data::MobCategory::Creature) ++creatures;
        if (mob.category() == data::MobCategory::Monster) ++monsters;
    }
    // A day-time initial pass cannot place monsters; the cap still has to hold at night.
    EXPECT_EQ(monsters, 0u) << "nothing hostile appears in the daylight";
    EXPECT_LE(creatures,
        static_cast<std::size_t>(entity::Population::max_instances(data::MobCategory::Creature)));
    EXPECT_GT(creatures, 0u) << "plains lists cows and sheep";
}

TEST(PopulationTest, AnimalsNeedGrassAndStayOutOfTheWater) {
    SKIP_WITHOUT_MOB_DATA();

    // Sand is a solid spawn surface, but it is not animals_spawnable_on: no cows on a beach.
    entity::MobManager on_sand;
    make_manager(on_sand);
    entity::Population sand_spawner;
    sand_spawner.set_world(flat_world(world::terrain::kPlains, entity::SpawnBlock::Solid));
    std::uint32_t sand_rng = 0x5A5A5Au;
    const std::vector<entity::PlayerPos> players = { { 0.0, 64.0, 0.0, 1 } };
    EXPECT_EQ(sand_spawner.initial(on_sand, players, 48.0, sand_rng, false), 0u)
        << "an animal wants the animals tag under it";

    // A flooded plains column has no ground to stand on, so nothing landbound spawns.
    entity::MobManager flooded;
    make_manager(flooded);
    entity::Population water_spawner;
    water_spawner.set_world(flat_world(world::terrain::kPlains, entity::SpawnBlock::Soil, true));
    std::uint32_t water_rng = 0x5A5A5Au;
    EXPECT_EQ(water_spawner.initial(flooded, players, 48.0, water_rng, true), 0u);
    for (int tick = 0; tick < 200; ++tick) {
        water_spawner.tick(flooded, { { 0.0, 64.0, 0.0, 1 } }, true, water_rng);
    }
    EXPECT_TRUE(flooded.mobs().empty()) << "no land mob spawns inside water";
}

TEST(PopulationTest, WaterMobsOnlySpawnInWater) {
    SKIP_WITHOUT_MOB_DATA();

    // The ocean's list is squid and fish; their InWater placement rejects dry ground.
    entity::MobManager dry;
    make_manager(dry);
    entity::Population dry_spawner;
    dry_spawner.set_world(flat_world(world::terrain::kOcean));
    std::uint32_t dry_rng = 0xC0FFEEu;
    EXPECT_EQ(dry_spawner.initial(dry, { { 0.0, 64.0, 0.0, 1 } }, 48.0, dry_rng, false), 0u);

    entity::MobManager wet;
    make_manager(wet);
    entity::Population wet_spawner;
    wet_spawner.set_world(flat_world(world::terrain::kOcean, entity::SpawnBlock::Solid, true));
    std::uint32_t wet_rng = 0xC0FFEEu;
    EXPECT_GT(wet_spawner.initial(wet, { { 0.0, 64.0, 0.0, 1 } }, 48.0, wet_rng, false), 0u);
    for (const auto& mob : wet.mobs()) {
        const bool water = mob.category() == data::MobCategory::WaterCreature ||
            mob.category() == data::MobCategory::WaterAmbient ||
            mob.category() == data::MobCategory::UndergroundWaterCreature ||
            mob.category() == data::MobCategory::Axolotls;
        EXPECT_TRUE(water) << mob.type_name << " belongs in the water";
    }
}

TEST(PopulationTest, MonstersOnlyArriveAtNight) {
    SKIP_WITHOUT_MOB_DATA();

    const std::vector<entity::PlayerPos> players = { { 0.0, 64.0, 0.0, 1 } };

    entity::MobManager daytime;
    make_manager(daytime);
    entity::Population day_spawner;
    day_spawner.set_world(flat_world(world::terrain::kPlains));
    std::uint32_t day_rng = 0xABCDEFu;
    for (int tick = 0; tick < 400; ++tick) {
        day_spawner.tick(daytime, players, false, day_rng);
    }
    for (const auto& mob : daytime.mobs()) {
        EXPECT_NE(mob.category(), data::MobCategory::Monster) << "no monsters in daylight";
    }

    entity::MobManager mobs;
    make_manager(mobs);
    entity::Population spawner;
    spawner.set_world(flat_world(world::terrain::kPlains));
    std::uint32_t night_rng = 0xABCDEFu;
    for (int tick = 0; tick < 400; ++tick) {
        spawner.tick(mobs, players, true, night_rng);
    }
    // The cap is counted over the spawnable chunks; a mob that wandered out of that area is
    // still alive, so only the ones inside it are counted here.
    const auto in_area = [](const entity::Mob& mob) {
        return std::abs(mob.x) < 136.0 && std::abs(mob.z) < 136.0;
    };
    const auto monsters = std::count_if(mobs.mobs().begin(), mobs.mobs().end(),
        [&](const entity::Mob& mob) {
            return in_area(mob) && mob.category() == data::MobCategory::Monster;
        });
    EXPECT_GT(monsters, 0) << "the night brings monsters";
    EXPECT_LE(static_cast<std::size_t>(monsters),
        static_cast<std::size_t>(entity::Population::max_instances(data::MobCategory::Monster)));
}

TEST(PopulationTest, RuntimeSpawnsKeepTheirDistanceFromPlayers) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);

    entity::Population spawner;
    spawner.set_world(flat_world(world::terrain::kPlains));

    std::uint32_t rng = 0x7654321u;
    const std::vector<entity::PlayerPos> players = { { 0.0, 64.0, 0.0, 1 } };
    for (int tick = 0; tick < 200; ++tick) {
        spawner.tick(mobs, players, true, rng);
    }

    EXPECT_GT(mobs.mobs().size(), 0u);
    for (const auto& mob : mobs.mobs()) {
        const double distance = std::sqrt(mob.x * mob.x + mob.z * mob.z);
        // The group is at least 24 blocks out; a pack then spreads by up to 3 per axis.
        EXPECT_GE(distance, 24.0 - 5.0) << "nothing spawns next to a player";
    }
}

TEST(PopulationTest, PeacefulNeverSpawnsAMonster) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);

    entity::Population spawner;
    spawner.set_world(flat_world(world::terrain::kPlains));
    spawner.set_difficulty(entity::Difficulty::Peaceful);

    std::uint32_t rng = 0x13572468u;
    const std::vector<entity::PlayerPos> players = { { 0.0, 64.0, 0.0, 1 } };
    for (int tick = 0; tick < 400; ++tick) {
        spawner.tick(mobs, players, true, rng);
    }
    for (const auto& mob : mobs.mobs()) {
        EXPECT_NE(mob.category(), data::MobCategory::Monster)
            << "peaceful keeps the monsters away even at night";
    }
}

TEST(DifficultyTest, TheThreatLevelGrowsWithTimeAndMoon) {
    SKIP_WITHOUT_MOB_DATA();

    const auto peaceful = entity::threat_level(entity::Difficulty::Peaceful, 0, 0, 1.0f);
    EXPECT_FLOAT_EQ(peaceful.effective, 0.0f);
    EXPECT_FLOAT_EQ(peaceful.special_multiplier(), 0.0f);

    // A fresh normal world: 2 * 0.75.
    const auto fresh = entity::threat_level(entity::Difficulty::Normal, 0, 0, 0.0f);
    EXPECT_FLOAT_EQ(fresh.effective, 1.5f);
    EXPECT_FALSE(fresh.hard());
    EXPECT_FLOAT_EQ(fresh.special_multiplier(), 0.0f);

    // Hard starts higher but a new world is still not "hard" by the effective measure.
    const auto fresh_hard = entity::threat_level(entity::Difficulty::Hard, 0, 0, 0.0f);
    EXPECT_FLOAT_EQ(fresh_hard.effective, 2.25f);
    EXPECT_FALSE(fresh_hard.hard());

    // Everything maxed: 0.75 + 0.25 global + 1.25 local, times 3.
    const auto grown = entity::threat_level(entity::Difficulty::Hard, 72000 + 1440000,
        3600000, 1.0f);
    EXPECT_FLOAT_EQ(grown.effective, 6.75f);
    EXPECT_TRUE(grown.hard());
    EXPECT_TRUE(grown.harder_than(4.0f));
    EXPECT_FLOAT_EQ(grown.special_multiplier(), 1.0f);

    // Easy halves the local part: (0.75 + 0.25 + 0.5) * 1.
    const auto easy = entity::threat_level(entity::Difficulty::Easy, 72000 + 1440000,
        3600000, 1.0f);
    EXPECT_FLOAT_EQ(easy.effective, 1.5f);
}

TEST(PopulationTest, MonsterGroupsFollowTheWorldsThreatLevel) {
    SKIP_WITHOUT_MOB_DATA();

    entity::Population spawner;
    spawner.set_world(flat_world(world::terrain::kPlains));

    // A peaceful world never earns a group, however old it is.
    spawner.set_difficulty(entity::Difficulty::Peaceful);
    spawner.set_game_time(72000 + 1440000);
    spawner.set_moon_brightness(1.0f);
    EXPECT_EQ(spawner.monster_groups(0, 0), 0);

    // Easy starts at the quarter of the budget the scale is floored to.
    spawner.set_difficulty(entity::Difficulty::Easy);
    spawner.set_game_time(0);
    spawner.set_moon_brightness(0.0f);
    EXPECT_EQ(spawner.monster_groups(0, 0), 1);

    // A fresh normal world has grown into half of it.
    spawner.set_difficulty(entity::Difficulty::Normal);
    EXPECT_EQ(spawner.monster_groups(0, 0), 2);

    // A hard world that has run for days under a full moon spends the whole budget.
    spawner.set_difficulty(entity::Difficulty::Hard);
    spawner.set_game_time(72000 + 1440000);
    spawner.set_moon_brightness(1.0f);
    EXPECT_EQ(spawner.monster_groups(0, 0), 3);

    // The moon alone is not enough while the world is young: its share only counts once the
    // world itself has aged.
    spawner.set_game_time(0);
    EXPECT_LT(spawner.monster_groups(0, 0), 3);
}

TEST(PopulationTest, AStartingWorldOnlyStartsWithTheMonstersItEarned) {
    SKIP_WITHOUT_MOB_DATA();

    const auto monsters_at_start = [](entity::Difficulty difficulty, std::int64_t game_time,
                                       float moon) {
        entity::MobManager mobs;
        make_manager(mobs);
        entity::Population spawner;
        spawner.set_world(flat_world(world::terrain::kPlains));
        spawner.set_difficulty(difficulty);
        spawner.set_game_time(game_time);
        spawner.set_moon_brightness(moon);

        const std::vector<entity::PlayerPos> players = { { 0.0, 64.0, 0.0, 1 } };
        std::uint32_t rng = 0x1A17u;
        const std::size_t spawned = spawner.initial(mobs, players, 160.0, rng, true);
        EXPECT_GT(spawned, 0u) << "the pass still fills the world";
        return static_cast<std::size_t>(std::count_if(mobs.mobs().begin(), mobs.mobs().end(),
            [](const entity::Mob& mob) {
                return mob.category() == data::MobCategory::Monster;
            }));
    };

    // The same rule as the cycle: a peaceful world is handed nothing hostile, an old hard
    // one is handed its full share.
    EXPECT_EQ(monsters_at_start(entity::Difficulty::Peaceful, 72000 + 1440000, 1.0f), 0u);
    EXPECT_GT(monsters_at_start(entity::Difficulty::Hard, 72000 + 1440000, 1.0f), 0u);
}

TEST(PopulationTest, AMoreDangerousWorldCarriesMoreMonsters) {
    SKIP_WITHOUT_MOB_DATA();

    // Same seed, same terrain, same night, same players: only the threat level differs, so a
    // different monster count can only come from the budget it decides.
    const auto monsters_after = [](entity::Difficulty difficulty, std::int64_t game_time,
                                    float moon) {
        entity::MobManager mobs;
        make_manager(mobs);
        run_the_cycle(mobs, difficulty, game_time, moon);
        return count_monsters(mobs, false);
    };

    const std::size_t fresh = monsters_after(entity::Difficulty::Normal, 0, 0.0f);
    const std::size_t grown = monsters_after(entity::Difficulty::Hard, 72000 + 1440000, 1.0f);
    EXPECT_GT(fresh, 0u) << "a fresh world still gets its share";
    EXPECT_GT(grown, fresh) << "the older, harder world carries more"
        << " (fresh " << fresh << ", grown " << grown << ")";
}

TEST(PopulationTest, OnlyADangerousWorldArmoursItsMonsters) {
    SKIP_WITHOUT_MOB_DATA();

    // The special multiplier is zero below the middle of the scale and full at its top, so a
    // fresh normal world gears nobody and an old hard one hands out what it has earned.
    const auto armoured = [](entity::Difficulty difficulty, std::int64_t game_time, float moon) {
        entity::MobManager mobs;
        make_manager(mobs);
        run_the_cycle(mobs, difficulty, game_time, moon);
        return count_monsters(mobs, true);
    };

    EXPECT_EQ(armoured(entity::Difficulty::Normal, 0, 0.0f), 0u)
        << "nothing is geared below the special multiplier";
    EXPECT_GT(armoured(entity::Difficulty::Hard, 72000 + 1440000, 1.0f), 3u)
        << "a full share gears a real part of the population";
}

TEST(DifficultyTest, PeacefulRemovesTheMonstersThatWereAlreadyThere) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:zombie", 0.0, 0.0));
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 6.0, 0.0));

    const std::vector<entity::PlayerPos> players = { { 0.0, 64.0, 2.0, 1 } };
    mobs.tick(players, entity::Difficulty::Peaceful);

    ASSERT_EQ(mobs.mobs().size(), 1u) << "the zombie is gone, the cow stays";
    EXPECT_EQ(mobs.mobs().front().type_name, "minecraft:cow");
}

TEST(MobTest, AFarMobDespawnsAndAPersistentOneDoesNot) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:zombie", 0.0, 0.0));
    ASSERT_TRUE(mobs.spawn_at("minecraft:zombie", 1000.0, 64.0, 1000.0));

    const std::vector<entity::PlayerPos> players = { { 0.0, 64.0, 200.0, 1 } };
    mobs.tick(players);

    ASSERT_EQ(mobs.mobs().size(), 1u) << "the natural zombie left, the summoned one stayed";
    EXPECT_TRUE(mobs.mobs().front().persistent);
}

TEST(DifficultyTest, DifficultyNamesRoundTrip) {
    SKIP_WITHOUT_MOB_DATA();

    using entity::Difficulty;
    EXPECT_EQ(entity::difficulty_from("peaceful"), Difficulty::Peaceful);
    EXPECT_EQ(entity::difficulty_from("easy"), Difficulty::Easy);
    EXPECT_EQ(entity::difficulty_from("normal"), Difficulty::Normal);
    EXPECT_EQ(entity::difficulty_from("hard"), Difficulty::Hard);
    EXPECT_FALSE(entity::difficulty_from("impossible").has_value());
    EXPECT_STREQ(entity::difficulty_name(Difficulty::Hard), "hard");
}

TEST(MobAiTest, MostGoalRegistrationsAreImplemented) {
    SKIP_WITHOUT_MOB_DATA();

    std::size_t total = 0;
    std::size_t mapped = 0;
    std::size_t ranged = 0;
    for (const auto& mob : data::mobs()) {
        for (int i = 0; i < mob.goal_count; ++i) {
            const auto kind = entity::goal_kind_from(data::goals()[mob.goal_begin + i].kind);
            ++total;
            if (kind != entity::GoalKind::Unsupported) {
                ++mapped;
            }
            if (kind == entity::GoalKind::Ranged) {
                ++ranged;
            }
        }
    }
    ASSERT_GT(total, 400u);
    // The remainder is raids, taming, trading, boss spells and the nether/end families.
    EXPECT_GT(mapped * 100 / total, 60u) << mapped << " of " << total << " goal rows";
    EXPECT_GT(ranged, 0u);
}

TEST(MobAiTest, ASkeletonShootsThePlayerItSees) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:skeleton", 0.0, 0.0));

    const std::vector<entity::PlayerPos> players = { { 0.0, 64.0, 10.0, 9 } };
    bool shot = false;
    for (int tick = 0; tick < 120 && !shot; ++tick) {
        mobs.tick(players);
        for (const auto& hit : mobs.hits()) {
            if (hit.player != 9) {
                continue;
            }
            EXPECT_TRUE(hit.ranged) << "a skeleton's hit is an arrow";
            EXPECT_EQ(hit.attacker, "minecraft:skeleton");
            EXPECT_GT(hit.damage, 0.0);
            shot = true;
        }
    }
    EXPECT_TRUE(shot) << "the bow is added at runtime, so the AI supplies it";
    EXPECT_EQ(mobs.mobs().front().goal, entity::GoalKind::Ranged);
}

TEST(MobAiTest, ASkeletonKeepsItsDistance) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:skeleton", 0.0, 0.0));

    const std::vector<entity::PlayerPos> players = { { 0.0, 64.0, 2.0, 9 } };
    for (int tick = 0; tick < 80; ++tick) {
        mobs.tick(players);
    }
    const auto& skeleton = mobs.mobs().front();
    const double distance = std::sqrt(skeleton.x * skeleton.x + skeleton.z * skeleton.z);
    EXPECT_GT(distance, 3.0) << "RangedAttackGoal backs away from a target that is too close";
}

TEST(MobAiTest, ACreeperSwellsAndExplodes) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:creeper", 0.0, 0.0));

    const std::vector<entity::PlayerPos> players = { { 0.0, 64.0, 1.5, 11 } };
    double damage = 0.0;
    for (int tick = 0; tick < 80; ++tick) {
        mobs.tick(players);
        for (const auto& hit : mobs.hits()) {
            EXPECT_EQ(hit.player, 11);
            EXPECT_FALSE(hit.ranged);
            damage = std::max(damage, hit.damage);
        }
    }
    EXPECT_GT(damage, 4.0) << "the blast hits harder than a punch";
    EXPECT_TRUE(mobs.mobs().empty()) << "the creeper is gone after the explosion";
}

TEST(MobAiTest, ASlimeHopsAround) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:slime", 0.0, 0.0));

    double highest = 64.0;
    for (int tick = 0; tick < 120; ++tick) {
        mobs.tick({});
        highest = std::max(highest, mobs.mobs().front().y);
    }
    EXPECT_GT(highest, 64.05) << "KeepOnJumpingGoal keeps a slime in the air";
}

TEST(MobAiTest, UndeadBurnInTheOpenSunAndSeekShade) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    mobs.set_shade_resolver([](double, double, double) { return false; });
    ASSERT_TRUE(mobs.spawn("minecraft:skeleton", 0.0, 0.0));

    for (int tick = 0; tick < 60; ++tick) {
        mobs.tick({}, entity::Difficulty::Normal, false);
    }
    EXPECT_LT(mobs.mobs().front().health, 20.0) << "daylight burns undead";

    // Under a roof, or at night, nothing burns.
    entity::MobManager sheltered;
    make_manager(sheltered);
    sheltered.set_shade_resolver([](double, double, double) { return true; });
    ASSERT_TRUE(sheltered.spawn("minecraft:skeleton", 0.0, 0.0));
    for (int tick = 0; tick < 60; ++tick) {
        sheltered.tick({}, entity::Difficulty::Normal, false);
    }
    EXPECT_DOUBLE_EQ(sheltered.mobs().front().health, 20.0);
}

TEST(MobAiTest, ACreativePlayerIsNotATarget) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:zombie", 0.0, 0.0));

    entity::PlayerPos creative;
    creative.z = 5.0;
    creative.id = 3;
    creative.creative = true;
    for (int tick = 0; tick < 40; ++tick) {
        mobs.tick({ creative });
        EXPECT_TRUE(mobs.hits().empty());
    }
    EXPECT_NE(mobs.mobs().front().goal, entity::GoalKind::Melee);
    EXPECT_EQ(mobs.mobs().front().target_id, 0);
}

TEST(MobAiTest, TheGoalSpeedModifierIsApplied) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 0.0, 0.0));
    mobs.tick({});

    // The first runnable goal of a cow is its water-avoiding stroll, registered at 1.0.
    double expected = 1.0;
    for (int i = 0; i < mobs.mobs().front().spec->goal_count; ++i) {
        const auto& goal = data::goals()[mobs.mobs().front().spec->goal_begin + i];
        if (entity::goal_kind_from(goal.kind) == mobs.mobs().front().goal) {
            expected = goal.speed;
            break;
        }
    }
    EXPECT_DOUBLE_EQ(mobs.mobs().front().goal_speed, expected);
}

TEST(PopulationTest, TheLocalTimeMapDoesNotGrowForever) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);

    entity::Population spawner;
    spawner.set_world(flat_world(world::terrain::kPlains));

    std::uint32_t rng = 0x0BADF00Du;
    // A player walking east forever: every tick ages a new three by three patch of chunks.
    for (int step = 0; step < 600; ++step) {
        const std::vector<entity::PlayerPos> players = {
            { static_cast<double>(step) * 16.0 + 8.0, 64.0, 0.0, 1 } };
        spawner.tick(mobs, players, true, rng);
    }

    EXPECT_GT(spawner.tracked_chunks(), 0u);
    EXPECT_LE(spawner.tracked_chunks(), 4096u + 9u)
        << "the per-chunk time map is trimmed once it passes its bound";
}

TEST(PopulationTest, TheChunkListIsOnlyRebuiltWhenAPlayerChangesChunk) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);

    entity::Population spawner;
    spawner.set_world(flat_world(world::terrain::kPlains));

    std::uint32_t rng = 0xFEEDFACEu;
    const std::vector<entity::PlayerPos> still = { { 8.0, 64.0, 8.0, 1 } };
    for (int tick = 0; tick < 50; ++tick) {
        spawner.tick(mobs, still, true, rng);
    }
    EXPECT_EQ(spawner.chunk_list_builds(), 1u)
        << "standing still does not rebuild the chunk list every tick";

    const std::vector<entity::PlayerPos> moved = { { 8.0 + 16.0, 64.0, 8.0, 1 } };
    spawner.tick(mobs, moved, true, rng);
    EXPECT_EQ(spawner.chunk_list_builds(), 2u) << "crossing a chunk border rebuilds it";
}

TEST(MobAiTest, AttackCapabilityIsDerivedOnceAtSpawn) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:skeleton", 0.0, 0.0));
    ASSERT_TRUE(mobs.spawn("minecraft:zombie", 2.0, 0.0));
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 4.0, 0.0));

    const auto& skeleton = mobs.mobs()[0];
    const auto& zombie = mobs.mobs()[1];
    const auto& cow = mobs.mobs()[2];

    // The extracted list has no bow for a skeleton, so it needs the ranged fallback.
    EXPECT_TRUE(skeleton.needs_attack_fallback);
    EXPECT_EQ(skeleton.fallback_attack, entity::GoalKind::Ranged);
    EXPECT_TRUE(skeleton.undead);

    // A zombie walks up and hits, and its list already carries the attack goal.
    EXPECT_FALSE(zombie.needs_attack_fallback);
    EXPECT_EQ(zombie.fallback_attack, entity::GoalKind::Melee);
    EXPECT_TRUE(zombie.undead);

    EXPECT_FALSE(cow.needs_attack_fallback);
    EXPECT_FALSE(cow.undead);
}

TEST(MobTest, TheIdIndexFollowsRemovals) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:zombie", 0.0, 0.0));
    ASSERT_TRUE(mobs.spawn("minecraft:cow", 5.0, 0.0));
    ASSERT_TRUE(mobs.spawn("minecraft:zombie", 10.0, 0.0));

    const std::int32_t first = mobs.mobs()[0].id;
    const std::int32_t cow = mobs.mobs()[1].id;
    const std::int32_t last = mobs.mobs()[2].id;
    ASSERT_NE(mobs.find(cow), nullptr);

    // Kill the last zombie and let its body leave, which renumbers every index behind it.
    ASSERT_TRUE(mobs.damage(last, 100, 0.0f));
    for (int tick = 0; tick < 25; ++tick) {
        mobs.tick({});
    }
    ASSERT_EQ(mobs.mobs().size(), 2u);
    EXPECT_EQ(mobs.find(last), nullptr) << "a removed id is gone from the index";

    ASSERT_NE(mobs.find(first), nullptr);
    ASSERT_NE(mobs.find(cow), nullptr);
    EXPECT_EQ(mobs.find(cow)->type_name, "minecraft:cow");
    EXPECT_TRUE(mobs.damage(first, 1, 0.0f)) << "hits still resolve by id";
    EXPECT_TRUE(mobs.feed(cow, "minecraft:wheat")) << "feeding still resolves by id";
}

TEST(MobTest, ComingCloseResetsTheIdleDespawnTimer) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn("minecraft:zombie", 0.0, 0.0));

    // The timer is high after a long time far away, then the player walks up to it.
    mobs.mobs().front().no_action_ticks = 5000;
    const std::vector<entity::PlayerPos> close = { { 0.0, 64.0, 8.0, 1 } };
    mobs.tick(close);
    ASSERT_FALSE(mobs.mobs().empty());
    EXPECT_LE(mobs.mobs().front().no_action_ticks, 1)
        << "within 32 blocks the idle timer starts over";

    // Between 32 and 128 blocks it keeps counting, which is what the random drop checks.
    mobs.mobs().front().no_action_ticks = 5000;
    const std::vector<entity::PlayerPos> distant = { { 0.0, 64.0, 40.0, 1 } };
    mobs.tick(distant);
    ASSERT_FALSE(mobs.mobs().empty());
    EXPECT_GT(mobs.mobs().front().no_action_ticks, 5000)
        << "outside 32 blocks the timer keeps running";
}

TEST(EntityIdTest, EachKindTakesTheNextIdOfOneCounter) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    entity::ItemDropManager drops;
    entity::ExperienceBottleManager bottles;
    entity::BoatManager boats;
    boats.set_ground_resolver([](double, double) { return 64.0; });
    boats.set_water_resolver([](double, double, double) { return false; });

    ASSERT_TRUE(mobs.spawn("minecraft:cow", 0.0, 0.0));
    const std::int32_t mob = mobs.mobs().front().id;

    const std::int32_t drop = drops.spawn(1, 1, 0.0, 64.0, 0.0, 64.0);
    EXPECT_EQ(drop, mob + 1) << "the drop drew from a counter of its own";

    const std::int32_t bottle =
        bottles.throw_bottle(0, 0.0, 64.0, 0.0, 0.0, 0.0, 0.0, 0.0f, 0.0f);
    EXPECT_EQ(bottle, drop + 1) << "the bottle drew from a counter of its own";

    const std::int32_t boat = boats.spawn(1, 2, 0.0, 64.0, 0.0, 0.0f, true);
    EXPECT_EQ(boat, bottle + 1) << "the boat drew from a counter of its own";
}
