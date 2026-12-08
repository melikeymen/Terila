#include <gtest/gtest.h>

#include "item/enchanting.hpp"
#include "world/worldgen/java_random.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace item = terila::item;
namespace worldgen = terila::world::worldgen;

namespace {

    const item::data::EnchantmentSpec& spec_of(std::string_view id) {
        const auto* spec = item::find_enchantment(id);
        EXPECT_NE(spec, nullptr) << id;
        static const item::data::EnchantmentSpec fallback{};
        return spec != nullptr ? *spec : fallback;
    }

    std::vector<std::string> ids(const std::vector<item::RolledEnchantment>& rolled) {
        std::vector<std::string> out;
        for (const auto& entry : rolled) {
            out.emplace_back(entry.id);
        }
        return out;
    }

    bool contains(const std::vector<std::string>& values, std::string_view wanted) {
        for (const auto& value : values) {
            if (value == wanted) {
                return true;
            }
        }
        return false;
    }

} // namespace

// The table is generated from the game's own registry dump, so it has to hold every
// enchantment and keep the registry's order.
TEST(EnchantingTest, TablesCarryEveryEnchantmentInRegistryOrder) {
    EXPECT_EQ(sizeof(item::data::kEnchantments) / sizeof(item::data::kEnchantments[0]), 43u);
    EXPECT_EQ(item::data::kEnchantments[0].id, "minecraft:aqua_affinity");
    EXPECT_EQ(item::data::kEnchantments[3].id, "minecraft:blast_protection");
    EXPECT_EQ(item::data::kEnchantments[42].id, "minecraft:wind_burst");
}

TEST(EnchantingTest, FindsAnEnchantmentByNameAndNothingForATypo) {
    ASSERT_NE(item::find_enchantment("minecraft:sharpness"), nullptr);
    EXPECT_EQ(item::find_enchantment("minecraft:sharpness")->max_level, 5);
    EXPECT_EQ(item::find_enchantment("minecraft:sharpness")->weight, 10);
    EXPECT_EQ(item::find_enchantment("minecraft:mending")->max_level, 1);
    EXPECT_EQ(item::find_enchantment("minecraft:does_not_exist"), nullptr);
}

// The cost window is a formula over the level, and vanilla's numbers are what the table's
// three slots are compared against.
TEST(EnchantingTest, CostWindowsGrowWithTheLevel) {
    const auto& sharpness = spec_of("minecraft:sharpness");
    EXPECT_EQ(item::min_cost(sharpness, 1), 1);
    EXPECT_EQ(item::max_cost(sharpness, 1), 21);
    EXPECT_EQ(item::min_cost(sharpness, 5), 45);
    EXPECT_EQ(item::max_cost(sharpness, 5), 65);

    const auto& efficiency = spec_of("minecraft:efficiency");
    EXPECT_EQ(item::min_cost(efficiency, 1), 1);
    EXPECT_EQ(item::max_cost(efficiency, 5), 91);
}

// supported_items decides what the enchantment may go on; primary_items narrows it to the
// items the table offers it for.
TEST(EnchantingTest, SupportedAndPrimaryItemsComeFromTheTags) {
    const auto& sharpness = spec_of("minecraft:sharpness");
    EXPECT_TRUE(item::accepts(sharpness, "minecraft:diamond_sword"));
    EXPECT_TRUE(item::accepts(sharpness, "minecraft:wooden_axe"));
    EXPECT_FALSE(item::accepts(sharpness, "minecraft:diamond_pickaxe"));
    EXPECT_FALSE(item::accepts(sharpness, "minecraft:bow"));

    EXPECT_TRUE(item::is_primary(sharpness, "minecraft:diamond_sword"));
    EXPECT_FALSE(item::is_primary(sharpness, "minecraft:diamond_axe"));

    const auto& efficiency = spec_of("minecraft:efficiency");
    EXPECT_TRUE(item::accepts(efficiency, "minecraft:diamond_pickaxe"));
    EXPECT_FALSE(item::accepts(efficiency, "minecraft:diamond_sword"));
    EXPECT_TRUE(item::is_primary(efficiency, "minecraft:diamond_pickaxe"));
}

TEST(EnchantingTest, AnItemInTheWiderTagIsSupportedButNotRolled) {
    std::vector<item::RolledEnchantment> rolled;
    item::available(30, "minecraft:diamond_axe", rolled);
    EXPECT_FALSE(contains(ids(rolled), "minecraft:sharpness"));

    item::available(30, "minecraft:diamond_sword", rolled);
    EXPECT_TRUE(contains(ids(rolled), "minecraft:sharpness"));
}

