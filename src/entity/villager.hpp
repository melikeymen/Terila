#pragma once

// Villagers: the people a village is built around. A villager has a career, a career level it
// climbs by trading, and the offers that career level rolls from the game's own trade data. A
// price is not fixed: it follows how much of an offer has been sold and the reputation the
// village holds of the player, and a villager restocks at most twice a day. The day itself
// decides what a villager is doing, which is what keeps it working in the morning and asleep
// at midnight.

#include "entity/villager_data.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace terila::entity {

    inline constexpr std::int64_t kDayLength = 24000;

    // The default villager schedule, in ticks from sunrise: the morning and afternoon are
    // for work, noon is the meeting at the bell, the evening is spent at home and the night
    // is for sleep.
    inline constexpr std::int64_t kWorkStart = 2000;
    inline constexpr std::int64_t kMeetStart = 9000;
    inline constexpr std::int64_t kRestStart = 11000;
    inline constexpr std::int64_t kSleepStart = 12000;
    inline constexpr std::int64_t kSleepEnd = 10;

    enum class VillagerActivity : std::uint8_t { Work, Meet, Rest, Sleep, Idle };

    VillagerActivity activity_at(std::int64_t time_of_day) noexcept;

    // A villager that is resting or asleep stays where it is instead of wandering off.
    bool keeps_still(VillagerActivity activity) noexcept;

    // The career ladder: five levels, and the xp that buys the next one.
    inline constexpr int kMinLevel = 1;
    inline constexpr int kMaxLevel = 5;
    inline constexpr int kLevelXp[] = { 0, 10, 70, 150, 250 };

    // A restock at most twice a day, the second one 2400 ticks after the first.
    inline constexpr std::int64_t kRestockGap = 2400;
    inline constexpr int kMaxRestocksPerDay = 2;
    // A full day since the last restock rolls the day over.
    inline constexpr std::int64_t kNewDayTicks = 12000;

    struct Offer {
        std::uint16_t trade = 0;   // a row of data::kVillagerTrades
        int uses = 0;
        int demand = 0;
        int special_price = 0;
    };

    struct Villager {
        std::string profession = "minecraft:none";
        int level = kMinLevel;
        int xp = 0;
        std::vector<Offer> offers;
        std::int64_t last_restock = 0;
        int restocks_today = 0;
        // The village record this villager belongs to (VillageBook id), or -1 for a
        // villager that was never part of one — a summon, or a spawn before villages
        // existed.
        std::int32_t village_id = -1;

        // The schedule's anchors, assigned from the village's points of interest: the bed
        // it sleeps in, the workstation it works at and the bell it meets at. Each is
        // only meaningful while its flag is set.
        double home_x = 0.0;
        double home_y = 0.0;
        double home_z = 0.0;
        bool has_home = false;
        double work_x = 0.0;
        double work_y = 0.0;
        double work_z = 0.0;
        bool has_work = false;
        double meet_x = 0.0;
        double meet_y = 0.0;
        double meet_z = 0.0;
        bool has_meet = false;

        bool sells() const noexcept { return !offers.empty(); }
    };

    // A career that has trades to offer; what a villager that appears in the world takes.
    std::string_view random_profession(std::uint32_t& rng);
    bool known_profession(std::string_view profession) noexcept;

    // The level the xp has earned, and the xp the next level still needs.
    int level_for_xp(int xp) noexcept;
    int xp_to_next_level(int level) noexcept;

    Villager create(std::string_view profession, std::uint32_t& rng);

    // What one sale costs and pays, with the price already adjusted for reputation. The
    // counts are the final ones, not the table's base costs.
    struct Price {
        std::string_view wants;
        int wants_count = 0;
        std::string_view extra;
        int extra_count = 0;
        std::string_view gives;
        int gives_count = 0;
    };

    // The first cost of a sale: the base count, plus what demand added, minus what the
    // player's reputation took off. Vanilla clamps it to one item at least and to the
    // stack's own size.
    int price(const Offer& offer, int reputation) noexcept;
    Price quote(const Offer& offer, int reputation) noexcept;

    bool needs_restock(const Villager& villager) noexcept;
    bool allowed_to_restock(const Villager& villager, std::int64_t game_time) noexcept;
    bool should_restock(const Villager& villager, std::int64_t game_time) noexcept;
    // Sends every sale back and rolls the offers' demand forward. A restock that fell on a
    // new day starts the day's own count over.
    void restock(Villager& villager, std::int64_t game_time);

    // What a player's inventory can do for a trade. The server backs these with the real
    // inventory; a test backs them with a small map.
    struct TradeStock {
        std::function<int(std::string_view)> count;
        std::function<bool(std::string_view, int)> take;
        std::function<bool(std::string_view, int)> give;
    };

    enum class TradeResult : std::uint8_t { Done, OutOfStock, MissingItems, NoRoom, UnknownOffer };

    // One sale: the costs leave the stock, the result arrives, and the villager remembers the
    // sale. A sale that empties the offer leaves it out of stock until the next restock.
    TradeResult trade(Villager& villager, std::size_t offer_index, const TradeStock& stock,
        int reputation, std::uint32_t& rng);

    // The xp the trade paid and the level it may have bought. A level up adds the new
    // level's own offers, which is what makes a master a better merchant than a novice.
    int reward(Villager& villager, const Offer& offer, std::uint32_t& rng);

} // namespace terila::entity
