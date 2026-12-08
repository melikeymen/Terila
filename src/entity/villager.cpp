#include "entity/villager.hpp"

#include <algorithm>
#include <cmath>

namespace terila::entity {

    namespace {

        // The villager's own draw: the top bits of the next value, so a roll is independent
        // of how many draws came before it.
        std::uint32_t next_random(std::uint32_t& rng) {
            rng = rng * 1664525u + 1013904223u;
            return rng >> 8;
        }

        // A cost is clamped to the stack it is paid in; every cost in the trade data is an
        // item that stacks to sixty-four, and vanilla clamps to the item's own maximum.
        constexpr int kMaxCostCount = 64;

        const data::VillagerTradeSpec& lookup(const Offer& offer) {
            const auto index = static_cast<std::size_t>(offer.trade);
            if (index >= std::size(data::kVillagerTrades)) {
                return data::kVillagerTrades[0];
            }
            return data::kVillagerTrades[index];
        }

        int demand_added(const data::VillagerTradeSpec& trade, const Offer& offer) noexcept {
            if (offer.demand <= 0) {
                return 0;
            }
            const float added = static_cast<float>(trade.wants_count * offer.demand) *
                trade.price_multiplier;
            return static_cast<int>(std::floor(added));
        }

        int reputation_taken(const data::VillagerTradeSpec& trade, int reputation) noexcept {
            if (reputation <= 0) {
                return 0;
            }
            return static_cast<int>(std::floor(
                static_cast<float>(reputation) * trade.price_multiplier));
        }

        // One level's offers: the trade set names how many of its rows an offer picks from,
        // and the picks are distinct, so a novice never offers the same trade twice.
        void offer_level(Villager& villager, int level, std::uint32_t& rng) {
            const auto* set = data::find_trade_set(villager.profession, level);
            if (set == nullptr || set->count == 0) {
                return;
            }
            std::vector<std::uint16_t> pool;
            pool.reserve(set->count);
            for (std::uint16_t i = 0; i < set->count; ++i) {
                pool.push_back(static_cast<std::uint16_t>(
                    data::kVillagerTradePool[set->begin + i]));
            }

            const int picks = std::min<int>(set->amount, static_cast<int>(pool.size()));
            for (int taken = 0; taken < picks; ++taken) {
                const auto index = static_cast<std::size_t>(next_random(rng) % pool.size());
                Offer offer;
                offer.trade = pool[index];
                villager.offers.push_back(offer);
                pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(index));
            }
        }

