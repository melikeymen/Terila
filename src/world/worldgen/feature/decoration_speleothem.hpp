#pragma once

// Speleothem feature bodies: pointed speleothems, clusters and large cones.
// Included by ore_decoration.hpp after the class definition.

        inline bool OreDecoration::speleo_base(const PointedStates& pointed,
            const std::unordered_set<std::int32_t>& replaceable, std::int32_t state) const {
            return state >= 0 && (state == pointed.base ||
                replaceable.find(state) != replaceable.end());
        }


        inline bool OreDecoration::speleo_pointed(const PointedStates& pointed, std::int32_t state) const {
            if (state < 0) {
                return false;
            }
            for (const std::int32_t id : pointed.states) {
                if (id == state) {
                    return true;
                }
            }
            return false;
        }


        inline void OreDecoration::grow_speleothem(Pass& pass, bool up, int x, int y, int z, int height,
            bool merge, const PointedStates& pointed,
            const std::unordered_set<std::int32_t>& replaceable,
            bool transform_attached) const {
            const int behind_y = y + (up ? -1 : 1);
            if (!speleo_base(pointed, replaceable, current(pass, x, behind_y, z))) {
                return;
            }
            int py = y;
            for (int remaining = height; remaining > 0; --remaining) {
                const bool column_base = remaining == height;
                int thickness = 1;
                if (remaining == 2) {
                    thickness = 2;
                }
                else if (remaining == 1) {
                    thickness = merge ? 4 : 3;
                }
                else if (column_base) {
                    thickness = 0;
                }
                const bool attached = transform_attached && column_base;
                const bool water = current(pass, x, py, z) == pass.view->water;
                const std::int32_t state = pointed.get(up, thickness, water, attached);
                if (state > 0 && writable(pass, x, py, z)) {
                    write(pass, x, py, z, state);
                }
                py += up ? 1 : -1;
            }
        }


        inline void OreDecoration::speleothem(Pass& pass, const SpeleothemFeature& feature, RandomSource& random,
            int x, int y, int z) const {
            const PointedStates& pointed = feature.pointed;
            const bool can_above = speleo_base(pointed, feature.replaceable,
                current(pass, x, y + 1, z));
            const bool can_below = speleo_base(pointed, feature.replaceable,
                current(pass, x, y - 1, z));
            bool up = false;
            if (can_above && can_below) {
                up = !random.next_legacy_boolean();
            }
            else if (can_above) {
                up = false;
            }
            else if (can_below) {
                up = true;
            }
            else {
                return;
            }
            const int root_y = up ? y - 1 : y + 1;
            const auto place_base = [&](int px, int py, int pz) {
                const std::int32_t state = current(pass, px, py, pz);
                if (feature.replaceable.find(state) != feature.replaceable.end() &&
                    writable(pass, px, py, pz)) {
                    write(pass, px, py, pz, pointed.base);
                }
            };
            place_base(x, root_y, z);
            static constexpr int kHorizontal[4] = { 2, 5, 3, 4 };
            for (int index = 0; index < 4; ++index) {
                if (random.next_legacy_float() > feature.chance_directional) {
                    continue;
                }
                const int face = kHorizontal[index];
                const int px1 = x + kFaceDx[face];
                const int pz1 = z + kFaceDz[face];
                place_base(px1, root_y, pz1);
                if (random.next_legacy_float() > feature.chance_radius2) {
                    continue;
                }
                const int face2 = random.next_legacy_int(6);
                const int px2 = px1 + kFaceDx[face2];
                const int py2 = root_y + kFaceDy[face2];
                const int pz2 = pz1 + kFaceDz[face2];
                place_base(px2, py2, pz2);
                if (random.next_legacy_float() > feature.chance_radius3) {
                    continue;
                }
                const int face3 = random.next_legacy_int(6);
                place_base(px2 + kFaceDx[face3], py2 + kFaceDy[face3],
                    pz2 + kFaceDz[face3]);
            }
            int height = 1;
            if (random.next_legacy_float() < feature.chance_taller) {
                const int front_y = y + (up ? 1 : -1);
                const std::int32_t front = current(pass, x, front_y, z);
                if (is_air_state(pass, front) || front == pass.view->water) {
                    height = 2;
                }
            }
            grow_speleothem(pass, up, x, y, z, height, false, pointed,
                feature.replaceable, false);
        }


        inline void OreDecoration::speleothem_selector(Pass& pass, const SelectorFeature& feature,
            RandomSource& random, int x, int y, int z) const {
            if (feature.branches.empty()) {
                return;
            }
            const std::size_t chosen = static_cast<std::size_t>(
                random.next_legacy_int(static_cast<int>(feature.branches.size())));
            const SelectorBranch& branch = feature.branches[chosen];
            static const std::vector<std::uint8_t> no_biomes;
            place_from(pass, branch.modifiers, no_biomes, random, x, y, z,
                [&](int px, int py, int pz) {
                    speleothem(pass, branch.feature, random, px, py, pz);
                });
        }


        inline float OreDecoration::mth_clamped_map_float(float value, float from_min, float from_max,
            float to_min, float to_max) {
            const float factor = (value - from_min) / (from_max - from_min);
            if (factor < 0.0f) {
                return to_min;
            }
            if (factor > 1.0f) {
                return to_max;
            }
            return to_min + factor * (to_max - to_min);
        }


        inline double OreDecoration::mth_clamped_map_double(double value, double from_min,
            double from_max, double to_min, double to_max) {
            const double factor = (value - from_min) / (from_max - from_min);
            if (factor < 0.0) {
                return to_min;
            }
            if (factor > 1.0) {
                return to_max;
            }
            return to_min + factor * (to_max - to_min);
        }


        inline double OreDecoration::speleothem_height_curve(double xz_distance, double speleothem_radius,
            double scale, double bluntness) {
            if (xz_distance < bluntness) {
                xz_distance = bluntness;
            }
            const double r = xz_distance / speleothem_radius * 0.384;
            const double part1 = 0.75 * std::pow(r, 1.3333333333333333);
            const double part2 = std::pow(r, 0.6666666666666666);
            const double part3 = 0.3333333333333333 * std::log(r);
            double relative = scale * (part1 - part2 - part3);
            relative = std::max(relative, 0.0);
            return relative / 0.384 * speleothem_radius;
        }


        inline double OreDecoration::cluster_chance(int x_radius, int z_radius, int dx, int dz,
            const SpeleothemClusterFeature& feature) const {
            const int x_edge = x_radius - std::abs(dx);
            const int z_edge = z_radius - std::abs(dz);
            const int distance = std::min(x_edge, z_edge);
            return static_cast<double>(mth_clamped_map_float(
                static_cast<float>(distance), 0.0f,
                static_cast<float>(feature.max_dist_edge), feature.chance_at_max, 1.0f));
        }


        inline int OreDecoration::cluster_speleo_height(RandomSource& random, int dx, int dz, float density,
            int max_height, const SpeleothemClusterFeature& feature) const {
            if (random.next_legacy_float() > density) {
                return 0;
            }
            const int distance = std::abs(dx) + std::abs(dz);
            const double mapped = mth_clamped_map_double(static_cast<double>(distance), 0.0,
                static_cast<double>(feature.max_dist_center),
                static_cast<double>(max_height) / 2.0, 0.0);
            const float height_mean = static_cast<float>(mapped);
            const float gauss = height_mean + static_cast<float>(
                random.next_gaussian()) * static_cast<float>(feature.height_deviation);
            const float clamped = std::clamp(gauss, 0.0f,
                static_cast<float>(max_height));
            return static_cast<int>(clamped);
        }


        inline int OreDecoration::cluster_max_height(const SpeleothemClusterFeature& feature,
            const ScannedColumn& scanned, int cluster_height) const {
            if (feature.placement_mode != 0 && scanned.has_floor && scanned.has_ceiling) {
                return std::min(cluster_height, scanned.ceiling - scanned.floor - 1);
            }
            return cluster_height;
        }


        inline void OreDecoration::cluster_replace_with_base(Pass& pass, const SpeleothemClusterFeature& feature,
            int x, int y, int z, int count, bool up) const {
            int py = y;
            for (int i = 0; i < count; ++i) {
                const std::int32_t state = current(pass, x, py, z);
                if (feature.replaceable.find(state) == feature.replaceable.end()) {
                    return;
                }
                if (writable(pass, x, py, z)) {
                    write(pass, x, py, z, feature.pointed.base);
                }
                py += up ? 1 : -1;
            }
        }


        inline bool OreDecoration::cluster_adjacent_water(const Pass& pass, int x, int y, int z) const {
            const std::int32_t state = current(pass, x, y, z);
            if (state < 0) {
                return false;
            }
            return state_in_tag("minecraft:base_stone_overworld", state) ||
                state == pass.view->water;
        }


        inline bool OreDecoration::cluster_can_place_pool(const Pass& pass,
            const SpeleothemClusterFeature& feature, int x, int y, int z) const {
            const std::int32_t state = current(pass, x, y, z);
            if (state == pass.view->water || state == feature.pointed.base ||
                speleo_pointed(feature.pointed, state)) {
                return false;
            }
            if (current(pass, x, y + 1, z) == pass.view->water) {
                return false;
            }
            static constexpr int kHorizontal[4] = { 2, 5, 3, 4 };
            for (int index = 0; index < 4; ++index) {
                const int face = kHorizontal[index];
                if (!cluster_adjacent_water(pass, x + kFaceDx[face], y,
                    z + kFaceDz[face])) {
                    return false;
                }
            }
            return cluster_adjacent_water(pass, x, y - 1, z);
        }


        inline void OreDecoration::speleothem_cluster(Pass& pass, const SpeleothemClusterFeature& feature,
            RandomSource& random, int x, int y, int z) const {
            const std::int32_t origin = current(pass, x, y, z);
            if (!(is_air_state(pass, origin) || origin == pass.view->water)) {
                return;
            }
            const int cluster_height = feature.height.sample(random);
            const float wetness = feature.wetness.sample(random);
            const float density = feature.density.sample(random);
            const int x_radius = feature.radius.sample(random);
            const int z_radius = feature.radius.sample(random);
            const auto can_place = [&](std::int32_t state) {
                if (state < 0) {
                    return false;
                }
                if (is_air_state(pass, state)) {
                    return true;
                }
                return feature.allow_water && state == pass.view->water;
            };
            const auto valid_edge = [&](std::int32_t state) {
                return state >= 0 && !is_air_state(pass, state) &&
                    state != pass.view->water;
            };
            for (int dx = -x_radius; dx <= x_radius; ++dx) {
                for (int dz = -z_radius; dz <= z_radius; ++dz) {
                    const double chance = cluster_chance(x_radius, z_radius, dx, dz,
                        feature);
                    cluster_column(pass, feature, random, x + dx, y, z + dz, dx, dz,
                        wetness, chance, cluster_height, density, can_place,
                        valid_edge);
                }
            }
        }


        inline bool OreDecoration::large_suitable(const LargeSpeleothemShape& shape,
            const LargeSpeleothemFeature& feature) {
            return shape.radius >= feature.min_radius_for_wind &&
                shape.bluntness >= static_cast<double>(feature.min_bluntness_for_wind);
        }


        inline int OreDecoration::large_height_at(const LargeSpeleothemShape& shape,
            float check_radius) {
            return static_cast<int>(speleothem_height_curve(
                static_cast<double>(check_radius), static_cast<double>(shape.radius),
                shape.scale, shape.bluntness));
        }


        inline bool OreDecoration::large_circle_embedded(const Pass& pass, int cx, int cy, int cz,
            int xz_radius) const {
            const auto empty_liquid = [&](std::int32_t state) {
                return state < 0 || is_air_state(pass, state) ||
                    state == pass.view->water || state == pass.view->lava;
            };
            if (empty_liquid(current(pass, cx, cy, cz))) {
                return false;
            }
            const float increment = 6.0f / static_cast<float>(xz_radius);
            const float limit = static_cast<float>(3.14159265358979323846 * 2.0);
            for (float angle = 0.0f; angle < limit; angle += increment) {
                const int dx = static_cast<int>(mth_cos_exact(
                    static_cast<double>(angle)) * static_cast<float>(xz_radius));
                const int dz = static_cast<int>(mth_sin_exact(
                    static_cast<double>(angle)) * static_cast<float>(xz_radius));
                if (empty_liquid(current(pass, cx + dx, cy, cz + dz))) {
                    return false;
                }
            }
            return true;
        }


        inline bool OreDecoration::large_move_back(Pass& pass, const LargeSpeleothemShape& shape,
            const WindOffset& wind, int& root_x, int& root_y, int& root_z,
            int& radius) const {
            while (radius > 1) {
                int nx = root_x;
                int ny = root_y;
                int nz = root_z;
                const int max_tries = std::min(10, large_height_at(
                    LargeSpeleothemShape{ shape.pointing_up, root_x, root_y, root_z,
                        radius, shape.bluntness, shape.scale }, 0.0f));
                for (int i = 0; i < max_tries; ++i) {
                    if (current(pass, nx, ny, nz) == pass.view->lava) {
                        return false;
                    }
                    int wx = 0;
                    int wz = 0;
                    wind.apply(nx, ny, nz, wx, wz);
                    if (large_circle_embedded(pass, wx, ny, wz, radius)) {
                        root_x = nx;
                        root_y = ny;
                        root_z = nz;
                        return true;
                    }
                    ny += shape.pointing_up ? -1 : 1;
                }
                radius /= 2;
            }
            return false;
        }


        inline void OreDecoration::large_place_blocks(Pass& pass, const LargeSpeleothemFeature& feature,
            const LargeSpeleothemShape& shape, RandomSource& random,
            const WindOffset& wind) const {
            for (int dx = -shape.radius; dx <= shape.radius; ++dx) {
                for (int dz = -shape.radius; dz <= shape.radius; ++dz) {
                    const float current_radius = static_cast<float>(std::sqrt(
                        static_cast<double>(dx * dx + dz * dz)));
                    if (current_radius > static_cast<float>(shape.radius)) {
                        continue;
                    }
                    int height = large_height_at(shape, current_radius);
                    if (height <= 0) {
                        continue;
                    }
                    if (static_cast<double>(random.next_legacy_float()) < 0.2) {
                        const float r = random.next_legacy_float() *
                            (1.0f - 0.8f) + 0.8f;
                        height = static_cast<int>(static_cast<float>(height) * r);
                    }
                    const int px = shape.root_x + dx;
                    int py = shape.root_y;
                    const int pz = shape.root_z + dz;
                    bool out_of_stone = false;
                    int max_y = std::numeric_limits<int>::max();
                    if (shape.pointing_up) {
                        int top = pass.view->min_y;
                        for (int wy = pass.view->world_top - 1;
                            wy >= pass.view->min_y; --wy) {
                            const std::int32_t state = current(pass, px, wy, pz);
                            if (state >= 0 && !is_air_state(pass, state)) {
                                top = wy + 1;
                                break;
                            }
                        }
                        max_y = top;
                    }
                    for (int i = 0; i < height && py < max_y; ++i) {
                        int wx = 0;
                        int wz = 0;
                        wind.apply(px, py, pz, wx, wz);
                        const std::int32_t state = current(pass, wx, py, wz);
                        if (is_air_state(pass, state) || state == pass.view->water ||
                            state == pass.view->lava) {
                            out_of_stone = true;
                            if (writable(pass, wx, py, wz)) {
                                write(pass, wx, py, wz, feature.pointed.base);
                            }
                        }
                        else if (out_of_stone && state_in_tag(
                            "minecraft:base_stone_overworld", state)) {
                            break;
                        }
                        py += shape.pointing_up ? 1 : -1;
                    }
                }
            }
        }


        inline void OreDecoration::large_speleothem(Pass& pass, const LargeSpeleothemFeature& feature,
            RandomSource& random, int x, int y, int z) const {
            const std::int32_t origin = current(pass, x, y, z);
            if (!(is_air_state(pass, origin) || origin == pass.view->water)) {
                return;
            }
            const auto inside = [&](std::int32_t state) {
                return state >= 0 && (is_air_state(pass, state) ||
                    state == pass.view->water);
            };
            const auto valid_edge = [&](std::int32_t state) {
                if (state < 0) {
                    return false;
                }
                if (state == feature.pointed.base ||
                    feature.replaceable.find(state) != feature.replaceable.end()) {
                    return true;
                }
                return state == pass.view->lava;
            };
            ScannedColumn column;
            if (!scan_column(pass, x, y, z, feature.search_range, inside, valid_edge,
                column)) {
                return;
            }
            if (!column.has_floor || !column.has_ceiling ||
                column.ceiling - column.floor - 1 < 4) {
                return;
            }
            const int height = column.ceiling - column.floor - 1;
            const int max_based = static_cast<int>(static_cast<float>(height) *
                feature.max_radius_ratio);
            const int max_radius = std::clamp(max_based, feature.column_radius.min,
                feature.column_radius.max);
            const int radius = random.next_legacy_int(max_radius -
                feature.column_radius.min + 1) + feature.column_radius.min;
            LargeSpeleothemShape stalactite;
            stalactite.pointing_up = false;
            stalactite.root_x = x;
            stalactite.root_y = column.ceiling - 1;
            stalactite.root_z = z;
            stalactite.radius = radius;
            stalactite.bluntness = static_cast<double>(
                feature.stalactite_bluntness.sample(random));
            stalactite.scale = static_cast<double>(feature.height_scale.sample(random));
            LargeSpeleothemShape stalagmite;
            stalagmite.pointing_up = true;
            stalagmite.root_x = x;
            stalagmite.root_y = column.floor + 1;
            stalagmite.root_z = z;
            stalagmite.radius = radius;
            stalagmite.bluntness = static_cast<double>(
                feature.stalagmite_bluntness.sample(random));
            stalagmite.scale = static_cast<double>(feature.height_scale.sample(random));
            WindOffset wind;
            if (large_suitable(stalactite, feature) &&
                large_suitable(stalagmite, feature)) {
                wind.origin_y = y;
                wind.active = true;
                wind.max_offset = 16 - radius;
                const float speed = feature.wind_speed.sample(random);
                const float direction = random.next_legacy_float() *
                    static_cast<float>(3.14159265358979323846);
                const float cos_value = mth_cos_exact(static_cast<double>(direction));
                const float sin_value = mth_sin_exact(static_cast<double>(direction));
                wind.x = static_cast<double>(cos_value * speed);
                wind.z = static_cast<double>(sin_value * speed);
            }
            int stalactite_x = stalactite.root_x;
            int stalactite_y = stalactite.root_y;
            int stalactite_z = stalactite.root_z;
            int stalactite_radius = stalactite.radius;
            const bool stalactite_ok = large_move_back(pass, stalactite, wind,
                stalactite_x, stalactite_y, stalactite_z, stalactite_radius);
            int stalagmite_x = stalagmite.root_x;
            int stalagmite_y = stalagmite.root_y;
            int stalagmite_z = stalagmite.root_z;
            int stalagmite_radius = stalagmite.radius;
            const bool stalagmite_ok = large_move_back(pass, stalagmite, wind,
                stalagmite_x, stalagmite_y, stalagmite_z, stalagmite_radius);
            if (stalactite_ok) {
                stalactite.root_x = stalactite_x;
                stalactite.root_y = stalactite_y;
                stalactite.root_z = stalactite_z;
                stalactite.radius = stalactite_radius;
                large_place_blocks(pass, feature, stalactite, random, wind);
            }
            if (stalagmite_ok) {
                stalagmite.root_x = stalagmite_x;
                stalagmite.root_y = stalagmite_y;
                stalagmite.root_z = stalagmite_z;
                stalagmite.radius = stalagmite_radius;
                large_place_blocks(pass, feature, stalagmite, random, wind);
            }
        }

