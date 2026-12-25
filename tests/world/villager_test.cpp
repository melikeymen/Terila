#include <gtest/gtest.h>

#include "entity/mob.hpp"
#include "entity/villager.hpp"
#include "entity/villager_store.hpp"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace entity = terila::entity;
namespace data = terila::entity::data;

// The mob table is read from input/ now, so a checkout without it has no mobs to test.
#define SKIP_WITHOUT_MOB_DATA() \
    if (data::mobs().empty()) GTEST_SKIP() << "input/ is not next to the build tree"

namespace {

    // The trade API only asks an inventory for a count, a take and a give; a map is enough to
    // see what a sale did.
    struct Stock {
        std::map<std::string, int> items;
        bool full = false;

        entity::TradeStock view() {
            entity::TradeStock stock;
            stock.count = [this](std::string_view item) {
                const auto found = items.find(std::string(item));
                return found == items.end() ? 0 : found->second;
                };
            stock.take = [this](std::string_view item, int count) {
                auto found = items.find(std::string(item));
                if (found == items.end() || found->second < count) {
                    return false;
                }
                found->second -= count;
                if (found->second == 0) {
                    items.erase(found);
                }
                return true;
                };
            stock.give = [this](std::string_view item, int count) {
                if (full) {
                    return false;
                }
                items[std::string(item)] += count;
                return true;
                };
            return stock;
        }
    };

    // The first offer of a fresh armorer, whose costs are emeralds and whose result is a
    // piece of iron armour.
    entity::Offer first_offer(const entity::Villager& villager) {
        EXPECT_FALSE(villager.offers.empty());
        return villager.offers.front();
    }

    entity::Villager armorer() {
        std::uint32_t rng = 0x1234u;
        return entity::create("minecraft:armorer", rng);
    }

    // Flat ground at y=64, no water, and a manager that answers surface queries.
    void make_manager(entity::MobManager& mobs) {
        mobs.set_ground_resolver([](double, double) { return 64.0; });
        mobs.set_water_resolver([](double, double) { return false; });
    }

} // namespace

TEST(VillagerDataTest, CareersAndTradesComeFromTheGameData) {
    EXPECT_GE(std::size(data::kVillagerProfessions), 15u);
    EXPECT_GT(std::size(data::kVillagerTrades), 300u);
    EXPECT_GT(std::size(data::kVillagerTradeSets), 50u);

    // Every career that sells has a set for each of the five levels; the two that do not are
    // the unemployed and the nitwit.
    for (const auto& profession : data::kVillagerProfessions) {
        for (int level = 1; level <= 5; ++level) {
            const auto* set = data::find_trade_set(profession.id, level);
            if (!profession.sells) {
                EXPECT_EQ(set, nullptr) << profession.id;
                continue;
            }
            ASSERT_NE(set, nullptr) << profession.id << " level " << level;
            // The game rolls two offers per level; a level whose trades the generator had to
            // leave out still exists, as an empty set.
            EXPECT_LE(set->amount, 3) << profession.id << " level " << level;
            for (std::uint16_t i = 0; i < set->count; ++i) {
                EXPECT_LT(static_cast<std::size_t>(
                    data::kVillagerTradePool[set->begin + i]), std::size(data::kVillagerTrades));
            }
        }
    }
}

TEST(VillagerDataTest, TheVillagerIsAMobOfItsOwn) {
    SKIP_WITHOUT_MOB_DATA();

    const auto* villager = data::find_mob("minecraft:villager");
    ASSERT_NE(villager, nullptr);
    EXPECT_EQ(villager->category, data::MobCategory::Misc);
    EXPECT_FLOAT_EQ(villager->width, 0.6f);
    EXPECT_FLOAT_EQ(villager->height, 1.95f);
    // Its behaviour is a brain, not a goal selector, so the table has no goals for it.
    EXPECT_EQ(villager->goal_count, 0);
}

TEST(VillagerTest, ANoviceStartsWithTheFirstLevelsOffers) {
    const auto villager = armorer();
    EXPECT_EQ(villager.profession, "minecraft:armorer");
    EXPECT_EQ(villager.level, 1);
    EXPECT_EQ(villager.xp, 0);
    ASSERT_EQ(villager.offers.size(), 2u);

    for (const auto& offer : villager.offers) {
        ASSERT_LT(static_cast<std::size_t>(offer.trade), std::size(data::kVillagerTrades));
        EXPECT_EQ(offer.uses, 0);
        EXPECT_EQ(offer.demand, 0);
        const auto cost = entity::quote(offer, 0);
        EXPECT_EQ(cost.wants, "minecraft:emerald");
        EXPECT_GT(cost.wants_count, 0);
        EXPECT_GT(cost.gives_count, 0);
    }
}