TEST(EnchantingTest, ExclusiveSetsKeepProtectionApart) {
    EXPECT_FALSE(item::compatible("minecraft:protection", "minecraft:blast_protection"));
    EXPECT_FALSE(item::compatible("minecraft:blast_protection", "minecraft:fire_protection"));
    EXPECT_FALSE(item::compatible("minecraft:protection", "minecraft:projectile_protection"));
    EXPECT_TRUE(item::compatible("minecraft:protection", "minecraft:thorns"));
    EXPECT_TRUE(item::compatible("minecraft:protection", "minecraft:mending"));
}

TEST(EnchantingTest, AnEnchantmentRefusesToSitNextToItself) {
    EXPECT_FALSE(item::compatible("minecraft:sharpness", "minecraft:sharpness"));
}

TEST(EnchantingTest, CompatibilityReadsTheStack) {
    item::Components components;
    components.enchantments.push_back({ "minecraft:smite", 5 });
    EXPECT_FALSE(item::compatible_with(components, "minecraft:sharpness"));
    EXPECT_TRUE(item::compatible_with(components, "minecraft:knockback"));
    EXPECT_FALSE(item::compatible_with(components, "minecraft:smite"));
}

TEST(EnchantingTest, EnchantabilityComesFromTheItem) {
    EXPECT_EQ(item::enchantability("minecraft:diamond_sword"), 10);
    EXPECT_EQ(item::enchantability("minecraft:golden_sword"), 22);
    EXPECT_EQ(item::enchantability("minecraft:netherite_pickaxe"), 15);
    EXPECT_EQ(item::enchantability("minecraft:book"), 1);
    EXPECT_EQ(item::enchantability("minecraft:dirt"), 0);
    EXPECT_EQ(item::enchantability("minecraft:not_an_item"), 0);
}

TEST(EnchantingTest, CanEnchantChecksTheItemAndTheName) {
    EXPECT_TRUE(item::can_enchant("minecraft:diamond_sword", "minecraft:sharpness"));
    EXPECT_FALSE(item::can_enchant("minecraft:diamond_pickaxe", "minecraft:sharpness"));
    EXPECT_FALSE(item::can_enchant("minecraft:diamond_sword", "minecraft:nope"));
}

// Pinned against a replica of java.util.Random: the three slots are drawn from the same
// generator in the same order, so a drifting draw shows up here.
TEST(EnchantingTest, TableCostFollowsTheSlotAndTheShelves) {
    worldgen::LegacyRandom first(1234);
    EXPECT_EQ(item::table_cost(first, 0, 15, "minecraft:diamond_sword"), 5);
    worldgen::LegacyRandom second(1234);
    EXPECT_EQ(item::table_cost(second, 1, 15, "minecraft:diamond_sword"), 12);
    worldgen::LegacyRandom third(1234);
    EXPECT_EQ(item::table_cost(third, 2, 15, "minecraft:diamond_sword"), 30);

    worldgen::LegacyRandom bare(1234);
    EXPECT_EQ(item::table_cost(bare, 0, 0, "minecraft:diamond_sword"), 2);

    worldgen::LegacyRandom shelves(42);
    EXPECT_EQ(item::table_cost(shelves, 0, 15, "minecraft:diamond_sword"), 4);
    worldgen::LegacyRandom top(7);
    EXPECT_EQ(item::table_cost(top, 2, 15, "minecraft:diamond_sword"), 30);
}

TEST(EnchantingTest, TableCostIsZeroForAnItemNothingGoesOn) {
    worldgen::LegacyRandom random(1234);
    EXPECT_EQ(item::table_cost(random, 0, 15, "minecraft:dirt"), 0);
    EXPECT_EQ(item::table_cost(random, 2, 15, "minecraft:stone"), 0);
}

// More than fifteen bookshelves cannot lift the cost any further.
TEST(EnchantingTest, ShelvesStopsAtFifteen) {
    worldgen::LegacyRandom saturated(42);
    EXPECT_EQ(item::table_cost(saturated, 2, 40, "minecraft:diamond_sword"), 30);
}

TEST(EnchantingTest, AvailableOffersEveryEnchantmentABookCouldTake) {
    std::vector<item::RolledEnchantment> rolled;
    item::available(30, "minecraft:book", rolled);
    EXPECT_GT(rolled.size(), 30u);
    EXPECT_TRUE(contains(ids(rolled), "minecraft:protection"));
    EXPECT_TRUE(contains(ids(rolled), "minecraft:riptide"));

    for (const auto& entry : rolled) {
        const auto& spec = spec_of(entry.id);
        EXPECT_GE(entry.level, 1);
        EXPECT_LE(entry.level, spec.max_level);
        EXPECT_GE(30, item::min_cost(spec, entry.level));
        EXPECT_LE(30, item::max_cost(spec, entry.level));
    }
}

