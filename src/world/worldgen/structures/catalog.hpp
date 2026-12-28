#pragma once

// The structures the game assembles from a jigsaw start pool, and the placement and biome
// data their sets and tags carry. Every one of them is named in `worldgen/structures.json`
// and placed by one of the sets in `worldgen/structure_sets.json`, so the catalog is read
// from those files instead of being spelled out in code: a structure the data adds appears
// here without a new line of C++.

#include "data/input_store.hpp"
#include "world/terrain_noise.hpp"
#include "world/worldgen/structures/placement.hpp"

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "world/worldgen/json_alias.hpp"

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

    // The catalog keeps every parsed file for the life of the server: its values point into
    // the buffer that the document owns. A file is parsed once, however many registries ask
    // for it.
    inline json::Value read_worldgen_doc(const std::string& path) {
        static std::mutex lock;
        static std::unordered_map<std::string, json::Value> loaded;
        {
            const std::lock_guard guard(lock);
            if (const auto found = loaded.find(path); found != loaded.end()) {
                return found->second;
            }
        }

        std::string text;
        if (!data::input::read_text_anywhere(path, text)) {
            return json::Value{};
        }
        std::string error;
        const json::Value root = json::parse_shared(text, error);
        if (!root.valid() || !root["data"].is_array()) {
            return json::Value{};
        }
        {
            const std::lock_guard guard(lock);
            loaded[path] = root;
        }
        return root;
    }

    // The two documents every lookup below starts from, parsed once: startup asks for a set,
    // its spread and its biomes repeatedly, and the files name hundreds of entries.
    inline const json::Value& structures_doc() {
        static const json::Value doc = read_worldgen_doc("worldgen/structures.json");
        return doc;
    }

    inline const json::Value& structure_sets_doc() {
        static const json::Value doc = read_worldgen_doc("worldgen/structure_sets.json");
        return doc;
    }

    // One registry's tags from tags/all.json. A structure names its biomes as a tag far more
    // often than as a list, and a processor names its blocks the same way, so both readers
    // share this table.
    inline std::unordered_map<std::string, std::vector<std::string>> load_registry_tags(
        std::string_view registry) {
        std::unordered_map<std::string, std::vector<std::string>> loaded;
        const json::Value parsed = read_worldgen_doc("tags/all.json");
        if (!parsed.valid()) {
            return loaded;
        }
        for (const json::Value entry : parsed.at("data")) {
            if (entry.value("registry", std::string()) != registry) {
                continue;
            }
            for (const json::Value tag : entry.at("tags")) {
                std::vector<std::string>& names = loaded[tag.value("id", std::string())];
                for (const json::Value value : tag.at("values")) {
                    const std::string name = value.is_string()
                        ? value.text()
                        : value.value("id", std::string());
                    if (!name.empty()) {
                        names.push_back(name);
                    }
                }
            }
            break;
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
    inline std::vector<std::string> expand_biomes(const json::Value& field) {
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
            add(field.text());
        }
        else if (field.is_array()) {
            for (const json::Value entry : field) {
                add(entry.is_string() ? entry.text() : entry.value("id", std::string()));
            }
        }
        return names;
    }

    // The biomes of every structure, expanded from its tags, read once per structure id.
    inline const std::unordered_map<std::string, std::vector<std::string>>& structure_biomes() {
        static const std::unordered_map<std::string, std::vector<std::string>> table = [] {
            std::unordered_map<std::string, std::vector<std::string>> loaded;
            const json::Value& doc = structures_doc();
            for (const json::Value entry : doc.at("data")) {
                const json::Value data = entry.at("data");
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
            const json::Value& doc = structure_sets_doc();
            for (const json::Value entry : doc.at("data")) {
                const json::Value data = entry.at("data");
                if (!data.contains("placement")) {
                    continue;
                }
                const json::Value placement = data.at("placement");
                StructureSpread spread;
                spread.set_id = entry.value("id", std::string());
                spread.salt = static_cast<std::uint64_t>(placement.at("salt").integer(0));
                spread.spacing = static_cast<int>(placement.at("spacing").integer(0));
                spread.separation = static_cast<int>(placement.at("separation").integer(0));
                if (placement.value("spread_type", std::string("minecraft:linear")) ==
                    "minecraft:triangular") {
                    spread.spread_type = SpreadType::Triangular;
                }
                spread.frequency = placement.value("frequency", 1.0);
                const std::string method = placement.value("frequency_reduction_method",
                    std::string("default"));
                if (method == "legacy_type_1") {
                    spread.frequency_method = FrequencyMethod::LegacyType1;
                }
                else if (method == "legacy_type_2") {
                    spread.frequency_method = FrequencyMethod::LegacyType2;
                }
                else if (method == "legacy_type_3") {
                    spread.frequency_method = FrequencyMethod::LegacyType3;
                }
                if (placement.contains("locate_offset") &&
                    placement.at("locate_offset").is_array()) {
                    const json::Value& offset = placement.at("locate_offset");
                    if (offset.size() >= 3) {
                        spread.locate_x = static_cast<std::int32_t>(offset.at(0).integer(0));
                        spread.locate_z = static_cast<std::int32_t>(offset.at(2).integer(0));
                    }
                }
                if (placement.contains("exclusion_zone") &&
                    placement.at("exclusion_zone").is_object()) {
                    const json::Value& zone = placement.at("exclusion_zone");
                    spread.has_exclusion = true;
                    spread.exclusion_set = zone.value("other_set", std::string());
                    spread.exclusion_range =
                        static_cast<int>(zone.at("chunk_count").integer(0));
                }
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

    // One weighted member of a structure set.
    struct StructureSetMember {
        std::string id;
        int weight = 1;
    };

    inline const std::unordered_map<std::string, std::vector<StructureSetMember>>&
    structure_set_members() {
        static const std::unordered_map<std::string, std::vector<StructureSetMember>> table = [] {
            std::unordered_map<std::string, std::vector<StructureSetMember>> loaded;
            const json::Value& doc = structure_sets_doc();
            for (const json::Value entry : doc.at("data")) {
                const json::Value data = entry.at("data");
                if (!data.contains("structures")) {
                    continue;
                }
                std::vector<StructureSetMember>& members =
                    loaded[entry.value("id", std::string())];
                for (const json::Value member : data.at("structures")) {
                    StructureSetMember item;
                    item.id = member.value("structure", std::string());
                    item.weight = static_cast<int>(member.at("weight").integer(1));
                    if (!item.id.empty()) {
                        members.push_back(std::move(item));
                    }
                }
            }
            return loaded;
        }();
        return table;
    }

    // The set a structure belongs to, read once from structure_sets.json.
    inline const std::unordered_map<std::string, std::string>& structure_set_of() {
        static const std::unordered_map<std::string, std::string> table = [] {
            std::unordered_map<std::string, std::string> loaded;
            const json::Value& sets = structure_sets_doc();
            for (const json::Value set : sets.at("data")) {
                const std::string set_id = set.value("id", std::string());
                const json::Value data = set.at("data");
                if (!data.contains("structures")) {
                    continue;
                }
                for (const json::Value member : data.at("structures")) {
                    const std::string id = member.value("structure", std::string());
                    if (!id.empty()) {
                        loaded.emplace(id, set_id);
                    }
                }
            }
            return loaded;
        }();
        return table;
    }

    // The structures a set may place, so a set that names five village kinds hands each kind
    // the placement of the one set they share.
    inline std::vector<JigsawSpec> jigsaw_specs() {
        std::vector<JigsawSpec> specs;
        const json::Value& structures = structures_doc();
        if (!structures.contains("data")) {
            return specs;
        }
        const auto& set_of = structure_set_of();

        for (const json::Value entry : structures.at("data")) {
            const json::Value data = entry.at("data");
            if (data.value("type", std::string()) != "minecraft:jigsaw") {
                continue;
            }
            JigsawSpec spec;
            spec.id = entry.value("id", std::string());
            const auto set = set_of.find(spec.id);
            spec.set_id = set == set_of.end() ? std::string() : set->second;
            spec.start_pool = data.value("start_pool", std::string());
            spec.start_jigsaw_name = data.value("start_jigsaw_name", std::string());
            spec.size = static_cast<int>(data.at("size").integer(0));
            spec.max_distance =
                static_cast<int>(data.at("max_distance_from_center").integer(0));
            spec.terrain_adaptation = data.value("terrain_adaptation", "minecraft:none");
            spec.use_expansion_hack = data.value("use_expansion_hack", false);
            spec.project_start_to_heightmap = data.contains("project_start_to_heightmap");
            if (data.contains("start_height") && data.at("start_height").is_object()) {
                const json::Value height = data.at("start_height");
                // A height provider is either one absolute height (`{"absolute": -27}`),
                // a constant provider, or a uniform range between two absolute heights.
                // The range is what puts trial chambers between -40 and -20.
                const auto absolute = [](const json::Value& value, int fallback) {
                    if (value.is_object() && value.contains("absolute")) {
                        return static_cast<int>(value.at("absolute").integer(fallback));
                    }
                    if (value.is_number()) {
                        return static_cast<int>(value.integer(fallback));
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
                        absolute(height.value("min_inclusive", json::Value()), 0);
                    spec.height_max = absolute(
                        height.value("max_inclusive", json::Value()), spec.height_min);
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

    // The structures that are not jigsaw assemblies: igloos, ocean ruins, swamp huts, buried
    // treasure, nether fossils and the single-piece desert pyramid and jungle temple. Their
    // data names the same fields the game's codecs read: the placement set and biomes, and
    // the type's own settings.
    struct TemplateStructureSpec {
        std::string id;
        std::string type;
        std::string set_id;
        std::vector<std::string> biome_names;
        bool cold = false;
        float large_probability = 0.0f;
        float cluster_probability = 0.0f;
        std::string terrain_adaptation = "minecraft:none";
        bool has_height = false;
        std::string height_min_kind = "absolute";
        int height_min_value = 0;
        std::string height_max_kind = "absolute";
        int height_max_value = 0;
    };

    inline std::vector<TemplateStructureSpec> template_structure_specs() {
        std::vector<TemplateStructureSpec> specs;
        const json::Value& structures = structures_doc();
        if (!structures.contains("data")) {
            return specs;
        }
        const auto& set_of = structure_set_of();
        for (const json::Value entry : structures.at("data")) {
            const json::Value data = entry.at("data");
            const std::string type = data.value("type", std::string());
            if (type != "minecraft:igloo" && type != "minecraft:ocean_ruin" &&
                type != "minecraft:swamp_hut" && type != "minecraft:buried_treasure" &&
                type != "minecraft:nether_fossil" && type != "minecraft:desert_pyramid" &&
                type != "minecraft:jungle_temple") {
                continue;
            }
            TemplateStructureSpec spec;
            spec.id = entry.value("id", std::string());
            spec.type = type;
            const auto set = set_of.find(spec.id);
            spec.set_id = set == set_of.end() ? std::string() : set->second;
            spec.biome_names = biome_names_of(spec.id);
            spec.cold = data.value("biome_temp", std::string("warm")) == "cold";
            spec.large_probability = data.value("large_probability", 0.0);
            spec.cluster_probability = data.value("cluster_probability", 0.0);
            spec.terrain_adaptation =
                data.value("terrain_adaptation", std::string("minecraft:none"));
            if (data.contains("height") && data.at("height").is_object()) {
                const json::Value height = data.at("height");
                const auto anchor = [](const json::Value& value, std::string& kind, int& out) {
                    if (!value.is_object()) {
                        if (value.is_number()) {
                            kind = "absolute";
                            out = static_cast<int>(value.integer());
                        }
                        return;
                    }
                    if (value.contains("absolute")) {
                        kind = "absolute";
                        out = static_cast<int>(value.at("absolute").integer());
                    }
                    else if (value.contains("below_top")) {
                        kind = "below_top";
                        out = static_cast<int>(value.at("below_top").integer());
                    }
                    else if (value.contains("above_bottom")) {
                        kind = "above_bottom";
                        out = static_cast<int>(value.at("above_bottom").integer());
                    }
                    else if (value.contains("relative_to_sea_level")) {
                        kind = "relative_to_sea_level";
                        out = static_cast<int>(value.at("relative_to_sea_level").integer());
                    }
                };
                if (height.contains("min_inclusive") || height.contains("max_inclusive")) {
                    const json::Value low = height.contains("min_inclusive")
                        ? height.at("min_inclusive") : height.at("max_inclusive");
                    const json::Value high = height.contains("max_inclusive")
                        ? height.at("max_inclusive") : height.at("min_inclusive");
                    anchor(low, spec.height_min_kind, spec.height_min_value);
                    anchor(high, spec.height_max_kind, spec.height_max_value);
                    spec.has_height = true;
                }
                else if (height.contains("value")) {
                    anchor(height.at("value"), spec.height_min_kind, spec.height_min_value);
                    spec.height_max_kind = spec.height_min_kind;
                    spec.height_max_value = spec.height_min_value;
                    spec.has_height = true;
                }
                else if (height.contains("absolute") || height.is_number()) {
                    anchor(height, spec.height_min_kind, spec.height_min_value);
                    spec.height_max_kind = spec.height_min_kind;
                    spec.height_max_value = spec.height_min_value;
                    spec.has_height = true;
                }
            }
            specs.push_back(std::move(spec));
        }
        return specs;
    }

} // namespace terila::world::worldgen