TEST(VillagerTest, AnUnemployedVillagerHasNothingToSell) {
    std::uint32_t rng = 7u;
    const auto villager = entity::create("minecraft:none", rng);
    EXPECT_TRUE(villager.offers.empty());
    EXPECT_FALSE(villager.sells());
}

TEST(VillagerTest, ThePriceFollowsDemandAndReputation) {
    auto villager = armorer();
    auto& offer = villager.offers.front();
    const auto& trade = data::kVillagerTrades[offer.trade];
    const int base = trade.wants_count;

    EXPECT_EQ(entity::price(offer, 0), base);

    // Demand raises the first cost; reputation lowers it again, by the trade's own scale.
    offer.demand = 10;
    const int dearer = entity::price(offer, 0);
    EXPECT_GE(dearer, base);
    EXPECT_LE(entity::price(offer, 5), dearer);

    // A price never drops below one item.
    offer.special_price = -1000;
    EXPECT_EQ(entity::price(offer, 0), 1);
}

TEST(VillagerTest, ASaleTakesTheCostsAndHandsOverTheResult) {
    auto villager = armorer();
    const auto& offer = first_offer(villager);
    const auto cost = entity::quote(offer, 0);

    Stock stock;
    stock.items[std::string(cost.wants)] = cost.wants_count * 2;
    const auto result_before = stock.items[std::string(cost.gives)];
    auto view = stock.view();
    std::uint32_t rng = 99u;

    EXPECT_EQ(entity::trade(villager, 0, view, 0, rng), entity::TradeResult::Done);
    EXPECT_EQ(stock.items[std::string(cost.wants)], cost.wants_count);
    EXPECT_EQ(stock.items[std::string(cost.gives)], result_before + cost.gives_count);
    EXPECT_EQ(villager.offers[0].uses, 1);
    EXPECT_EQ(villager.xp, data::kVillagerTrades[offer.trade].xp);
}

TEST(VillagerTest, ASaleWithoutTheItemsChangesNothing) {
    auto villager = armorer();
    Stock stock;
    auto view = stock.view();
    std::uint32_t rng = 5u;

    EXPECT_EQ(entity::trade(villager, 0, view, 0, rng), entity::TradeResult::MissingItems);
    EXPECT_TRUE(stock.items.empty());
    EXPECT_EQ(villager.offers[0].uses, 0);
    EXPECT_EQ(villager.xp, 0);

    EXPECT_EQ(entity::trade(villager, 7, view, 0, rng), entity::TradeResult::UnknownOffer);
}

TEST(VillagerTest, AFullInventoryRefusesTheSaleBeforeItTakesAnything) {
    auto villager = armorer();
    const auto cost = entity::quote(villager.offers.front(), 0);

    Stock stock;
    stock.items[std::string(cost.wants)] = cost.wants_count;
    stock.full = true;
    auto view = stock.view();
    std::uint32_t rng = 3u;

    EXPECT_EQ(entity::trade(villager, 0, view, 0, rng), entity::TradeResult::NoRoom);
    EXPECT_EQ(stock.items[std::string(cost.wants)], cost.wants_count);
}

TEST(VillagerTest, AnOfferRunsOutAndComesBackAtTheRestock) {
    auto villager = armorer();
    auto& offer = villager.offers.front();
    const int max_uses = data::kVillagerTrades[offer.trade].max_uses;
    offer.uses = max_uses;

    Stock stock;
    stock.items["minecraft:emerald"] = 999;
    auto view = stock.view();
    std::uint32_t rng = 11u;
    EXPECT_EQ(entity::trade(villager, 0, view, 0, rng), entity::TradeResult::OutOfStock);

    // The first restock of a day is allowed as soon as anything is sold.
    EXPECT_TRUE(entity::should_restock(villager, 1000));
    entity::restock(villager, 1000);
    EXPECT_EQ(villager.offers[0].uses, 0);
    EXPECT_EQ(villager.restocks_today, 1);
    EXPECT_FALSE(entity::should_restock(villager, 2000));

    // The second waits out the gap; a whole day later the count starts over.
    villager.offers[0].uses = 1;
    EXPECT_TRUE(entity::should_restock(villager, 1000 + entity::kRestockGap + 1));
    entity::restock(villager, 1000 + entity::kRestockGap + 1);
    EXPECT_EQ(villager.restocks_today, 2);
    villager.offers[0].uses = 1;
    const std::int64_t second = 1000 + entity::kRestockGap + 1;
    EXPECT_TRUE(entity::should_restock(villager, second + entity::kNewDayTicks + 1));
    entity::restock(villager, second + entity::kNewDayTicks + 1);
    EXPECT_EQ(villager.restocks_today, 1);
}

