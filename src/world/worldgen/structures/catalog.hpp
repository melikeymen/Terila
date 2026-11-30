#pragma once

// The structures the game assembles from a jigsaw start pool, and the placement and biome
// data their sets and tags carry. Every one of them is named in `worldgen/structures.json`
// and placed by one of the sets in `worldgen/structure_sets.json`, so the catalog is read
// from those files instead of being spelled out in code: a structure the data adds appears
// here without a new line of C++.

#include "data/input_store.hpp"
#include "world/terrain_noise.hpp"
#include "world/worldgen/structures/placement.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    // The bounds the assembler falls back on: the expansion depth the game stops at, how far
    // from the start a piece may reach, and the piece cap that keeps a breadth-first walk
    // finite when a pool refers back to itself.
    inline constexpr int kJigsawDepth = 7;
    inline constexpr int kJigsawReach = 80;
    inline constexpr int kJigsawPieces = 32;
    inline constexpr int kJigsawPiecesPerLayer = 16;

    // One `minecraft:jigsaw` entry of structures.json, flattened into the few fields the
    // assembler reads.
    struct JigsawSpec {
        std::string id;
        std::string set_id;
        std::string start_pool;
        std::string start_jigsaw_name;
        // The height the start piece stands at: one fixed value, or a range the site draws
        // from. Trial chambers use a range of their own, deep under the surface.
        int height_min = 0;
        int height_max = 0;
        bool has_height = false;
        bool project_start_to_heightmap = false;
        int size = 0;
        int max_distance = 0;
        std::string terrain_adaptation;
        bool use_expansion_hack = false;
        std::vector<std::string> biome_names;

        // The height this site starts at. A range is drawn from the site itself, so the same
        // seed always puts the same structure at the same depth. When the structure projects
        // its start onto the heightmap the caller adds the ground under it to this value,
        // which is how villages stand on the surface while trail ruins sit below it.
        std::int32_t sample_start_height(std::uint64_t seed, std::int32_t chunk_x,
            std::int32_t chunk_z) const {
            if (!has_height) {
                return 0;
            }
            if (height_max <= height_min) {
                return height_min;
            }
            const std::uint64_t mixed =
                site_seed(seed, chunk_x, chunk_z, 0x2545F4914F6CDD1Dull);
            const std::uint64_t span = static_cast<std::uint64_t>(height_max - height_min + 1);
            return static_cast<std::int32_t>(height_min + static_cast<int>(mixed % span));
        }
    };

    inline bool read_worldgen_doc(const char* path, nlohmann::json& out) {
        std::string text;
        if (!data::input::read_text(path, text)) {
            return false;
        }
        try {
            out = nlohmann::json::parse(text);
        }
        catch (const std::exception&) {
            return false;
        }
        return out.contains("data") && out["data"].is_array();
    }

    // The two documents every lookup below starts from, parsed once: startup asks for a set,
    // its spread and its biomes repeatedly, and the files name hundreds of entries.
    inline const nlohmann::json& structures_doc() {
        static const nlohmann::json doc = [] {
            nlohmann::json parsed;
            read_worldgen_doc("worldgen/structures.json", parsed);
            return parsed;
        }();
        return doc;
    }

    inline const nlohmann::json& structure_sets_doc() {
        static const nlohmann::json doc = [] {
            nlohmann::json parsed;
            read_worldgen_doc("worldgen/structure_sets.json", parsed);
            return parsed;
        }();
        return doc;
    }

    // One registry's tags from tags/all.json. A structure names its biomes as a tag far more
    // often than as a list, and a processor names its blocks the same way, so both readers
    // share this table.
    inline std::unordered_map<std::string, std::vector<std::string>> load_registry_tags(
        std::string_view registry) {
        std::unordered_map<std::string, std::vector<std::string>> loaded;
        std::string text;
        if (!data::input::read_text("tags/all.json", text)) {
            return loaded;
        }
        try {
            const nlohmann::json parsed = nlohmann::json::parse(text);
            for (const nlohmann::json& entry : parsed.at("data")) {
                if (entry.value("registry", std::string()) != registry) {
                    continue;
                }
                for (const nlohmann::json& tag : entry.at("tags")) {
                    std::vector<std::string>& names = loaded[tag.value("id", std::string())];
                    for (const nlohmann::json& value : tag.at("values")) {
                        const std::string name = value.is_string()
                            ? value.get<std::string>()
                            : value.value("id", std::string());
                        if (!name.empty()) {
                            names.push_back(name);
                        }
                    }
                }
                break;
            }
        }
        catch (const std::exception&) {
        }
        return loaded;
    }

    inline const std::unordered_map<std::string, std::vector<std::string>>& biome_tags() {
        static const std::unordered_map<std::string, std::vector<std::string>> table =
            load_registry_tags("minecraft:worldgen/biome");
        return table;
    }

    inline const std::unordered_map<std::string, std::vector<std::string>>& block_tags() {
        static const std::unordered_map<std::string, std::vector<std::string>> table =
            load_registry_tags("minecraft:block");
        return table;
    }

    // A `biomes` field names either one tag (`#minecraft:has_structure/village_plains`) or a
    // list of them, each with or without a biome of its own.
    inline std::vector<std::string> expand_biomes(const nlohmann::json& field) {
        std::vector<std::string> names;
        const auto add = [&names](const std::string& entry) {
            if (entry.empty()) {
                return;
            }
            if (entry.front() != '#') {
                names.push_back(entry);
                return;
            }
            const auto found = biome_tags().find(entry.substr(1));
            if (found == biome_tags().end()) {
                return;
            }
            for (const std::string& name : found->second) {
                if (name.front() != '#') {
                    names.push_back(name);
                }
            }
        };
        if (field.is_string()) {
            add(field.get<std::string>());
        }
        else if (field.is_array()) {
            for (const nlohmann::json& entry : field) {
                add(entry.is_string() ? entry.get<std::string>()
                                      : entry.value("id", std::string()));
            }
        }
        return names;
    }

    // The biomes of every structure, expanded from its tags, read once per structure id.
    inline const std::unordered_map<std::string, std::vector<std::string>>& structure_biomes() {
        static const std::unordered_map<std::string, std::vector<std::string>> table = [] {
            std::unordered_map<std::string, std::vector<std::string>> loaded;
            const nlohmann::json& doc = structures_doc();
            if (!doc.contains("data")) {
                return loaded;
            }
            for (const nlohmann::json& entry : doc.at("data")) {
                const nlohmann::json& data = entry.at("data");
                if (data.contains("biomes")) {
                    loaded.emplace(entry.value("id", std::string()),
                        expand_biomes(data.at("biomes")));
                }
            }
            return loaded;
        }();
        return table;
    }

    inline std::vector<std::string> biome_names_of(const std::string& structure_id) {
        const auto found = structure_biomes().find(structure_id);
        return found == structure_biomes().end() ? std::vector<std::string>{}
                                                 : found->second;
    }

    // The placement block of every set, keyed by set id.
    inline const std::unordered_map<std::string, StructureSpread>& structure_spreads() {
        static const std::unordered_map<std::string, StructureSpread> table = [] {
            std::unordered_map<std::string, StructureSpread> loaded;
            const nlohmann::json& doc = structure_sets_doc();
            if (!doc.contains("data")) {
                return loaded;
            }
            for (const nlohmann::json& entry : doc.at("data")) {
                const nlohmann::json& data = entry.at("data");
                if (!data.contains("placement")) {
                    continue;
                }
                const nlohmann::json& placement = data.at("placement");
                StructureSpread spread;
                spread.salt = placement.value("salt", 0);
                spread.spacing = placement.value("spacing", 0);
                spread.separation = placement.value("separation", 0);
                loaded.emplace(entry.value("id", std::string()), spread);
            }
            return loaded;
        }();
        return table;
    }

    // An unknown set places nothing, which is what a set with no spacing does as well.
    inline StructureSpread spread_of_set(const std::string& set_id) {
        const auto found = structure_spreads().find(set_id);
        return found == structure_spreads().end() ? StructureSpread{} : found->second;
    }

    // The structures a set may place, so a set that names five village kinds hands each kind
    // the placement of the one set they share.
    inline std::vector<JigsawSpec> jigsaw_specs() {
        std::vector<JigsawSpec> specs;
        const nlohmann::json& structures = structures_doc();
        const nlohmann::json& sets = structure_sets_doc();
        if (!structures.contains("data") || !sets.contains("data")) {
            return specs;
        }

        std::unordered_map<std::string, std::string> set_of;
        for (const nlohmann::json& set : sets.at("data")) {
            const std::string set_id = set.value("id", std::string());
            const nlohmann::json& data = set.at("data");
            if (!data.contains("structures")) {
                continue;
            }
            for (const nlohmann::json& member : data.at("structures")) {
                const std::string id = member.value("structure", std::string());
                if (!id.empty()) {
                    set_of.emplace(id, set_id);
                }
            }
        }

        for (const nlohmann::json& entry : structures.at("data")) {
            const nlohmann::json& data = entry.at("data");
            if (data.value("type", std::string()) != "minecraft:jigsaw") {
                continue;
            }
            JigsawSpec spec;
            spec.id = entry.value("id", std::string());
            const auto set = set_of.find(spec.id);
            spec.set_id = set == set_of.end() ? std::string() : set->second;
            spec.start_pool = data.value("start_pool", std::string());
            spec.start_jigsaw_name = data.value("start_jigsaw_name", std::string());
            spec.size = data.value("size", 0);
            spec.max_distance = data.value("max_distance_from_center", 0);
            spec.terrain_adaptation = data.value("terrain_adaptation", "minecraft:none");
            spec.use_expansion_hack = data.value("use_expansion_hack", false);
            spec.project_start_to_heightmap = data.contains("project_start_to_heightmap");
            if (data.contains("start_height") && data.at("start_height").is_object()) {
                const nlohmann::json& height = data.at("start_height");
                // A height provider is either one absolute height (`{"absolute": -27}`),
                // a constant provider, or a uniform range between two absolute heights.
                // The range is what puts trial chambers between -40 and -20.
                const auto absolute = [](const nlohmann::json& value, int fallback) {
                    if (value.is_object() && value.contains("absolute")) {
                        return value.at("absolute").get<int>();
                    }
                    if (value.is_number()) {
                        return value.get<int>();
                    }
                    return fallback;
                };
                if (height.contains("absolute")) {
                    spec.height_min = absolute(height, 0);
                    spec.height_max = spec.height_min;
                    spec.has_height = true;
                }
                else if (height.contains("min_inclusive") || height.contains("max_inclusive")) {
                    spec.height_min =
                        absolute(height.value("min_inclusive", nlohmann::json()), 0);
                    spec.height_max = absolute(
                        height.value("max_inclusive", nlohmann::json()), spec.height_min);
                    if (spec.height_max < spec.height_min) {
                        std::swap(spec.height_min, spec.height_max);
                    }
                    spec.has_height = true;
                }
                else if (height.contains("value")) {
                    spec.height_min = absolute(height.at("value"), 0);
                    spec.height_max = spec.height_min;
                    spec.has_height = true;
                }
            }
            spec.biome_names = biome_names_of(spec.id);
            if (spec.start_pool.empty()) {
                continue;
            }
            specs.push_back(std::move(spec));
        }
        return specs;
    }

} // namespace terila::world::worldgen
