#pragma once

// One player's own file: where he stood, what he carried and the state a relog has to put
// back. It is written as the tag tree the rest of the data speaks, so the file needs no
// parser of its own, and it is read back under the same budget as any other disk payload.

#include "item/components.hpp"
#include "nbt/nbt_codec.hpp"
#include "nbt/nbt_value.hpp"

#include <algorithm>
#include <atomic>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#  include <process.h>
#else
#  include <unistd.h>
#endif

namespace terila::world::players {

    // Slots 0..26 of the player window are the main inventory, 27..35 the hotbar, which is
    // the order every other inventory path in this server uses.
    inline constexpr std::int32_t kProfileSlots = 36;

    // One slot of the file. An item is kept by its name, so a re-extracted registry that
    // numbers the items differently still reads the same stacks back.
    struct Stack {
        std::string item;
        std::int32_t count = 0;
        bool has_components = false;
        item::Components components;
    };

    // One finished criterion: the advancement it belongs to, the criterion's own name and
    // the moment it was met, which is what the client prints beside a finished goal.
    struct CriterionDone {
        std::string advancement;
        std::string criterion;
        std::int64_t millis = 0;
    };

    // One effect the file keeps: the registry name, how many ticks remain and how the
    // client drew it. -1 ticks means the effect never runs out.
    struct SavedEffect {
        std::string effect;
        std::int32_t duration_ticks = 0;
        std::int32_t amplifier = 0;
        bool ambient = false;
        bool particles = true;
        bool icon = true;
    };

    struct Profile {
        bool valid = false;
        // The dimension is the index of `DimensionKind`, so a file names one without the
        // reader needing the worldgen tables.
        int dimension = 0;
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        float yaw = 0.0f;
        float pitch = 0.0f;
        float health = 20.0f;
        std::int32_t food = 20;
        float saturation = 5.0f;
        std::int32_t experience_points = 0;
        std::int32_t experience_level = 0;
        int gamemode = 0;
        std::int32_t spawn_x = 0;
        std::int32_t spawn_y = 0;
        std::int32_t spawn_z = 0;
        bool spawn_exact = false;
        float spawn_yaw = 0.0f;
        float spawn_pitch = 0.0f;
        std::int32_t carried_slot = 0;
        std::array<Stack, kProfileSlots> slots{};
        std::vector<CriterionDone> advancement_criteria;
        std::vector<SavedEffect> effects;
    };

    namespace detail {

        inline const nbt::NbtValue* member(const nbt::NbtCompound& map, std::string_view name) {
            const auto found = map.find(name);
            return found == map.end() ? nullptr : &found->second;
        }

        inline std::int64_t integer_of(const nbt::NbtValue* value, std::int64_t fallback) {
            if (value == nullptr) {
                return fallback;
            }
            if (const auto* number = value->get_if<std::int8_t>()) {
                return *number;
            }
            if (const auto* number = value->get_if<std::int16_t>()) {
                return *number;
            }
            if (const auto* number = value->get_if<std::int32_t>()) {
                return *number;
            }
            if (const auto* number = value->get_if<std::int64_t>()) {
                return *number;
            }
            return fallback;
        }

        inline double real_of(const nbt::NbtValue* value, double fallback) {
            if (value == nullptr) {
                return fallback;
            }
            if (const auto* number = value->get_if<double>()) {
                return *number;
            }
            if (const auto* number = value->get_if<float>()) {
                return static_cast<double>(*number);
            }
            return fallback;
        }

        inline std::string text_of(const nbt::NbtValue* value) {
            if (value == nullptr) {
                return {};
            }
            if (const auto* text = value->get_if<std::string>()) {
                return *text;
            }
            return {};
        }

        inline std::vector<std::uint8_t> bytes_of(const nbt::NbtValue* value) {
            if (value == nullptr) {
                return {};
            }
            if (const auto* bytes = value->get_if<nbt::NbtBytes>()) {
                return *bytes;
            }
            return {};
        }

