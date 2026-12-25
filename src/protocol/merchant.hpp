#pragma once

#include "entity/villager.hpp"
#include "log/logger.hpp"
#include "protocol/item.hpp"
#include "protocol/packet.hpp"
#include "protocol/packet_ids.hpp"
#include "protocol/primitives.hpp"
#include "protocol/varint.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace terila::protocol {

    // The wire shape of one MerchantOffer: the first cost, the result, an optional second
    // cost, then the bookkeeping the client renders (uses, xp, demand, price). Counts are
    // already final — price() applied demand and reputation before this point.
    struct MerchantOfferWire {
        std::int32_t cost_a_id = 0;
        std::int32_t cost_a_count = 0;
        std::int32_t cost_b_id = 0;      // 0 when the offer has a single cost
        std::int32_t cost_b_count = 0;
        std::int32_t result_id = 0;
        std::int32_t result_count = 0;
        bool out_of_stock = false;
        std::int32_t uses = 0;
        std::int32_t max_uses = 0;
        std::int32_t xp = 0;
        std::int32_t special_price_diff = 0;
        float price_multiplier = 0.0f;
        std::int32_t demand = 0;
    };

    // ItemCost: the item holder, the count and a component predicate list. Villager trades
    // carry no predicate, so the list is always empty (a single zero varint).
    inline void write_item_cost(std::vector<std::uint8_t>& output, std::int32_t item_id,
        std::int32_t count) {
        write_varint(output, item_id);
        write_varint(output, count);
        write_varint(output, 0);
    }

    inline void write_merchant_offer(std::vector<std::uint8_t>& output,
        const MerchantOfferWire& offer,
        const terila::item::ComponentIds* component_ids = nullptr) {
        write_item_cost(output, offer.cost_a_id, offer.cost_a_count);
        write_item_stack(output, offer.result_id, offer.result_count, nullptr, component_ids);
        if (offer.cost_b_id > 0) {
            output.push_back(1);
            write_item_cost(output, offer.cost_b_id, offer.cost_b_count);
        }
        else {
            output.push_back(0);
        }
        output.push_back(offer.out_of_stock ? 1 : 0);
        write_int32(output, offer.uses);
        write_int32(output, offer.max_uses);
        write_int32(output, offer.xp);
        write_int32(output, offer.special_price_diff);
        write_float(output, offer.price_multiplier);
        write_int32(output, offer.demand);
    }

    // ClientboundMerchantOffersPacket: the window's container id, the offers, then the
    // villager's own level, xp and whether its trades can restock.
    inline bool write_merchant_offers(std::vector<std::uint8_t>& output,
        std::int32_t container_id, const std::vector<MerchantOfferWire>& offers,
        std::int32_t villager_level, std::int32_t villager_xp, bool show_progress,
        bool can_restock,
        const terila::item::ComponentIds* component_ids = nullptr) {
        std::vector<std::uint8_t> payload;
        write_varint(payload, container_id);
        write_varint(payload, static_cast<std::int32_t>(offers.size()));
        for (const auto& offer : offers) {
            write_merchant_offer(payload, offer, component_ids);
        }
        write_varint(payload, villager_level);
        write_varint(payload, villager_xp);
        payload.push_back(show_progress ? 1 : 0);
        payload.push_back(can_restock ? 1 : 0);

        if (!write_packet(output, packet_ids().play_merchant_offers, payload)) {
            LOG_WARN(Protocol, "write_merchant_offers: failed (container={})", container_id);
            return false;
        }
        return true;
    }

    // ServerboundSelectTradePacket is a single varint: the index of the picked offer.
    inline std::optional<std::int32_t> read_select_trade(const std::uint8_t* data,
        std::size_t length) {
        const auto index = read_varint(data, length);
        if (!index || index->value < 0) {
            return std::nullopt;
        }
        return index->value;
    }

    // The villager's synced data: DATA_VILLAGER_DATA sits at index 19 of the entity data
    // table (Entity's eight fields, LivingEntity's seven, Mob's one, AgeableMob's two and
    // AbstractVillager's one come before it), and the serializer id is VILLAGER_DATA's
    // registration order in EntityDataSerializers.
    inline constexpr std::uint8_t kVillagerDataIndex = 19;
    inline constexpr std::int32_t kMetadataVillagerData = 18;

    // VillagerData on the wire: the villager type holder, the profession holder and the
    // career level, each a registry id varint.
    inline bool write_villager_entity_data(std::vector<std::uint8_t>& output,
        std::int32_t entity_id, std::int32_t villager_type, std::int32_t profession,
        std::int32_t level) {
        std::vector<std::uint8_t> payload;
        write_varint(payload, entity_id);
        payload.push_back(kVillagerDataIndex);
        write_varint(payload, kMetadataVillagerData);
        write_varint(payload, villager_type);
        write_varint(payload, profession);
        write_varint(payload, level);
        payload.push_back(0xFF);    // end of metadata

        if (!write_packet(output, packet_ids().play_set_entity_data, payload)) {
            LOG_WARN(Protocol, "write_villager_entity_data: failed (id={})", entity_id);
            return false;
        }
        return true;
    }

} // namespace terila::protocol
