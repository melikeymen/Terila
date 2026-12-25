#pragma once

// The villager half of the world save: profession, career level, xp, every offer's uses,
// demand and special price, and the restock clock. Mobs themselves are still spawned by
// the population, so the file is a list of villagers to put back, keyed by the uuid the
// entity already carries — a restart restores the same villager, not a lookalike.

#include "entity/mob.hpp"
#include "entity/villager.hpp"
#include "log/logger.hpp"
#include "nbt/nbt_codec.hpp"
#include "nbt/nbt_value.hpp"
#include "world/player_data.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace terila::entity {

    struct StoredVillager {
        std::array<std::uint8_t, 16> uuid{};
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        float yaw = 0.0f;
        float pitch = 0.0f;
        std::string profession;
        int level = kMinLevel;
        int xp = 0;
        std::vector<Offer> offers;
        std::int64_t last_restock = 0;
        int restocks_today = 0;
        std::int32_t village_id = -1;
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
    };

    namespace detail {

        inline nbt::NbtValue write_offers(const std::vector<Offer>& offers) {
            nbt::NbtList list;
            for (const auto& offer : offers) {
                nbt::NbtCompound entry;
                entry["Trade"] = nbt::NbtValue(std::int32_t(offer.trade));
                entry["Uses"] = nbt::NbtValue(offer.uses);
                entry["Demand"] = nbt::NbtValue(offer.demand);
                entry["SpecialPrice"] = nbt::NbtValue(offer.special_price);
                list.push_back(nbt::NbtValue(std::move(entry)));
            }
            return nbt::NbtValue(std::move(list));
        }

        inline std::vector<Offer> read_offers(const nbt::NbtValue* value) {
            std::vector<Offer> offers;
            if (value == nullptr) {
                return offers;
            }
            const auto* list = value->get_if<nbt::NbtList>();
            if (list == nullptr) {
                return offers;
            }
            for (const auto& entry : *list) {
                const auto* map = entry.get_if<nbt::NbtCompound>();
                if (map == nullptr) {
                    continue;
                }
                Offer offer;
                offer.trade = static_cast<std::uint16_t>(world::players::detail::integer_of(
                    world::players::detail::member(*map, "Trade"), 0));
                offer.uses = static_cast<int>(world::players::detail::integer_of(
                    world::players::detail::member(*map, "Uses"), 0));
                offer.demand = static_cast<int>(world::players::detail::integer_of(
                    world::players::detail::member(*map, "Demand"), 0));
                offer.special_price = static_cast<int>(world::players::detail::integer_of(
                    world::players::detail::member(*map, "SpecialPrice"), 0));
                offers.push_back(offer);
            }
            return offers;
        }

    } // namespace detail

    // Written beside the world like the player files: a missing or foreign file simply
    // means no villagers to restore, never a refused startup.
    inline bool write_villagers(const std::filesystem::path& file, const MobManager& mobs) {
        nbt::NbtCompound root;
        root["Version"] = nbt::NbtValue(std::int32_t(1));

        nbt::NbtList list;
        for (const auto& mob : mobs.mobs()) {
            if (!mob.is_villager || mob.dead) {
                continue;
            }
            nbt::NbtCompound entry;
            entry["UUID"] = nbt::NbtValue(nbt::NbtBytes(
                std::vector<std::uint8_t>(mob.uuid.begin(), mob.uuid.end())));
            entry["Pos"] = nbt::NbtValue(nbt::NbtList{
                nbt::NbtValue(mob.x), nbt::NbtValue(mob.y), nbt::NbtValue(mob.z) });
            entry["Rotation"] = nbt::NbtValue(nbt::NbtList{
                nbt::NbtValue(static_cast<double>(mob.yaw)),
                nbt::NbtValue(static_cast<double>(mob.pitch)) });
            entry["Profession"] = nbt::NbtValue(mob.villager.profession);
            entry["Level"] = nbt::NbtValue(mob.villager.level);
            entry["Xp"] = nbt::NbtValue(mob.villager.xp);
            entry["Offers"] = detail::write_offers(mob.villager.offers);
            entry["LastRestock"] = nbt::NbtValue(mob.villager.last_restock);
            entry["RestocksToday"] = nbt::NbtValue(mob.villager.restocks_today);
            entry["Village"] = nbt::NbtValue(mob.villager.village_id);
            const auto anchor = [](double x, double y, double z) {
                nbt::NbtCompound value;
                value["Pos"] = nbt::NbtValue(nbt::NbtList{
                    nbt::NbtValue(x), nbt::NbtValue(y), nbt::NbtValue(z) });
                return nbt::NbtValue(std::move(value));
            };
            if (mob.villager.has_home) {
                entry["Home"] = anchor(mob.villager.home_x, mob.villager.home_y,
                    mob.villager.home_z);
            }
            if (mob.villager.has_work) {
                entry["Work"] = anchor(mob.villager.work_x, mob.villager.work_y,
                    mob.villager.work_z);
            }
            if (mob.villager.has_meet) {
                entry["Meet"] = anchor(mob.villager.meet_x, mob.villager.meet_y,
                    mob.villager.meet_z);
            }
            list.push_back(nbt::NbtValue(std::move(entry)));
        }
        root["Villagers"] = nbt::NbtValue(std::move(list));

        const auto bytes = nbt::encode_nbt(nbt::NbtValue(std::move(root)));
        if (bytes.empty()) {
            return false;
        }

        std::error_code directory_ec;
        std::filesystem::create_directories(file.parent_path(), directory_ec);

        std::filesystem::path temporary = file;
        temporary += ".tmp";
        {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            if (!output) {
                LOG_WARN(Entity, "cannot write the villager file '{}'", temporary.string());
                return false;
            }
            output.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
            if (!output) {
                LOG_WARN(Entity, "writing the villager file '{}' failed", temporary.string());
                return false;
            }
        }

        std::error_code remove_ec;
        std::filesystem::remove(file, remove_ec);
        std::error_code rename_ec;
        std::filesystem::rename(temporary, file, rename_ec);
        if (rename_ec) {
            LOG_WARN(Entity, "cannot replace the villager file '{}': {}", file.string(),
                rename_ec.message());
            return false;
        }
        return true;
    }

    inline std::vector<StoredVillager> read_villagers(const std::filesystem::path& file) {
        std::vector<StoredVillager> stored;

        std::error_code size_ec;
        if (!std::filesystem::exists(file, size_ec) || size_ec) {
            return stored;
        }
        std::ifstream input(file, std::ios::binary);
        if (!input) {
            LOG_WARN(Entity, "cannot read the villager file '{}'", file.string());
            return stored;
        }
        const std::vector<std::uint8_t> bytes{
            std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
        if (bytes.empty()) {
            return stored;
        }

        nbt::NbtReader reader(bytes, nbt::Layout::Unnamed, nbt::ReadBudget::from_disk());
        const auto root = reader.root_map();
        if (!root.has_value() || world::players::detail::integer_of(
                world::players::detail::member(*root, "Version"), 0) != 1) {
            LOG_WARN(Entity, "villager file '{}' is not a version this build reads",
                file.string());
            return stored;
        }

        const auto* list = world::players::detail::member(*root, "Villagers");
        if (list == nullptr || list->get_if<nbt::NbtList>() == nullptr) {
            return stored;
        }
        for (const auto& entry : *list->get_if<nbt::NbtList>()) {
            const auto* map = entry.get_if<nbt::NbtCompound>();
            if (map == nullptr) {
                continue;
            }

            StoredVillager villager;
            const auto uuid_bytes = world::players::detail::bytes_of(
                world::players::detail::member(*map, "UUID"));
            if (uuid_bytes.size() != villager.uuid.size()) {
                continue;
            }
            std::copy(uuid_bytes.begin(), uuid_bytes.end(), villager.uuid.begin());

            const auto position = world::players::detail::numbers_of(
                world::players::detail::member(*map, "Pos"));
            if (position.size() == 3) {
                villager.x = position[0];
                villager.y = position[1];
                villager.z = position[2];
            }
            const auto rotation = world::players::detail::numbers_of(
                world::players::detail::member(*map, "Rotation"));
            if (rotation.size() == 2) {
                villager.yaw = static_cast<float>(rotation[0]);
                villager.pitch = static_cast<float>(rotation[1]);
            }
            villager.profession = world::players::detail::text_of(
                world::players::detail::member(*map, "Profession"));
            villager.level = static_cast<int>(world::players::detail::integer_of(
                world::players::detail::member(*map, "Level"), kMinLevel));
            villager.xp = static_cast<int>(world::players::detail::integer_of(
                world::players::detail::member(*map, "Xp"), 0));
            villager.offers = detail::read_offers(
                world::players::detail::member(*map, "Offers"));
            villager.last_restock = world::players::detail::integer_of(
                world::players::detail::member(*map, "LastRestock"), 0);
            villager.restocks_today = static_cast<int>(world::players::detail::integer_of(
                world::players::detail::member(*map, "RestocksToday"), 0));
            villager.village_id = static_cast<std::int32_t>(world::players::detail::integer_of(
                world::players::detail::member(*map, "Village"), -1));
            const auto read_anchor = [&](const char* name, double& ax, double& ay,
                double& az, bool& valid) {
                const auto* anchor_map = world::players::detail::member(*map, name);
                if (anchor_map == nullptr) {
                    return;
                }
                const auto* inner = anchor_map->get_if<nbt::NbtCompound>();
                if (inner == nullptr) {
                    return;
                }
                const auto numbers = world::players::detail::numbers_of(
                    world::players::detail::member(*inner, "Pos"));
                if (numbers.size() == 3) {
                    ax = numbers[0];
                    ay = numbers[1];
                    az = numbers[2];
                    valid = true;
                }
            };
            read_anchor("Home", villager.home_x, villager.home_y, villager.home_z,
                villager.has_home);
            read_anchor("Work", villager.work_x, villager.work_y, villager.work_z,
                villager.has_work);
            read_anchor("Meet", villager.meet_x, villager.meet_y, villager.meet_z,
                villager.has_meet);
            stored.push_back(std::move(villager));
        }
        return stored;
    }

    // Each record becomes a real mob again: spawned where it stood, persistent so the
    // population's cleanup never takes it, and then overwritten with the career it had.
    inline void restore_villagers(MobManager& mobs,
        const std::vector<StoredVillager>& stored) {
        for (const auto& record : stored) {
            if (!mobs.spawn_at("minecraft:villager", record.x, record.y, record.z,
                    false, true)) {
                continue;
            }
            auto& mob = mobs.mobs().back();
            mob.uuid = record.uuid;
            mob.yaw = record.yaw;
            mob.pitch = record.pitch;
            mob.head_yaw = record.yaw;

            mob.villager.profession = record.profession;
            mob.villager.level = record.level;
            mob.villager.xp = record.xp;
            mob.villager.offers = record.offers;
            mob.villager.last_restock = record.last_restock;
            mob.villager.restocks_today = record.restocks_today;
            mob.villager.village_id = record.village_id;
            mob.villager.home_x = record.home_x;
            mob.villager.home_y = record.home_y;
            mob.villager.home_z = record.home_z;
            mob.villager.has_home = record.has_home;
            mob.villager.work_x = record.work_x;
            mob.villager.work_y = record.work_y;
            mob.villager.work_z = record.work_z;
            mob.villager.has_work = record.has_work;
            mob.villager.meet_x = record.meet_x;
            mob.villager.meet_y = record.meet_y;
            mob.villager.meet_z = record.meet_z;
            mob.villager.has_meet = record.has_meet;
        }
    }

} // namespace terila::entity