        // A list of numbers is how the file spells a coordinate and a rotation.
        inline std::vector<double> numbers_of(const nbt::NbtValue* value) {
            std::vector<double> out;
            if (value == nullptr) {
                return out;
            }
            const auto* list = value->get_if<nbt::NbtList>();
            if (list == nullptr) {
                return out;
            }
            out.reserve(list->size());
            for (const auto& entry : *list) {
                out.push_back(real_of(&entry, 0.0));
            }
            return out;
        }

        inline item::Components read_components(const nbt::NbtValue* value) {
            item::Components components;
            if (value == nullptr) {
                return components;
            }
            const auto* map = value->get_if<nbt::NbtCompound>();
            if (map == nullptr) {
                return components;
            }
            if (const auto* list = member(*map, "enchantments");
                list != nullptr && list->get_if<nbt::NbtList>() != nullptr) {
                for (const auto& entry : *list->get_if<nbt::NbtList>()) {
                    const auto* enchantment = entry.get_if<nbt::NbtCompound>();
                    if (enchantment == nullptr) {
                        continue;
                    }
                    item::Enchantment parsed;
                    parsed.id = text_of(member(*enchantment, "id"));
                    parsed.level = static_cast<std::int32_t>(
                        integer_of(member(*enchantment, "level"), 1));
                    if (!parsed.id.empty()) {
                        components.enchantments.push_back(std::move(parsed));
                    }
                }
            }
            components.enchantments_present =
                integer_of(member(*map, "enchantments_present"), 0) != 0;
            components.custom_name = text_of(member(*map, "custom_name"));
            components.item_name = text_of(member(*map, "item_name"));
            components.custom_name_nbt = bytes_of(member(*map, "custom_name_nbt"));
            components.item_name_nbt = bytes_of(member(*map, "item_name_nbt"));
            if (const auto* damage = member(*map, "damage")) {
                components.damage = static_cast<std::int32_t>(integer_of(damage, 0));
            }
            if (const auto* size = member(*map, "max_stack_size")) {
                components.max_stack_size = static_cast<std::int32_t>(integer_of(size, 0));
            }
            components.unbreakable = integer_of(member(*map, "unbreakable"), 0) != 0;
            if (const auto* removed = member(*map, "removed")) {
                if (const auto* list = removed->get_if<nbt::NbtInts>()) {
                    components.removed = *list;
                }
            }
            return components;
        }

        inline nbt::NbtValue write_components(const item::Components& components) {
            nbt::NbtCompound map;
            nbt::NbtList enchantments;
            enchantments.reserve(components.enchantments.size());
            for (const auto& enchantment : components.enchantments) {
                nbt::NbtCompound entry;
                entry["id"] = nbt::NbtValue(enchantment.id);
                entry["level"] = nbt::NbtValue(enchantment.level);
                enchantments.push_back(nbt::NbtValue(std::move(entry)));
            }
            map["enchantments"] = nbt::NbtValue(std::move(enchantments));
            map["enchantments_present"] = nbt::NbtValue(
                static_cast<std::int8_t>(components.enchantments_present ? 1 : 0));
            map["custom_name"] = nbt::NbtValue(components.custom_name);
            map["item_name"] = nbt::NbtValue(components.item_name);
            map["custom_name_nbt"] = nbt::NbtValue(
                nbt::NbtBytes(components.custom_name_nbt));
            map["item_name_nbt"] = nbt::NbtValue(nbt::NbtBytes(components.item_name_nbt));
            if (components.damage.has_value()) {
                map["damage"] = nbt::NbtValue(*components.damage);
            }
            if (components.max_stack_size.has_value()) {
                map["max_stack_size"] = nbt::NbtValue(*components.max_stack_size);
            }
            map["unbreakable"] = nbt::NbtValue(
                static_cast<std::int8_t>(components.unbreakable ? 1 : 0));
            map["removed"] = nbt::NbtValue(nbt::NbtInts(components.removed));
            return nbt::NbtValue(std::move(map));
        }

    } // namespace detail