TEST(VillagerTest, TradingLevelsTheVillagerUpAndAddsTheNextTrades) {
    auto villager = armorer();
    const std::size_t novice_offers = villager.offers.size();
    std::uint32_t rng = 21u;

    // A sale's own xp is small; one point short of the next level, the same sale finishes it.
    villager.xp = entity::kLevelXp[1] - 1;
    const entity::Offer sold = villager.offers.front();
    entity::reward(villager, sold, rng);
    EXPECT_EQ(villager.level, 2);
    EXPECT_GT(villager.offers.size(), novice_offers);

    // The next level's offers are the second level's set, and the career stops at master.
    villager.xp = 10000;
    entity::reward(villager, sold, rng);
    EXPECT_EQ(villager.level, entity::kMaxLevel);
    EXPECT_EQ(entity::level_for_xp(0), 1);
    EXPECT_EQ(entity::level_for_xp(10), 2);
    EXPECT_EQ(entity::level_for_xp(70), 3);
    EXPECT_EQ(entity::level_for_xp(250), 5);
    EXPECT_EQ(entity::xp_to_next_level(entity::kMaxLevel), 0);
}

TEST(VillagerTest, TheDayDecidesWhatAVillagerIsDoing) {
    using entity::VillagerActivity;
    EXPECT_EQ(entity::activity_at(0), VillagerActivity::Sleep);
    EXPECT_EQ(entity::activity_at(500), VillagerActivity::Idle);
    EXPECT_EQ(entity::activity_at(3000), VillagerActivity::Work);
    EXPECT_EQ(entity::activity_at(9500), VillagerActivity::Meet);
    EXPECT_EQ(entity::activity_at(11500), VillagerActivity::Rest);
    EXPECT_EQ(entity::activity_at(13000), VillagerActivity::Sleep);
    EXPECT_EQ(entity::activity_at(23000), VillagerActivity::Sleep);
    // The same tick of another day reads the same way.
    EXPECT_EQ(entity::activity_at(entity::kDayLength + 3000), VillagerActivity::Work);

    EXPECT_TRUE(entity::keeps_still(VillagerActivity::Rest));
    EXPECT_TRUE(entity::keeps_still(VillagerActivity::Sleep));
    EXPECT_FALSE(entity::keeps_still(VillagerActivity::Work));
}

TEST(VillagerTest, AVillagerWorksByDayAndStandsStillAtNight) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn_at("minecraft:villager", 8.0, 64.0, 8.0));
    const auto& villager = mobs.mobs().front();
    EXPECT_TRUE(villager.is_villager);
    EXPECT_TRUE(villager.villager.sells());

    // A working day: the villager strolls, so it is somewhere else after a few seconds.
    const std::vector<entity::PlayerPos> nobody;
    const double start_x = villager.x;
    const double start_z = villager.z;
    for (int tick = 0; tick < 200; ++tick) {
        mobs.tick(nobody, entity::Difficulty::Normal, false, 3000 + tick);
    }
    const auto& walked = mobs.mobs().front();
    EXPECT_NE(walked.x, start_x);
    EXPECT_NE(walked.z, start_z);

    // Midnight: the same villager keeps its ground.
    const double night_x = walked.x;
    const double night_z = walked.z;
    for (int tick = 0; tick < 200; ++tick) {
        mobs.tick(nobody, entity::Difficulty::Normal, true, 15000 + tick);
    }
    EXPECT_DOUBLE_EQ(mobs.mobs().front().x, night_x);
    EXPECT_DOUBLE_EQ(mobs.mobs().front().z, night_z);
}

