#pragma once

// Structure templates: a template is the palette of block states a structure is built from,
// plus the cells each state fills. The game keeps them as NBT files; the extraction turns
// every one into JSON (`input/structures/templates/<name>.json`) whose palette names each
// state in full, so loading one is reading the size and the cells of its palette.

#include "data/input_store.hpp"
#include "data/registry_data.hpp"

#include "data/json_dom.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    // A template cell the game leaves untouched: `minecraft:structure_void` is a marker, not
    // a block, so the cell it sits in keeps whatever the terrain already holds.
    inline constexpr std::int32_t kStructureVoid = -1;

    struct TemplateCell {
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::int32_t z = 0;
        std::int32_t state = 0;
    };

    struct StructureTemplate {
        std::int32_t size_x = 0;
        std::int32_t size_y = 0;
        std::int32_t size_z = 0;
        std::vector<TemplateCell> cells;

        bool empty() const { return cells.empty(); }
    };

    // "minecraft:stone_brick_stairs[facing=east,half=bottom]" -> the number the world stores
    // for that state. A state the registry does not carry falls back to the block's default
    // state and, when even that is missing, to air.
    template <typename Defaults>
    inline std::int32_t template_state_id(std::string_view text,
        const data::RegistryData::BlockStates& block_states,
        const Defaults& defaults) {
        const std::size_t bracket = text.find('[');
        const std::string_view name =
            bracket == std::string_view::npos ? text : text.substr(0, bracket);
        const std::string block(name);
        if (bracket == std::string_view::npos) {
            if (const auto single = defaults.find(block); single != defaults.end()) {
                return single->second;
            }
            return 0;
        }

        std::vector<std::pair<std::string_view, std::string_view>> wanted;
        std::size_t at = bracket + 1;
        while (at < text.size()) {
            const std::size_t end = text.find_first_of(",]", at);
            if (end == std::string_view::npos) {
                break;
            }
            const std::string_view pair = text.substr(at, end - at);
            const std::size_t equals = pair.find('=');
            if (equals != std::string_view::npos) {
                wanted.emplace_back(pair.substr(0, equals), pair.substr(equals + 1));
            }
            at = end + 1;
        }

        if (const auto known = block_states.find(block); known != block_states.end()) {
            for (const data::BlockStateInfo& variant : known->second) {
                if (variant.properties.size() != wanted.size()) {
                    continue;
                }
                bool matches = true;
                for (const auto& [key, value] : wanted) {
                    const auto property = variant.properties.find(key);
                    if (property == variant.properties.end() || property->second != value) {
                        matches = false;
                        break;
                    }
                }
                if (matches) {
                    return variant.id;
                }
            }
        }

        if (const auto single = defaults.find(block); single != defaults.end()) {
            return single->second;
        }
        return 0;
    }

    // The extracted form of a template, keyed by the template id the structure data names.
    inline std::string template_path(std::string_view id) {
        std::string name(id);
        if (name.rfind("minecraft:", 0) == 0) {
            name.erase(0, 10);
        }
        return "structures/templates/minecraft/" + name + ".json";
    }

    // Turns a state string into the number the world stores; the generator has no registry
    // at hand and answers with the block's default state instead.
    using StateTextResolver = std::function<std::int32_t(std::string_view)>;

    // The reverse of the palette lookup: a state id turned the way the game lays a template
    // into the world, mirror first and then clockwise quarter turns. Without it a rotated
    // piece keeps its stairs, doors, panes and pillars facing the unturned way.
    struct StateRotator {
        std::function<std::int32_t(std::int32_t state, int quarter_turns)> turn;
        std::function<std::int32_t(std::int32_t state, int mirror, int quarter_turns)> transform;

        StateRotator() = default;
        template<class Function,
            std::enable_if_t<std::is_invocable_v<const Function&, std::int32_t, int> &&
                !std::is_same_v<std::decay_t<Function>, StateRotator>, int> = 0>
        StateRotator(Function function) : turn(std::move(function)) {
            const auto copied = turn;
            transform = [copied](std::int32_t state, int, int quarter_turns) {
                return copied ? copied(state, quarter_turns) : state;
            };
        }

        std::int32_t operator()(std::int32_t state, int quarter_turns) const {
            return turn ? turn(state, quarter_turns) : state;
        }

        std::int32_t operator()(std::int32_t state, int mirror, int quarter_turns) const {
            if (transform) {
                return transform(state, mirror, quarter_turns);
            }
            return mirror == 0 ? (*this)(state, quarter_turns) : state;
        }

        explicit operator bool() const {
            return static_cast<bool>(turn) || static_cast<bool>(transform);
        }
    };

    // Builds the transform table from the registry's own variants. Every state is looked up
    // after its properties are changed the way the game's block classes change them: facing,
    // axis, jigsaw and crafter orientation, sign rotation, pane, wall, fence and wire sides,
    // rail shape, stair corner and door hinge. A state the table does not know the changed
    // form of stays as it is.
    inline StateRotator template_rotator(const data::RegistryData& registry) {
        const auto property_text = [](const std::map<std::string, std::string>& properties) {
            std::string text;
            for (const auto& [key, value] : properties) {
                if (!text.empty()) text.push_back(',');
                text += key;
                text.push_back('=');
                text += value;
            }
            return text;
        };
        // Mirror one is left_right, which flips z; mirror two is front_back, which flips x.
        const auto mirror_direction = [](std::string side, int mirror) {
            if (mirror == 1) {
                if (side == "north") return std::string("south");
                if (side == "south") return std::string("north");
            }
            else if (mirror == 2) {
                if (side == "east") return std::string("west");
                if (side == "west") return std::string("east");
            }
            return side;
        };
        const auto turn_direction = [](std::string side, int quarters) {
            for (int index = 0; index < (quarters & 3); ++index) {
                if (side == "north") side = "east";
                else if (side == "east") side = "south";
                else if (side == "south") side = "west";
                else if (side == "west") side = "north";
            }
            return side;
        };
        const auto rail_mirror = [](const std::string& shape, int mirror) {
            if (mirror == 1) {
                if (shape == "ascending_north") return std::string("ascending_south");
                if (shape == "ascending_south") return std::string("ascending_north");
                if (shape == "south_east") return std::string("north_east");
                if (shape == "north_east") return std::string("south_east");
                if (shape == "south_west") return std::string("north_west");
                if (shape == "north_west") return std::string("south_west");
            }
            else if (mirror == 2) {
                if (shape == "ascending_east") return std::string("ascending_west");
                if (shape == "ascending_west") return std::string("ascending_east");
                if (shape == "south_east") return std::string("south_west");
                if (shape == "south_west") return std::string("south_east");
                if (shape == "north_west") return std::string("north_east");
                if (shape == "north_east") return std::string("north_west");
            }
            return shape;
        };
        const auto rail_turn = [](const std::string& shape, int quarters) {
            const auto once = [](const std::string& value) {
                if (value == "north_south") return std::string("east_west");
                if (value == "east_west") return std::string("north_south");
                if (value == "ascending_east") return std::string("ascending_south");
                if (value == "ascending_south") return std::string("ascending_west");
                if (value == "ascending_west") return std::string("ascending_north");
                if (value == "ascending_north") return std::string("ascending_east");
                if (value == "south_east") return std::string("south_west");
                if (value == "south_west") return std::string("north_west");
                if (value == "north_west") return std::string("north_east");
                if (value == "north_east") return std::string("south_east");
                return value;
            };
            std::string result = shape;
            for (int index = 0; index < (quarters & 3); ++index) {
                result = once(result);
            }
            return result;
        };
        const auto stair_mirror = [](const std::string& shape, const std::string& facing,
            int mirror) {
            const bool along_z = facing == "north" || facing == "south";
            const bool along_x = facing == "east" || facing == "west";
            if (mirror == 1 && along_z) {
                if (shape == "inner_left") return std::string("inner_right");
                if (shape == "inner_right") return std::string("inner_left");
                if (shape == "outer_left") return std::string("outer_right");
                if (shape == "outer_right") return std::string("outer_left");
            }
            else if (mirror == 2 && along_x) {
                if (shape == "outer_left") return std::string("outer_right");
                if (shape == "outer_right") return std::string("outer_left");
            }
            return shape;
        };
        // The four horizontal connection booleans, ordered north, east, south, west. The
        // table gives the original side whose value a new side takes.
        static constexpr int kMirrorSide[3][4] = {
            { 0, 1, 2, 3 }, { 2, 1, 0, 3 }, { 0, 3, 2, 1 }
        };
        static constexpr int kTurnSide[4][4] = {
            { 0, 1, 2, 3 }, { 3, 0, 1, 2 }, { 2, 3, 0, 1 }, { 1, 2, 3, 0 }
        };
        const auto transform_properties =
            [&](const data::BlockStateInfo::BlockStateProperties& original, int mirror,
                int quarters) {
                std::map<std::string, std::string> out(original.begin(), original.end());
                const auto value_of = [&original](const char* key) {
                    const auto found = original.find(key);
                    return found == original.end() ? std::string() : found->second;
                };
                static constexpr const char* kSides[4] = { "north", "east", "south", "west" };
                if (original.find("north") != original.end() ||
                    original.find("east") != original.end() ||
                    original.find("south") != original.end() ||
                    original.find("west") != original.end()) {
                    for (int side = 0; side < 4; ++side) {
                        if (original.find(kSides[side]) == original.end()) {
                            continue;
                        }
                        const int source =
                            kMirrorSide[mirror][kTurnSide[quarters & 3][side]];
                        out[kSides[side]] = value_of(kSides[source]);
                    }
                }
                for (const auto& [key, value] : original) {
                    if (key == "north" || key == "east" || key == "south" || key == "west") {
                        continue;
                    }
                    if (key == "facing") {
                        out[key] = turn_direction(mirror_direction(value, mirror), quarters);
                    }
                    else if (key == "orientation") {
                        const std::size_t cut = value.find('_');
                        if (cut == std::string::npos) {
                            out[key] = turn_direction(mirror_direction(value, mirror), quarters);
                        }
                        else {
                            std::string first = value.substr(0, cut);
                            std::string second = value.substr(cut + 1);
                            first = turn_direction(mirror_direction(first, mirror), quarters);
                            second = turn_direction(mirror_direction(second, mirror), quarters);
                            out[key] = first + "_" + second;
                        }
                    }
                    else if (key == "axis") {
                        if ((quarters & 1) != 0) {
                            if (value == "x") out[key] = "z";
                            else if (value == "z") out[key] = "x";
                        }
                    }
                    else if (key == "rotation") {
                        try {
                            int turns = std::stoi(value);
                            const int corrected = turns > 8 ? turns - 16 : turns;
                            if (mirror == 1) {
                                turns = (8 - corrected + 16) % 16;
                            }
                            else if (mirror == 2) {
                                turns = ((16 - corrected) % 16 + 16) % 16;
                            }
                            turns = (turns + 4 * (quarters & 3)) % 16;
                            out[key] = std::to_string(turns);
                        }
                        catch (const std::exception&) {
                        }
                    }
                    else if (key == "shape") {
                        if (value == "straight" || value.rfind("inner_", 0) == 0 ||
                            value.rfind("outer_", 0) == 0) {
                            out[key] = stair_mirror(value, value_of("facing"), mirror);
                        }
                        else {
                            out[key] = rail_turn(rail_mirror(value, mirror), quarters);
                        }
                    }
                    else if (key == "hinge") {
                        const std::string facing = value_of("facing");
                        const bool flips =
                            (mirror == 1 && (facing == "north" || facing == "south")) ||
                            (mirror == 2 && (facing == "east" || facing == "west"));
                        if (flips) {
                            if (value == "left") out[key] = "right";
                            else if (value == "right") out[key] = "left";
                        }
                    }
                }
                return out;
            };

        std::int32_t max_state = 0;
        for (const auto& entry : registry.block_states) {
            for (const data::BlockStateInfo& variant : entry.second) {
                max_state = std::max(max_state, variant.id);
            }
        }
        auto table = std::make_shared<std::vector<std::int32_t>>();
        table->assign((static_cast<std::size_t>(max_state) + 1) * 12, -1);
        const auto relevant = [](const data::BlockStateInfo::BlockStateProperties& properties) {
            for (const auto& [key, value] : properties) {
                if (key == "facing" || key == "orientation" || key == "axis" ||
                    key == "rotation" || key == "shape" || key == "hinge" ||
                    key == "north" || key == "east" || key == "south" || key == "west") {
                    return true;
                }
            }
            return false;
        };
        for (const auto& entry : registry.block_states) {
            bool directional = false;
            for (const data::BlockStateInfo& variant : entry.second) {
                if (variant.id >= 0) {
                    for (int mirror = 0; mirror < 3; ++mirror) {
                        for (int quarters = 0; quarters < 4; ++quarters) {
                            (*table)[static_cast<std::size_t>(variant.id) * 12 +
                                static_cast<std::size_t>(mirror * 4 + quarters)] = variant.id;
                        }
                    }
                }
                directional = directional || relevant(variant.properties);
            }
            if (!directional) {
                continue;
            }
            std::unordered_map<std::string, std::int32_t> by_text;
            for (const data::BlockStateInfo& variant : entry.second) {
                std::map<std::string, std::string> properties(
                    variant.properties.begin(), variant.properties.end());
                by_text.emplace(property_text(properties), variant.id);
            }
            for (const data::BlockStateInfo& variant : entry.second) {
                if (variant.id < 0) {
                    continue;
                }
                for (int mirror = 0; mirror < 3; ++mirror) {
                    for (int quarters = 0; quarters < 4; ++quarters) {
                        if (mirror == 0 && quarters == 0) {
                            continue;
                        }
                        const auto changed =
                            transform_properties(variant.properties, mirror, quarters);
                        const auto found = by_text.find(property_text(changed));
                        if (found == by_text.end()) {
                            continue;
                        }
                        (*table)[static_cast<std::size_t>(variant.id) * 12 +
                            static_cast<std::size_t>(mirror * 4 + quarters)] = found->second;
                    }
                }
            }
        }
        const auto apply = [table](std::int32_t state, int mirror, int quarters) {
            if (state <= 0) {
                return state;
            }
            const std::size_t index = static_cast<std::size_t>(state) * 12 +
                static_cast<std::size_t>((mirror & 3) * 4 + (quarters & 3));
            if (index >= table->size()) {
                return state;
            }
            const std::int32_t found = (*table)[index];
            return found < 0 ? state : found;
        };
        StateRotator rotator;
        rotator.turn = [apply](std::int32_t state, int quarters) {
            return apply(state, 0, quarters);
        };
        rotator.transform = [apply](std::int32_t state, int mirror, int quarters) {
            return apply(state, mirror, quarters);
        };
        return rotator;
    }

    inline bool load_template(std::string_view id, const StateTextResolver& resolve,
        StructureTemplate& out) {
        out = StructureTemplate{};
        std::string text;
        if (!data::input::read_text(template_path(id), text)) {
            return false;
        }

        terila::data::json::Document document;
        if (std::string error; !document.load_text(text, error)) {
            return false;
        }

        const auto parsed = terila::data::json::Value{ document.root(), true };
        const auto size = parsed["size"];
        out.size_x = static_cast<std::int32_t>(size["x"].integer());
        out.size_y = static_cast<std::int32_t>(size["y"].integer());
        out.size_z = static_cast<std::int32_t>(size["z"].integer());

        // The game keeps a template's blocks in three groups, solid blocks first, then the
        // rest, then block entities, each sorted by y, x, z, and places them in that order.
        struct EntityPos {
            std::int32_t x = 0;
            std::int32_t y = 0;
            std::int32_t z = 0;
        };
        std::vector<EntityPos> entities;
        const auto block_entities = parsed["block_entities"];
        if (block_entities.is_array()) {
            for (const auto& entity : block_entities) {
                if (!entity.is_object()) {
                    continue;
                }
                const auto pos = entity.at("pos");
                if (!pos.is_array() || pos.size() < 3) {
                    continue;
                }
                entities.push_back(EntityPos{
                    static_cast<std::int32_t>(pos.at(0).integer()),
                    static_cast<std::int32_t>(pos.at(1).integer()),
                    static_cast<std::int32_t>(pos.at(2).integer()) });
            }
        }
        const auto is_entity = [&entities](std::int32_t x, std::int32_t y, std::int32_t z) {
            for (const EntityPos& entity : entities) {
                if (entity.x == x && entity.y == y && entity.z == z) {
                    return true;
                }
            }
            return false;
        };

        const auto blocks = parsed["blocks"];
        if (!blocks.is_object()) {
            return true;
        }
        struct OrderedCell {
            TemplateCell cell;
            int group = 0;
        };
        std::vector<OrderedCell> ordered;
        for (const auto& [key, positions] : blocks.members()) {
            // Structure blocks are markers the game removes before a piece lands, so they
            // are never written as blocks.
            const std::int32_t state =
                (key.find("minecraft:structure_void") == 0 ||
                    key.find("minecraft:structure_block") == 0)
                ? kStructureVoid : resolve(key);
            for (const auto& position : positions) {
                if (!position.is_array() || position.size() < 3) {
                    continue;
                }
                TemplateCell cell;
                cell.x = static_cast<std::int32_t>(position.at(0).integer());
                cell.y = static_cast<std::int32_t>(position.at(1).integer());
                cell.z = static_cast<std::int32_t>(position.at(2).integer());
                cell.state = state;
                int group = 0;
                if (is_entity(cell.x, cell.y, cell.z)) {
                    group = 2;
                }
                else if (state == 0 || state == kStructureVoid) {
                    group = 1;
                }
                ordered.push_back(OrderedCell{ cell, group });
            }
        }
        std::stable_sort(ordered.begin(), ordered.end(),
            [](const OrderedCell& a, const OrderedCell& b) {
                if (a.group != b.group) {
                    return a.group < b.group;
                }
                if (a.cell.y != b.cell.y) {
                    return a.cell.y < b.cell.y;
                }
                if (a.cell.x != b.cell.x) {
                    return a.cell.x < b.cell.x;
                }
                return a.cell.z < b.cell.z;
            });
        out.cells.reserve(ordered.size());
        for (const OrderedCell& entry : ordered) {
            out.cells.push_back(entry.cell);
        }
        return true;
    }

    inline bool load_template(std::string_view id, const data::RegistryData& registry,
        StructureTemplate& out) {
        return load_template(id,
            [&registry](std::string_view text) {
                return template_state_id(text, registry.block_states, registry.block_state_ids);
            },
            out);
    }

} // namespace terila::world::worldgen
