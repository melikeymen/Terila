#include "item/enchanting.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace terila::item {

    namespace {

        constexpr std::string_view kBook = "minecraft:book";
        constexpr int kMaxShelves = 15;

        // The item lists are sorted, so membership is a binary search; each list holds at
        // most a few dozen names.
        bool listed(std::uint16_t begin, std::uint16_t count, std::string_view item) {
            const std::string_view* first = data::kEnchantmentItems + begin;
            return std::binary_search(first, first + count, item);
        }

        bool in_list(std::uint16_t begin, std::uint16_t count, std::string_view item) {
            return count != 0 && listed(begin, count, item);
        }

        // Weighted pick over the pool, the way the game draws one: walk the weights until the
        // draw falls inside the running total.
        const RolledEnchantment* pick(world::worldgen::LegacyRandom& random,
            const std::vector<RolledEnchantment>& pool) {
            int total = 0;
            for (const auto& entry : pool) {
                total += entry.weight;
            }
            if (total <= 0) {
                return nullptr;
            }
            int draw = random.next_int(total);
            for (const auto& entry : pool) {
                draw -= entry.weight;
                if (draw < 0) {
                    return &entry;
                }
            }
            return &pool.back();
        }

    } // namespace

    const data::EnchantmentSpec* find_enchantment(std::string_view id) {
        for (const auto& spec : data::kEnchantments) {
            if (spec.id == id) {
                return &spec;
            }
        }
        return nullptr;
    }

    int enchantability(std::string_view item) {
        const auto* first = data::kItemEnchantability;
        const auto* last =
            first + sizeof(data::kItemEnchantability) / sizeof(data::kItemEnchantability[0]);
        const auto found = std::lower_bound(first, last, item,
            [](const data::ItemEnchantability& entry, std::string_view wanted) {
                return entry.item < wanted;
            });
        if (found == last || found->item != item) {
            return 0;
        }
        return found->value;
    }

    bool accepts(const data::EnchantmentSpec& spec, std::string_view item) {
        return in_list(spec.supported_begin, spec.supported_count, item);
    }

    bool is_primary(const data::EnchantmentSpec& spec, std::string_view item) {
        // An enchantment without a primary list takes every item it supports as a first
        // choice, which is how the game reads a missing primary_items.
        if (spec.primary_count == 0) {
            return accepts(spec, item);
        }
        return in_list(spec.primary_begin, spec.primary_count, item);
    }

    std::int32_t min_cost(const data::EnchantmentSpec& spec, std::int32_t level) {
        const std::int32_t above = std::max<std::int32_t>(level - 1, 0);
        return spec.min_cost_base + spec.min_cost_per_level * above;
    }

    std::int32_t max_cost(const data::EnchantmentSpec& spec, std::int32_t level) {
        const std::int32_t above = std::max<std::int32_t>(level - 1, 0);
        return spec.max_cost_base + spec.max_cost_per_level * above;
    }

    bool compatible(std::string_view first, std::string_view second) {
        if (first == second) {
            return false;
        }
        const data::EnchantmentSpec* a = find_enchantment(first);
        const data::EnchantmentSpec* b = find_enchantment(second);
        if (a == nullptr || b == nullptr) {
            return true;
        }
        const auto names = [](const data::EnchantmentSpec& spec, std::string_view other) {
            for (std::uint8_t i = 0; i < spec.exclusive_count; ++i) {
                const auto index = data::kEnchantmentExclusive[spec.exclusive_begin + i];
                if (data::kEnchantments[index].id == other) {
                    return true;
                }
            }
            return false;
        };
        return !names(*a, second) && !names(*b, first);
    }

    bool compatible_with(const Components& components, std::string_view id) {
        for (const auto& existing : components.enchantments) {
            if (existing.level > 0 && !compatible(existing.id, id)) {
                return false;
            }
        }
        return true;
    }

    bool can_enchant(std::string_view item, std::string_view id) {
        const data::EnchantmentSpec* spec = find_enchantment(id);
        return spec != nullptr && accepts(*spec, item);
    }

    std::int32_t table_cost(world::worldgen::LegacyRandom& random, int slot, int shelves,
        std::string_view item) {
        if (enchantability(item) <= 0) {
            return 0;
        }
        const int bookcases = std::clamp(shelves, 0, kMaxShelves);
        const int selected = random.next_int(8) + 1 + (bookcases >> 1) +
            random.next_int(bookcases + 1);
        if (slot <= 0) {
            return std::max(selected / 3, 1);
        }
        if (slot == 1) {
            return selected * 2 / 3 + 1;
        }
        return std::max(selected, bookcases * 2);
    }

    void available(std::int32_t cost, std::string_view item,
        std::vector<RolledEnchantment>& out) {
        out.clear();
        const bool book = item == kBook;
        for (const auto& spec : data::kEnchantments) {
            if (!book && !is_primary(spec, item)) {
                continue;
            }
            for (std::int32_t level = spec.max_level; level >= 1; --level) {
                if (cost >= min_cost(spec, level) && cost <= max_cost(spec, level)) {
                    out.push_back(RolledEnchantment{ spec.id, level, spec.weight });
                    break;
                }
            }
        }
    }

    void select(world::worldgen::LegacyRandom& random, std::string_view item,
        std::int32_t cost, std::vector<RolledEnchantment>& out) {
        out.clear();
        const int value = enchantability(item);
        if (value <= 0) {
            return;
        }

        const int quarter = value / 4 + 1;
        std::int32_t rolled = cost + 1 + random.next_int(quarter) + random.next_int(quarter);
        const float span = (random.next_float() + random.next_float() - 1.0f) * 0.15f;
        const float scaled = static_cast<float>(rolled) + static_cast<float>(rolled) * span;
        rolled = std::clamp<std::int32_t>(static_cast<std::int32_t>(std::lround(scaled)), 1,
            std::numeric_limits<std::int32_t>::max());

        std::vector<RolledEnchantment> pool;
        available(rolled, item, pool);
        if (pool.empty()) {
            return;
        }

        if (const RolledEnchantment* first = pick(random, pool); first != nullptr) {
            out.push_back(*first);
        }

        while (random.next_int(50) <= rolled) {
            if (!out.empty()) {
                const std::string_view last = out.back().id;
                pool.erase(std::remove_if(pool.begin(), pool.end(),
                    [last](const RolledEnchantment& entry) {
                        return !compatible(entry.id, last);
                    }), pool.end());
            }
            if (pool.empty()) {
                break;
            }
            if (const RolledEnchantment* next = pick(random, pool); next != nullptr) {
                out.push_back(*next);
            }
            rolled /= 2;
        }
    }

    bool apply(Components& components, std::string_view id, std::int32_t level) {
        if (find_enchantment(id) == nullptr) {
            return false;
        }
        const std::int32_t capped = std::min<std::int32_t>(level, 255);

        for (auto it = components.enchantments.begin(); it != components.enchantments.end();
            ++it) {
            if (it->id != id) {
                continue;
            }
            if (capped <= 0) {
                components.enchantments.erase(it);
            }
            else {
                it->level = capped;
            }
            components.enchantments_present = true;
            return true;
        }
        if (capped > 0) {
            components.enchantments.push_back(Enchantment{ std::string(id), capped });
        }
        components.enchantments_present = true;
        return true;
    }

} // namespace terila::item
