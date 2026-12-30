#pragma once

// Jigsaw structure assembly: a structure starts from a template pool, each piece exposes
// jigsaw blocks that name a target pool and a target jigsaw name. The game picks a piece
// from that pool whose jigsaw block matches, aligns the two jigsaws so they face each
// other, checks the footprint against the space already taken and lays the piece at the
// height the connection gives it. The flow follows the game's placer: the start piece is
// shifted to its ground plane, terrain-matching connections take their height from the
// world surface, and every connection leaves a junction the terrain beardifier smooths.

#include "data/input_store.hpp"
#include "world/worldgen/structures/catalog.hpp"
#include "world/worldgen/structures/placement.hpp"
#include "world/worldgen/structures/site.hpp"
#include "world/worldgen/structures/template.hpp"
#include "world/worldgen/java_random.hpp"

#include "world/worldgen/json_alias.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    // A template pool element.
    struct PoolElement {
        enum class Type { Single, LegacySingle, List, Feature, Empty } type = Type::Empty;

        std::string location;
        std::vector<PoolElement> elements;
        std::string feature;
        std::string processors;
        std::string projection = "rigid";
        int weight = 1;
    };

    // A template pool (from template_pools.json).
    struct TemplatePool {
        std::string id;
        std::vector<PoolElement> elements;
        std::string fallback;

        int total_weight() const {
            int total = 0;
            for (const PoolElement& element : elements) {
                total += std::max(1, element.weight);
            }
            return total;
        }

        const PoolElement* template_at(int index) const {
            for (const PoolElement& element : elements) {
                const int weight = std::max(1, element.weight);
                if (index < weight) {
                    return &element;
                }
                index -= weight;
            }
            return nullptr;
        }
    };

    inline PoolElement parse_pool_element(const json::Value& je);

    inline bool load_pool_into(const std::string& pool_id, TemplatePool& out) {
        static std::unordered_map<std::string, TemplatePool> cache;
        static std::once_flag once;
        std::call_once(once, [&] {
            std::string text;
            if (!data::input::read_text_anywhere("worldgen/template_pools.json", text)) {
                return;
            }
            std::string error;
            const json::Value parsed = json::parse_shared(text, error);
            for (const json::Value entry : parsed.at("data")) {
                const std::string id = entry.at("id").text();
                TemplatePool pool;
                pool.id = id;
                pool.fallback = entry.at("data").value("fallback", "minecraft:empty");
                for (const json::Value elem : entry.at("data").at("elements")) {
                    pool.elements.push_back(parse_pool_element(elem.at("element")));
                }
                cache.emplace(std::move(id), std::move(pool));
            }
        });
        const auto found = cache.find(pool_id);
        if (found == cache.end()) {
            return false;
        }
        out = found->second;
        return true;
    }

    // Parse a pool element from JSON.
    inline PoolElement parse_pool_element(const json::Value& je) {
        PoolElement pe;
        const std::string type = je.value("element_type", std::string());
        if (type == "minecraft:single_pool_element") {
            pe.type = PoolElement::Type::Single;
        }
        else if (type == "minecraft:legacy_single_pool_element") {
            pe.type = PoolElement::Type::LegacySingle;
        }
        else if (type == "minecraft:list_pool_element") {
            pe.type = PoolElement::Type::List;
        }
        else if (type == "minecraft:feature_pool_element") {
            pe.type = PoolElement::Type::Feature;
        }
        else if (type == "minecraft:empty_pool_element") {
            pe.type = PoolElement::Type::Empty;
        }
        pe.location = je.value("location", std::string());
        pe.feature = je.value("feature", std::string());
        if (je.contains("processors")) {
            const json::Value proc = je.at("processors");
            if (proc.is_string()) {
                pe.processors = proc.text();
            }
            else if (proc.is_object() && proc.contains("processors")) {
                pe.processors = "inline";
            }
        }
        pe.projection = je.value("projection", "rigid");
        pe.weight = static_cast<int>(je.at("weight").integer(1));
        if (pe.type == PoolElement::Type::List) {
            for (const json::Value child : je["elements"]) {
                pe.elements.push_back(parse_pool_element(child));
            }
        }
        return pe;
    }

    inline std::optional<TemplatePool> load_pool(const std::string& pool_id) {
        TemplatePool pool;
        if (!load_pool_into(pool_id, pool)) {
            return std::nullopt;
        }
        return pool;
    }

    // ---------------------------------------------------------------------------------
    // Processor lists: the worldgen rules that weather a placed piece (cracked bricks,
    // mossy cobble, rot). A piece names a list in its pool element; the list runs over the
    // template cells before they are placed.
    // ---------------------------------------------------------------------------------

    struct RuleEntry {
        enum class InputType { AlwaysTrue, BlockMatch, RandomBlockMatch, TagMatch } input =
            InputType::AlwaysTrue;

        std::int32_t input_state = -1;
        std::vector<std::int32_t> input_states;
        double probability = 1.0;
        std::int32_t output_state = 0;
    };

    struct ProcessorList {
        std::vector<RuleEntry> rules;
        bool has_rot = false;
        double integrity = 1.0;
        bool has_rot_table = false;
        std::vector<std::int32_t> rot_table;
        std::vector<std::int32_t> protected_states;
    };

    inline bool state_in(const std::vector<std::int32_t>& states, std::int32_t state) {
        for (const std::int32_t value : states) {
            if (value == state) {
                return true;
            }
        }
        return false;
    }

    template<class Rng>
    inline double unit_draw(Rng& rng) {
        return rng.next_double();
    }

    inline double unit_draw(std::uint64_t& state) {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<double>(state >> 11) * (1.0 / 9007199254740992.0);
    }

    inline std::vector<std::int32_t> resolve_tag(const std::string& tag,
        const StateTextResolver& resolve) {
        std::vector<std::int32_t> states;
        std::string name = tag;
        if (!name.empty() && name.front() == '#') {
            name.erase(0, 1);
        }
        const auto found = block_tags().find(name);
        if (found == block_tags().end()) {
            return states;
        }
        for (const std::string& block : found->second) {
            const std::int32_t state = resolve(block);
            if (state >= 0) {
                states.push_back(state);
            }
        }
        return states;
    }

    inline std::string property_text(const json::Value& value) {
        if (value.is_string()) {
            return value.text();
        }
        if (value.is_boolean()) {
            return value.boolean() ? "true" : "false";
        }
        if (value.is_number()) {
            return std::to_string(value.integer());
        }
        return {};
    }

    inline std::string state_text(const json::Value& value) {
        if (value.is_string()) {
            return value.text();
        }
        if (!value.is_object()) {
            return "minecraft:air";
        }
        std::string text = value.value("id", std::string("minecraft:air"));
        const json::Value properties = value.at("properties");
        if (properties.is_object()) {
            std::map<std::string, std::string> ordered;
            for (const auto& [key, property] : properties.members()) {
                ordered.emplace(key, property_text(property));
            }
            text.push_back('[');
            bool first = true;
            for (const auto& [key, property] : ordered) {
                if (!first) {
                    text.push_back(',');
                }
                first = false;
                text += key;
                text.push_back('=');
                text += property;
            }
            text.push_back(']');
        }
        return text;
    }

    inline std::int32_t predicate_state(const json::Value& predicate,
        const StateTextResolver& resolve) {
        if (predicate.contains("block_state")) {
            return resolve(state_text(predicate.at("block_state")));
        }
        if (predicate.contains("block")) {
            return resolve(state_text(predicate.at("block")));
        }
        return -1;
    }

    inline std::optional<ProcessorList> load_processor_list(const std::string& id,
        const StateTextResolver& resolve) {
        static const json::Value file = [] {
            std::string text;
            if (!data::input::read_text_anywhere("worldgen/processor_lists.json", text)) {
                return json::Value{};
            }
            std::string error;
            return json::parse_shared(text, error);
        }();
        if (!file.valid()) {
            return std::nullopt;
        }

        for (const json::Value entry : file.at("data")) {
            if (entry.at("id").text() != id) {
                continue;
            }
            ProcessorList list;
            if (!entry.contains("data") || !entry.at("data").contains("processors")) {
                return list;
            }
            for (const json::Value processor : entry.at("data").at("processors")) {
                const std::string type = processor.value("processor_type", std::string());
                if (type == "minecraft:block_rot") {
                    list.has_rot = true;
                    list.integrity = processor.value("integrity", 1.0);
                    if (processor.contains("rottable_blocks")) {
                        list.has_rot_table = true;
                        list.rot_table =
                            resolve_tag(processor.at("rottable_blocks").text(), resolve);
                    }
                }
                else if (type == "minecraft:protected_blocks") {
                    if (processor.contains("value")) {
                        const auto states = resolve_tag(processor.at("value").text(), resolve);
                        list.protected_states.insert(list.protected_states.end(),
                            states.begin(), states.end());
                    }
                }
                else if (type == "minecraft:rule") {
                    for (const json::Value rule : processor.at("rules")) {
                        if (rule.contains("location_predicate") &&
                            rule.at("location_predicate").value("predicate_type",
                                std::string()) != "minecraft:always_true") {
                            continue;
                        }
                        if (rule.contains("position_predicate")) {
                            continue;
                        }
                        RuleEntry compiled;
                        const json::Value predicate = rule.at("input_predicate");
                        const std::string predicate_type =
                            predicate.value("predicate_type", "minecraft:always_true");
                        if (predicate_type == "minecraft:block_match") {
                            compiled.input = RuleEntry::InputType::BlockMatch;
                            compiled.input_state = predicate_state(predicate, resolve);
                        }
                        else if (predicate_type == "minecraft:random_block_match") {
                            compiled.input = RuleEntry::InputType::RandomBlockMatch;
                            compiled.input_state = predicate_state(predicate, resolve);
                            compiled.probability = predicate.value("probability", 0.0);
                        }
                        else if (predicate_type == "minecraft:tag_match") {
                            compiled.input = RuleEntry::InputType::TagMatch;
                            compiled.input_states =
                                resolve_tag(predicate.value("tag", std::string()), resolve);
                            if (compiled.input_states.empty()) {
                                continue;
                            }
                        }
                        else {
                            compiled.input = RuleEntry::InputType::AlwaysTrue;
                        }
                        compiled.output_state = rule.contains("output_state")
                            ? resolve(state_text(rule.at("output_state")))
                            : 0;
                        list.rules.push_back(std::move(compiled));
                    }
                }
            }
            return list;
        }
        return std::nullopt;
    }

    template<class Rng>
    inline void apply_processors(StructureTemplate& tmpl, const ProcessorList& list, Rng& rng) {
        if (list.has_rot) {
            for (TemplateCell& cell : tmpl.cells) {
                if (cell.state == 0) {
                    continue;
                }
                if (state_in(list.protected_states, cell.state)) {
                    continue;
                }
                if (list.has_rot_table && !state_in(list.rot_table, cell.state)) {
                    continue;
                }
                if (unit_draw(rng) >= list.integrity) {
                    cell.state = 0;
                }
            }
        }
        for (TemplateCell& cell : tmpl.cells) {
            if (cell.state == 0) {
                continue;
            }
            for (const RuleEntry& rule : list.rules) {
                bool matches = false;
                switch (rule.input) {
                    case RuleEntry::InputType::AlwaysTrue:
                        matches = true;
                        break;
                    case RuleEntry::InputType::BlockMatch:
                        matches = cell.state == rule.input_state;
                        break;
                    case RuleEntry::InputType::RandomBlockMatch:
                        matches = cell.state == rule.input_state &&
                            unit_draw(rng) < rule.probability;
                        break;
                    case RuleEntry::InputType::TagMatch:
                        matches = state_in(rule.input_states, cell.state);
                        break;
                }
                if (matches) {
                    cell.state = rule.output_state;
                    break;
                }
            }
        }
    }

    // Extract jigsaw blocks from a template's block_entities.
    inline std::vector<JigsawBlock> extract_jigsaws(const StructureTemplate& tmpl,
        const json::Value& parsed) {
        std::vector<JigsawBlock> jigsaws;
        const json::Value block_entities = parsed.at("block_entities");
        if (!block_entities.is_array()) {
            return jigsaws;
        }
        for (const json::Value be : block_entities) {
            if (!be.is_object()) continue;
            const json::Value nbt = be.at("nbt");
            if (!nbt.is_object()) continue;
            if (nbt.value("id", std::string()) != "minecraft:jigsaw") continue;

            JigsawBlock jb;
            const json::Value pos = be.at("pos");
            if (pos.is_array() && pos.size() >= 3) {
                jb.x = static_cast<std::int32_t>(pos.at(std::size_t{ 0 }).integer());
                jb.y = static_cast<std::int32_t>(pos.at(std::size_t{ 1 }).integer());
                jb.z = static_cast<std::int32_t>(pos.at(std::size_t{ 2 }).integer());
            }
            jb.orientation = be.value("state", std::string());
            parse_jigsaw_orientation(jb.orientation, jb.front, jb.top, jb.has_orientation);
            jb.name = nbt.value("name", std::string());
            jb.target_pool = nbt.value("pool", std::string());
            jb.target_name = nbt.value("target", std::string());
            jb.final_state = nbt.value("final_state", "minecraft:air");
            jb.joint = nbt.value("joint", "");
            if (jb.joint.empty()) {
                const bool horizontal = jb.front != kDirUp && jb.front != kDirDown;
                jb.joint = horizontal ? "aligned" : "rollable";
            }
            jb.placement_priority =
                static_cast<int>(nbt.at("placement_priority").integer(0));
            jb.selection_priority =
                static_cast<int>(nbt.at("selection_priority").integer(0));
            jigsaws.push_back(jb);
        }
        return jigsaws;
    }

    inline bool load_template_with_jigsaws(std::string_view id,
        const StateTextResolver& resolve, StructureTemplate& out_tmpl,
        std::vector<JigsawBlock>& out_jigsaws) {
        static std::unordered_map<std::string, std::pair<StructureTemplate, std::vector<JigsawBlock>>> cache;
        static std::unordered_map<std::string, bool> negative_cache;
        static std::mutex mutex;

        // The resolved states in a cached template depend on the caller's resolver, so the
        // key carries a small fingerprint of it: a caller that resolves states to other
        // numbers gets its own template instead of the states of an earlier caller.
        std::string key = data::input::root() + '|' + std::string(id) + '|';
        if (resolve) {
            key += std::to_string(resolve("minecraft:air")) + ',' +
                std::to_string(resolve("minecraft:stone")) + ',' +
                std::to_string(resolve("minecraft:stone_bricks")) + ',' +
                std::to_string(resolve("minecraft:oak_stairs[facing=north,half=bottom,shape=straight,waterlogged=false]"));
        }
        {
            const std::lock_guard lock(mutex);
            const auto cached = cache.find(key);
            if (cached != cache.end()) {
                out_tmpl = cached->second.first;
                out_jigsaws = cached->second.second;
                return true;
            }
            if (negative_cache.find(key) != negative_cache.end()) {
                return false;
            }
        }

        std::string text;
        if (!data::input::read_text_anywhere(template_path(id), text)) {
            return false;
        }

        {
            std::string error;
            const json::Value parsed = json::parse_shared(text, error);
            if (!parsed.valid()) {
                const std::lock_guard lock(mutex);
                negative_cache.emplace(key, true);
                return false;
            }
            StructureTemplate tmpl;
            if (!load_template(id, resolve, tmpl)) {
                return false;
            }

            std::vector<JigsawBlock> jigsaws = extract_jigsaws(tmpl, parsed);
            for (const JigsawBlock& jb : jigsaws) {
                const std::int32_t final_state =
                    jb.final_state.find("minecraft:structure_void") != std::string::npos
                        ? kStructureVoid : resolve(jb.final_state);
                for (TemplateCell& cell : tmpl.cells) {
                    if (cell.x == jb.x && cell.y == jb.y && cell.z == jb.z) {
                        cell.state = final_state;
                        break;
                    }
                }
            }
            out_tmpl = std::move(tmpl);
            out_jigsaws = std::move(jigsaws);
            const std::lock_guard lock(mutex);
            cache.emplace(key, std::make_pair(out_tmpl, out_jigsaws));
            return true;
        }
    }

    template<class T>
    inline void java_shuffle(std::vector<T>& list, LegacyRandom& random) {
        for (int i = static_cast<int>(list.size()); i > 1; --i) {
            const int j = random.next_int(i);
            std::swap(list[static_cast<std::size_t>(i - 1)], list[static_cast<std::size_t>(j)]);
        }
    }

    inline void collect_templates(const PoolElement& elem, std::vector<std::string>& out) {
        switch (elem.type) {
            case PoolElement::Type::Single:
            case PoolElement::Type::LegacySingle:
                if (!elem.location.empty()) out.push_back(elem.location);
                break;
            case PoolElement::Type::List:
                for (const auto& child : elem.elements) {
                    collect_templates(child, out);
                }
                break;
            case PoolElement::Type::Feature:
            case PoolElement::Type::Empty:
                break;
        }
    }

    inline std::vector<std::string> pool_templates(const TemplatePool& pool) {
        std::vector<std::string> out;
        for (const auto& elem : pool.elements) {
            collect_templates(elem, out);
        }
        return out;
    }

    inline int element_bounding_box_size_y(const PoolElement& elem,
        const StateTextResolver& resolve) {
        int max_y = 0;
        std::vector<std::string> templates;
        collect_templates(elem, templates);
        for (const std::string& id : templates) {
            StructureTemplate tmpl;
            std::vector<JigsawBlock> jigsaws;
            if (load_template_with_jigsaws(id, resolve, tmpl, jigsaws)) {
                max_y = std::max(max_y, tmpl.size_y);
            }
        }
        return max_y;
    }

    inline int pool_max_size(const std::string& pool_id, const StateTextResolver& resolve) {
        static std::unordered_map<std::string, int> cache;
        static std::mutex mutex;
        const std::string key = data::input::root() + '|' + pool_id;
        {
            const std::lock_guard lock(mutex);
            const auto found = cache.find(key);
            if (found != cache.end()) {
                return found->second;
            }
        }
        TemplatePool pool;
        int max_y = 0;
        if (load_pool_into(pool_id, pool)) {
            const int total = pool.total_weight();
            for (int index = 0; index < total; ++index) {
                const PoolElement* element = pool.template_at(index);
                if (element == nullptr) {
                    continue;
                }
                max_y = std::max(max_y, element_bounding_box_size_y(*element, resolve));
            }
        }
        const std::lock_guard lock(mutex);
        cache.emplace(key, max_y);
        return max_y;
    }

    // The world position and rotated directions of each jigsaw of an element, shuffled and
    // sorted by selection priority, as the game asks for them when it grows a structure.
    inline std::vector<JigsawBlock> element_jigsaws(const PoolElement& elem,
        const StateTextResolver& resolve, std::int32_t position_x, std::int32_t position_y,
        std::int32_t position_z, int rotation, LegacyRandom& random) {
        std::vector<JigsawBlock> result;
        switch (elem.type) {
            case PoolElement::Type::Single:
            case PoolElement::Type::LegacySingle: {
                if (elem.location.empty()) {
                    return result;
                }
                StructureTemplate tmpl;
                std::vector<JigsawBlock> jigsaws;
                if (!load_template_with_jigsaws(elem.location, resolve, tmpl, jigsaws)) {
                    return result;
                }
                for (const JigsawBlock& source : jigsaws) {
                    JigsawBlock jb = source;
                    int tx = 0, ty = 0, tz = 0;
                    transform_position(0, rotation, 0, 0, jb.x, jb.y, jb.z, tx, ty, tz);
                    jb.x = tx + position_x;
                    jb.y = ty + position_y;
                    jb.z = tz + position_z;
                    jb.front = rotate_direction(jb.front, rotation);
                    jb.top = rotate_direction(jb.top, rotation);
                    result.push_back(std::move(jb));
                }
                break;
            }
            case PoolElement::Type::List:
                for (const PoolElement& child : elem.elements) {
                    auto part = element_jigsaws(child, resolve, position_x, position_y,
                        position_z, rotation, random);
                    result.insert(result.end(), part.begin(), part.end());
                }
                break;
            case PoolElement::Type::Feature:
            case PoolElement::Type::Empty:
                break;
        }
        java_shuffle(result, random);
        std::stable_sort(result.begin(), result.end(),
            [](const JigsawBlock& a, const JigsawBlock& b) {
                return a.selection_priority > b.selection_priority;
            });
        return result;
    }

    inline bool elem_is_rigid(const PoolElement& elem) {
        return elem.projection != "terrain_matching";
    }

    inline bool elem_ignore_air(const PoolElement& elem) {
        return elem.type == PoolElement::Type::LegacySingle;
    }

    // The bounding box of an element laid at a position with a rotation, with the transform
    // around the origin the game uses for jigsaw pieces.
    inline BeardBox element_box(const PoolElement& elem, const StateTextResolver& resolve,
        std::int32_t position_x, std::int32_t position_y, std::int32_t position_z,
        int rotation) {
        std::vector<std::string> templates;
        collect_templates(elem, templates);
        BeardBox result;
        for (const std::string& id : templates) {
            StructureTemplate tmpl;
            std::vector<JigsawBlock> jigsaws;
            if (!load_template_with_jigsaws(id, resolve, tmpl, jigsaws)) {
                continue;
            }
            result = beard_union(result, piece_box(position_x, position_y, position_z,
                rotation, 0, 0, 0, tmpl.size_x, tmpl.size_y, tmpl.size_z));
        }
        return result;
    }

    inline int element_ground_delta(const PoolElement&) {
        return 1;
    }

    // Load a template for an element once per piece and build the placed piece.
    inline bool make_piece(const PoolElement& elem, const StateTextResolver& resolve,
        std::int32_t origin_x, std::int32_t origin_y, std::int32_t origin_z, int rotation,
        int ground_delta, LegacyRandom& random, PlacedPiece& out) {
        if (elem.type != PoolElement::Type::Single &&
            elem.type != PoolElement::Type::LegacySingle) {
            return false;
        }
        if (elem.location.empty()) {
            return false;
        }
        StructureTemplate tmpl;
        std::vector<JigsawBlock> jigsaws;
        if (!load_template_with_jigsaws(elem.location, resolve, tmpl, jigsaws)) {
            return false;
        }
        if (tmpl.empty()) {
            return false;
        }
        if (!elem.processors.empty() && elem.processors != "inline") {
            if (auto list = load_processor_list(elem.processors, resolve)) {
                apply_processors(tmpl, *list, random);
            }
        }
        out = PlacedPiece{};
        out.tmpl = std::move(tmpl);
        out.origin_x = origin_x;
        out.origin_y = origin_y;
        out.origin_z = origin_z;
        out.rotation = rotation & 3;
        out.ground_delta = ground_delta;
        out.terrain_matching = !elem_is_rigid(elem);
        out.ignore_air = elem_ignore_air(elem);
        out.jigsaws = std::move(jigsaws);
        return true;
    }

    struct JigsawPlacementContext {
        const StateTextResolver* resolve = nullptr;
        std::string start_pool_id;
        std::uint64_t seed = 0;
        std::int32_t chunk_x = 0;
        std::int32_t chunk_z = 0;
        std::int32_t start_y = 0;
        // Draws the start height already took from the shared random before the placer
        // picks the rotation and the center piece.
        int random_pre_draws = 0;
        bool project_start_to_heightmap = false;
        int max_depth = kJigsawDepth;
        int max_pieces = 1024;
        int max_horizontal = kJigsawReach;
        int max_vertical = 384;
        bool expansion_hack = false;
        std::string start_jigsaw_name;
        std::function<int(std::int32_t, std::int32_t)> world_surface_first_free;
        std::int32_t world_min_y = -64;
        std::int32_t world_max_y = 320;
    };

    struct JigsawPlacementResult {
        std::vector<PlacedPiece> pieces;
        std::int32_t anchor_x = 0;
        std::int32_t anchor_y = 0;
        std::int32_t anchor_z = 0;
        bool has_anchor = false;
    };

    struct JigsawPieceState {
        std::size_t piece_index = 0;
        int depth = 0;
        int priority = 0;
        std::uint64_t sequence = 0;
        bool forbidden_is_source = false;
        BeardBox forbidden;
    };

    // The pieces a piece may connect to, in the order the game tries them.
    inline std::vector<PoolElement> shuffled_pool_templates(const std::string& pool_id,
        LegacyRandom& random, bool include_pool) {
        std::vector<PoolElement> result;
        TemplatePool pool;
        if (!load_pool_into(pool_id, pool)) {
            return result;
        }
        auto append = [&result, &random](const TemplatePool& source) {
            std::vector<PoolElement> expanded;
            const int total = source.total_weight();
            for (int index = 0; index < total; ++index) {
                const PoolElement* element = source.template_at(index);
                if (element != nullptr) {
                    expanded.push_back(*element);
                }
            }
            java_shuffle(expanded, random);
            result.insert(result.end(), expanded.begin(), expanded.end());
        };
        if (include_pool) {
            append(pool);
        }
        if (!pool.fallback.empty() && pool.fallback != "minecraft:empty") {
            TemplatePool fallback;
            if (load_pool_into(pool.fallback, fallback)) {
                append(fallback);
            }
        }
        return result;
    }

    inline bool can_attach(const JigsawBlock& source, const JigsawBlock& target) {
        if (source.front != direction_opposite(target.front)) {
            return false;
        }
        const bool rollable = source.joint == "rollable";
        if (!rollable && source.top != target.top) {
            return false;
        }
        if (!target.name.empty() && source.target_name != target.name) {
            return false;
        }
        return true;
    }

    inline bool boxes_intersect(const BeardBox& a, const BeardBox& b, double shrink = 0.0) {
        const double ax0 = a.min_x + shrink;
        const double ax1 = a.max_x + 1 - shrink;
        const double ay0 = a.min_y + shrink;
        const double ay1 = a.max_y + 1 - shrink;
        const double az0 = a.min_z + shrink;
        const double az1 = a.max_z + 1 - shrink;
        const double bx0 = b.min_x;
        const double bx1 = b.max_x + 1;
        const double by0 = b.min_y;
        const double by1 = b.max_y + 1;
        const double bz0 = b.min_z;
        const double bz1 = b.max_z + 1;
        return ax0 < bx1 && ax1 > bx0 && ay0 < by1 && ay1 > by0 && az0 < bz1 && az1 > bz0;
    }

    inline bool box_inside(const BeardBox& outer, const BeardBox& inner) {
        return inner.min_x >= outer.min_x && inner.max_x <= outer.max_x &&
            inner.min_y >= outer.min_y && inner.max_y <= outer.max_y &&
            inner.min_z >= outer.min_z && inner.max_z <= outer.max_z;
    }

    inline int pool_with_fallback_max_size(const std::string& pool_id,
        const StateTextResolver& resolve) {
        int max_y = pool_max_size(pool_id, resolve);
        TemplatePool pool;
        if (load_pool_into(pool_id, pool) && !pool.fallback.empty() &&
            pool.fallback != "minecraft:empty") {
            max_y = std::max(max_y, pool_max_size(pool.fallback, resolve));
        }
        return max_y;
    }

    inline bool point_in_box(const BeardBox& box, int x, int y, int z) {
        return x >= box.min_x && x <= box.max_x && y >= box.min_y && y <= box.max_y &&
            z >= box.min_z && z <= box.max_z;
    }

    // Assemble a jigsaw structure with the game's placer.
    inline JigsawPlacementResult assemble_jigsaw_planned(
        const JigsawPlacementContext& context) {
        JigsawPlacementResult result;
        const StateTextResolver& resolve = *context.resolve;
        LegacyRandom random;
        random.set_large_feature_seed(context.seed, context.chunk_x, context.chunk_z);
        for (int draw = 0; draw < context.random_pre_draws; ++draw) {
            random.next_int();
        }

        const int center_rotation = random.next_int(4);
        TemplatePool start_pool;
        if (!load_pool_into(context.start_pool_id, start_pool)) {
            return result;
        }
        const int total = start_pool.total_weight();
        if (total <= 0) {
            return result;
        }
        const PoolElement* center_element = start_pool.template_at(random.next_int(total));
        if (center_element == nullptr || center_element->type == PoolElement::Type::Empty) {
            return result;
        }

        const std::int32_t position_x = context.chunk_x * 16;
        const std::int32_t position_y = context.start_y;
        const std::int32_t position_z = context.chunk_z * 16;

        std::int32_t anchored_x = position_x;
        std::int32_t anchored_y = position_y;
        std::int32_t anchored_z = position_z;
        if (!context.start_jigsaw_name.empty()) {
            bool found = false;
            const auto jigsaws = element_jigsaws(*center_element, resolve, position_x,
                position_y, position_z, center_rotation, random);
            for (const JigsawBlock& jigsaw : jigsaws) {
                if (jigsaw.name == context.start_jigsaw_name) {
                    anchored_x = jigsaw.x;
                    anchored_y = jigsaw.y;
                    anchored_z = jigsaw.z;
                    found = true;
                    break;
                }
            }
            if (!found) {
                return result;
            }
        }
        const std::int32_t local_anchor_x = anchored_x - position_x;
        const std::int32_t local_anchor_y = anchored_y - position_y;
        const std::int32_t local_anchor_z = anchored_z - position_z;
        const std::int32_t adjusted_x = position_x - local_anchor_x;
        const std::int32_t adjusted_y = position_y - local_anchor_y;
        const std::int32_t adjusted_z = position_z - local_anchor_z;

        PlacedPiece center;
        if (!make_piece(*center_element, resolve, adjusted_x, adjusted_y, adjusted_z,
                center_rotation, element_ground_delta(*center_element), random, center)) {
            return result;
        }
        BeardBox center_box = piece_box(center);
        const int center_x = (center_box.max_x + center_box.min_x) / 2;
        const int center_z = (center_box.max_z + center_box.min_z) / 2;
        std::int32_t bottom_y = adjusted_y;
        if (context.project_start_to_heightmap) {
            if (!context.world_surface_first_free) {
                return result;
            }
            bottom_y = position_y + context.world_surface_first_free(center_x, center_z);
        }
        const int old_absolute_ground = center_box.min_y + center.ground_delta;
        const int move_y = bottom_y - old_absolute_ground;
        center.origin_y += move_y;
        center_box = piece_box(center);
        const int center_y = bottom_y + local_anchor_y;

        result.anchor_x = center_x;
        result.anchor_y = center_y;
        result.anchor_z = center_z;
        result.has_anchor = true;
        result.pieces.push_back(std::move(center));

        BeardBox max_box;
        max_box.min_x = center_x - context.max_horizontal;
        max_box.max_x = center_x + context.max_horizontal;
        max_box.min_z = center_z - context.max_horizontal;
        max_box.max_z = center_z + context.max_horizontal;
        max_box.min_y = std::max(center_y - context.max_vertical, context.world_min_y);
        max_box.max_y = std::min(center_y + context.max_vertical, context.world_max_y);

        std::vector<PoolElement> piece_elements;
        piece_elements.push_back(*center_element);

        std::vector<JigsawPieceState> queue;
        std::vector<BeardBox> occupied;
        std::uint64_t sequence = 0;
        queue.push_back(JigsawPieceState{ 0, 0, 0, sequence++, false, center_box });

        // A small stable priority queue: the highest placement priority grows first, and
        // equal priorities keep the order they were added in.
        std::size_t queue_head = 0;
        while (queue_head < queue.size()) {
            std::size_t best = queue_head;
            for (std::size_t index = queue_head + 1; index < queue.size(); ++index) {
                if (queue[index].priority > queue[best].priority ||
                    (queue[index].priority == queue[best].priority &&
                        queue[index].sequence < queue[best].sequence)) {
                    best = index;
                }
            }
            std::swap(queue[queue_head], queue[best]);
            const JigsawPieceState state = queue[queue_head++];
            if (state.depth > context.max_depth) {
                continue;
            }
            const std::size_t source_index = state.piece_index;
            const PlacedPiece source = result.pieces[source_index];
            const PoolElement source_element = piece_elements[source_index];
            const BeardBox source_box = piece_box(source);
            const int source_box_y = source_box.min_y;
            const bool source_rigid = elem_is_rigid(source_element);
            const int source_ground_delta = source.ground_delta;
            const auto source_jigsaws = element_jigsaws(source_element, resolve,
                source.origin_x, source.origin_y, source.origin_z, source.rotation, random);

            if (result.pieces.size() >= static_cast<std::size_t>(context.max_pieces)) {
                break;
            }
            for (const JigsawBlock& source_jigsaw : source_jigsaws) {
                const int source_front = source_jigsaw.front;
                int step_x = 0, step_y = 0, step_z = 0;
                direction_step(source_front, step_x, step_y, step_z);
                const std::int32_t source_pos_x = source_jigsaw.x;
                const std::int32_t source_pos_y = source_jigsaw.y;
                const std::int32_t source_pos_z = source_jigsaw.z;
                const std::int32_t target_jigsaw_x = source_pos_x + step_x;
                const std::int32_t target_jigsaw_y = source_pos_y + step_y;
                const std::int32_t target_jigsaw_z = source_pos_z + step_z;
                const int source_local_y = source_pos_y - source_box_y;
                const bool attach_inside = point_in_box(source_box, target_jigsaw_x,
                    target_jigsaw_y, target_jigsaw_z);
                std::vector<BeardBox> inside_boxes;
                if (source_jigsaw.target_pool.empty()) {
                    continue;
                }
                TemplatePool check_pool;
                if (!load_pool_into(source_jigsaw.target_pool, check_pool)) {
                    continue;
                }
                std::int32_t source_base_height = std::numeric_limits<std::int32_t>::min();
                const auto target_pieces = shuffled_pool_templates(source_jigsaw.target_pool,
                    random, state.depth != context.max_depth);
                bool placed_one = false;
                bool stop_targets = false;
                for (const PoolElement& target_element : target_pieces) {
                    if (target_element.type == PoolElement::Type::Empty) {
                        break;
                    }
                    std::vector<int> rotations{ 0, 1, 2, 3 };
                    java_shuffle(rotations, random);
                    for (const int target_rotation : rotations) {
                        const auto target_jigsaws = element_jigsaws(target_element, resolve,
                            0, 0, 0, target_rotation, random);
                        const BeardBox hack_box = element_box(target_element, resolve, 0, 0, 0,
                            target_rotation);
                        int expand_to = 0;
                        if (context.expansion_hack &&
                            hack_box.max_y - hack_box.min_y + 1 <= 16) {
                            for (const JigsawBlock& candidate : target_jigsaws) {
                                int cx = 0, cy = 0, cz = 0;
                                direction_step(candidate.front, cx, cy, cz);
                                const int nx = candidate.x + cx;
                                const int ny = candidate.y + cy;
                                const int nz = candidate.z + cz;
                                if (!point_in_box(hack_box, nx, ny, nz)) {
                                    continue;
                                }
                                expand_to = std::max(expand_to,
                                    pool_with_fallback_max_size(candidate.target_pool,
                                        resolve));
                            }
                        }
                        for (const JigsawBlock& target_jigsaw : target_jigsaws) {
                            if (!can_attach(source_jigsaw, target_jigsaw)) {
                                continue;
                            }
                            const std::int32_t raw_x = target_jigsaw_x - target_jigsaw.x;
                            const std::int32_t raw_y = target_jigsaw_y - target_jigsaw.y;
                            const std::int32_t raw_z = target_jigsaw_z - target_jigsaw.z;
                            const BeardBox raw_box = element_box(target_element, resolve,
                                raw_x, raw_y, raw_z, target_rotation);
                            const int raw_target_y = raw_box.min_y;
                            const bool target_rigid = elem_is_rigid(target_element);
                            const int delta_y = source_local_y - target_jigsaw.y + step_y;
                            int target_box_y = 0;
                            if (source_rigid && target_rigid) {
                                target_box_y = source_box_y + delta_y;
                            }
                            else {
                                if (source_base_height ==
                                    std::numeric_limits<std::int32_t>::min()) {
                                    source_base_height = context.world_surface_first_free
                                        ? context.world_surface_first_free(source_pos_x,
                                              source_pos_z)
                                        : context.start_y;
                                }
                                target_box_y = source_base_height - target_jigsaw.y;
                            }
                            const int y_offset = target_box_y - raw_target_y;
                            BeardBox target_box = raw_box;
                            target_box.min_y += y_offset;
                            target_box.max_y += y_offset;
                            if (expand_to > 0) {
                                const int new_size = std::max(expand_to + 1,
                                    target_box.max_y - target_box.min_y);
                                target_box.max_y = std::max(target_box.max_y,
                                    target_box.min_y + new_size);
                            }
                            bool fits = false;
                            if (attach_inside) {
                                fits = box_inside(source_box, target_box);
                                if (fits) {
                                    for (const BeardBox& other : inside_boxes) {
                                        if (boxes_intersect(target_box, other, 0.25)) {
                                            fits = false;
                                            break;
                                        }
                                    }
                                }
                            }
                            else {
                                fits = box_inside(max_box, target_box) &&
                                    !boxes_intersect(target_box, center_box, 0.25);
                                if (fits) {
                                    for (const BeardBox& other : occupied) {
                                        if (boxes_intersect(target_box, other, 0.25)) {
                                            fits = false;
                                            break;
                                        }
                                    }
                                }
                            }
                            if (!fits) {
                                continue;
                            }
                            if (result.pieces.size() >= static_cast<std::size_t>(context.max_pieces)) {
                                stop_targets = true;
                                break;
                            }
                            const int target_ground_delta = target_rigid
                                ? source_ground_delta - delta_y
                                : element_ground_delta(target_element);
                            PlacedPiece target_piece;
                            if (!make_piece(target_element, resolve, raw_x, raw_y + y_offset,
                                    raw_z, target_rotation, target_ground_delta, random,
                                    target_piece)) {
                                continue;
                            }
                            int junction_y = 0;
                            if (source_rigid) {
                                junction_y = source_box_y + source_local_y;
                            }
                            else if (target_rigid) {
                                junction_y = target_box_y + target_jigsaw.y;
                            }
                            else {
                                if (source_base_height ==
                                    std::numeric_limits<std::int32_t>::min()) {
                                    source_base_height = context.world_surface_first_free
                                        ? context.world_surface_first_free(source_pos_x,
                                              source_pos_z)
                                        : context.start_y;
                                }
                                junction_y = source_base_height + delta_y / 2;
                            }
                            PieceJunction source_junction;
                            source_junction.source_x = target_jigsaw_x;
                            source_junction.source_ground_y =
                                junction_y - source_local_y + source_ground_delta;
                            source_junction.source_z = target_jigsaw_z;
                            source_junction.delta_y = delta_y;
                            source_junction.target_rigid = target_rigid;
                            result.pieces[source_index].junctions.push_back(source_junction);
                            PieceJunction target_junction;
                            target_junction.source_x = source_pos_x;
                            target_junction.source_ground_y =
                                junction_y - target_jigsaw.y + target_ground_delta;
                            target_junction.source_z = source_pos_z;
                            target_junction.delta_y = -delta_y;
                            target_junction.target_rigid = source_rigid;
                            target_piece.junctions.push_back(target_junction);
                            if (attach_inside) {
                                inside_boxes.push_back(target_box);
                            }
                            else {
                                occupied.push_back(target_box);
                            }
                            const std::size_t new_index = result.pieces.size();
                            result.pieces.push_back(std::move(target_piece));
                            piece_elements.push_back(target_element);
                            if (state.depth + 1 <= context.max_depth) {
                                queue.push_back(JigsawPieceState{ new_index, state.depth + 1,
                                    source_jigsaw.placement_priority, sequence++, false,
                                    BeardBox{} });
                            }
                            placed_one = true;
                            stop_targets = true;
                            break;
                        }
                        if (stop_targets) {
                            break;
                        }
                    }
                    if (stop_targets) {
                        break;
                    }
                }
                (void)placed_one;
            }
        }

        return result;
    }

    // Compatibility entry point for callers that lay an assembly down at a position
    // instead of a chunk: the chunk is derived from the origin and the start height is the
    // origin's height.
    inline std::vector<PlacedPiece> assemble_jigsaw(const std::string& start_pool_id,
        const StateTextResolver& resolve, std::int32_t origin_x, std::int32_t origin_y,
        std::int32_t origin_z, std::uint64_t seed, int max_pieces = 64, int max_depth = 200,
        int max_distance = 0, const StateRotator& rotate = {}) {
        (void)rotate;
        JigsawPlacementContext context;
        context.resolve = &resolve;
        context.start_pool_id = start_pool_id;
        context.seed = seed;
        context.chunk_x = floor_div(origin_x, 16);
        context.chunk_z = floor_div(origin_z, 16);
        context.start_y = origin_y;
        context.max_depth = max_depth;
        context.max_pieces = max_pieces;
        context.max_horizontal = max_distance > 0 ? max_distance : 128;
        context.max_vertical = 384;
        context.world_min_y = -2048;
        context.world_max_y = 2048;
        context.world_surface_first_free = [origin_y](std::int32_t, std::int32_t) {
            return origin_y;
        };
        JigsawPlacementResult result = assemble_jigsaw_planned(context);
        if (origin_x != context.chunk_x * 16 || origin_z != context.chunk_z * 16) {
            for (PlacedPiece& piece : result.pieces) {
                piece.origin_x += origin_x - context.chunk_x * 16;
                piece.origin_z += origin_z - context.chunk_z * 16;
            }
        }
        return std::move(result.pieces);
    }

    // Touches every lazily-built structure table so the first generated column does not
    // pay the JSON parses and index builds on a chunk worker in the middle of a join.
    // Safe to run on any thread: the tables sit behind function-local statics.
    inline void prewarm_structures() {
        (void)structures_doc();
        (void)structure_sets_doc();
        (void)biome_tags();
        (void)block_tags();
        (void)structure_biomes();
        (void)structure_spreads();
        (void)structure_set_of();
        (void)jigsaw_specs();
        (void)template_structure_specs();
        // The pool file parses once behind a call_once inside load_pool_into; any id
        // forces the parse. Same for the processor-list file's static initializer.
        TemplatePool pool;
        (void)load_pool_into("minecraft:empty", pool);
        const StateTextResolver resolve = [](std::string_view) { return -1; };
        (void)load_processor_list("minecraft:noop", resolve);
    }

} // namespace terila::world::worldgen
