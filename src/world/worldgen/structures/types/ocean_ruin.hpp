#pragma once

// Ocean ruins lie on the sea floor. A site picks a turn, rolls whether the ruin is large
// and which template shape it takes, then weathers the template: a block rot processor keeps
// cells by its integrity, air and structure blocks are dropped, and up to five sand or
// gravel cells turn into the suspicious block of the ruin's warmth. A large ruin can spawn a
// cluster of small ruins around it, and every piece takes its own height from the sea floor
// under its columns.

#include "world/worldgen/structures/site.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    inline const std::vector<std::string>& ocean_ruin_templates(const char* group) {
        static const std::unordered_map<std::string, std::vector<std::string>> table = {
            { "warm",
                { "warm_1", "warm_2", "warm_3", "warm_4", "warm_5", "warm_6", "warm_7",
                    "warm_8" } },
            { "big_warm", { "big_warm_4", "big_warm_5", "big_warm_6", "big_warm_7" } },
            { "brick", { "brick_1", "brick_2", "brick_3", "brick_4", "brick_5", "brick_6",
                           "brick_7", "brick_8" } },
            { "cracked", { "cracked_1", "cracked_2", "cracked_3", "cracked_4", "cracked_5",
                             "cracked_6", "cracked_7", "cracked_8" } },
            { "mossy", { "mossy_1", "mossy_2", "mossy_3", "mossy_4", "mossy_5", "mossy_6",
                           "mossy_7", "mossy_8" } },
            { "big_brick", { "big_brick_1", "big_brick_2", "big_brick_3", "big_brick_8" } },
            { "big_cracked",
                { "big_cracked_1", "big_cracked_2", "big_cracked_3", "big_cracked_8" } },
            { "big_mossy", { "big_mossy_1", "big_mossy_2", "big_mossy_3", "big_mossy_8" } },
        };
        static const std::vector<std::string> none;
        const auto found = table.find(group);
        return found == table.end() ? none : found->second;
    }

    class OceanRuinType {
    public:
        OceanRuinType(StructureSpread spread, std::vector<int> biomes,
            StateTextResolver resolve, bool cold, float large_probability,
            float cluster_probability)
            : spread_(std::move(spread)), biomes_(std::move(biomes)),
              resolve_(std::move(resolve)), cold_(cold),
              large_probability_(large_probability),
              cluster_probability_(cluster_probability) {}

        const StructureSpread& spread() const { return spread_; }

        std::int32_t reach_chunks() const { return 4; }

        TerrainAdaptation adaptation() const { return TerrainAdaptation::None; }

        bool wants(const SiteQuery& site) const {
            return site_in_biomes(site, biomes_);
        }

        StructurePlan plan(const SiteQuery& site) const {
            LegacyRandom random;
            random.set_large_feature_seed(static_cast<std::int64_t>(site.seed), site.chunk_x,
                site.chunk_z);
            const int rotation = random.next_int(4);
            std::vector<PlacedPiece> pieces;
            const bool large = random.next_float() <= large_probability_;
            const float integrity = large ? 0.9f : 0.8f;
            add_piece(site, pieces, random, site.origin_x, site.origin_z, rotation, large,
                integrity);
            if (large && random.next_float() <= cluster_probability_) {
                add_cluster(site, pieces, random, rotation, site.origin_x, site.origin_z);
            }
            return plan_of(std::move(pieces));
        }

    private:
        struct Bounds {
            std::int32_t min_x = 0;
            std::int32_t max_x = 0;
            std::int32_t min_z = 0;
            std::int32_t max_z = 0;
        };

        static Bounds corners(std::int32_t ax, std::int32_t az, std::int32_t bx,
            std::int32_t bz) {
            Bounds bounds;
            bounds.min_x = std::min(ax, bx);
            bounds.max_x = std::max(ax, bx);
            bounds.min_z = std::min(az, bz);
            bounds.max_z = std::max(az, bz);
            return bounds;
        }

        static bool intersects(const Bounds& a, const Bounds& b) {
            return a.min_x <= b.max_x && a.max_x >= b.min_x && a.min_z <= b.max_z &&
                a.max_z >= b.min_z;
        }

        void add_piece(const SiteQuery& site, std::vector<PlacedPiece>& pieces,
            LegacyRandom& random, std::int32_t x, std::int32_t z, int rotation, bool large,
            float integrity) const {
            const auto emit = [&](const std::string& name, float keep) {
                const std::string id = "minecraft:underwater_ruin/" + name;
                StructureTemplate tmpl;
                if (load_cached(id, tmpl)) {
                    apply_processors(site, tmpl, random, keep);
                    place_piece(site, pieces, std::move(tmpl), x, z, rotation);
                }
            };
            if (!cold_) {
                const auto& shapes =
                    ocean_ruin_templates(large ? "big_warm" : "warm");
                if (shapes.empty()) {
                    return;
                }
                emit(shapes[static_cast<std::size_t>(random.next_int(
                         static_cast<int>(shapes.size())))], integrity);
                return;
            }
            const char* brick = large ? "big_brick" : "brick";
            const char* cracked = large ? "big_cracked" : "cracked";
            const char* mossy = large ? "big_mossy" : "mossy";
            const auto& bricks = ocean_ruin_templates(brick);
            if (bricks.empty()) {
                return;
            }
            const int index = random.next_int(static_cast<int>(bricks.size()));
            emit(bricks[static_cast<std::size_t>(index)], integrity);
            const auto& cracks = ocean_ruin_templates(cracked);
            emit(cracks[static_cast<std::size_t>(index)], 0.7f);
            const auto& moss = ocean_ruin_templates(mossy);
            emit(moss[static_cast<std::size_t>(index)], 0.5f);
        }

        void add_cluster(const SiteQuery& site, std::vector<PlacedPiece>& pieces,
            LegacyRandom& random, int rotation, std::int32_t origin_x,
            std::int32_t origin_z) const {
            int corner_x = 0, corner_y = 0, corner_z = 0;
            transform_position(0, rotation, 0, 0, 15, 0, 15, corner_x, corner_y, corner_z);
            const Bounds parent = corners(origin_x, origin_z, origin_x + corner_x,
                origin_z + corner_z);
            const std::int32_t bottom_x = parent.min_x;
            const std::int32_t bottom_z = parent.min_z;

            struct Point {
                std::int32_t x;
                std::int32_t z;
            };
            std::vector<Point> positions;
            const auto add = [&positions, &random, bottom_x, bottom_z](int dx_min, int dx_max,
                                int dz_min, int dz_max) {
                const int dx = random_range(random, dx_min, dx_max);
                const int dz = random_range(random, dz_min, dz_max);
                positions.push_back(Point{ bottom_x + dx, bottom_z + dz });
            };
            add(-16 + 1, -16 + 8, 16 + 1, 16 + 7);
            add(-16 + 1, -16 + 8, 1, 7);
            add(-16 + 1, -16 + 8, -16 + 4, -16 + 8);
            add(1, 7, 16 + 1, 16 + 7);
            add(1, 7, -16 + 4, -16 + 6);
            add(16 + 1, 16 + 7, 16 + 3, 16 + 8);
            add(16 + 1, 16 + 7, 1, 7);
            add(16 + 1, 16 + 7, -16 + 4, -16 + 8);

            const int ruins = random_range(random, 4, 8);
            for (int index = 0; index < ruins && !positions.empty(); ++index) {
                const std::size_t picked =
                    static_cast<std::size_t>(random.next_int(static_cast<int>(positions.size())));
                const Point pos = positions[picked];
                positions.erase(positions.begin() + static_cast<std::ptrdiff_t>(picked));
                const int next_rotation = random.next_int(4);
                int next_x = 0, next_y = 0, next_z = 0;
                transform_position(0, next_rotation, 0, 0, 5, 0, 6, next_x, next_y, next_z);
                const Bounds next = corners(pos.x, pos.z, pos.x + next_x, pos.z + next_z);
                if (!intersects(next, parent)) {
                    add_piece(site, pieces, random, pos.x, pos.z, next_rotation, false, 0.8f);
                }
            }
        }

        void apply_processors(const SiteQuery& site, StructureTemplate& tmpl,
            LegacyRandom& random, float integrity) const {
            for (TemplateCell& cell : tmpl.cells) {
                const bool kept = random.next_float() <= integrity;
                if (!kept && cell.state != 0 && cell.state != kStructureVoid) {
                    cell.state = 0;
                }
            }
            const std::int32_t candidate =
                resolve_ ? resolve_(cold_ ? "minecraft:gravel" : "minecraft:sand") : -1;
            const std::int32_t replacement = resolve_
                ? resolve_(cold_ ? "minecraft:suspicious_gravel" : "minecraft:suspicious_sand")
                : -1;
            if (candidate < 0 || replacement < 0) {
                return;
            }
            std::vector<std::size_t> survivors;
            for (std::size_t index = 0; index < tmpl.cells.size(); ++index) {
                if (tmpl.cells[index].state != 0 &&
                    tmpl.cells[index].state != kStructureVoid) {
                    survivors.push_back(index);
                }
            }
            for (int i = static_cast<int>(survivors.size()); i > 1; --i) {
                const int j = random.next_int(i);
                std::swap(survivors[static_cast<std::size_t>(i - 1)],
                    survivors[static_cast<std::size_t>(j)]);
            }
            const int limit = std::min(5, static_cast<int>(survivors.size()));
            int replaced = 0;
            for (const std::size_t index : survivors) {
                if (replaced >= limit) {
                    break;
                }
                if (tmpl.cells[index].state == candidate) {
                    tmpl.cells[index].state = replacement;
                    ++replaced;
                }
            }
            (void)site;
        }

        void place_piece(const SiteQuery& site, std::vector<PlacedPiece>& pieces,
            StructureTemplate tmpl, std::int32_t x, std::int32_t z, int rotation) const {
            const std::int32_t height = site.ocean_floor_first_free
                ? site.ocean_floor_first_free(x, z)
                : site.ground + 1;
            int corner_x = 0, corner_y = 0, corner_z = 0;
            transform_position(0, rotation, 0, 0, tmpl.size_x - 1, 0, tmpl.size_z - 1,
                corner_x, corner_y, corner_z);
            int new_y = height;
            if (site.terrain_top) {
                const std::int32_t top_y = height - 1;
                int min_y = 512;
                int area = 0;
                const std::int32_t min_x = std::min(x, x + corner_x);
                const std::int32_t max_x = std::max(x, x + corner_x);
                const std::int32_t min_z = std::min(z, z + corner_z);
                const std::int32_t max_z = std::max(z, z + corner_z);
                for (std::int32_t cz = min_z; cz <= max_z; ++cz) {
                    for (std::int32_t cx = min_x; cx <= max_x; ++cx) {
                        const int floor_y = std::min(top_y, site.terrain_top(cx, cz));
                        min_y = std::min(min_y, floor_y);
                        if (floor_y < top_y - 2) {
                            ++area;
                        }
                    }
                }
                const int width = std::abs(x - (x + corner_x));
                if (top_y - min_y > 2 && area > width - 2) {
                    new_y = min_y + 1;
                }
            }
            PlacedPiece piece;
            piece.tmpl = std::move(tmpl);
            piece.origin_x = x;
            piece.origin_y = new_y;
            piece.origin_z = z;
            piece.rotation = rotation & 3;
            piece.pivot_x = 0;
            piece.pivot_z = 0;
            piece.ground_delta = 1;
            piece.ignore_air = true;
            pieces.push_back(std::move(piece));
        }

        bool load_cached(const std::string& id, StructureTemplate& out) const {
            // The resolved states belong to the caller's resolver, so the cache key carries
            // the states this type compares and writes.
            static std::unordered_map<std::string, StructureTemplate> cache;
            static std::mutex mutex;
            std::string key = data::input::root() + '|' + id + '|';
            if (resolve_) {
                key += std::to_string(resolve_("minecraft:air")) + ',' +
                    std::to_string(resolve_("minecraft:sand")) + ',' +
                    std::to_string(resolve_("minecraft:gravel")) + ',' +
                    std::to_string(resolve_("minecraft:suspicious_sand")) + ',' +
                    std::to_string(resolve_("minecraft:suspicious_gravel"));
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
        bool cold_ = false;
        float large_probability_ = 0.0f;
        float cluster_probability_ = 0.0f;
    };

} // namespace terila::world::worldgen
