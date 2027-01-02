#include "network/connection.hpp"

#include "entity/villager.hpp"
#include "entity/villager_data.hpp"
#include "protocol/menu.hpp"
#include "protocol/merchant.hpp"
#include "world/villages.hpp"

#include <algorithm>
#include <cctype>
#include <string>

namespace terila::network {

    namespace {

        // Menu registry id of minecraft:merchant from input/misc/menus.json.
        constexpr std::int32_t kMenuTypeMerchant = 19;

        // The merchant window's first three slots are the trade display the client fills
        // from the offers packet; the player's own inventory follows, like the furnace's.
        constexpr std::size_t kMerchantSlots = 39;

        // The villager's look is a biome question the world does not answer yet, so the
        // window is titled after the career instead of a name.
        std::string profession_title(std::string_view profession) {
            const auto colon = profession.find(':');
            std::string name = colon == std::string_view::npos
                ? std::string(profession) : std::string(profession.substr(colon + 1));
            if (!name.empty()) {
                name[0] = static_cast<char>(std::toupper(name[0]));
            }
            return name;
        }

    } // namespace

    // Room left for one item across the real inventory, counted the way add_to_inventory
    // fills it: matching stacks first, then empty slots.
    std::int32_t Connection::inventory_room(std::int32_t item_id,
        const terila::item::ComponentsPtr& components) const {
        std::int32_t room = 0;
        for (const auto& slot : inventory_) {
            if (slot.count <= 0) {
                room += kMaxStackSize;
            }
            else if (slot.item_id == item_id &&
                terila::item::same_components(slot.components, components)) {
                room += kMaxStackSize - slot.count;
            }
        }
        return room;
    }

    // The mirror the merchant window keeps of the player inventory is written back before
    // a trade reads it, so a click the client already sent is never traded away unseen.
    void Connection::commit_menu_player_to_inventory() {
        if (menu_kind_ != kMenuMerchant) {
            return;
        }
        const std::int32_t offset = menu_player_offset();
        for (std::int32_t i = 0; i < kInventorySlots; ++i) {
            const auto& entry = menu_slots_[static_cast<std::size_t>(offset + i)];
            inventory_[static_cast<std::size_t>(i)] =
                InvSlot{ entry.item_id, entry.count, entry.components };
        }
    }

    void Connection::refresh_menu_player_from_inventory() {
        if (menu_kind_ != kMenuMerchant) {
            return;
        }
        const std::int32_t offset = menu_player_offset();
        for (std::int32_t i = 0; i < kInventorySlots; ++i) {
            const auto& entry = inventory_[static_cast<std::size_t>(i)];
            menu_slots_[static_cast<std::size_t>(offset + i)] =
                MenuSlot{ entry.item_id, entry.count, entry.components };
        }
    }

    std::int32_t Connection::trade_village(const terila::entity::Mob& mob) const {
        auto& book = terila::world::VillageBook::shared();
        if (mob.villager.village_id >= 0 &&
            book.village_by_id(mob.villager.village_id)) {
            return mob.villager.village_id;
        }
        if (const auto closest = book.village_near(mob.x, mob.z, 160.0)) {
            return closest->id;
        }
        return -1;
    }

    int Connection::trade_reputation(std::int32_t village_id) const {
        if (village_id < 0) {
            return 0;
        }
        return terila::world::VillageBook::shared().reputation(village_id, username_);
    }

    void Connection::send_merchant_offers(terila::entity::Mob& mob) {
        const std::int64_t game_time = clock_ != nullptr ? clock_->game_time : 0;

        std::vector<terila::protocol::MerchantOfferWire> offers;
        offers.reserve(mob.villager.offers.size());
        const int reputation = trade_reputation(trade_village(mob));
        for (const auto& offer : mob.villager.offers) {
            const auto index = static_cast<std::size_t>(offer.trade);
            if (index >= std::size(terila::entity::data::kVillagerTrades)) {
                continue;
            }
            const auto& spec = terila::entity::data::kVillagerTrades[index];
            const auto cost = terila::entity::quote(offer, reputation);

            terila::protocol::MerchantOfferWire wire;
            wire.cost_a_count = cost.wants_count;
            if (const auto found = data_.item_ids.find(cost.wants);
                found != data_.item_ids.end()) {
                wire.cost_a_id = found->second;
            }
            if (!cost.extra.empty()) {
                wire.cost_b_count = cost.extra_count;
                if (const auto found = data_.item_ids.find(cost.extra);
                    found != data_.item_ids.end()) {
                    wire.cost_b_id = found->second;
                }
            }
            if (const auto found = data_.item_ids.find(cost.gives);
                found != data_.item_ids.end()) {
                wire.result_id = found->second;
                wire.result_count = cost.gives_count;
            }
            wire.out_of_stock = offer.uses >= spec.max_uses;
            wire.uses = offer.uses;
            wire.max_uses = spec.max_uses;
            wire.xp = spec.xp;
            wire.special_price_diff = offer.special_price;
            wire.price_multiplier = spec.price_multiplier;
            wire.demand = offer.demand;
            offers.push_back(wire);
        }

        std::vector<std::uint8_t> out;
        if (terila::protocol::write_merchant_offers(out, menu_id_, offers,
                mob.villager.level, mob.villager.xp,
                mob.villager.level < terila::entity::kMaxLevel,
                terila::entity::allowed_to_restock(mob.villager, game_time),
                &component_ids_)) {
            send(out);
        }
    }

