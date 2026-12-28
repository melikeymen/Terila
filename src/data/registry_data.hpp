#pragma once

#include "world/block_break.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace terila::world::advancements { class Tree; }

namespace terila::data {

    // What the game reads from a block state for lighting and for walking into it, joined
    // to the state ids the chunk format carries.
    struct BlockLightInfo {
        std::uint8_t emission = 0;
        std::uint8_t dampening = 15;
        bool sky_down = false;
        bool collides = true;
    };

    struct DimensionInfo {
        std::int32_t min_y = -64;
        std::int32_t height = 384;
        std::int32_t logical_height = 384;
        // The darkness a monster needs to appear here: a range of light levels it tests the
        // raw brightness against, and the block light above which it never spawns.
        int monster_spawn_light_min = 0;
        int monster_spawn_light_max = 7;
        int monster_spawn_block_light_limit = 0;
    };

    // Transparent hash and equality so lookups take a string_view without a temporary
    // std::string allocation. The nested marker is what the standard library checks
    // before it enables a heterogeneous find.
    struct BlockStateHash {
        using is_transparent = void;

        std::size_t operator()(std::string_view text) const noexcept {
            return std::hash<std::string_view>{}(text);
        }
    };

    // One variant of a block, as listed by blocks/state_ids.json.
    struct BlockStateInfo {
        std::int32_t id = -1;
        using BlockStateProperties = std::unordered_map<std::string, std::string,
            BlockStateHash, std::equal_to<>>;
        BlockStateProperties properties;
    };

    // What a block does when it is dug at, as far as breaking is concerned.
    struct BlockBreakInfo {
        float hardness = 0.0f;
        bool requires_correct_tool = false;
        // A block entity makes a block too heavy for a piston to move.
        bool has_block_entity = false;
        // The block kind behind the state, so a tool's tag rules can be answered.
        std::string block;
    };

    struct RegistryData {

        std::unordered_map<std::string, std::vector<std::uint8_t>> nbt_payloads;
        std::vector<std::string> datapack_registries;
        std::vector<std::uint8_t> tag_payload;
        std::vector<std::uint8_t> recipe_payload;
        std::vector<std::uint8_t> loot_payload;
        std::vector<std::uint8_t> advancement_payload;
        std::vector<std::uint8_t> command_tree_payload;

        using BlockStateIds = std::unordered_map<std::string, std::int32_t,
            BlockStateHash, std::equal_to<>>;
        BlockStateIds block_state_ids;
        using BlockStates = std::unordered_map<std::string,
            std::vector<BlockStateInfo>, BlockStateHash, std::equal_to<>>;
        BlockStates block_states;
        // Per state: light emission, light dampening and the collision answer.
        std::unordered_map<std::int32_t, BlockLightInfo> block_light;
        // Keyed by state id because a dig names the block it hits, not the block kind.
        std::unordered_map<std::int32_t, BlockBreakInfo> block_break_info;
        // Which tags each block answers to, and what each tool item is good at.
        std::unordered_map<std::string, std::unordered_set<std::string>> block_tags;
        std::unordered_map<std::int32_t, std::vector<world::ToolRule>> tool_rules;
        using BiomeIds = std::unordered_map<std::string, std::int32_t,
            BlockStateHash, std::equal_to<>>;
        BiomeIds biome_ids;
        using EntityTypeIds = std::unordered_map<std::string, std::int32_t,
            BlockStateHash, std::equal_to<>>;
        EntityTypeIds entity_type_ids;
        std::unordered_map<std::string, std::string>  entity_categories;
        using ItemIds = std::unordered_map<std::string, std::int32_t,
            BlockStateHash, std::equal_to<>>;
        ItemIds item_ids;
        using ComponentIds = std::unordered_map<std::string, std::int32_t,
            BlockStateHash, std::equal_to<>>;
        ComponentIds component_ids;
        // minecraft:villager_type and minecraft:villager_profession, read by the villager
        // metadata packet and the merchant window.
        ComponentIds villager_type_ids;
        ComponentIds villager_profession_ids;
        // minecraft:mob_effect, the ids the effect packet and /effect name effects by.
        ComponentIds mob_effect_ids;
        std::unordered_map<std::string, std::int32_t> enchantment_ids;
        // minecraft:command_argument_type, needed to describe arguments in the command tree.
        using CommandArgumentTypes = std::unordered_map<std::string, std::int32_t,
            BlockStateHash, std::equal_to<>>;
        CommandArgumentTypes command_argument_types;
        // minecraft:command_suggestion_type, the words the client asks the server to fill in.
        CommandArgumentTypes command_suggestion_types;
        // The tree the client is shown. Shared because every connection reads the same one
        // and a login sends it whole instead of rebuilding it per player.
        std::shared_ptr<const world::advancements::Tree> advancements;
        DimensionInfo overworld;

    };

}
