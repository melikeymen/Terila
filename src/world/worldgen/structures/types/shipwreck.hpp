#pragma once

// Shipwrecks ship as whole hulls. A wreck starts at the first block of the site chunk at
// height 90 around the hull pivot (4, 0, 15). The game then lifts it to its resting height:
// a wreck at sea takes the mean first free height over the hull footprint on the ocean
// floor, a beached wreck takes the lowest first free height over the footprint and drops by
// half the hull height and up to two more blocks. Hulls ignore air and structure blocks.

#include "world/worldgen/structures/site.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    class ShipwreckType {
    public:
        ShipwreckType(StructureSpread spread, bool underwater,
            std::vector<StructureTemplate> hulls, std::vector<int> biomes)
            : spread_(std::move(spread)), underwater_(underwater), hulls_(std::move(hulls)),
              biomes_(std::move(biomes)) {
            for (const StructureTemplate& hull : hulls_) {
                const std::int32_t span = std::max(hull.size_x, hull.size_z);
                reach_chunks_ = std::max(reach_chunks_, (span / 2 + 16) / 16 + 2);
            }
        }

        const StructureSpread& spread() const { return spread_; }

        std::int32_t reach_chunks() const { return reach_chunks_; }

        // A shipwreck names no terrain adaptation in the data, so it gets none.
        TerrainAdaptation adaptation() const { return TerrainAdaptation::None; }

        bool wants(const SiteQuery& site) const {
            if (hulls_.empty()) {
                return false;
            }
            if (underwater_ ? (site.ground >= site.sea_level)
                            : (site.ground < site.sea_level)) {
                return false;
            }
            return site_in_biomes(site, biomes_);
        }

        StructurePlan plan(const SiteQuery& site) const {
            if (hulls_.empty()) {
                return StructurePlan{};
            }
            LegacyRandom random;
            random.set_large_feature_seed(static_cast<std::int64_t>(site.seed),
                site.chunk_x, site.chunk_z);
            const int rotation = random.next_int(4);
            const int picked = random.next_int(static_cast<int>(hulls_.size())) % 11;
            std::size_t index = static_cast<std::size_t>(
                random.next_int(static_cast<int>(hulls_.size())));
            (void)picked;
            if (index >= hulls_.size()) {
                index = 0;
            }
            const StructureTemplate& tmpl = hulls_[index];
            const std::int32_t pivot_x = 4;
            const std::int32_t pivot_z = 15;
            const std::int32_t origin_x = site.origin_x;
            const std::int32_t origin_z = site.origin_z;
            const BeardBox box = piece_box(origin_x, 90, origin_z, rotation, 0, pivot_x,
                pivot_z, tmpl.size_x, tmpl.size_y, tmpl.size_z);

            std::int32_t new_y = 90;
            if (underwater_) {
                if (site.ocean_floor_first_free) {
                    std::int64_t sum = 0;
                    int count = 0;
                    for (std::int32_t z = box.min_z; z <= box.max_z; ++z) {
                        for (std::int32_t x = box.min_x; x <= box.max_x; ++x) {
                            sum += site.ocean_floor_first_free(x, z);
                            ++count;
                        }
                    }
                    new_y = count > 0 ? static_cast<std::int32_t>(sum / count) : 90;
                }
            }
            else {
                const auto first_free = [&site](std::int32_t x, std::int32_t z) {
                    if (site.world_surface_first_free) {
                        return site.world_surface_first_free(x, z);
                    }
                    return site.ground + 1;
                };
                std::int32_t min_y = first_free(origin_x, origin_z);
                if (tmpl.size_x * tmpl.size_z != 0) {
                    std::int64_t sum = 0;
                    int count = 0;
                    const std::int32_t corner_x = origin_x + tmpl.size_x - 1;
                    const std::int32_t corner_z = origin_z + tmpl.size_z - 1;
                    for (std::int32_t z = origin_z; z <= corner_z; ++z) {
                        for (std::int32_t x = origin_x; x <= corner_x; ++x) {
                            const int height = first_free(x, z);
                            sum += height;
                            min_y = std::min(min_y, height);
                            ++count;
                        }
                    }
                    const int mean = count > 0 ? static_cast<int>(sum / count) : min_y;
                    if ((tmpl.size_x > 32 || tmpl.size_y > 32)) {
                        new_y = mean;
                    }
                }
                if (tmpl.size_x <= 32 && tmpl.size_y <= 32) {
                    new_y = min_y - tmpl.size_y / 2 - random.next_int(3);
                }
            }
            PieceView piece = whole_piece(tmpl, origin_x, new_y, origin_z, rotation, 0,
                pivot_x, pivot_z, true);
            return plan_of(std::vector<PieceView>{ piece });
        }

    private:
        StructureSpread spread_;
        bool underwater_ = false;
        std::vector<StructureTemplate> hulls_;
        std::vector<int> biomes_;
        std::int32_t reach_chunks_ = 2;
    };

} // namespace terila::world::worldgen