    void Connection::open_merchant(terila::entity::Mob& mob) {
        if (!mob.is_villager || mob.dead || mob.villager.offers.empty()) {
            return;
        }

        const std::int64_t game_time = clock_ != nullptr ? clock_->game_time : 0;
        if (terila::entity::should_restock(mob.villager, game_time)) {
            terila::entity::restock(mob.villager, game_time);
        }

        if (menu_open_) {
            close_menu();
        }

        menu_kind_ = kMenuMerchant;
        menu_open_ = true;
        merchant_entity_id_ = mob.id;
        ++menu_id_;
        ++menu_state_id_;

        menu_slots_.assign(kMerchantSlots, MenuSlot{});
        refresh_menu_player_from_inventory();

        cursor_ = MenuSlot{};

        std::vector<std::uint8_t> out;
        if (terila::protocol::write_open_screen(out, menu_id_, kMenuTypeMerchant,
                profession_title(mob.villager.profession))) {
            send(out);
        }
        send_menu_content();
        send_merchant_offers(mob);
        LOG_DEBUG(Network, "{} opened the trade window of {}", username_, mob.type_name);
    }

    void Connection::handle_select_trade(const std::vector<std::uint8_t>& payload) {
        const auto index = terila::protocol::read_select_trade(payload.data(), payload.size());
        if (!index.has_value()) {
            LOG_WARN(Network, "invalid select_trade ({} bytes)", payload.size());
            return;
        }
        if (!menu_open_ || menu_kind_ != kMenuMerchant || merchant_entity_id_ == 0) {
            return;
        }

        auto* mob = mobs_.find_mutable(merchant_entity_id_);
        if (mob == nullptr || !mob->is_villager || mob->dead) {
            close_menu();
            return;
        }
        // Reach check on trade: 4.5 blocks squared, vanilla survival attack reach.
        const double dx = mob->x - player_x_;
        const double dz = mob->z - player_z_;
        if (dx * dx + dz * dz > 20.25) {
            LOG_DEBUG(Network, "{} trade out of reach on entity {}",
                username_, merchant_entity_id_);
            close_menu();
            return;
        }
        if (*index >= static_cast<std::int32_t>(mob->villager.offers.size())) {
            return;
        }

        // The window's copy of the inventory is what the player arranged; commit it before
        // the trade counts the costs.
        commit_menu_player_to_inventory();

        std::uint32_t rng = next_effect_random();
        terila::entity::TradeStock stock;
        stock.count = [this](std::string_view name) -> int {
            const auto found = data_.item_ids.find(name);
            if (found == data_.item_ids.end()) {
                return 0;
            }
            std::int32_t total = 0;
            for (const auto& slot : inventory_) {
                if (slot.item_id == found->second) {
                    total += slot.count;
                }
            }
            return total;
        };
        stock.take = [this](std::string_view name, int count) -> bool {
            const auto found = data_.item_ids.find(name);
            if (found == data_.item_ids.end()) {
                return false;
            }
            return clear_inventory(found->second, count) == count;
        };
        stock.give = [this](std::string_view name, int count) -> bool {
            const auto found = data_.item_ids.find(name);
            if (found == data_.item_ids.end()) {
                return false;
            }
            if (inventory_room(found->second, nullptr) < count) {
                return false;
            }
            return add_to_inventory(found->second, count, nullptr);
        };

        const std::int32_t village = trade_village(*mob);
        const int reputation = trade_reputation(village);
        const auto result = terila::entity::trade(mob->villager,
            static_cast<std::size_t>(*index), stock, reputation, rng);

        if (result == terila::entity::TradeResult::Done) {
            const auto& spec = terila::entity::data::kVillagerTrades[
                mob->villager.offers[static_cast<std::size_t>(*index)].trade];
            // The trade's xp is the villager's: reward() inside trade() already paid it.
            // Vanilla gives the player nothing for a sale, so none is granted here.
            // Trading is the gossip the village remembers: the harder the deal the more
            // standing it earns, and reputation() reads it back on the next quote.
            if (village >= 0) {
                terila::world::VillageBook::shared().add_reputation(
                    village, username_, spec.xp);
            }
            send_merchant_offers(*mob);
            send_villager_data(*mob);
            LOG_DEBUG(Network, "{} traded offer {} with {}", username_, *index, mob->type_name);
        }
        else {
            LOG_DEBUG(Network, "{} trade {} refused: {}", username_, *index,
                static_cast<int>(result));
        }

        // Whatever the trade moved in the real inventory has to reach both the client's
        // inventory bar and the window's mirror of it.
        for (std::int32_t i = 0; i < kInventorySlots; ++i) {
            send_inventory_slot(kFirstInventorySlot + i);
        }
        refresh_menu_player_from_inventory();
        send_menu_content();
    }

} // namespace terila::network
