#pragma once

// The chunk's ore and stone veins, drawn the way the game draws them. A vein is not something
// the terrain knows while it paints rock: the game finishes the chunk first and then walks the
// biome's decoration steps, giving every placed feature a stream of its own that starts from
// the chunk's decoration seed, the feature's position in its step and the step number. This
// header rebuilds that chain for the ore features: the seed chain, the order the game sorts the
// features into, the placement modifiers that pick a spot in the chunk, and the vein body
// itself, so a vein lands on the block it lands on in the game instead of wherever a hash puts
// it.
//
// Only `minecraft:ore` is grown here. Every other feature keeps its own hash-based shortcut in
// the rest of the generator; they still take part in the feature order, because that order is
// what decides a feature's index and therefore its seed.

#include "data/input_store.hpp"
#include "world/terrain_biomes.hpp"
#include "world/worldgen/density/noise.hpp"
#include "log/logger.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "world/worldgen/json_alias.hpp"

namespace terila::world::worldgen {

    // One chunk as the decoration pass sees it: the finished rock, and the biome of a column.
    // A block read outside the chunk answers nothing, which is what the vein's target test
    // needs to know about a cell it cannot write anyway.
    struct DecorationView {
        std::int32_t cx = 0;
        std::int32_t cz = 0;
        std::int32_t min_y = -64;
        std::int32_t world_top = 320;
        int sea_level = 63;
        std::vector<std::int32_t>* blocks = nullptr;
        std::int32_t air = 0;
        std::int32_t water = 0;
        std::int32_t lava = 0;
        std::function<int(std::int32_t, int, std::int32_t)> biome_at;
        // The blocks of a chunk outside the one being generated, or -1 when the pass has
        // none: a feature rooted in a neighbour chunk still sees the cave it grows in.
        std::function<std::int32_t(std::int32_t, int, std::int32_t)> terrain_at;
    };

    class OreDecoration {
    public:
        using Json = json::Value;
        using Overlay = std::unordered_map<std::uint64_t, std::int32_t>;

        // The registered biomes in the order the source hands them out, which is the order the
        // ore features are indexed by.
        void build_biomes() {
            biome_names_ = biome_order();
            for (const auto& name : biome_names_) {
                biome_ids_.emplace(name, static_cast<int>(biome_ids_.size()));
            }
            for (const auto& [name, data] : biomes_) {
                (void)data;
                biome_ids_.emplace(name, static_cast<int>(biome_ids_.size()));
            }
            biome_names_.clear();
            biome_names_.reserve(biome_ids_.size());
            biome_names_.resize(biome_ids_.size());
            for (const auto& [name, id] : biome_ids_) {
                biome_names_[static_cast<std::size_t>(id)] = name;
            }
        }

        bool load(std::uint64_t seed, const terrain::IdResolver& block) {
            seed_ = seed;
            block_ = block;
            configured_doc_ = read_json("worldgen/features.json");
            placed_doc_ = read_json("worldgen/placed_features.json");
            biome_doc_ = read_json("worldgen/biomes.json");
            tag_doc_ = read_json("tags/blocks.json");
            parameter_doc_ = read_json("worldgen/biome_parameters.json");
            if (!index(configured_doc_, "features", configured_) ||
                !index(placed_doc_, "placed", placed_) ||
                !index(biome_doc_, "biomes", biomes_)) {
                return false;
            }
            build_biomes();
            load_tags();
            build_features();
            build_order();
            loaded_ = !features_.empty() && !steps_.empty();
            if (!loaded_) {
                LOG_WARN(Chunk, "worldgen: the ore features cannot be read from the data");
            }
            return loaded_;
        }

        bool loaded() const noexcept { return loaded_; }

        // The id a biome name has in this pass, or -1 for a name the data does not list.
        int biome_id(const std::string& name) const {
            const auto found = biome_ids_.find(name);
            return found == biome_ids_.end() ? -1 : found->second;
        }

