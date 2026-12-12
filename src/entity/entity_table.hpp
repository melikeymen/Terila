#pragma once

// Fills the mob catalog from the game data the server ships with: entity sizes and categories
// (input/entities/minecraft.json), the attributes and goal chains the class hierarchy registers
// (input/entities/mob_traits.json), and the natural spawn list of every biome
// (input/worldgen/biomes.json). No mob number is compiled in, so a data fix reaches the server
// without rebuilding the tables.

#include "data/input_store.hpp"
#include "data/json_dom.hpp"
#include "entity/mob_data.hpp"

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

namespace terila::entity::data {

    namespace json = terila::data::json;

    struct CatalogLoadResult {
        std::size_t mobs = 0;
        std::size_t goals = 0;
        std::size_t biomes = 0;
        std::string error;

        bool ok() const noexcept { return error.empty(); }
    };

    inline std::optional<MobCategory> parse_category(std::string_view text) {
        if (text == "monster") return MobCategory::Monster;
        if (text == "creature") return MobCategory::Creature;
        if (text == "ambient") return MobCategory::Ambient;
        if (text == "axolotls") return MobCategory::Axolotls;
        if (text == "underground_water_creature") return MobCategory::UndergroundWaterCreature;
        if (text == "water_creature") return MobCategory::WaterCreature;
        if (text == "water_ambient") return MobCategory::WaterAmbient;
        if (text == "misc") return MobCategory::Misc;
        return std::nullopt;
    }

    inline std::optional<SpawnPlacement> parse_placement(std::string_view text) {
        if (text == "OnGround") return SpawnPlacement::OnGround;
        if (text == "InWater") return SpawnPlacement::InWater;
        if (text == "InLava") return SpawnPlacement::InLava;
        if (text == "NoRestrictions") return SpawnPlacement::NoRestrictions;
        return std::nullopt;
    }

    inline std::optional<SpawnLight> parse_light(std::string_view text) {
        if (text == "Dark") return SpawnLight::Dark;
        if (text == "Bright") return SpawnLight::Bright;
        if (text == "Any") return SpawnLight::Any;
        return std::nullopt;
    }

    namespace detail {

        // The document must outlive the value it hands back: both stay in the caller.
        inline json::Value data_array(json::Document& document, std::string_view text,
            std::string_view name, std::string& error) {

            if (!document.load_text(text, error)) {
                error = std::string(name) + ": " + error;
                return {};
            }
            const json::Value root{ document.root(), true };
            if (!root["data"].is_array()) {
                error = std::string(name) + ": no data array";
                return {};
            }
            return root["data"];
        }

    }

    // The trait file names the chain, the attribute values and the food of each type, and the
    // entity file gives that type its size and category. A type the entity file does not name
    // is skipped: the spawner and the client both describe it by that file.
    inline CatalogLoadResult apply_mob_data(std::string_view entities_text,
        std::string_view traits_text, MobCatalog& out) {

        CatalogLoadResult result;
        json::Document entities_document;
        const json::Value entities =
            detail::data_array(entities_document, entities_text, "entities", result.error);
        if (!entities.valid()) {
            return result;
        }
        json::Document traits_document;
        const json::Value traits =
            detail::data_array(traits_document, traits_text, "mob traits", result.error);
        if (!traits.valid()) {
            return result;
        }

        out.goals.clear();
        out.food.clear();
        out.mobs.clear();

        // The goal chain and the food list sit beside the data array, not inside it.
        const json::Value traits_root{ traits_document.root(), true };
        for (const json::Value row : traits_root["goals"]) {
            GoalSpec goal;
            goal.kind = row["kind"].text();
            goal.priority = static_cast<std::uint8_t>(row.value("priority", 0));
            goal.speed = static_cast<float>(row.value("speed", 1.0));
            goal.target = row["target"].text();
            out.goals.push_back(std::move(goal));
        }
        for (const json::Value item : traits_root["food"]) {
            if (item.is_string()) {
                out.food.push_back(item.text());
            }
        }

        for (const json::Value row : traits) {
            const std::string id = row["id"].text();
            if (id.empty()) {
                continue;
            }

            json::Value entity;
            for (const json::Value candidate : entities) {
                if (candidate["id"].text() == id) {
                    entity = candidate;
                    break;
                }
            }
            if (!entity.valid()) {
                continue;
            }

            MobSpec spec;
            spec.id = id;
            spec.width = entity.value("width", spec.width);
            spec.height = entity.value("height", spec.height);
            if (const auto category = parse_category(entity["category"].text());
                category.has_value()) {
                spec.category = *category;
            }
            spec.max_health = row.value("max_health", spec.max_health);
            spec.movement_speed = row.value("movement_speed", spec.movement_speed);
            spec.attack_damage = row.value("attack_damage", spec.attack_damage);
            spec.follow_range = row.value("follow_range", spec.follow_range);
            spec.armor = row.value("armor", spec.armor);
            if (const auto placement = parse_placement(row["placement"].text());
                placement.has_value()) {
                spec.placement = *placement;
            }
            if (const auto light = parse_light(row["light"].text()); light.has_value()) {
                spec.light = *light;
            }
            spec.goal_begin = static_cast<std::uint16_t>(row.value("goal_begin", 0));
            spec.goal_count = static_cast<std::uint16_t>(row.value("goal_count", 0));
            spec.food_begin = static_cast<std::uint16_t>(row.value("food_begin", 0));
            spec.food_count = static_cast<std::uint16_t>(row.value("food_count", 0));
            out.mobs.push_back(std::move(spec));
        }

        result.mobs = out.mobs.size();
        result.goals = out.goals.size();
        return result;
    }

