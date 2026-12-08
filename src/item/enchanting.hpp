#pragma once

#include "item/components.hpp"
#include "item/enchantment_data.hpp"
#include "world/worldgen/java_random.hpp"

#include <cstdint>
#include <string_view>
#include <vector>

namespace terila::item {

    // One offer the enchanting table would put on an item: the enchantment and the level
    // the roll landed on.
    struct RolledEnchantment {
        std::string_view id;
        std::int32_t level = 1;
        std::int32_t weight = 1;
    };

    // The row the tables carry for an enchantment, or null when the name is not one.
    const data::EnchantmentSpec* find_enchantment(std::string_view id);

    // How many enchantment points an item is worth. Zero means the item cannot be enchanted
    // at all, which is also how the game reads a missing enchantable component.
    int enchantability(std::string_view item);

    // Whether the enchantment may go on that item, and whether the item is one of the
    // enchantment's first choices rather than a secondary one.
    bool accepts(const data::EnchantmentSpec& spec, std::string_view item);
    bool is_primary(const data::EnchantmentSpec& spec, std::string_view item);

    // The cost window a level sits in. A level past the enchantment's cap keeps climbing,
    // because the window is a formula and not a clamp.
    std::int32_t min_cost(const data::EnchantmentSpec& spec, std::int32_t level);
    std::int32_t max_cost(const data::EnchantmentSpec& spec, std::int32_t level);

    // Two enchantments cannot share an item when either one names the other in its
    // exclusive set; an enchantment also refuses to sit next to itself.
    bool compatible(std::string_view first, std::string_view second);
    bool compatible_with(const Components& components, std::string_view id);

    // The whole check /enchant makes: the item is supported by the enchantment.
    bool can_enchant(std::string_view item, std::string_view id);

    // What the game writes into the three bookshelf-powered slots: zero when the item holds
    // no enchantment points, so the table greys the slot out.
    std::int32_t table_cost(world::worldgen::LegacyRandom& random, int slot, int shelves,
        std::string_view item);

    // Every enchantment-and-level pair whose cost window covers the value, in registry
    // order. A book takes anything; any other item only its primary enchantments.
    void available(std::int32_t cost, std::string_view item,
        std::vector<RolledEnchantment>& out);

    // The game's own roll: the item's enchantment value nudges the cost, a weighted pick
    // lands the first enchantment, and each further one is rolled against a halved cost
    // once the pool has dropped everything that clashes with what is already chosen.
    void select(world::worldgen::LegacyRandom& random, std::string_view item,
        std::int32_t cost, std::vector<RolledEnchantment>& out);

    // Sets one enchantment on a stack, or takes it off when the level is zero. False when
    // the name is not an enchantment, which leaves the components untouched.
    bool apply(Components& components, std::string_view id, std::int32_t level);

} // namespace terila::item