TEST(VillagerTest, ASaveAndLoadRoundTripRestoresTheWholeCareer) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn_at("minecraft:villager", 10.0, 64.0, 10.0, false, true));
    auto& mob = mobs.mobs().back();
    mob.villager.profession = "minecraft:librarian";
    mob.villager.level = 3;
    mob.villager.xp = 42;
    mob.villager.village_id = 7;
    mob.villager.offers.front().uses = 2;
    mob.villager.offers.front().demand = 5;
    mob.villager.offers.front().special_price = -1;
    mob.villager.last_restock = 123456;
    mob.villager.restocks_today = 1;
    mob.villager.home_x = 11.0;
    mob.villager.home_y = 64.0;
    mob.villager.home_z = 12.0;
    mob.villager.has_home = true;
    mob.villager.work_x = 20.0;
    mob.villager.work_y = 64.0;
    mob.villager.work_z = 20.0;
    mob.villager.has_work = true;
    mob.villager.meet_x = 15.0;
    mob.villager.meet_y = 64.0;
    mob.villager.meet_z = 15.0;
    mob.villager.has_meet = true;

    const auto file = std::filesystem::temp_directory_path() /
        "terila_villager_store_test.nbt";
    std::error_code ignored;
    std::filesystem::remove(file, ignored);
    ASSERT_TRUE(entity::write_villagers(file, mobs));

    entity::MobManager restored;
    make_manager(restored);
    entity::restore_villagers(restored, entity::read_villagers(file));
    std::filesystem::remove(file, ignored);

    ASSERT_EQ(restored.mobs().size(), 1u);
    const auto& back = restored.mobs().front();
    EXPECT_TRUE(back.is_villager);
    EXPECT_TRUE(back.persistent);
    EXPECT_DOUBLE_EQ(back.x, 10.0);
    EXPECT_EQ(back.villager.profession, "minecraft:librarian");
    EXPECT_EQ(back.villager.level, 3);
    EXPECT_EQ(back.villager.xp, 42);
    EXPECT_EQ(back.villager.village_id, 7);
    ASSERT_FALSE(back.villager.offers.empty());
    EXPECT_EQ(back.villager.offers.front().uses, 2);
    EXPECT_EQ(back.villager.offers.front().demand, 5);
    EXPECT_EQ(back.villager.offers.front().special_price, -1);
    EXPECT_EQ(back.villager.last_restock, 123456);
    EXPECT_EQ(back.villager.restocks_today, 1);
    ASSERT_TRUE(back.villager.has_home);
    EXPECT_DOUBLE_EQ(back.villager.home_x, 11.0);
    ASSERT_TRUE(back.villager.has_work);
    EXPECT_DOUBLE_EQ(back.villager.work_z, 20.0);
    ASSERT_TRUE(back.villager.has_meet);
    EXPECT_DOUBLE_EQ(back.villager.meet_x, 15.0);
}

TEST(VillagerTest, AScheduleWalksTheVillagerBetweenItsAnchors) {
    SKIP_WITHOUT_MOB_DATA();

    entity::MobManager mobs;
    make_manager(mobs);
    ASSERT_TRUE(mobs.spawn_at("minecraft:villager", 10.0, 64.0, 10.0));
    auto& mob = mobs.mobs().back();
    mob.villager.work_x = 18.0;
    mob.villager.work_y = 64.0;
    mob.villager.work_z = 10.0;
    mob.villager.has_work = true;
    mob.villager.home_x = 2.0;
    mob.villager.home_y = 64.0;
    mob.villager.home_z = 10.0;
    mob.villager.has_home = true;

    const std::vector<entity::PlayerPos> nobody;
    const auto distance_to = [](const entity::Mob& m, double x, double z) {
        const double dx = m.x - x;
        const double dz = m.z - z;
        return dx * dx + dz * dz;
    };

    // Morning work: the villager walks to the workstation, not a random stroll.
    for (int tick = 0; tick < 400; ++tick) {
        mobs.tick(nobody, entity::Difficulty::Normal, false, 3000 + tick);
    }
    EXPECT_LT(distance_to(mobs.mobs().front(), 18.0, 10.0),
        distance_to(mobs.mobs().front(), 10.0, 10.0));

    // Night: it turns for home instead — home sits west of the workstation.
    const double night_start_home = distance_to(mobs.mobs().front(), 2.0, 10.0);
    for (int tick = 0; tick < 400; ++tick) {
        mobs.tick(nobody, entity::Difficulty::Normal, true, 15000 + tick);
    }
    const auto& night = mobs.mobs().front();
    EXPECT_LT(distance_to(night, 2.0, 10.0), night_start_home);
}
