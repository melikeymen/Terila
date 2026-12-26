#pragma once

// Ruined portals are placed from whole templates instead of being assembled from pools.
// The game picks a rotation and a mirror, lays the template at the first block of the site
// chunk around its own pivot, measures the center of the turned bounding box against the
// world surface and then walks down until three of the four bottom corners stand on opaque
// ground. The template ignores air and structure blocks, so a portal never cuts a hole in
// the terrain it stands on.

#include "world/worldgen/structures/site.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    class RuinedPortalType {
    public:
        RuinedPortalType(StructureSpread spread, std::vector<StructureTemplate> shapes,
            std::vector<int> biomes)
            : spread_(std::move(spread)), shapes_(std::move(shapes)),
              biomes_(std::move(biomes)) {
            for (const StructureTemplate& shape : shapes_) {
                const std::int32_t span = std::max(shape.size_x, shape.size_z);
                reach_chunks_ = std::max(reach_chunks_, (span / 2 + 16) / 16 + 2);
            }
        }

        const StructureSpread& spread() const { return spread_; }

        std::int32_t reach_chunks() const { return reach_chunks_; }

        // A ruined portal names no terrain adaptation in the data, so it gets none.
        TerrainAdaptation adaptation() const { return TerrainAdaptation::None; }

        bool wants(const SiteQuery& site) const {
            if (shapes_.empty()) {
                return false;
            }
            if (site.ground < site.sea_level) {
                return false;
            }
            return site_in_biomes(site, biomes_);
        }

        StructurePlan plan(const SiteQuery& site) const {
            if (shapes_.empty()) {
                return StructurePlan{};
            }
            LegacyRandom random;
            random.set_large_feature_seed(static_cast<std::int64_t>(site.seed),
                site.chunk_x, site.chunk_z);
            // The setup roll and its air-pocket roll happen before the template pick.
            random.next_float();
            random.next_float();

            bool giant = false;
            std::size_t pool_size = shapes_.size();
            if (shapes_.size() > 10 && random.next_float() < 0.05f) {
                giant = true;
                pool_size = shapes_.size() - 10;
            }
            const int rotation = random.next_int(4);
            const int mirror = random.next_float() < 0.5f ? 0 : 2;
            std::size_t first = 0;
            if (giant) {
                first = 10;
            }
            else if (shapes_.size() > 10) {
                pool_size = 10;
            }
            const std::size_t picked = first +
                static_cast<std::size_t>(random.next_int(static_cast<int>(pool_size)));
            const StructureTemplate& tmpl = shapes_[picked];

            const std::int32_t pivot_x = tmpl.size_x / 2;
            const std::int32_t pivot_z = tmpl.size_z / 2;
            const std::int32_t base_x = site.origin_x;
            const std::int32_t base_z = site.origin_z;
            const BeardBox box = piece_box(base_x, 0, base_z, rotation, mirror, pivot_x,
                pivot_z, tmpl.size_x, tmpl.size_y, tmpl.size_z);
            const std::int32_t center_x = (box.min_x + box.max_x) / 2;
            const std::int32_t center_z = (box.min_z + box.max_z) / 2;
            const int surface_y = site.world_surface_first_free
                ? site.world_surface_first_free(center_x, center_z) - 1
                : site.ground;
            const int min_y = -64 + 15;
            const auto opaque = [&site](int x, int y, int z) {
                if (site.world_opaque_at) {
                    return site.world_opaque_at(x, y, z);
                }
                return site.terrain_top ? y <= site.terrain_top(x, z) : false;
            };
            const std::int32_t corner_x[4] = { box.min_x, box.max_x, box.min_x, box.max_x };
            const std::int32_t corner_z[4] = { box.min_z, box.min_z, box.max_z, box.max_z };
            int projected_y = surface_y;
            for (; projected_y > min_y; --projected_y) {
                int corners_on_ground = 0;
                for (int corner = 0; corner < 4; ++corner) {
                    if (opaque(corner_x[corner], projected_y, corner_z[corner])) {
                        ++corners_on_ground;
                        if (corners_on_ground == 3) {
                            break;
                        }
                    }
                }
                if (corners_on_ground >= 3) {
                    break;
                }
            }
            PieceView piece = whole_piece(tmpl, base_x, projected_y, base_z, rotation, mirror,
                pivot_x, pivot_z, true);
            return plan_of(std::vector<PieceView>{ piece });
        }

    private:
        StructureSpread spread_;
        std::vector<StructureTemplate> shapes_;
        std::vector<int> biomes_;
        std::int32_t reach_chunks_ = 2;
    };

} // namespace terila::world::worldgen
