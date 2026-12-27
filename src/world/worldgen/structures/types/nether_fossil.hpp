#pragma once

// Nether fossils sit on a shelf of soul sand or sturdy floor in the nether. A site draws a
// column inside its chunk and a height from its height provider, then walks down from that
// height until an air cell rests on a soul sand block or a sturdy block; a fossil that falls
// to the lava sea is left out. The piece picks a turn, one of the fourteen bone templates
// and places it ignoring air and structure markers.

#include "world/worldgen/structures/site.hpp"

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    class NetherFossilType {
    public:
        NetherFossilType(StructureSpread spread, std::vector<int> biomes,
            StateTextResolver resolve, std::string height_min_kind, int height_min_value,
            std::string height_max_kind, int height_max_value, TerrainAdaptation adaptation)
            : spread_(std::move(spread)), biomes_(std::move(biomes)),
              resolve_(std::move(resolve)), height_min_kind_(std::move(height_min_kind)),
              height_min_value_(height_min_value), height_max_kind_(std::move(height_max_kind)),
              height_max_value_(height_max_value), adaptation_(adaptation) {}

        const StructureSpread& spread() const { return spread_; }

        std::int32_t reach_chunks() const { return 3; }

        TerrainAdaptation adaptation() const { return adaptation_; }

        bool wants(const SiteQuery& site) const {
            return site_in_biomes(site, biomes_);
        }

        StructurePlan plan(const SiteQuery& site) const {
            if (!site.state_at) {
                return StructurePlan{};
            }
            LegacyRandom random;
            random.set_large_feature_seed(static_cast<std::int64_t>(site.seed), site.chunk_x,
                site.chunk_z);
            const std::int32_t block_x = site.origin_x + random.next_int(16);
            const std::int32_t block_z = site.origin_z + random.next_int(16);
            const int low = resolve_anchor(height_min_kind_, height_min_value_, site);
            const int high = resolve_anchor(height_max_kind_, height_max_value_, site);
            int y = low > high ? low : low + random.next_int(high - low + 1);

            const std::int32_t air = resolve_ ? resolve_("minecraft:air") : 0;
            const std::int32_t water = resolve_ ? resolve_("minecraft:water") : 0;
            const std::int32_t lava = resolve_ ? resolve_("minecraft:lava") : 0;
            const auto sturdy = [&](std::int32_t state) {
                return state != air && state != water && state != lava;
            };
            while (y > site.sea_level) {
                const std::int32_t current = site.state_at(block_x, y, block_z);
                --y;
                const std::int32_t below = site.state_at(block_x, y, block_z);
                if (current == air && sturdy(below)) {
                    break;
                }
            }
            if (y <= site.sea_level) {
                return StructurePlan{};
            }

            const int rotation = random.next_int(4);
            const int index = random.next_int(14) + 1;
            const std::string id =
                "minecraft:nether_fossils/fossil_" + std::to_string(index);
            StructureTemplate tmpl;
            if (!load_cached(id, tmpl) || tmpl.empty()) {
                return StructurePlan{};
            }
            PlacedPiece piece;
            piece.tmpl = std::move(tmpl);
            piece.origin_x = block_x;
            piece.origin_y = y;
            piece.origin_z = block_z;
            piece.rotation = rotation & 3;
            piece.ground_delta = 1;
            piece.ignore_air = true;
            return plan_of(std::vector<PlacedPiece>{ std::move(piece) });
        }

    private:
        static int resolve_anchor(const std::string& kind, int value, const SiteQuery& site) {
            if (kind == "below_top") {
                return site.world_top_y - 1 - value;
            }
            if (kind == "above_bottom") {
                return site.world_min_y + value;
            }
            if (kind == "relative_to_sea_level") {
                return site.sea_level + value;
            }
            return value;
        }

        bool load_cached(const std::string& id, StructureTemplate& out) const {
            static std::unordered_map<std::string, StructureTemplate> cache;
            static std::mutex mutex;
            std::string key = data::input::root() + '|' + id + '|';
            if (resolve_) {
                key += std::to_string(resolve_("minecraft:air")) + ',' +
                    std::to_string(resolve_("minecraft:netherrack"));
            }
            {
                const std::lock_guard lock(mutex);
                const auto found = cache.find(key);
                if (found != cache.end()) {
                    out = found->second;
                    return !out.empty();
                }
            }
            if (!load_template(id, resolve_, out) || out.empty()) {
                return false;
            }
            const std::lock_guard lock(mutex);
            cache.emplace(std::move(key), out);
            return true;
        }

        StructureSpread spread_;
        std::vector<int> biomes_;
        StateTextResolver resolve_;
        std::string height_min_kind_;
        int height_min_value_ = 0;
        std::string height_max_kind_;
        int height_max_value_ = 0;
        TerrainAdaptation adaptation_ = TerrainAdaptation::BeardThin;
    };

} // namespace terila::world::worldgen