        // MerchantOffer#getModifiedCostCount, with the reputation part folded in.
        int modified_cost(const data::VillagerTradeSpec& trade, const Offer& offer,
            int reputation) noexcept {
            const int base = trade.wants_count;
            const int special = offer.special_price - reputation_taken(trade, reputation);
            return std::clamp(base + demand_added(trade, offer) + special, 1, kMaxCostCount);
        }

    } // namespace

    VillagerActivity activity_at(std::int64_t time_of_day) noexcept {
        if (time_of_day < 0) {
            return VillagerActivity::Idle;
        }
        const std::int64_t tick = time_of_day % kDayLength;
        if (tick < kSleepEnd) {
            return VillagerActivity::Sleep;
        }
        if (tick < kWorkStart) {
            return VillagerActivity::Idle;
        }
        if (tick < kMeetStart) {
            return VillagerActivity::Work;
        }
        if (tick < kRestStart) {
            return VillagerActivity::Meet;
        }
        if (tick < kSleepStart) {
            return VillagerActivity::Rest;
        }
        return VillagerActivity::Sleep;
    }

    bool keeps_still(VillagerActivity activity) noexcept {
        return activity == VillagerActivity::Rest || activity == VillagerActivity::Sleep;
    }

    bool known_profession(std::string_view profession) noexcept {
        for (const auto& entry : data::kVillagerProfessions) {
            if (entry.id == profession) {
                return true;
            }
        }
        return false;
    }

    std::string_view random_profession(std::uint32_t& rng) {
        std::size_t sells = 0;
        for (const auto& entry : data::kVillagerProfessions) {
            if (entry.sells) {
                ++sells;
            }
        }
        if (sells == 0) {
            return "minecraft:none";
        }

        std::size_t pick = static_cast<std::size_t>(next_random(rng)) % sells;
        for (const auto& entry : data::kVillagerProfessions) {
            if (!entry.sells) {
                continue;
            }
            if (pick == 0) {
                return entry.id;
            }
            --pick;
        }
        return "minecraft:none";
    }

    int xp_to_next_level(int level) noexcept {
        if (level < kMinLevel || level >= kMaxLevel) {
            return 0;
        }
        return kLevelXp[level];
    }

    int level_for_xp(int xp) noexcept {
        int level = kMinLevel;
        while (level < kMaxLevel && xp >= kLevelXp[level]) {
            ++level;
        }
        return level;
    }

    Villager create(std::string_view profession, std::uint32_t& rng) {
        Villager villager;
        if (known_profession(profession)) {
            villager.profession = std::string(profession);
        }
        offer_level(villager, kMinLevel, rng);
        return villager;
    }

    int price(const Offer& offer, int reputation) noexcept {
        return modified_cost(lookup(offer), offer, reputation);
    }

    Price quote(const Offer& offer, int reputation) noexcept {
        const auto& trade = lookup(offer);
        Price price_out;
        price_out.wants = trade.wants;
        price_out.wants_count = modified_cost(trade, offer, reputation);
        price_out.extra = trade.extra;
        price_out.extra_count = trade.extra_count;
        price_out.gives = trade.gives;
        price_out.gives_count = trade.gives_count;
        return price_out;
    }

    bool needs_restock(const Villager& villager) noexcept {
        return std::any_of(villager.offers.begin(), villager.offers.end(),
            [](const Offer& offer) { return offer.uses > 0; });
    }

    bool allowed_to_restock(const Villager& villager, std::int64_t game_time) noexcept {
        if (villager.restocks_today <= 0) {
            return true;
        }
        return villager.restocks_today < kMaxRestocksPerDay &&
            game_time > villager.last_restock + kRestockGap;
    }

    bool should_restock(const Villager& villager, std::int64_t game_time) noexcept {
        if (!needs_restock(villager)) {
            return false;
        }
        // A day since the last restock is enough on its own; the second restock of a day has
        // to wait out the gap.
        if (game_time > villager.last_restock + kNewDayTicks) {
            return true;
        }
        return allowed_to_restock(villager, game_time);
    }

    void restock(Villager& villager, std::int64_t game_time) {
        if (game_time > villager.last_restock + kNewDayTicks) {
            villager.restocks_today = 0;
        }

        for (auto& offer : villager.offers) {
            const auto& trade = lookup(offer);
            // MerchantOffer#updateDemand: unsold offers get cheaper, sold-out ones dearer.
            offer.demand += offer.uses - (trade.max_uses - offer.uses);
            offer.uses = 0;
        }

        villager.last_restock = game_time;
        ++villager.restocks_today;
    }

    TradeResult trade(Villager& villager, std::size_t offer_index, const TradeStock& stock,
        int reputation, std::uint32_t& rng) {
        if (offer_index >= villager.offers.size()) {
            return TradeResult::UnknownOffer;
        }
        auto& offer = villager.offers[offer_index];
        const auto& trade_spec = lookup(offer);
        if (offer.uses >= trade_spec.max_uses) {
            return TradeResult::OutOfStock;
        }

        const Price cost = quote(offer, reputation);
        if (!stock.count || stock.count(cost.wants) < cost.wants_count) {
            return TradeResult::MissingItems;
        }
        if (!cost.extra.empty() &&
            (!stock.count || stock.count(cost.extra) < cost.extra_count)) {
            return TradeResult::MissingItems;
        }
        if (!stock.give || !stock.take) {
            return TradeResult::MissingItems;
        }
        // The result is handed over first: a full inventory must not cost the player the
        // items the trade took.
        if (!stock.give(cost.gives, cost.gives_count)) {
            return TradeResult::NoRoom;
        }
        if (!stock.take(cost.wants, cost.wants_count)) {
            return TradeResult::MissingItems;
        }
        if (!cost.extra.empty() && !stock.take(cost.extra, cost.extra_count)) {
            return TradeResult::MissingItems;
        }

        ++offer.uses;
        reward(villager, offer, rng);
        return TradeResult::Done;
    }

    int reward(Villager& villager, const Offer& offer, std::uint32_t& rng) {
        const auto& trade_spec = lookup(offer);
        villager.xp += trade_spec.xp;
        while (villager.level < kMaxLevel && villager.xp >= kLevelXp[villager.level]) {
            ++villager.level;
            offer_level(villager, villager.level, rng);
        }
        return villager.level;
    }

} // namespace terila::entity
