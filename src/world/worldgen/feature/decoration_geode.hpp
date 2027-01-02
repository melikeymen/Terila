#pragma once

// Geode feature bodies: shell layering and crystal bud placement.
// Included by ore_decoration.hpp after the class definition.

        inline int OreDecoration::geode_distance(int x, int y, int z, int px, int py, int pz) {
            const int dx = x - px;
            const int dy = y - py;
            const int dz = z - pz;
            return dx * dx + dy * dy + dz * dz;
        }


        inline double OreDecoration::geode_inv_sqrt(int value) {
            static constexpr int kTableSize = 4096;
            static const std::array<double, kTableSize> table = [] {
                std::array<double, kTableSize> values{};
                for (int i = 0; i < kTableSize; ++i) {
                    values[static_cast<std::size_t>(i)] =
                        1.0 / std::sqrt(static_cast<double>(i));
                }
                return values;
            }();
            if (value >= 0 && value < kTableSize) {
                return table[static_cast<std::size_t>(value)];
            }
            return 1.0 / std::sqrt(static_cast<double>(value));
        }


        inline // Writes one geode cell when the block there is not in the cannot-replace set. The
        // write zone of the origin still bounds it.
        void OreDecoration::geode_set(Pass& pass, const GeodeFeature& feature, int x, int y, int z,
            std::int32_t state) const {
            if (!writable(pass, x, y, z)) {
                return;
            }
            const std::int32_t here = current(pass, x, y, z);
            if (feature.cannot_replace.find(here) != feature.cannot_replace.end()) {
                return;
            }
            write(pass, x, y, z, state);
        }


        inline // An amethyst geode: rolls the point count, the crack size and the crack flag, picks
        // the cluster points on the positive octant of the anchor, then walks the cube
        // around the anchor in z, y, x order and layers the shell by its summed inverse
        // distance field. The inner layer may become budding amethyst and collect crystal
        // buds, which take the first of the six neighbours that can hold one.
        void OreDecoration::geode(Pass& pass, const GeodeFeature& feature, RandomSource& random, int x, int y,
            int z) const {
            const DecorationView& view = *pass.view;
            struct GeodePoint {
                int x = 0;
                int y = 0;
                int z = 0;
                int offset = 0;
            };
            const int num_points = feature.distribution_points.sample(random);
            const double crack_adjust = static_cast<double>(num_points) /
                static_cast<double>(feature.outer_wall_distance.max);
            const double inner_air = 1.0 / std::sqrt(feature.filling_layer);
            const double innermost_block = 1.0 /
                std::sqrt(feature.inner_layer + crack_adjust);
            const double inner_crust = 1.0 /
                std::sqrt(feature.middle_layer + crack_adjust);
            const double outer_crust = 1.0 /
                std::sqrt(feature.outer_layer + crack_adjust);
            const double crack_size = 1.0 / std::sqrt(feature.base_crack_size +
                random.next_legacy_double() / 2.0 +
                (num_points > 3 ? crack_adjust : 0.0));
            const bool generate_crack =
                static_cast<double>(random.next_legacy_float()) <
                feature.generate_crack_chance;
            std::vector<GeodePoint> points;
            points.reserve(8);
            int invalid_points = 0;
            for (int i = 0; i < num_points; ++i) {
                const int offset_x = feature.outer_wall_distance.sample(random);
                const int offset_y = feature.outer_wall_distance.sample(random);
                const int offset_z = feature.outer_wall_distance.sample(random);
                const int px = x + offset_x;
                const int py = y + offset_y;
                const int pz = z + offset_z;
                const std::int32_t state = current(pass, px, py, pz);
                if (is_air_state(pass, state) ||
                    feature.invalid_blocks.find(state) != feature.invalid_blocks.end()) {
                    if (++invalid_points > feature.invalid_blocks_threshold) {
                        return;
                    }
                }
                points.push_back({ px, py, pz, feature.point_offset.sample(random) });
            }
            std::vector<GeodePoint> crack_points;
            if (generate_crack) {
                const int index = random.next_legacy_int(4);
                const int crack_offset = num_points * 2 + 1;
                if (index == 0) {
                    crack_points.push_back({ x + crack_offset, y + 7, z, 0 });
                    crack_points.push_back({ x + crack_offset, y + 5, z, 0 });
                    crack_points.push_back({ x + crack_offset, y + 1, z, 0 });
                }
                else if (index == 1) {
                    crack_points.push_back({ x, y + 7, z + crack_offset, 0 });
                    crack_points.push_back({ x, y + 5, z + crack_offset, 0 });
                    crack_points.push_back({ x, y + 1, z + crack_offset, 0 });
                }
                else if (index == 2) {
                    crack_points.push_back({ x + crack_offset, y + 7, z + crack_offset, 0 });
                    crack_points.push_back({ x + crack_offset, y + 5, z + crack_offset, 0 });
                    crack_points.push_back({ x + crack_offset, y + 1, z + crack_offset, 0 });
                }
                else {
                    crack_points.push_back({ x, y + 7, z, 0 });
                    crack_points.push_back({ x, y + 5, z, 0 });
                    crack_points.push_back({ x, y + 1, z, 0 });
                }
            }
            std::vector<GeodePoint> potential;
            const int min_x = x + feature.min_gen_offset;
            const int max_x = x + feature.max_gen_offset;
            const int min_y = y + feature.min_gen_offset;
            const int max_y = y + feature.max_gen_offset;
            const int min_z = z + feature.min_gen_offset;
            const int max_z = z + feature.max_gen_offset;
            const int nx = max_x - min_x + 1;
            const int ny = max_y - min_y + 1;
            const int nz = max_z - min_z + 1;
            std::vector<float> noise;
            geode_noise_.sample_box(min_x, min_y, min_z, nx, ny, nz, noise);
            std::size_t noise_index = 0;
            for (int pz = min_z; pz <= max_z; ++pz) {
                for (int py = min_y; py <= max_y; ++py) {
                    for (int px = min_x; px <= max_x; ++px) {
                        const double noise_offset = static_cast<double>(
                            noise[noise_index++]) * feature.noise_multiplier;
                        double shell = 0.0;
                        for (const auto& point : points) {
                            shell += geode_inv_sqrt(
                                geode_distance(px, py, pz, point.x, point.y, point.z) +
                                point.offset) + noise_offset;
                        }
                        if (shell < outer_crust) {
                            continue;
                        }
                        if (shell >= inner_air) {
                            geode_set(pass, feature, px, py, pz, feature.filling);
                        }
                        else {
                            double crack = 0.0;
                            for (const auto& point : crack_points) {
                                crack += geode_inv_sqrt(
                                    geode_distance(px, py, pz, point.x, point.y, point.z) +
                                    feature.crack_point_offset) + noise_offset;
                            }
                            if (generate_crack && crack >= crack_size) {
                                geode_set(pass, feature, px, py, pz, view.air);
                            }
                            else if (shell >= innermost_block) {
                                const bool alternate =
                                    static_cast<double>(random.next_legacy_float()) <
                                    feature.alternate_layer0_chance;
                                geode_set(pass, feature, px, py, pz,
                                    alternate ? feature.alternate_inner : feature.inner);
                                if ((!feature.placements_require_alternate || alternate) &&
                                    static_cast<double>(random.next_legacy_float()) <
                                        feature.potential_placements_chance) {
                                    potential.push_back({ px, py, pz, 0 });
                                }
                            }
                            else if (shell >= inner_crust) {
                                geode_set(pass, feature, px, py, pz, feature.middle);
                            }
                            else if (shell >= outer_crust) {
                                geode_set(pass, feature, px, py, pz, feature.outer);
                            }
                        }
                    }
                }
            }
            static constexpr int kDirections[6][3] = {
                { 0, -1, 0 }, { 0, 1, 0 }, { 0, 0, -1 },
                { 0, 0, 1 }, { -1, 0, 0 }, { 1, 0, 0 } };
            for (const auto& crystal : potential) {
                const int choice = random.next_legacy_int(
                    static_cast<int>(feature.buds.size()));
                const GeodeBud& bud = feature.buds[static_cast<std::size_t>(choice)];
                for (int face = 0; face < 6; ++face) {
                    const int px = crystal.x + kDirections[face][0];
                    const int py = crystal.y + kDirections[face][1];
                    const int pz = crystal.z + kDirections[face][2];
                    const std::int32_t place_state = current(pass, px, py, pz);
                    const bool waterlogged = place_state == view.water;
                    if (is_air_state(pass, place_state) || place_state == view.water) {
                        geode_set(pass, feature, px, py, pz,
                            bud.states[face][waterlogged ? 1 : 0]);
                        break;
                    }
                }
            }
        }