    // Each biome keeps the weighted list of what may spawn in it, grouped by category as the
    // spawner asks for it.
    inline std::size_t apply_biome_spawns(std::string_view biomes_text, MobCatalog& out) {
        out.biome_spawns.clear();
        out.biome_lists.clear();

        json::Document document;
        std::string error;
        const json::Value biomes = detail::data_array(document, biomes_text, "biomes", error);
        if (!biomes.valid()) {
            return 0;
        }

        for (const json::Value biome : biomes) {
            const std::string id = biome["id"].text();
            if (id.empty()) {
                continue;
            }
            const json::Value by_category = biome["data"]["attributes"]
                ["minecraft:gameplay/natural_mob_spawns"]["argument"]["spawns_by_category"];
            if (!by_category.is_object()) {
                continue;
            }

            BiomeSpawnList list;
            list.id = id;
            list.begin = static_cast<std::uint16_t>(out.biome_spawns.size());
            for (const auto& [category, entries] : by_category.members()) {
                for (const json::Value entry : entries) {
                    BiomeSpawn spawn;
                    spawn.type = entry["type"].text();
                    spawn.category = category;
                    spawn.weight = static_cast<std::uint16_t>(entry.value("weight", 0));
                    // The pack size is a number or a min/max pair, as the biome data allows.
                    const json::Value count = entry["count"];
                    if (count.is_object()) {
                        spawn.min_count = static_cast<std::uint8_t>(
                            count.value("min_inclusive", 1));
                        spawn.max_count = static_cast<std::uint8_t>(count.value("max_inclusive",
                            static_cast<int>(spawn.min_count)));
                    }
                    else if (count.is_integer()) {
                        spawn.min_count = static_cast<std::uint8_t>(count.integer());
                        spawn.max_count = spawn.min_count;
                    }
                    out.biome_spawns.push_back(std::move(spawn));
                }
            }
            list.count = static_cast<std::uint16_t>(out.biome_spawns.size() - list.begin);
            out.biome_lists.push_back(std::move(list));
        }
        return out.biome_lists.size();
    }

    // The tests and the server both run with an input directory somewhere above the working
    // directory, and an embedded build answers without a filesystem at all.
    inline bool read_data_file(const std::string& relative, std::string& text) {
        std::error_code ec;
        for (const char* prefix : { "input/", "", "../input/", "../../input/", "../../../input/" }) {
            const std::filesystem::path path = std::string(prefix) + relative;
            if (!std::filesystem::is_regular_file(path, ec) || ec) {
                ec.clear();
                continue;
            }
            std::ifstream file(path, std::ios::binary);
            if (!file) {
                continue;
            }
            text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
            if (!text.empty()) {
                return true;
            }
        }
        return terila::data::input::read_text(relative, text);
    }

    inline CatalogLoadResult load_catalog(MobCatalog& target) {
        CatalogLoadResult result;
        std::string entities;
        std::string traits;
        if (!read_data_file("entities/minecraft.json", entities)) {
            result.error = "cannot read entities/minecraft.json";
            return result;
        }
        if (!read_data_file("entities/mob_traits.json", traits)) {
            result.error = "cannot read entities/mob_traits.json";
            return result;
        }
        result = apply_mob_data(entities, traits, target);
        if (!result.error.empty()) {
            return result;
        }

        std::string biomes;
        if (!read_data_file("worldgen/biomes.json", biomes)) {
            result.error = "cannot read worldgen/biomes.json";
            return result;
        }
        result.biomes = apply_biome_spawns(biomes, target);
        return result;
    }

    inline CatalogLoadResult load_catalog() {
        return load_catalog(edit_catalog());
    }

} // namespace terila::entity::data
