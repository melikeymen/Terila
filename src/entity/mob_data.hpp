#pragma once

// The mob table: one row per spawnable type, and the biome spawn lists the natural spawner
// rolls against. Nothing in here carries a number of its own. The server reads the sizes and
// categories from input/entities/minecraft.json, the attributes, goals and food from
// input/entities/mob_traits.json, and the spawn lists from input/worldgen/biomes.json, and
// fills the catalog once at startup (entity/entity_table.hpp).

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace terila::entity::data {

    enum class MobCategory : std::uint8_t {
        Monster,
        Creature,
        Ambient,
        Axolotls,
        UndergroundWaterCreature,
        WaterCreature,
        WaterAmbient,
        Misc,
    };

    struct GoalSpec {
        std::string kind;            // vanilla goal class, e.g. "MeleeAttackGoal"
        std::uint8_t priority = 0;   // lower runs first
        float speed = 1.0f;          // speed modifier the goal was built with
        std::string target;          // class the goal targets, e.g. "Player"
    };

    // Where the type may appear (SpawnPlacementTypes) and the light it needs
    // (the checkSpawnRules predicate SpawnPlacements registers for it).
    enum class SpawnPlacement : std::uint8_t {
        NoRestrictions,
        OnGround,
        InWater,
        InLava,
    };

    enum class SpawnLight : std::uint8_t {
        Any,
        Dark,
        Bright,
    };

    struct MobSpec {
        std::string id;
        MobCategory category = MobCategory::Misc;
        float width = 0.6f;
        float height = 1.8f;
        float max_health = 20.0f;
        float movement_speed = 0.7f;
        float attack_damage = 2.0f;
        float follow_range = 32.0f;
        float armor = 0.0f;
        SpawnPlacement placement = SpawnPlacement::NoRestrictions;
        SpawnLight light = SpawnLight::Any;
        std::uint16_t goal_begin = 0;
        std::uint16_t goal_count = 0;
        std::uint16_t food_begin = 0;
        std::uint16_t food_count = 0;
    };

    struct BiomeSpawn {
        std::string type;
        std::string category;
        std::uint16_t weight = 0;
        std::uint8_t min_count = 1;
        std::uint8_t max_count = 1;
    };

    struct BiomeSpawnList {
        std::string id;
        std::uint16_t begin = 0;
        std::uint16_t count = 0;
    };

    struct MobCatalog {
        std::vector<MobSpec> mobs;
        std::vector<GoalSpec> goals;
        std::vector<std::string> food;
        std::vector<BiomeSpawn> biome_spawns;
        std::vector<BiomeSpawnList> biome_lists;

        const MobSpec* find(std::string_view id) const;
        const MobSpec* find_by_name(const std::string& name) const;
        bool eats(const MobSpec& mob, std::string_view item) const;
        const BiomeSpawnList* find_biome_spawns(std::string_view id) const;
    };

    // Filled once by load_catalog(); empty before that and after a failed read.
    const MobCatalog& catalog();
    MobCatalog& edit_catalog();

    inline const MobSpec* find_mob(std::string_view id) { return catalog().find(id); }

    inline const MobSpec* find_mob_by_name(const std::string& name) {
        return catalog().find_by_name(name);
    }

    inline bool eats(const MobSpec& mob, std::string_view item) {
        return catalog().eats(mob, item);
    }

    inline const std::vector<GoalSpec>& goals() { return catalog().goals; }
    inline const std::vector<BiomeSpawn>& biome_spawns() { return catalog().biome_spawns; }
    inline const std::vector<MobSpec>& mobs() { return catalog().mobs; }

    inline const BiomeSpawnList* find_biome_spawns(std::string_view id) {
        return catalog().find_biome_spawns(id);
    }

} // namespace terila::entity::data