TEST(EnchantingTest, AvailableOnASwordHoldsOnlyItsOwnEnchantments) {
    std::vector<item::RolledEnchantment> rolled;
    item::available(30, "minecraft:diamond_sword", rolled);
    EXPECT_TRUE(contains(ids(rolled), "minecraft:sharpness"));
    EXPECT_TRUE(contains(ids(rolled), "minecraft:unbreaking"));
    EXPECT_FALSE(contains(ids(rolled), "minecraft:protection"));
    EXPECT_FALSE(contains(ids(rolled), "minecraft:efficiency"));
}

TEST(EnchantingTest, SelectIsReproducible) {
    worldgen::LegacyRandom first(42);
    std::vector<item::RolledEnchantment> once;
    item::select(first, "minecraft:diamond_sword", 30, once);

    worldgen::LegacyRandom second(42);
    std::vector<item::RolledEnchantment> twice;
    item::select(second, "minecraft:diamond_sword", 30, twice);

    ASSERT_EQ(once.size(), twice.size());
    for (std::size_t i = 0; i < once.size(); ++i) {
        EXPECT_EQ(once[i].id, twice[i].id);
        EXPECT_EQ(once[i].level, twice[i].level);
    }
}

TEST(EnchantingTest, SelectMatchesTheGamesOwnRoll) {
    worldgen::LegacyRandom sword(42);
    std::vector<item::RolledEnchantment> rolled;
    item::select(sword, "minecraft:diamond_sword", 30, rolled);
    ASSERT_EQ(rolled.size(), 2u);
    EXPECT_EQ(rolled[0].id, "minecraft:bane_of_arthropods");
    EXPECT_EQ(rolled[0].level, 4);
    EXPECT_EQ(rolled[1].id, "minecraft:knockback");
    EXPECT_EQ(rolled[1].level, 2);

    worldgen::LegacyRandom smite(7);
    item::select(smite, "minecraft:diamond_sword", 20, rolled);
    ASSERT_EQ(rolled.size(), 2u);
    EXPECT_EQ(rolled[0].id, "minecraft:smite");
    EXPECT_EQ(rolled[0].level, 3);
    EXPECT_EQ(rolled[1].id, "minecraft:unbreaking");

    worldgen::LegacyRandom book(1234);
    item::select(book, "minecraft:book", 30, rolled);
    ASSERT_EQ(rolled.size(), 1u);
    EXPECT_EQ(rolled[0].id, "minecraft:protection");
    EXPECT_EQ(rolled[0].level, 3);
}

TEST(EnchantingTest, SelectNeverRollsTwoEnchantmentsThatClash) {
    for (std::uint64_t seed = 1; seed <= 40; ++seed) {
        worldgen::LegacyRandom random(seed);
        std::vector<item::RolledEnchantment> rolled;
        item::select(random, "minecraft:diamond_sword", 40, rolled);
        for (std::size_t i = 0; i < rolled.size(); ++i) {
            for (std::size_t j = i + 1; j < rolled.size(); ++j) {
                EXPECT_TRUE(item::compatible(rolled[i].id, rolled[j].id))
                    << rolled[i].id << " with " << rolled[j].id;
            }
        }
    }
}

TEST(EnchantingTest, SelectReturnsNothingForAnItemWithoutAnEnchantmentValue) {
    worldgen::LegacyRandom random(11);
    std::vector<item::RolledEnchantment> rolled;
    item::select(random, "minecraft:dirt", 30, rolled);
    EXPECT_TRUE(rolled.empty());

    item::select(random, "minecraft:stone", 40, rolled);
    EXPECT_TRUE(rolled.empty());
}

TEST(EnchantingTest, ApplyingSetsReplacesAndRemoves) {
    item::Components components;
    EXPECT_TRUE(item::apply(components, "minecraft:sharpness", 3));
    ASSERT_EQ(components.enchantments.size(), 1u);
    EXPECT_EQ(components.enchantments[0].level, 3);
    EXPECT_TRUE(components.enchantments_present);

    EXPECT_TRUE(item::apply(components, "minecraft:sharpness", 5));
    ASSERT_EQ(components.enchantments.size(), 1u);
    EXPECT_EQ(components.enchantments[0].level, 5);

    EXPECT_TRUE(item::apply(components, "minecraft:unbreaking", 3));
    EXPECT_EQ(components.enchantments.size(), 2u);

    EXPECT_TRUE(item::apply(components, "minecraft:sharpness", 0));
    ASSERT_EQ(components.enchantments.size(), 1u);
    EXPECT_EQ(components.enchantments[0].id, "minecraft:unbreaking");
    EXPECT_TRUE(components.enchantments_present);
}

TEST(EnchantingTest, ApplyingAnUnknownNameLeavesTheStackAlone) {
    item::Components components;
    EXPECT_FALSE(item::apply(components, "minecraft:nope", 2));
    EXPECT_TRUE(components.enchantments.empty());
    EXPECT_FALSE(components.enchantments_present);
}