        // Runs every ore feature of this chunk into `overlay`, and writes the same blocks into
        // the chunk the view points at. The game places features after the carvers, so the view
        // is the carved chunk and a vein sees the caves around it.
        void decorate(const DecorationView& view, Overlay& overlay) const {
            if (!loaded_ || view.blocks == nullptr) {
                return;
            }
            Pass pass;
            pass.view = &view;
            pass.overlay = &overlay;
            pass.heights.resize(256);

            // A vein is centred in its own chunk but its body reaches across the border, and
            // the game lets the features of the surrounding chunks write into the one being
            // generated. The same walk runs for that ring here; every pass writes only the
            // cells that belong to this chunk, so a vein from a neighbour lands where it
            // would have landed had the world generated that neighbour first.
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    decorate_from(pass, (view.cx + dx) * 16, (view.cz + dz) * 16);
                }
            }
        }

    private:
        // Everything one chunk needs while the pass runs, carried explicitly so two threads
        // generating two chunks cannot see each other's chunk.
        struct Pass {
            const DecorationView* view = nullptr;
            Overlay* overlay = nullptr;
            std::vector<int> heights;
        };

        // Every step of the decoration order for one chunk origin, seeded the way the game
        // seeds a chunk's features so the same seed always grows the same veins.
        void decorate_from(Pass& pass, std::int32_t origin_x, std::int32_t origin_z) const {
            fill_heights(pass, origin_x, origin_z);
            const std::int64_t decoration = decoration_seed(origin_x, origin_z);
            for (std::size_t step = 0; step < steps_.size(); ++step) {
                const std::vector<Entry>& order = steps_[step];
                for (std::size_t position = 0; position < order.size(); ++position) {
                    const Entry& entry = order[position];
                    if (entry.ore < 0 && entry.disk < 0 && entry.patch < 0) {
                        continue;
                    }
                    RandomSource random = RandomSource::from_seed(static_cast<std::uint64_t>(
                        decoration + static_cast<std::int64_t>(position) +
                        static_cast<std::int64_t>(10000) * static_cast<std::int64_t>(step)));
                    if (entry.ore >= 0) {
                        const OreFeature& feature = features_[static_cast<std::size_t>(
                            entry.ore)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, ore_reach(feature), [&](int x, int y, int z) {
                                vein(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.disk >= 0) {
                        const DiskFeature& feature = disks_[static_cast<std::size_t>(
                            entry.disk)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, feature.radius_max, [&](int x, int y, int z) {
                                disk(pass, feature, random, x, y, z);
                            });
                    }
                    else {
                        const PatchFeature& feature = patches_[static_cast<std::size_t>(
                            entry.patch)];
                        int reach = 0;
                        for (const PatchBody& body : feature.bodies) {
                            reach = std::max(reach, body.radius.max + 1);
                        }
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, reach, [&](int x, int y, int z) {
                                patch(pass, feature, random, x, y, z);
                            });
                    }
                }
            }
        }

        // One rule of a target: the game tests the block a vein is about to replace against a
        // small tree of predicates rather than against a single block.
        struct Predicate {
            enum class Kind : std::uint8_t { Never, Tag, Height, All, Any, Not, Block };

            Kind kind = Kind::Never;
            std::unordered_set<std::int32_t> states;
            int min_y = 0;
            int max_y = 0;
            std::vector<Predicate> children;

            bool matches(std::int32_t state, int y) const {
                switch (kind) {
                case Kind::Tag:
                case Kind::Block:
                    return states.find(state) != states.end();
                case Kind::Height:
                    return y >= min_y && y <= max_y;
                case Kind::All:
                    for (const auto& child : children) {
                        if (!child.matches(state, y)) {
                            return false;
                        }
                    }
                    return true;
                case Kind::Any:
                    for (const auto& child : children) {
                        if (child.matches(state, y)) {
                            return true;
                        }
                    }
                    return false;
                case Kind::Not:
                    return children.empty() ? true : !children.front().matches(state, y);
                case Kind::Never:
                    break;
                }
                return false;
            }
        };

        struct Target {
            Predicate where;
            std::int32_t state = 0;
        };

        // The predicate a placement modifier or a disk target tests: the same small tree as a
        // vein target, plus the offset every read can carry and the fluid and solid tests a
        // disk asks about.
        struct BlockPredicate {
            enum class Kind : std::uint8_t { Never, Block, Fluid, Solid, Tag, Always, All, Any, Not };

            Kind kind = Kind::Never;
            std::unordered_set<std::int32_t> states;
            int dx = 0;
            int dy = 0;
            int dz = 0;
            std::vector<BlockPredicate> children;

            bool matches(const Pass& pass, int x, int y, int z) const;
        };

        // One placement modifier. The order the data lists them in is the order the game runs
        // them, and every one of them may draw from the feature's stream.
        struct Modifier {
            enum class Kind : std::uint8_t {
                Count, Rarity, InSquare, HeightRange, Biome, Heightmap, Filter, Offset,
                EnvironmentScan,
            };

            struct Anchor {
                enum class Kind : std::uint8_t { Absolute, AboveBottom, BelowTop, SeaLevel };
                Kind kind = Kind::Absolute;
                int value = 0;
            };

            Kind kind = Kind::Count;
            int chance = 1;
            bool count_uniform = false;
            int count_min = 1;
            int count_max = 1;
            bool trapezoid = false;
            int plateau = 0;
            int dx = 0;
            int dy = 0;
            int dz = 0;
            BlockPredicate filter;
            BlockPredicate target;
            BlockPredicate allowed;
            int max_steps = 0;
            int step_y = 0;
            Anchor min_anchor;
            Anchor max_anchor;
        };

        struct OreFeature {
            std::string name;
            int size = 0;
            float discard = 0.0f;
            std::vector<Target> targets;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A disk is a flat blob of one block painted into a round patch of the sea floor. The
        // state provider is a short rule list, so a sand disk lays sandstone where it sits on
        // top of a cave opening.
        struct DiskFeature {
            std::string name;
            std::vector<std::pair<BlockPredicate, std::int32_t>> rules;
            std::int32_t fallback = -1;
            BlockPredicate target;
            int radius_min = 0;
            int radius_max = 0;
            int half_height = 0;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // One cave vegetation patch: a carpet of moss or clay spread over a cave floor or
        // ceiling. The data gives the replaceable blocks, the ground state and the depth or
        // radius ranges; a boolean selector feature carries two of these and rolls which one
        // runs.
        struct IntRange {
            int min = 0;
            int max = 0;
            bool uniform = false;
        };

        struct PatchBody {
            bool waterlogged = false;
            bool ceiling = false;
            std::unordered_set<std::int32_t> replaceable;
            std::int32_t ground = -1;
            IntRange depth;
            IntRange radius;
            int vertical_range = 0;
            float extra_bottom = 0.0f;
            float extra_edge = 0.0f;
            float vegetation_chance = 0.0f;
        };

        struct PatchFeature {
            std::string name;
            bool random_boolean = false;
            std::vector<PatchBody> bodies;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A placed feature in the game's order: its name for the log, and the body it grows
        // when this checkout grows one.
        struct Entry {
            std::string name;
            int ore = -1;
            int disk = -1;
            int patch = -1;
        };

        // The parsed registries stay for the life of the server, so the parse keeps its
        // document in the shared list.
        static Json read_json(const std::string& relative) {
            std::string text;
            if (!data::input::read_text_anywhere(relative, text)) {
                LOG_WARN(Chunk, "worldgen: cannot find {}", relative);
                return Json{};
            }
            std::string error;
            if (const Json parsed = json::parse_shared(text, error); parsed.valid()) {
                return parsed;
            }
            LOG_WARN(Chunk, "worldgen: cannot parse {}: {}", relative, error);
            return Json{};
        }

        // The parsed registries stay for the life of the server, so the documents that own
        // their buffers live here as well.
        static Json parse_document(const std::string& text, const std::string& name) {
            static std::vector<std::unique_ptr<json::Document>> documents;
            auto document = std::make_unique<json::Document>();
            if (std::string error; !document->load_text(text, error)) {
                LOG_WARN(Chunk, "worldgen: cannot parse {}: {}", name, error);
                return Json{};
            }
            documents.push_back(std::move(document));
            return Json{ documents.back()->root(), true };
        }

        static bool index(const Json& root, const char* name,
            std::unordered_map<std::string, Json>& out) {
            if (!root.contains("data") || !root["data"].is_array()) {
                LOG_WARN(Chunk, "worldgen: the {} registry has no entries", name);
                return false;
            }
            for (const auto& entry : root["data"]) {
                const std::string id = entry.value("id", std::string());
                if (!id.empty() && entry.contains("data")) {
                    out[id] = entry["data"];
                }
            }
            return true;
        }

        // The tags a vein tests its host against, resolved to the state ids this checkout
        // stores. A tag value names a block and the resolver hands back its default state,
        // which is what the generator paints for that block.
        void load_tags() {
            if (!tag_doc_.contains("data") || !tag_doc_["data"].is_array()) {
                return;
            }
            for (const auto& entry : tag_doc_["data"]) {
                const std::string id = entry.value("id", std::string());
                if (id.empty() || !entry.contains("values") || !entry["values"].is_array()) {
                    continue;
                }
                std::unordered_set<std::int32_t>& states = tags_[id];
                for (const auto& value : entry["values"]) {
                    if (!value.is_string()) {
                        continue;
                    }
                    if (const auto state = block_(value.get<std::string>())) {
                        states.insert(*state);
                    }
                }
            }
        }

        Predicate parse_predicate(const Json& value) const {
            Predicate predicate;
            if (!value.is_object()) {
                return predicate;
            }
            const std::string type = value.value("predicate_type", std::string());
            if (type == "minecraft:tag_match") {
                predicate.kind = Predicate::Kind::Tag;
                const auto found = tags_.find(value.value("tag", std::string()));
                if (found != tags_.end()) {
                    predicate.states = found->second;
                }
                if (predicate.states.empty()) {
                    predicate.kind = Predicate::Kind::Never;
                }
            }
            else if (type == "minecraft:block_match") {
                predicate.kind = Predicate::Kind::Block;
                if (const auto state = block_(value.value("block", std::string()))) {
                    predicate.states.insert(*state);
                }
                if (predicate.states.empty()) {
                    predicate.kind = Predicate::Kind::Never;
                }
            }
            else if (type == "minecraft:height_match") {
                predicate.kind = Predicate::Kind::Height;
                predicate.min_y = value.value("min_inclusive",
                    std::numeric_limits<int>::min());
                predicate.max_y = value.value("max_inclusive",
                    std::numeric_limits<int>::max());
            }
            else if (type == "minecraft:all_of" || type == "minecraft:any_of") {
                predicate.kind = type == "minecraft:all_of" ? Predicate::Kind::All
                    : Predicate::Kind::Any;
                const Json rules = value.contains("rules") ? value["rules"] : value["predicates"];
                if (rules.is_array()) {
                    for (const auto& rule : rules) {
                        predicate.children.push_back(parse_predicate(rule));
                    }
                }
            }
            else if (type == "minecraft:not") {
                predicate.kind = Predicate::Kind::Not;
                if (value.contains("rule")) {
                    predicate.children.push_back(parse_predicate(value["rule"]));
                }
                else if (value.contains("predicate")) {
                    predicate.children.push_back(parse_predicate(value["predicate"]));
                }
            }
            return predicate;
        }

        BlockPredicate parse_block_predicate(const Json& value) const {
            BlockPredicate predicate;
            if (!value.is_object()) {
                return predicate;
            }
            if (value.contains("offset") && value["offset"].is_array() &&
                value["offset"].size() == 3) {
                predicate.dx = value["offset"][0].get<int>();
                predicate.dy = value["offset"][1].get<int>();
                predicate.dz = value["offset"][2].get<int>();
            }
            const std::string type = value.value("type", std::string());
            if (type == "minecraft:matching_blocks") {
                const Json& blocks = value.contains("blocks") ? value["blocks"]
                    : value.value("block", Json());
                const auto add = [&](const Json& entry) {
                    if (!entry.is_string()) {
                        return;
                    }
                    if (const auto state = block_(entry.get<std::string>())) {
                        predicate.states.insert(*state);
                    }
                };
                if (blocks.is_array()) {
                    for (const auto& entry : blocks) {
                        add(entry);
                    }
                }
                else {
                    add(blocks);
                }
                predicate.kind = predicate.states.empty() ? BlockPredicate::Kind::Never
                    : BlockPredicate::Kind::Block;
            }
            else if (type == "minecraft:matching_fluids") {
                const Json& fluids = value.contains("fluids") ? value["fluids"]
                    : value.value("fluid", Json());
                const auto add = [&](const Json& entry) {
                    if (entry.is_string()) {
                        if (const auto state = block_(entry.get<std::string>())) {
                            predicate.states.insert(*state);
                        }
                    }
                };
                if (fluids.is_array()) {
                    for (const auto& entry : fluids) {
                        add(entry);
                    }
                }
                else {
                    add(fluids);
                }
                predicate.kind = predicate.states.empty() ? BlockPredicate::Kind::Never
                    : BlockPredicate::Kind::Fluid;
            }
            else if (type == "minecraft:solid") {
                predicate.kind = BlockPredicate::Kind::Solid;
            }
            else if (type == "minecraft:matching_block_tag") {
                const auto found = tags_.find(value.value("tag", std::string()));
                if (found != tags_.end()) {
                    predicate.states = found->second;
                }
                predicate.kind = predicate.states.empty() ? BlockPredicate::Kind::Never
                    : BlockPredicate::Kind::Tag;
            }
            else if (type == "minecraft:all_of" || type == "minecraft:any_of") {
                predicate.kind = type == "minecraft:all_of" ? BlockPredicate::Kind::All
                    : BlockPredicate::Kind::Any;
                const Json rules =
                    value.contains("predicates") ? value["predicates"] : value["rules"];
                if (rules.is_array()) {
                    for (const auto& rule : rules) {
                        predicate.children.push_back(parse_block_predicate(rule));
                    }
                }
            }
            else if (type == "minecraft:not") {
                predicate.kind = BlockPredicate::Kind::Not;
                const Json& rule = value.contains("predicate") ? value["predicate"]
                    : value.value("rule", Json());
                predicate.children.push_back(parse_block_predicate(rule));
            }
            return predicate;
        }

        // A block state provider is either one block or a rule list with a fallback; a rule
        // whose predicate holds wins before the fallback is asked.
        bool parse_state_provider(const Json& value, DiskFeature& feature) const {
            if (!value.is_object()) {
                return false;
            }
            if (value.contains("id")) {
                const auto state = block_(value.value("id", std::string()));
                if (!state) {
                    return false;
                }
                feature.fallback = *state;
                return true;
            }
            if (value.value("type", std::string()) != "minecraft:rule_based") {
                return false;
            }
            const Json& fallback = value.value("fallback", Json());
            if (fallback.is_object() && fallback.contains("id")) {
                if (const auto state = block_(fallback.value("id", std::string()))) {
                    feature.fallback = *state;
                }
            }
            const Json rules = value["rules"];
            if (rules.valid() && !rules.is_array()) {
                return false;
            }
            for (const auto& rule : rules) {
                if (!rule.is_object()) {
                    return false;
                }
                const Json& then_block = rule.value("then", Json());
                if (!then_block.is_object() || !then_block.contains("id")) {
                    return false;
                }
                const auto state = block_(then_block.value("id", std::string()));
                if (!state) {
                    return false;
                }
                BlockPredicate condition = parse_block_predicate(rule.value("if_true", Json()));
                feature.rules.emplace_back(std::move(condition), *state);
            }
            return feature.fallback >= 0 || !feature.rules.empty();
        }

        static bool parse_int_range(const Json& value, IntRange& out) {
            if (value.is_number()) {
                out.min = out.max = static_cast<int>(value.get<double>());
                out.uniform = false;
                return true;
            }
            if (!value.is_object()) {
                return false;
            }
            const std::string type = value.value("type", std::string());
            if (type == "minecraft:uniform") {
                out.min = value.value("min_inclusive", 0);
                out.max = value.value("max_inclusive", 0);
                out.uniform = true;
                return out.max >= out.min;
            }
            if (type == "minecraft:constant") {
                out.min = out.max = value.value("value", 0);
                out.uniform = false;
                return true;
            }
            return false;
        }

        // A vegetation patch lays a ground state over replaceable cave blocks. Its fields are
        // the provider of the block, the replaceable set (a tag or a list), the surface it
        // hugs, the depth and radius ranges and the chances that widen the patch.
        bool parse_patch_body(const Json& config, PatchBody& body) const {
            if (!config.is_object()) {
                return false;
            }
            const std::string type = config.value("type", std::string());
            if (type != "minecraft:vegetation_patch" &&
                type != "minecraft:waterlogged_vegetation_patch") {
                return false;
            }
            body.waterlogged = type == "minecraft:waterlogged_vegetation_patch";
            const std::string surface = config.value("surface", std::string());
            if (surface == "ceiling") {
                body.ceiling = true;
            }
            else if (surface != "floor") {
                return false;
            }
            if (!config.contains("replaceable")) {
                return false;
            }
            const Json& replaceable = config["replaceable"];
            const auto add_state = [&](const std::string& id) {
                if (const auto state = block_(id)) {
                    body.replaceable.insert(*state);
                }
            };
            if (replaceable.is_string()) {
                const std::string id = replaceable.get<std::string>();
                if (!id.empty() && id.front() == '#') {
                    const auto tag = tags_.find(id.substr(1));
                    if (tag == tags_.end()) {
                        return false;
                    }
                    body.replaceable.insert(tag->second.begin(), tag->second.end());
                }
                else {
                    add_state(id);
                }
            }
            else if (replaceable.is_array()) {
                for (const auto& entry : replaceable) {
                    if (entry.is_string()) {
                        add_state(entry.get<std::string>());
                    }
                }
            }
            else {
                return false;
            }
            if (body.replaceable.empty()) {
                return false;
            }
            const Json& ground = config.value("ground_state", Json());
            std::optional<std::int32_t> ground_state;
            if (ground.is_string()) {
                ground_state = block_(ground.get<std::string>());
            }
            else if (ground.is_object() && ground.contains("id") &&
                ground["id"].is_string()) {
                ground_state = block_(ground["id"].get<std::string>());
            }
            if (!ground_state) {
                return false;
            }
            body.ground = *ground_state;
            if (!parse_int_range(config.value("depth", Json()), body.depth) ||
                !parse_int_range(config.value("xz_radius", Json()), body.radius)) {
                return false;
            }
            if (body.depth.max < 1 || body.radius.max < 0) {
                return false;
            }
            body.vertical_range = config.value("vertical_range", 0);
            if (body.vertical_range < 1) {
                return false;
            }
            body.extra_bottom = config.value("extra_bottom_block_chance", 0.0f);
            body.extra_edge = config.value("extra_edge_column_chance", 0.0f);
            body.vegetation_chance = config.value("vegetation_chance", 0.0f);
            return true;
        }

        static Modifier::Anchor parse_anchor(const Json& value) {
            Modifier::Anchor anchor;
            if (!value.is_object()) {
                return anchor;
            }
            if (value.contains("absolute")) {
                anchor.kind = Modifier::Anchor::Kind::Absolute;
                anchor.value = value.value("absolute", 0);
            }
            else if (value.contains("above_bottom")) {
                anchor.kind = Modifier::Anchor::Kind::AboveBottom;
                anchor.value = value.value("above_bottom", 0);
            }
            else if (value.contains("below_top")) {
                anchor.kind = Modifier::Anchor::Kind::BelowTop;
                anchor.value = value.value("below_top", 0);
            }
            else if (value.contains("relative_to_sea_level")) {
                anchor.kind = Modifier::Anchor::Kind::SeaLevel;
                anchor.value = value.value("relative_to_sea_level", 0);
            }
            return anchor;
        }

        static int resolve(const Modifier::Anchor& anchor, const DecorationView& view) {
            switch (anchor.kind) {
            case Modifier::Anchor::Kind::Absolute:
                return anchor.value;
            case Modifier::Anchor::Kind::AboveBottom:
                return view.min_y + anchor.value;
            case Modifier::Anchor::Kind::BelowTop:
                return view.world_top - 1 - anchor.value;
            case Modifier::Anchor::Kind::SeaLevel:
                return view.sea_level + anchor.value;
            }
            return anchor.value;
        }

        // Only the modifiers a feature of this checkout uses are understood; a feature that
        // asks for anything else is dropped whole rather than placed somewhere the game would
        // not have put it.
        bool parse_modifiers(const Json& placement, std::vector<Modifier>& out) const {
            // A feature without a placement list has nothing to apply and is kept.
            if (placement.valid() && !placement.is_array()) {
                return false;
            }
            for (const auto& entry : placement) {
                if (!entry.is_object()) {
                    return false;
                }
                const std::string type = entry.value("type", std::string());
                Modifier modifier;
                if (type == "minecraft:count") {
                    modifier.kind = Modifier::Kind::Count;
                    const Json& count = entry.value("count", Json());
                    if (count.is_number()) {
                        modifier.count_min = count.get<int>();
                        modifier.count_max = modifier.count_min;
                    }
                    else if (count.is_object() &&
                        count.value("type", std::string()) == "minecraft:uniform") {
                        modifier.count_uniform = true;
                        modifier.count_min = count.value("min_inclusive", 0);
                        modifier.count_max = count.value("max_inclusive", 0);
                    }
                    else {
                        return false;
                    }
                }
                else if (type == "minecraft:rarity_filter") {
                    modifier.kind = Modifier::Kind::Rarity;
                    modifier.chance = std::max(1, entry.value("chance", 1));
                }
                else if (type == "minecraft:in_square") {
                    modifier.kind = Modifier::Kind::InSquare;
                }
                else if (type == "minecraft:height_range") {
                    modifier.kind = Modifier::Kind::HeightRange;
                    const Json& height = entry.value("height", Json());
                    if (!height.is_object()) {
                        return false;
                    }
                    const std::string provider = height.value("type", std::string());
                    if (provider == "minecraft:trapezoid") {
                        modifier.trapezoid = true;
                        modifier.plateau = height.value("plateau", 0);
                    }
                    else if (provider != "minecraft:uniform") {
                        return false;
                    }
                    modifier.min_anchor = parse_anchor(height.value("min_inclusive", Json()));
                    modifier.max_anchor = parse_anchor(height.value("max_inclusive", Json()));
                }
                else if (type == "minecraft:biome") {
                    modifier.kind = Modifier::Kind::Biome;
                }
                else if (type == "minecraft:heightmap") {
                    // Every heightmap the overworld places features on counts the same
                    // blocks: the first cell above the sea floor.
                    modifier.kind = Modifier::Kind::Heightmap;
                }
                else if (type == "minecraft:offset") {
                    modifier.kind = Modifier::Kind::Offset;
                    modifier.dx = entry.value("x", 0);
                    modifier.dy = entry.value("y", 0);
                    modifier.dz = entry.value("z", 0);
                }
                else if (type == "minecraft:block_predicate_filter") {
                    modifier.kind = Modifier::Kind::Filter;
                    modifier.filter = parse_block_predicate(entry.value("predicate", Json()));
                }
                else if (type == "minecraft:environment_scan") {
                    modifier.kind = Modifier::Kind::EnvironmentScan;
                    const std::string direction =
                        entry.value("direction_of_search", std::string());
                    if (direction == "up") {
                        modifier.step_y = 1;
                    }
                    else if (direction == "down") {
                        modifier.step_y = -1;
                    }
                    else {
                        return false;
                    }
                    modifier.max_steps = entry.value("max_steps", 12);
                    if (modifier.max_steps < 1 || modifier.max_steps > 32) {
                        return false;
                    }
                    modifier.target = parse_block_predicate(entry.value("target_condition", Json()));
                    modifier.allowed = entry.contains("allowed_search_condition")
                        ? parse_block_predicate(entry["allowed_search_condition"])
                        : BlockPredicate{ BlockPredicate::Kind::Always };
                }
                else {
                    return false;
                }
                out.push_back(modifier);
            }
            return true;
        }

        void build_features() {
            std::unordered_map<std::string, int> index_of;
            std::unordered_map<std::string, int> disk_index_of;
            for (const auto& [id, data] : placed_) {
                const std::string configured = data.value("feature", std::string());
                const auto found = configured_.find(configured);
                if (found == configured_.end()) {
                    continue;
                }
                const Json& config = found->second;
                if (config.value("type", std::string()) == "minecraft:disk") {
                    DiskFeature disk;
                    disk.name = id;
                    disk.half_height = config.value("half_height", 0);
                    const Json& radius = config.value("radius", Json());
                    if (!radius.is_object()) {
                        continue;
                    }
                    disk.radius_min = radius.value("min_inclusive", 0);
                    disk.radius_max = radius.value("max_inclusive", 0);
                    if (disk.radius_max < disk.radius_min || disk.radius_max > 8 ||
                        disk.half_height < 0 || disk.half_height > 4) {
                        continue;
                    }
                    disk.target = parse_block_predicate(config.value("target", Json()));
                    if (!parse_state_provider(config.value("state_provider", Json()), disk) ||
                        !parse_modifiers(data["placement"], disk.modifiers)) {
                        continue;
                    }
                    disk.biomes.assign(biome_names_.size(), 0);
                    disk_index_of[id] = static_cast<int>(disks_.size());
                    disks_.push_back(std::move(disk));
                    continue;
                }
                if (config.value("type", std::string()) != "minecraft:ore") {
                    continue;
                }
                OreFeature feature;
                feature.name = id;
                feature.size = config.value("size", 0);
                feature.discard = config.value("discard_chance_on_air_exposure", 0.0f);
                if (feature.size <= 0 || feature.size > 64 || !config.contains("targets") ||
                    !config["targets"].is_array()) {
                    continue;
                }
                for (const auto& target : config["targets"]) {
                    if (!target.is_object()) {
                        continue;
                    }
                    Target parsed;
                    parsed.where = parse_predicate(target.value("target", Json()));
                    const auto state = block_(target.value("state", std::string()));
                    if (!state || parsed.where.kind == Predicate::Kind::Never) {
                        continue;
                    }
                    parsed.state = *state;
                    feature.targets.push_back(std::move(parsed));
                }
                if (feature.targets.empty() ||
                    !parse_modifiers(data["placement"], feature.modifiers)) {
                    continue;
                }
                feature.biomes.assign(biome_names_.size(), 0);
                index_of[id] = static_cast<int>(features_.size());
                features_.push_back(std::move(feature));
            }

            std::unordered_map<std::string, int> patch_index_of;
            for (const auto& [id, data] : placed_) {
                const std::string configured = data.value("feature", std::string());
                const auto found = configured_.find(configured);
                if (found == configured_.end()) {
                    continue;
                }
                const Json& config = found->second;
                const std::string type = config.value("type", std::string());
                PatchFeature patch;
                patch.name = id;
                if (type == "minecraft:vegetation_patch" ||
                    type == "minecraft:waterlogged_vegetation_patch") {
                    PatchBody body;
                    if (!parse_patch_body(config, body)) {
                        continue;
                    }
                    patch.bodies.push_back(std::move(body));
                }
                else if (type == "minecraft:random_boolean_selector") {
                    const auto branch = [&](const Json& entry, PatchBody& out) -> bool {
                        std::string target;
                        if (entry.is_string()) {
                            target = entry.get<std::string>();
                        }
                        else if (entry.is_object()) {
                            const Json& feature = entry.contains("feature")
                                ? entry["feature"] : entry;
                            if (feature.is_string()) {
                                target = feature.get<std::string>();
                            }
                            else if (feature.is_object() && feature.contains("feature") &&
                                feature["feature"].is_string()) {
                                target = feature["feature"].get<std::string>();
                            }
                        }
                        if (target.empty()) {
                            return false;
                        }
                        const auto branch_config = configured_.find(target);
                        return branch_config != configured_.end() &&
                            parse_patch_body(branch_config->second, out);
                    };
                    PatchBody when_true;
                    PatchBody when_false;
                    if (!branch(config.value("feature_true", Json()), when_true) ||
                        !branch(config.value("feature_false", Json()), when_false)) {
                        continue;
                    }
                    patch.random_boolean = true;
                    patch.bodies.push_back(std::move(when_true));
                    patch.bodies.push_back(std::move(when_false));
                }
                else {
                    continue;
                }
                if (!parse_modifiers(data["placement"], patch.modifiers)) {
                    continue;
                }
                patch.biomes.assign(biome_names_.size(), 0);
                patch_index_of[id] = static_cast<int>(patches_.size());
                patches_.push_back(std::move(patch));
            }

            // Which biome grows which ore, so the biome modifier answers the way the game's
            // biome generation settings do.
            for (const auto& [biome_id, data] : biomes_) {
                const int biome = this->biome_id(biome_id);
                if (biome < 0 || !data["features"].is_array()) {
                    continue;
                }
                for (const auto& step : data["features"]) {
                    if (!step.is_array()) {
                        continue;
                    }
                    for (const auto& entry : step) {
                        if (!entry.is_string()) {
                            continue;
                        }
                        const auto found = index_of.find(entry.get<std::string>());
                        if (found != index_of.end()) {
                            OreFeature& feature = features_[static_cast<std::size_t>(
                                found->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto disk = disk_index_of.find(entry.get<std::string>());
                        if (disk != disk_index_of.end()) {
                            DiskFeature& feature = disks_[static_cast<std::size_t>(
                                disk->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto patch = patch_index_of.find(entry.get<std::string>());
                        if (patch != patch_index_of.end()) {
                            PatchFeature& feature = patches_[static_cast<std::size_t>(
                                patch->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                    }
                }
            }
        }

        // The order the game sorts the placed features of every biome into. A feature's place
        // in its step is part of its seed, so the order has to be the game's: one node per biome
        // list entry at its step, an edge from each feature to the next one of the same biome,
        // then a depth first walk that emits a node after everything it leads to, reversed at
        // the end. The walk visits nodes by (step, first appearance of the feature), which is
        // also the order the ties are broken in.
        struct Node {
            int step = 0;
            int feature = 0;
            std::string name;
            int ore = -1;
            int disk = -1;
            int patch = -1;
        };

        void build_order() {
            const std::vector<std::string> sources = biome_order();
            std::unordered_map<std::string, int> feature_index;
            std::unordered_map<std::string, int> node_index;
            std::vector<Node> nodes;
            std::vector<std::vector<int>> edges;
            std::vector<std::vector<int>> per_biome;

            for (const auto& biome : sources) {
                const auto found = biomes_.find(biome);
                if (found == biomes_.end() || !found->second.contains("features") ||
                    !(found->second)["features"].is_array()) {
                    continue;
                }
                int step = 0;
                std::vector<int> list;
                for (const auto& bucket : (found->second)["features"]) {
                    if (bucket.is_array()) {
                        for (const auto& entry : bucket) {
                            if (!entry.is_string()) {
                                continue;
                            }
                            const std::string name = entry.get<std::string>();
                            auto feature = feature_index.find(name);
                            if (feature == feature_index.end()) {
                                feature = feature_index.emplace(name,
                                    static_cast<int>(feature_index.size())).first;
                            }
                            const std::string key = name + "#" + std::to_string(step);
                            auto seen = node_index.find(key);
                            if (seen == node_index.end()) {
                                Node node;
                                node.step = step;
                                node.feature = feature->second;
                                node.name = name;
                                node.ore = find_ore(name);
                                node.disk = find_disk(name);
                                node.patch = find_patch(name);
                                seen = node_index.emplace(key,
                                    static_cast<int>(nodes.size())).first;
                                nodes.push_back(std::move(node));
                            }
                            list.push_back(seen->second);
                        }
                    }
                    ++step;
                }
                if (!list.empty()) {
                    per_biome.push_back(std::move(list));
                }
            }

            edges.assign(nodes.size(), {});
            for (const auto& list : per_biome) {
                for (std::size_t i = 0; i + 1 < list.size(); ++i) {
                    std::vector<int>& out = edges[static_cast<std::size_t>(list[i])];
                    if (std::find(out.begin(), out.end(), list[i + 1]) == out.end()) {
                        out.push_back(list[i + 1]);
                    }
                }
            }

            const auto before = [&nodes](int a, int b) {
                const Node& left = nodes[static_cast<std::size_t>(a)];
                const Node& right = nodes[static_cast<std::size_t>(b)];
                if (left.step != right.step) {
                    return left.step < right.step;
                }
                return left.feature < right.feature;
            };
            std::vector<int> order(nodes.size());
            for (std::size_t i = 0; i < order.size(); ++i) {
                order[i] = static_cast<int>(i);
            }
            std::sort(order.begin(), order.end(), before);
            for (auto& out : edges) {
                std::sort(out.begin(), out.end(), before);
            }

            std::vector<char> visited(nodes.size(), 0);
            std::vector<char> visiting(nodes.size(), 0);
            std::vector<int> post;
            post.reserve(nodes.size());
            for (int start : order) {
                std::vector<std::pair<int, std::size_t>> stack;
                stack.emplace_back(start, 0);
                while (!stack.empty()) {
                    int node = stack.back().first;
                    std::size_t edge = stack.back().second;
                    if (edge == 0) {
                        if (visited[static_cast<std::size_t>(node)] != 0) {
                            stack.pop_back();
                            continue;
                        }
                        if (visiting[static_cast<std::size_t>(node)] != 0) {
                            LOG_WARN(Chunk, "worldgen: the feature order of the data holds a "
                                "cycle at {}", nodes[static_cast<std::size_t>(node)].name);
                            stack.pop_back();
                            continue;
                        }
                        visiting[static_cast<std::size_t>(node)] = 1;
                    }
                    const std::vector<int>& out = edges[static_cast<std::size_t>(node)];
                    if (edge < out.size()) {
                        stack.back().second = edge + 1;
                        const int next = out[edge];
                        if (visited[static_cast<std::size_t>(next)] == 0) {
                            stack.emplace_back(next, 0);
                        }
                        continue;
                    }
                    visiting[static_cast<std::size_t>(node)] = 0;
                    visited[static_cast<std::size_t>(node)] = 1;
                    post.push_back(node);
                    stack.pop_back();
                }
            }
            std::reverse(post.begin(), post.end());

            int max_step = 0;
            for (const auto& node : nodes) {
                max_step = std::max(max_step, node.step);
            }
            steps_.assign(static_cast<std::size_t>(max_step) + 1, {});
            for (int node : post) {
                const Node& entry = nodes[static_cast<std::size_t>(node)];
                steps_[static_cast<std::size_t>(entry.step)].push_back({ entry.name,
                    entry.ore, entry.disk, entry.patch });
            }
        }

        int find_ore(const std::string& name) const {
            for (std::size_t index = 0; index < features_.size(); ++index) {
                if (features_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_disk(const std::string& name) const {
            for (std::size_t index = 0; index < disks_.size(); ++index) {
                if (disks_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_patch(const std::string& name) const {
            for (std::size_t index = 0; index < patches_.size(); ++index) {
                if (patches_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        // The order the biome source hands its biomes to the sorter. The parameter list of the
        // source is that order; a checkout without it falls back to the registry order.
        std::vector<std::string> biome_order() const {
            std::vector<std::string> out;
            Json overworld;
            if (parameter_doc_["data"].is_object()) {
                for (const auto& [key, value] : parameter_doc_["data"].members()) {
                    if (key.find("overworld") != std::string::npos) {
                        overworld = value;
                        break;
                    }
                }
            }
            if (overworld.valid() && overworld["values"].contains("biomes") &&
                overworld["values"]["biomes"].is_array()) {
                for (const auto& entry : overworld["values"]["biomes"]) {
                    const std::string name = entry.value("biome", std::string());
                    if (!name.empty()) {
                        out.push_back(name);
                    }
                }
            }
            if (!out.empty()) {
                return out;
            }
            for (const auto& [id, data] : biomes_) {
                (void)data;
                out.push_back(id);
            }
            std::sort(out.begin(), out.end());
            return out;
        }

        // The chunk's decoration seed: two odd longs from a stream seeded with the level seed,
        // mixed with the chunk's origin and seeded again.
        std::int64_t decoration_seed(std::int64_t origin_x, std::int64_t origin_z) const {
            RandomSource random = RandomSource::from_seed(seed_);
            // These two scales come through a `WorldgenRandom` as well, so each long is two
            // thirty two bit halves instead of one draw of the generator.
            const std::uint64_t x_scale = random.next_legacy_long() | 1ull;
            const std::uint64_t z_scale = random.next_legacy_long() | 1ull;
            const std::uint64_t mixed = static_cast<std::uint64_t>(origin_x) * x_scale +
                static_cast<std::uint64_t>(origin_z) * z_scale;
            return static_cast<std::int64_t>(mixed ^ seed_);
        }

        // How far a vein body can reach horizontally from its origin, the box the body walk
        // builds from the feature's size.
        static int ore_reach(const OreFeature& feature) {
            const float spread = static_cast<float>(feature.size) / 8.0f;
            const int reach = static_cast<int>(std::ceil(spread));
            const int max_radius = static_cast<int>(std::ceil(
                (static_cast<float>(feature.size) / 16.0f * 2.0f + 1.0f) / 2.0f));
            return reach + max_radius;
        }

        // The game's sine lookup table over 65536 steps, used by the vein radius curve.
        static double mth_sin(double value) {
            const int index = static_cast<int>(value * 10430.378f) & 65535;
            return static_cast<double>(static_cast<float>(
                std::sin(static_cast<double>(index) * 9.587379924285257e-5)));
        }

        // The modifier chain: a number of starts, each moved inside the chunk, dropped on a
        // height and filtered by its biome, then the vein body. Every start draws its square
        // and its height before the body runs, in the order the data lists the modifiers.
        template <typename Body>
        void place_feature(Pass& pass, const std::vector<Modifier>& modifiers,
            const std::vector<std::uint8_t>& biomes, RandomSource& random,
            std::int32_t origin_x, std::int32_t origin_z, int horizontal_reach, Body&& body) const {
            int count = 1;
            for (const Modifier& modifier : modifiers) {
                if (modifier.kind == Modifier::Kind::Count) {
                    count = modifier.count_uniform
                        ? modifier.count_min + random.next_legacy_int(
                            std::max(1, modifier.count_max - modifier.count_min + 1))
                        : modifier.count_min;
                }
            }
            const int chunk_x0 = pass.view->cx * 16;
            const int chunk_z0 = pass.view->cz * 16;
            for (int start = 0; start < count; ++start) {
                std::int32_t x = origin_x;
                std::int32_t z = origin_z;
                std::int32_t y = pass.view->min_y;
                bool drop = false;
                for (std::size_t index = 0; index < modifiers.size(); ++index) {
                    const Modifier& modifier = modifiers[index];
                    switch (modifier.kind) {
                    case Modifier::Kind::Count:
                        break;
                    case Modifier::Kind::Rarity:
                        if (!(random.next_legacy_float() < 1.0f / static_cast<float>(modifier.chance))) {
                            drop = true;
                        }
                        break;
                    case Modifier::Kind::InSquare:
                        x += random.next_legacy_int(16);
                        z += random.next_legacy_int(16);
                        break;
                    case Modifier::Kind::HeightRange: {
                        const int low = resolve(modifier.min_anchor, *pass.view);
                        const int high = resolve(modifier.max_anchor, *pass.view);
                        if (low > high) {
                            y = low;
                        }
                        else if (modifier.trapezoid) {
                            const int range = high - low;
                            if (modifier.plateau >= range) {
                                y = low + random.next_legacy_int(range + 1);
                            }
                            else {
                                const int plateau_start = (range - modifier.plateau) / 2;
                                const int plateau_end = range - plateau_start;
                                y = low + random.next_legacy_int(plateau_end + 1) +
                                    random.next_legacy_int(plateau_start + 1);
                            }
                        }
                        else {
                            y = low + random.next_legacy_int(high - low + 1);
                        }
                        break;
                    }
                    case Modifier::Kind::Biome: {
                        // A start whose body box (after any offset still to come) misses this
                        // chunk cannot write into it, so its biome is never named here. The
                        // later modifiers and the body still run, because their random draws
                        // belong to the feature's stream and the next start depends on them.
                        int slack_x = horizontal_reach;
                        int slack_z = horizontal_reach;
                        for (std::size_t later = index + 1; later < modifiers.size(); ++later) {
                            if (modifiers[later].kind == Modifier::Kind::Offset) {
                                slack_x += std::abs(modifiers[later].dx);
                                slack_z += std::abs(modifiers[later].dz);
                            }
                        }
                        const bool reaches =
                            x + slack_x >= chunk_x0 && x - slack_x <= chunk_x0 + 15 &&
                            z + slack_z >= chunk_z0 && z - slack_z <= chunk_z0 + 15;
                        if (reaches && pass.view->biome_at) {
                            const int biome = pass.view->biome_at(x, y, z);
                            if (biome < 0 ||
                                static_cast<std::size_t>(biome) >= biomes.size() ||
                                biomes[static_cast<std::size_t>(biome)] == 0) {
                                drop = true;
                            }
                        }
                        break;
                    }
                    case Modifier::Kind::Heightmap: {
                        // The heightmap answers the cell above the topmost solid block, so a
                        // disk dropped on the sea floor starts at the water.
                        const std::size_t column = static_cast<std::size_t>(z & 15) * 16 +
                            static_cast<std::size_t>(x & 15);
                        y = pass.heights[column] + 1;
                        if (y <= pass.view->min_y) {
                            drop = true;
                        }
                        break;
                    }
                    case Modifier::Kind::Filter:
                        if (!modifier.filter.matches(pass, x, y, z)) {
                            drop = true;
                        }
                        break;
                    case Modifier::Kind::Offset:
                        x += modifier.dx;
                        y += modifier.dy;
                        z += modifier.dz;
                        break;
                    case Modifier::Kind::EnvironmentScan: {
                        bool found = false;
                        if (modifier.allowed.matches(pass, x, y, z)) {
                            for (int step = 0; step < modifier.max_steps; ++step) {
                                if (modifier.target.matches(pass, x, y, z)) {
                                    found = true;
                                    break;
                                }
                                y += modifier.step_y;
                                if (y < pass.view->min_y || y >= pass.view->world_top) {
                                    drop = true;
                                    break;
                                }
                                if (!modifier.allowed.matches(pass, x, y, z)) {
                                    break;
                                }
                            }
                            if (!drop && !found && modifier.target.matches(pass, x, y, z)) {
                                found = true;
                            }
                        }
                        if (!found) {
                            drop = true;
                        }
                        break;
                    }
                    }
                }
                if (drop) {
                    continue;
                }
                body(x, y, z);
            }
        }

        // The disk body: a round patch of columns, each painted from the top of the disk down
        // until the run of matching blocks ends.
        void disk(Pass& pass, const DiskFeature& feature, RandomSource& random,
            std::int32_t origin_x, std::int32_t origin_y, std::int32_t origin_z) const {
            const int span = feature.radius_max - feature.radius_min;
            const int radius = feature.radius_min +
                (span > 0 ? random.next_legacy_int(span + 1) : 0);
            const int top = origin_y + feature.half_height;
            const int bottom = origin_y - feature.half_height - 1;
            for (int x = origin_x - radius; x <= origin_x + radius; ++x) {
                const int dx = x - origin_x;
                for (int z = origin_z - radius; z <= origin_z + radius; ++z) {
                    const int dz = z - origin_z;
                    if (dx * dx + dz * dz > radius * radius) {
                        continue;
                    }
                    // The column is walked from the top of the disk down, and a gap does not
                    // stop the walk: the game paints every run of matching cells it finds.
                    for (int y = top; y > bottom; --y) {
                        if (!feature.target.matches(pass, x, y, z)) {
                            continue;
                        }
                        const std::int32_t state = disk_state(pass, feature, random, x, y, z);
                        if (state < 0 || !inside(pass, x, y, z)) {
                            continue;
                        }
                        write(pass, x, y, z, state);
                    }
                }
            }

        }

        // The first rule of the provider whose predicate holds wins; the fallback answers when
        // no rule does, and -1 stops the column.
        static std::int32_t disk_state(const Pass& pass, const DiskFeature& feature,
            RandomSource& random, int x, int y, int z) {
            (void)random;
            for (const auto& rule : feature.rules) {
                if (rule.first.matches(pass, x, y, z)) {
                    return rule.second;
                }
            }
            return feature.fallback;
        }

        static int sample_range(const IntRange& range, RandomSource& random) {
            if (!range.uniform) {
                return range.min;
            }
            return range.min + random.next_legacy_int(range.max - range.min + 1);
        }

        static bool is_air(const Pass& pass, int x, int y, int z) {
            return current(pass, x, y, z) == pass.view->air;
        }

        // A block with a sturdy face covers a cave wall; air, water and lava do not.
        static bool patch_solid(const Pass& pass, int x, int y, int z) {
            const std::int32_t state = current(pass, x, y, z);
            return state >= 0 && state != pass.view->air && state != pass.view->water &&
                state != pass.view->lava;
        }

        bool place_patch_ground(Pass& pass, const PatchBody& body, int x, int& y, int z,
            int depth) const {
            const int step = body.ceiling ? 1 : -1;
            for (int i = 0; i < depth; ++i) {
                const std::int32_t below = current(pass, x, y, z);
                if (body.ground != below) {
                    if (body.replaceable.find(below) == body.replaceable.end()) {
                        return i != 0;
                    }
                    if (inside(pass, x, y, z)) {
                        write(pass, x, y, z, body.ground);
                    }
                    y += step;
                }
            }
            return true;
        }

        // A vegetation patch: for every column of a round patch around the anchor, scan to the
        // nearest cave surface and paint the ground state into the replaceable blocks below it.
        // A waterlogged patch first turns the enclosed ground columns into water.
        void patch(Pass& pass, const PatchFeature& feature, RandomSource& random,
            std::int32_t ox, std::int32_t oy, std::int32_t oz) const {
            const PatchBody* selected = &feature.bodies.front();
            if (feature.random_boolean) {
                const bool first = random.next_legacy_boolean();
                selected = &feature.bodies[first ? 0 : 1];
            }
            const PatchBody& body = *selected;
            const int step = body.ceiling ? 1 : -1;
            const int x_radius = sample_range(body.radius, random) + 1;
            const int z_radius = sample_range(body.radius, random) + 1;
            std::vector<std::array<int, 3>> surface;
            for (int dx = -x_radius; dx <= x_radius; ++dx) {
                const bool x_edge = dx == -x_radius || dx == x_radius;
                for (int dz = -z_radius; dz <= z_radius; ++dz) {
                    const bool z_edge = dz == -z_radius || dz == z_radius;
                    const bool corner = x_edge && z_edge;
                    const bool edge_not_corner = (x_edge || z_edge) && !corner;
                    if (corner) {
                        continue;
                    }
                    if (edge_not_corner) {
                        if (body.extra_edge == 0.0f ||
                            !(random.next_legacy_float() <= body.extra_edge)) {
                            continue;
                        }
                    }
                    const int x = ox + dx;
                    const int z = oz + dz;
                    int y = oy;
                    for (int i = 0; i < body.vertical_range && is_air(pass, x, y, z); ++i) {
                        y += step;
                    }
                    for (int i = 0; i < body.vertical_range && !is_air(pass, x, y, z); ++i) {
                        y -= step;
                    }
                    const int ground_y = y + step;
                    if (is_air(pass, x, y, z) && patch_solid(pass, x, ground_y, z)) {
                        int depth = sample_range(body.depth, random);
                        if (body.extra_bottom > 0.0f &&
                            random.next_legacy_float() < body.extra_bottom) {
                            ++depth;
                        }
                        int cursor = ground_y;
                        if (place_patch_ground(pass, body, x, cursor, z, depth)) {
                            surface.push_back({ x, ground_y, z });
                        }
                    }
                }
            }
            if (!body.waterlogged) {
                return;
            }
            const auto exposed = [&](int x, int y, int z) {
                return !patch_solid(pass, x, y - 1, z) || !patch_solid(pass, x, y, z - 1) ||
                    !patch_solid(pass, x + 1, y, z) || !patch_solid(pass, x, y, z + 1) ||
                    !patch_solid(pass, x - 1, y, z);
            };
            std::vector<std::array<int, 3>> flooded;
            for (const auto& pos : surface) {
                if (!exposed(pos[0], pos[1], pos[2])) {
                    flooded.push_back(pos);
                }
            }
            for (const auto& pos : flooded) {
                if (inside(pass, pos[0], pos[1], pos[2])) {
                    write(pass, pos[0], pos[1], pos[2], pass.view->water);
                }
            }
        }

        // The vein body: a line of growing spheres from one end to the other, every sphere
        // written into the cells whose centre falls inside the radius it rolled.
        void vein(Pass& pass, const OreFeature& feature, RandomSource& random,
            std::int32_t origin_x, std::int32_t origin_y, std::int32_t origin_z) const {
            const DecorationView& view = *pass.view;
            const float direction = random.next_legacy_float() * 3.14159265358979323846f;
            const float spread = static_cast<float>(feature.size) / 8.0f;
            const int reach = static_cast<int>(std::ceil(spread));
            const int max_radius = static_cast<int>(std::ceil(
                (static_cast<float>(feature.size) / 16.0f * 2.0f + 1.0f) / 2.0f));
            const double x0 = static_cast<double>(origin_x) + std::sin(direction) * spread;
            const double x1 = static_cast<double>(origin_x) - std::sin(direction) * spread;
            const double z0 = static_cast<double>(origin_z) + std::cos(direction) * spread;
            const double z1 = static_cast<double>(origin_z) - std::cos(direction) * spread;
            const double y0 = origin_y + random.next_legacy_int(3) - 2;
            const double y1 = origin_y + random.next_legacy_int(3) - 2;
            const int x_start = origin_x - reach - max_radius;
            const int y_start = origin_y - 2 - max_radius;
            const int z_start = origin_z - reach - max_radius;
            const int size_xz = 2 * (reach + max_radius);
            const int size_y = 2 * (2 + max_radius);

            bool reached = false;
            for (int xprobe = x_start; xprobe <= x_start + size_xz && !reached; ++xprobe) {
                for (int zprobe = z_start; zprobe <= z_start + size_xz && !reached; ++zprobe) {
                    const std::size_t column = static_cast<std::size_t>(zprobe & 15) * 16 +
                        static_cast<std::size_t>(xprobe & 15);
                    if (y_start <= pass.heights[column]) {
                        reached = true;
                    }
                }
            }
            if (!reached) {
                return;
            }

            std::vector<double> data(static_cast<std::size_t>(feature.size) * 4);
            double largest_radius = 0.0;
            for (int i = 0; i < feature.size; ++i) {
                const float progress = static_cast<float>(i) / static_cast<float>(feature.size);
                const double xx = x0 + static_cast<double>(progress) * (x1 - x0);
                const double yy = y0 + static_cast<double>(progress) * (y1 - y0);
                const double zz = z0 + static_cast<double>(progress) * (z1 - z0);
                const double ss = random.next_legacy_double() *
                    static_cast<double>(feature.size) / 16.0;
                const double radius = ((mth_sin(static_cast<double>(
                    3.1415927410125732f * progress)) + 1.0) * ss + 1.0) / 2.0;
                const std::size_t base = static_cast<std::size_t>(i) * 4;
                data[base + 0] = xx;
                data[base + 1] = yy;
                data[base + 2] = zz;
                data[base + 3] = radius;
                largest_radius = std::max(largest_radius, radius);
            }

            // Two spheres on the same line hide each other when the smaller one sits inside
            // the larger one along the vein's step distance, not along the true chord.
            const double step_dist = std::sqrt((x1 - x0) * (x1 - x0) +
                (y1 - y0) * (y1 - y0) + (z1 - z0) * (z1 - z0)) /
                static_cast<double>(feature.size);
            for (int i = 0; i < feature.size - 1; ++i) {
                if (data[static_cast<std::size_t>(i) * 4 + 3] <= 0.0) {
                    continue;
                }
                const double radius = data[static_cast<std::size_t>(i) * 4 + 3];
                for (int j = i + 1; j < feature.size; ++j) {
                    const std::size_t a = static_cast<std::size_t>(i) * 4;
                    const std::size_t b = static_cast<std::size_t>(j) * 4;
                    const double other = data[b + 3];
                    if (other <= 0.0) {
                        continue;
                    }
                    const double dist = static_cast<double>(j - i) * step_dist;
                    const double dr = radius - other;
                    if (dr * dr > dist * dist) {
                        if (dr > 0.0) {
                            data[b + 3] = -1.0;
                        }
                        else {
                            data[a + 3] = -1.0;
                            break;
                        }
                    }
                    if (dist > largest_radius) {
                        break;
                    }
                }
            }

            // A body stays inside its own box, so a vein whose box misses this chunk cannot
            // put a block into it. The rolls of every sphere are drawn above, so leaving here
            // keeps the stream of the feature in step with the game.
            const int chunk_x0 = view.cx * 16;
            const int chunk_z0 = view.cz * 16;
            if (x_start + size_xz < chunk_x0 || x_start > chunk_x0 + 15 ||
                z_start + size_xz < chunk_z0 || z_start > chunk_z0 + 15) {
                return;
            }

            const std::size_t volume = static_cast<std::size_t>(size_xz) *
                static_cast<std::size_t>(size_y) * static_cast<std::size_t>(size_xz);
            std::vector<char> tested(volume, 0);

            for (int i = 0; i < feature.size; ++i) {
                const std::size_t base = static_cast<std::size_t>(i) * 4;
                const double radius = data[base + 3];
                if (radius < 0.0) {
                    continue;
                }
                const double xx = data[base];
                const double yy = data[base + 1];
                const double zz = data[base + 2];
                // The walk is clipped to the cells of this chunk: a sphere of a neighbour's
                // vein spends most of its cells outside, and those can never be written. No
                // roll happens for a cell that is skipped, which is what the game does too.
                const int x_min = std::max(static_cast<int>(std::floor(xx - radius)),
                    std::max(x_start, chunk_x0));
                const int y_min = std::max(static_cast<int>(std::floor(yy - radius)),
                    std::max(y_start, view.min_y));
                const int z_min = std::max(static_cast<int>(std::floor(zz - radius)),
                    std::max(z_start, chunk_z0));
                const int x_max = std::min(std::max(static_cast<int>(std::floor(xx + radius)), x_min),
                    chunk_x0 + 15);
                const int y_max = std::min(std::max(static_cast<int>(std::floor(yy + radius)), y_min),
                    view.world_top - 1);
                const int z_max = std::min(std::max(static_cast<int>(std::floor(zz + radius)), z_min),
                    chunk_z0 + 15);
                for (int x = x_min; x <= x_max; ++x) {
                    const double xd = (static_cast<double>(x) + 0.5 - xx) / radius;
                    if (xd * xd >= 1.0) {
                        continue;
                    }
                    for (int y = y_min; y <= y_max; ++y) {
                        const double yd = (static_cast<double>(y) + 0.5 - yy) / radius;
                        if (xd * xd + yd * yd >= 1.0) {
                            continue;
                        }
                        for (int z = z_min; z <= z_max; ++z) {
                            const double zd = (static_cast<double>(z) + 0.5 - zz) / radius;
                            if (xd * xd + yd * yd + zd * zd >= 1.0) {
                                continue;
                            }
                            const std::size_t index = static_cast<std::size_t>(x - x_start) +
                                static_cast<std::size_t>(y - y_start) *
                                    static_cast<std::size_t>(size_xz) +
                                static_cast<std::size_t>(z - z_start) *
                                    static_cast<std::size_t>(size_xz) *
                                    static_cast<std::size_t>(size_y);
                            if (tested[index] != 0) {
                                continue;
                            }
                            tested[index] = 1;
                            apply(pass, feature, random, x, y, z);
                        }
                    }
                }
            }
        }

        // One cell inside the vein's box: the first target whose rule accepts the block under
        // it wins, and a target that rolls against air exposure may still drop the cell.
        static bool inside(const Pass& pass, int x, int y, int z) {
            return x >= pass.view->cx * 16 && x < pass.view->cx * 16 + 16 &&
                z >= pass.view->cz * 16 && z < pass.view->cz * 16 + 16;
        }

        void apply(Pass& pass, const OreFeature& feature, RandomSource& random, int x, int y,
            int z) const {
            if (!inside(pass, x, y, z)) {
                return;
            }
            const std::int32_t state = current(pass, x, y, z);
            for (const Target& target : feature.targets) {
                if (!target.where.matches(state, y)) {
                    continue;
                }
                bool skip_air_check = true;
                if (feature.discard > 0.0f) {
                    if (feature.discard >= 1.0f) {
                        skip_air_check = false;
                    }
                    else {
                        skip_air_check = random.next_legacy_float() >= feature.discard;
                    }
                }
                if (!skip_air_check && touches_air(pass, x, y, z)) {
                    return;
                }
                write(pass, x, y, z, target.state);
                return;
            }
        }

        void fill_heights(Pass& pass, std::int32_t origin_x, std::int32_t origin_z) const {
            const DecorationView& view = *pass.view;
            const bool own_chunk = (origin_x >> 4) == view.cx && (origin_z >> 4) == view.cz;
            for (int lz = 0; lz < 16; ++lz) {
                for (int lx = 0; lx < 16; ++lx) {
                    const std::int32_t x = origin_x + lx;
                    const std::int32_t z = origin_z + lz;
                    int height = view.min_y - 1;
                    for (int y = view.world_top - 1; y >= view.min_y; --y) {
                        std::int32_t state = -1;
                        if (view.terrain_at) {
                            state = view.terrain_at(x, y, z);
                        }
                        else if (own_chunk) {
                            state = (*view.blocks)[
                                static_cast<std::size_t>(y - view.min_y) * 256 +
                                static_cast<std::size_t>(z & 15) * 16 +
                                static_cast<std::size_t>(x & 15)];
                        }
                        if (state >= 0 && state != view.air && state != view.water &&
                            state != view.lava) {
                            height = y;
                            break;
                        }
                    }
                    pass.heights[static_cast<std::size_t>(lz) * 16 +
                        static_cast<std::size_t>(lx)] = height;
                }
            }
        }

        static std::int32_t current(const Pass& pass, int x, int y, int z) {
            const int cx0 = pass.view->cx * 16;
            const int cz0 = pass.view->cz * 16;
            if (x >= cx0 && x < cx0 + 16 && z >= cz0 && z < cz0 + 16) {
                if (y < pass.view->min_y || y >= pass.view->world_top) {
                    return -1;
                }
                // Every write of this pass lands in the chunk array as well, so the array is
                // the state of the chunk and a hash lookup on the overlay would only repeat it.
                return (*pass.view->blocks)[
                    static_cast<std::size_t>(y - pass.view->min_y) * 256 +
                    static_cast<std::size_t>(z & 15) * 16 + static_cast<std::size_t>(x & 15)];
            }
            if (y < pass.view->min_y || y >= pass.view->world_top) {
                return -1;
            }
            if (pass.view->terrain_at) {
                return pass.view->terrain_at(x, y, z);
            }
            return -1;
        }

        static bool touches_air(const Pass& pass, int x, int y, int z) {
            const auto is_air_at = [&pass](int ax, int ay, int az) {
                if (ay < pass.view->min_y || ay >= pass.view->world_top) {
                    return true;
                }
                return current(pass, ax, ay, az) == pass.view->air;
            };
            return is_air_at(x + 1, y, z) || is_air_at(x - 1, y, z) ||
                is_air_at(x, y + 1, z) || is_air_at(x, y - 1, z) ||
                is_air_at(x, y, z + 1) || is_air_at(x, y, z - 1);
        }

        static void write(const Pass& pass, int x, int y, int z, std::int32_t state) {
            (*pass.view->blocks)[static_cast<std::size_t>(y - pass.view->min_y) * 256 +
                static_cast<std::size_t>(z & 15) * 16 + static_cast<std::size_t>(x & 15)] = state;
            (*pass.overlay)[pack(x, y, z)] = state;
        }

        static std::uint64_t pack(int x, int y, int z) {
            return (static_cast<std::uint64_t>(x & 15) << 24) |
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(y + 1024) & 0x3FF) << 12) |
                static_cast<std::uint64_t>(z & 15);
        }

        // The first block of a column that is neither air nor a fluid: the height the game
        // reads when it checks whether a vein starts above the ground.
        static int ocean_floor(const DecorationView& view, int lx, int lz) {
            for (int y = view.world_top - 1; y >= view.min_y; --y) {
                const std::int32_t state = (*view.blocks)[
                    static_cast<std::size_t>(y - view.min_y) * 256 +
                    static_cast<std::size_t>(lz) * 16 + static_cast<std::size_t>(lx)];
                if (state != view.air && state != view.water && state != view.lava) {
                    return y;
                }
            }
            return view.min_y - 1;
        }

        terrain::IdResolver block_;
        std::uint64_t seed_ = 0;
        Json configured_doc_;
        Json placed_doc_;
        Json biome_doc_;
        Json tag_doc_;
        Json parameter_doc_;
        std::unordered_map<std::string, Json> configured_;
        std::unordered_map<std::string, Json> placed_;
        std::unordered_map<std::string, Json> biomes_;
        std::unordered_map<std::string, std::unordered_set<std::int32_t>> tags_;
        std::vector<std::string> biome_names_;
        std::unordered_map<std::string, int> biome_ids_;
        std::vector<OreFeature> features_;
        std::vector<DiskFeature> disks_;
        std::vector<PatchFeature> patches_;
        std::vector<std::vector<Entry>> steps_;
        bool loaded_ = false;
    };

    // A block predicate reads one cell of the chunk (with its offset applied) and answers the
    // small tree the data describes. A cell the pass does not hold answers -1, which no block
    // list contains, so a predicate outside the chunk is false.
    inline bool OreDecoration::BlockPredicate::matches(const Pass& pass, int x, int y, int z) const {
        const int px = x + dx;
        const int py = y + dy;
        const int pz = z + dz;
        switch (kind) {
        case Kind::Block:
        case Kind::Fluid:
        case Kind::Tag:
            return states.find(OreDecoration::current(pass, px, py, pz)) != states.end();
        case Kind::Always:
            return true;
        case Kind::Solid: {
            const std::int32_t state = OreDecoration::current(pass, px, py, pz);
            return state >= 0 && state != pass.view->air && state != pass.view->water &&
                state != pass.view->lava;
        }
        case Kind::All:
            for (const auto& child : children) {
                if (!child.matches(pass, px, py, pz)) {
                    return false;
                }
            }
            return true;
        case Kind::Any:
            for (const auto& child : children) {
                if (child.matches(pass, px, py, pz)) {
                    return true;
                }
            }
            return false;
        case Kind::Not:
            return children.empty() ? true : !children.front().matches(pass, px, py, pz);
        case Kind::Never:
            break;
        }
        return false;
    }

} // namespace terila::world::worldgen