    // A file that is missing, unreadable or from a shape this build does not know answers
    // nothing, and the caller starts the player fresh instead of refusing the login.
    inline std::optional<Profile> read_profile(const std::filesystem::path& file) {
        std::error_code size_ec;
        if (!std::filesystem::exists(file, size_ec) || size_ec) {
            return std::nullopt;
        }

        std::ifstream input(file, std::ios::binary);
        if (!input) {
            LOG_WARN(Network, "cannot read the player file '{}'", file.string());
            return std::nullopt;
        }
        const std::vector<std::uint8_t> bytes{
            std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
        if (bytes.empty()) {
            return std::nullopt;
        }

        nbt::NbtReader reader(bytes, nbt::Layout::Unnamed, nbt::ReadBudget::from_disk());
        const auto root = reader.root_map();
        // A file written by an older format has no version of its own to trust, and one
        // written by a newer build may hold fields this one does not understand; both are
        // refused rather than half-applied.
        if (!root.has_value() || detail::integer_of(detail::member(*root, "Version"), 0) != 1) {
            LOG_WARN(Network, "player file '{}' is not a version this build reads",
                file.string());
            return std::nullopt;
        }

        Profile profile;
        profile.valid = true;
        profile.dimension = static_cast<int>(detail::integer_of(
            detail::member(*root, "Dimension"), 0));
        const auto position = detail::numbers_of(detail::member(*root, "Pos"));
        if (position.size() == 3) {
            profile.x = position[0];
            profile.y = position[1];
            profile.z = position[2];
        }
        const auto rotation = detail::numbers_of(detail::member(*root, "Rotation"));
        if (rotation.size() == 2) {
            profile.yaw = static_cast<float>(rotation[0]);
            profile.pitch = static_cast<float>(rotation[1]);
        }
        profile.health = static_cast<float>(detail::real_of(
            detail::member(*root, "Health"), profile.health));
        profile.food = static_cast<std::int32_t>(detail::integer_of(
            detail::member(*root, "foodLevel"), profile.food));
        profile.saturation = static_cast<float>(detail::real_of(
            detail::member(*root, "foodSaturation"), profile.saturation));
        profile.experience_points = static_cast<std::int32_t>(detail::integer_of(
            detail::member(*root, "XpTotal"), 0));
        profile.experience_level = static_cast<std::int32_t>(detail::integer_of(
            detail::member(*root, "XpLevel"), 0));
        profile.gamemode = static_cast<int>(detail::integer_of(
            detail::member(*root, "playerGameType"), profile.gamemode));
        profile.spawn_x = static_cast<std::int32_t>(detail::integer_of(
            detail::member(*root, "SpawnX"), 0));
        profile.spawn_y = static_cast<std::int32_t>(detail::integer_of(
            detail::member(*root, "SpawnY"), 0));
        profile.spawn_z = static_cast<std::int32_t>(detail::integer_of(
            detail::member(*root, "SpawnZ"), 0));
        profile.spawn_exact = detail::integer_of(detail::member(*root, "SpawnExact"), 0) != 0;
        profile.spawn_yaw = static_cast<float>(detail::real_of(
            detail::member(*root, "SpawnYaw"), 0.0));
        profile.spawn_pitch = static_cast<float>(detail::real_of(
            detail::member(*root, "SpawnPitch"), 0.0));
        profile.carried_slot = static_cast<std::int32_t>(detail::integer_of(
            detail::member(*root, "SelectedItemSlot"), 0));

        if (const auto* inventory = detail::member(*root, "Inventory");
            inventory != nullptr && inventory->get_if<nbt::NbtList>() != nullptr) {
            for (const auto& entry : *inventory->get_if<nbt::NbtList>()) {
                const auto* slot_map = entry.get_if<nbt::NbtCompound>();
                if (slot_map == nullptr) {
                    continue;
                }
                const auto slot = detail::integer_of(detail::member(*slot_map, "Slot"), -1);
                if (slot < 0 || slot >= kProfileSlots) {
                    continue;
                }
                Stack stack;
                stack.item = detail::text_of(detail::member(*slot_map, "id"));
                stack.count = static_cast<std::int32_t>(
                    detail::integer_of(detail::member(*slot_map, "Count"), 0));
                if (stack.item.empty() || stack.count <= 0) {
                    continue;
                }
                const auto components = detail::member(*slot_map, "components");
                if (components != nullptr) {
                    stack.components = detail::read_components(components);
                    stack.has_components = !stack.components.empty();
                }
                profile.slots[static_cast<std::size_t>(slot)] = std::move(stack);
            }
        }

        if (const auto* advancements = detail::member(*root, "Advancements");
            advancements != nullptr && advancements->get_if<nbt::NbtList>() != nullptr) {
            for (const auto& entry : *advancements->get_if<nbt::NbtList>()) {
                const auto* record_map = entry.get_if<nbt::NbtCompound>();
                if (record_map == nullptr) {
                    continue;
                }
                CriterionDone record;
                record.advancement = detail::text_of(detail::member(*record_map, "Advancement"));
                record.criterion = detail::text_of(detail::member(*record_map, "Criterion"));
                record.millis = detail::integer_of(detail::member(*record_map, "Time"), 0);
                if (record.advancement.empty() || record.criterion.empty()) {
                    continue;
                }
                profile.advancement_criteria.push_back(std::move(record));
            }
        }

        if (const auto* effects = detail::member(*root, "active_effects");
            effects != nullptr && effects->get_if<nbt::NbtList>() != nullptr) {
            for (const auto& entry : *effects->get_if<nbt::NbtList>()) {
                const auto* record_map = entry.get_if<nbt::NbtCompound>();
                if (record_map == nullptr) {
                    continue;
                }
                SavedEffect record;
                record.effect = detail::text_of(detail::member(*record_map, "id"));
                const auto duration = detail::integer_of(
                    detail::member(*record_map, "duration"), 0);
                if (record.effect.empty() || (duration != -1 && duration <= 0) ||
                    duration > 2147483647) {
                    continue;
                }
                record.duration_ticks = static_cast<std::int32_t>(duration);
                record.amplifier = static_cast<std::int32_t>(std::clamp<std::int64_t>(
                    detail::integer_of(detail::member(*record_map, "amplifier"), 0), 0, 255));
                record.ambient = detail::integer_of(detail::member(*record_map, "ambient"), 0) != 0;
                record.particles =
                    detail::integer_of(detail::member(*record_map, "show_particles"), 1) != 0;
                record.icon = detail::integer_of(detail::member(*record_map, "show_icon"), 1) != 0;
                profile.effects.push_back(std::move(record));
            }
        }
        return profile;
    }

    // The file is written beside the old one and moved over it, so a crash halfway through
    // a write leaves the last good profile in place instead of a truncated file.
    inline bool write_profile(const std::filesystem::path& file, const Profile& profile) {
        nbt::NbtCompound root;
        root["Version"] = nbt::NbtValue(std::int32_t(1));
        root["Dimension"] = nbt::NbtValue(std::int32_t(profile.dimension));
        root["Pos"] = nbt::NbtValue(nbt::NbtList{
            nbt::NbtValue(profile.x), nbt::NbtValue(profile.y), nbt::NbtValue(profile.z) });
        root["Rotation"] = nbt::NbtValue(nbt::NbtList{
            nbt::NbtValue(profile.yaw), nbt::NbtValue(profile.pitch) });
        root["Health"] = nbt::NbtValue(profile.health);
        root["foodLevel"] = nbt::NbtValue(profile.food);
        root["foodSaturation"] = nbt::NbtValue(profile.saturation);
        root["XpTotal"] = nbt::NbtValue(profile.experience_points);
        root["XpLevel"] = nbt::NbtValue(profile.experience_level);
        root["playerGameType"] = nbt::NbtValue(std::int32_t(profile.gamemode));
        root["SpawnX"] = nbt::NbtValue(profile.spawn_x);
        root["SpawnY"] = nbt::NbtValue(profile.spawn_y);
        root["SpawnZ"] = nbt::NbtValue(profile.spawn_z);
        root["SpawnExact"] = nbt::NbtValue(static_cast<std::int8_t>(profile.spawn_exact ? 1 : 0));
        root["SpawnYaw"] = nbt::NbtValue(profile.spawn_yaw);
        root["SpawnPitch"] = nbt::NbtValue(profile.spawn_pitch);
        root["SelectedItemSlot"] = nbt::NbtValue(profile.carried_slot);

        nbt::NbtList inventory;
        for (std::int32_t slot = 0; slot < kProfileSlots; ++slot) {
            const Stack& stack = profile.slots[static_cast<std::size_t>(slot)];
            if (stack.item.empty() || stack.count <= 0) {
                continue;
            }
            nbt::NbtCompound entry;
            entry["Slot"] = nbt::NbtValue(slot);
            entry["id"] = nbt::NbtValue(stack.item);
            entry["Count"] = nbt::NbtValue(stack.count);
            if (stack.has_components) {
                entry["components"] = detail::write_components(stack.components);
            }
            inventory.push_back(nbt::NbtValue(std::move(entry)));
        }
        root["Inventory"] = nbt::NbtValue(std::move(inventory));

        nbt::NbtList criteria;
        for (const auto& record : profile.advancement_criteria) {
            nbt::NbtCompound entry;
            entry["Advancement"] = nbt::NbtValue(record.advancement);
            entry["Criterion"] = nbt::NbtValue(record.criterion);
            entry["Time"] = nbt::NbtValue(record.millis);
            criteria.push_back(nbt::NbtValue(std::move(entry)));
        }
        root["Advancements"] = nbt::NbtValue(std::move(criteria));

        nbt::NbtList active_effects;
        for (const auto& record : profile.effects) {
            if (record.effect.empty() ||
                (record.duration_ticks != -1 && record.duration_ticks <= 0)) {
                continue;
            }
            nbt::NbtCompound entry;
            entry["id"] = nbt::NbtValue(record.effect);
            entry["duration"] = nbt::NbtValue(record.duration_ticks);
            entry["amplifier"] = nbt::NbtValue(record.amplifier);
            entry["ambient"] = nbt::NbtValue(static_cast<std::int8_t>(record.ambient ? 1 : 0));
            entry["show_particles"] =
                nbt::NbtValue(static_cast<std::int8_t>(record.particles ? 1 : 0));
            entry["show_icon"] = nbt::NbtValue(static_cast<std::int8_t>(record.icon ? 1 : 0));
            active_effects.push_back(nbt::NbtValue(std::move(entry)));
        }
        root["active_effects"] = nbt::NbtValue(std::move(active_effects));

        const auto bytes = nbt::encode_nbt(nbt::NbtValue(std::move(root)));
        if (bytes.empty()) {
            return false;
        }

        std::error_code directory_ec;
        std::filesystem::create_directories(file.parent_path(), directory_ec);

        // Unique temp name per process and save counter so concurrent saves cannot
        // collide on a fixed .tmp name.
        static std::atomic<std::uint64_t> save_counter{ 0 };
        const int pid =
#ifdef _WIN32
            static_cast<int>(_getpid());
#else
            static_cast<int>(getpid());
#endif
        std::filesystem::path temporary = file;
        temporary += ".tmp-" + std::to_string(pid) + "-" +
            std::to_string(++save_counter);
        {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            if (!output) {
                LOG_WARN(Network, "cannot write the player file '{}'", temporary.string());
                return false;
            }
            output.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
            if (!output) {
                LOG_WARN(Network, "writing the player file '{}' failed", temporary.string());
                return false;
            }
        }

        std::error_code remove_ec;
        std::filesystem::remove(file, remove_ec);
        std::error_code rename_ec;
        std::filesystem::rename(temporary, file, rename_ec);
        if (rename_ec) {
            LOG_WARN(Network, "cannot replace the player file '{}': {}", file.string(),
                rename_ec.message());
            return false;
        }
        return true;
    }

} // namespace terila::world::players
