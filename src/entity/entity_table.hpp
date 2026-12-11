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

        inline bool data_array(json::Document& document, std::string_view text,
            std::string_view name, simdjson::dom::array& out, std::string& error) {

            if (!document.load_text(text, error)) {
                error = std::string(name) + ": " + error;
                return false;
            }
            bool found = false;
            out = json::array_or_empty(document.root(), "data", found);
            if (!found) {
                error = std::string(name) + ": no data array";
                return false;
            }
            return true;
        }

    }

    // The trait file names the chain, the attribute values and the food of each type, and the
    // entity file gives that type its size and category. A type the entity file does not name
    // is skipped: the spawner and the client both describe it by that file.
    inline CatalogLoadResult apply_mob_data(std::string_view entities_text,
        std::string_view traits_text, MobCatalog& out) {

        CatalogLoadResult result;
        json::Document entities_document;
        simdjson::dom::array entities{};
        if (!detail::data_array(entities_document, entities_text, "entities", entities,
                result.error)) {
            return result;
        }
        json::Document traits_document;
        simdjson::dom::array traits{};
        if (!detail::data_array(traits_document, traits_text, "mob traits", traits,
                result.error)) {
            return result;
        }

        out.goals.clear();
        out.food.clear();
        out.mobs.clear();

        bool has_goals = false;
        for (simdjson::dom::element row : json::array_or_empty(traits_document.root(), "goals",
                 has_goals)) {
            GoalSpec goal;
            goal.kind = json::string_or(row, "kind");
            goal.priority = static_cast<std::uint8_t>(json::integer_or(row, "priority", 0));
            goal.speed = static_cast<float>(json::number_or(row, "speed", 1.0));
            goal.target = json::string_or(row, "target");
            out.goals.push_back(std::move(goal));
        }
        bool has_food = false;
        for (simdjson::dom::element item : json::array_or_empty(traits_document.root(), "food",
                 has_food)) {
            std::string_view value;
            if (item.get_string().get(value) == simdjson::SUCCESS) {
                out.food.emplace_back(value);
            }
        }

        for (simdjson::dom::element row : traits) {
            const std::string id = json::string_or(row, "id");
            if (id.empty()) {
                continue;
            }

            simdjson::dom::element entity{};
            bool matched = false;
            for (simdjson::dom::element candidate : entities) {
                if (json::string_or(candidate, "id") == id) {
                    entity = candidate;
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                continue;
            }

            MobSpec spec;
            spec.id = id;
            spec.width = static_cast<float>(json::number_or(entity, "width", spec.width));
            spec.height = static_cast<float>(json::number_or(entity, "height", spec.height));
            if (const auto category = parse_category(json::string_or(entity, "category"));
                category.has_value()) {
                spec.category = *category;
            }
            spec.max_health = static_cast<float>(json::number_or(row, "max_health",
                spec.max_health));
            spec.movement_speed = static_cast<float>(json::number_or(row, "movement_speed",
                spec.movement_speed));
            spec.attack_damage = static_cast<float>(json::number_or(row, "attack_damage",
                spec.attack_damage));
            spec.follow_range = static_cast<float>(json::number_or(row, "follow_range",
                spec.follow_range));
            spec.armor = static_cast<float>(json::number_or(row, "armor", spec.armor));
            if (const auto placement = parse_placement(json::string_or(row, "placement"));
                placement.has_value()) {
                spec.placement = *placement;
            }
            if (const auto light = parse_light(json::string_or(row, "light")); light.has_value()) {
                spec.light = *light;
            }
            spec.goal_begin = static_cast<std::uint16_t>(json::integer_or(row, "goal_begin", 0));
            spec.goal_count = static_cast<std::uint16_t>(json::integer_or(row, "goal_count", 0));
            spec.food_begin = static_cast<std::uint16_t>(json::integer_or(row, "food_begin", 0));
            spec.food_count = static_cast<std::uint16_t>(json::integer_or(row, "food_count", 0));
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
        simdjson::dom::array biomes{};
        std::string error;
        if (!detail::data_array(document, biomes_text, "biomes", biomes, error)) {
            return 0;
        }

        for (simdjson::dom::element biome : biomes) {
            const std::string id = json::string_or(biome, "id");
            if (id.empty()) {
                continue;
            }
            simdjson::dom::object by_category;
            if (biome["data"]["attributes"]["minecraft:gameplay/natural_mob_spawns"]
                    ["argument"]["spawns_by_category"].get_object().get(by_category) !=
                simdjson::SUCCESS) {
                continue;
            }

            BiomeSpawnList list;
            list.id = id;
            list.begin = static_cast<std::uint16_t>(out.biome_spawns.size());
            for (const auto& field : by_category) {
                const std::string category(field.key);
                simdjson::dom::array entries;
                if (field.value.get_array().get(entries) != simdjson::SUCCESS) {
                    continue;
                }
                for (simdjson::dom::element entry : entries) {
                    BiomeSpawn spawn;
                    spawn.type = json::string_or(entry, "type");
                    spawn.category = category;
                    spawn.weight = static_cast<std::uint16_t>(json::integer_or(entry, "weight", 0));
                    // The pack size is a number or a min/max pair, as the biome data allows.
                    simdjson::dom::element count{};
                    if (entry["count"].get(count) == simdjson::SUCCESS) {
                        if (count.is_object()) {
                            spawn.min_count = static_cast<std::uint8_t>(
                                json::integer_or(count, "min_inclusive", 1));
                            spawn.max_count = static_cast<std::uint8_t>(
                                json::integer_or(count, "max_inclusive", spawn.min_count));
                        }
                        else {
                            std::int64_t size = 1;
                            if (count.get_int64().get(size) == simdjson::SUCCESS) {
                                spawn.min_count = static_cast<std::uint8_t>(size);
                                spawn.max_count = spawn.min_count;
                            }
                        }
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
