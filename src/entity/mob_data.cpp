#include "entity/mob_data.hpp"

#include "entity/entity_table.hpp"

namespace terila::entity::data {

    namespace {

        MobCatalog& storage() {
            static MobCatalog instance;
            return instance;
        }

        // One read, on first use: the server loads the catalog before it accepts a player, and
        // a test binary that only asks for a mob gets the same table without its own setup.
        // A read that ran before the input directory was mounted leaves the catalog empty, so
        // the attempt is tied to the mounted root: a later root is read again.
        MobCatalog& loaded_storage() {
            auto& instance = storage();
            // A root that was never mounted is the empty string, so the sentinel keeps the
            // first attempt from being mistaken for one that already ran.
            static std::string attempted_root = "\x01";
            const std::string& root = terila::data::input::root();
            if (instance.mobs.empty() && attempted_root != root) {
                attempted_root = root;
                (void)load_catalog(instance);
            }
            return instance;
        }

    }

    const MobSpec* MobCatalog::find(std::string_view id) const {
        for (const auto& mob : mobs) {
            if (mob.id == id) {
                return &mob;
            }
        }
        return nullptr;
    }

    const MobSpec* MobCatalog::find_by_name(const std::string& name) const {
        const std::string key = name.find(':') == std::string::npos ? "minecraft:" + name : name;
        return find(key);
    }

    bool MobCatalog::eats(const MobSpec& mob, std::string_view item) const {
        for (int i = 0; i < mob.food_count; ++i) {
            if (food[mob.food_begin + i] == item) {
                return true;
            }
        }
        return false;
    }

    const BiomeSpawnList* MobCatalog::find_biome_spawns(std::string_view id) const {
        for (const auto& list : biome_lists) {
            if (list.id == id) {
                return &list;
            }
        }
        return nullptr;
    }

    const MobCatalog& catalog() {
        return loaded_storage();
    }

    MobCatalog& edit_catalog() {
        return storage();
    }

} // namespace terila::entity::data
