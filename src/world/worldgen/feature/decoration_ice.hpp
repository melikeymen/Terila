#pragma once

// Ice feature bodies: ice spikes, icebergs and crevasses.
// Included by ore_decoration.hpp after the class definition.

        inline void OreDecoration::spike(Pass& pass, const SpikeFeature& feature, RandomSource& random, int x, int y,
            int z) const {
            const DecorationView& view = *pass.view;
            while (current(pass, x, y, z) == view.air && y > view.min_y + 2) {
                --y;
            }
            if (!feature.can_place_on.matches(pass, x, y, z)) {
                return;
            }
            y += random.next_legacy_int(4);
            const int height = random.next_legacy_int(4) + 7;
            int width = height / 4 + random.next_legacy_int(2);
            if (width > 1 && random.next_legacy_int(60) == 0) {
                y += 10 + random.next_legacy_int(30);
            }
            for (int y_off = 0; y_off < height; ++y_off) {
                const float scale = (1.0f - static_cast<float>(y_off) /
                    static_cast<float>(height)) * static_cast<float>(width);
                const int new_width = static_cast<int>(std::ceil(scale));
                for (int xo = -new_width; xo <= new_width; ++xo) {
                    const float dx = static_cast<float>(std::abs(xo)) - 0.25f;
                    for (int zo = -new_width; zo <= new_width; ++zo) {
                        const float dz = static_cast<float>(std::abs(zo)) - 0.25f;
                        const bool inside = (xo == 0 && zo == 0) ||
                            !(dx * dx + dz * dz > scale * scale);
                        if (!inside) {
                            continue;
                        }
                        const bool boundary = xo == -new_width || xo == new_width ||
                            zo == -new_width || zo == new_width;
                        if (boundary && random.next_legacy_float() > 0.75f) {
                            continue;
                        }
                        const std::int32_t state = current(pass, x + xo, y + y_off, z + zo);
                        if (is_air_state(pass, state) ||
                            feature.can_replace.matches(pass, x + xo, y + y_off, z + zo)) {
                            if (writable(pass, x + xo, y + y_off, z + zo)) {
                                write(pass, x + xo, y + y_off, z + zo, feature.state);
                            }
                        }
                        if (y_off != 0 && new_width > 1) {
                            const std::int32_t below_state =
                                current(pass, x + xo, y - y_off, z + zo);
                            if (is_air_state(pass, below_state) ||
                                feature.can_replace.matches(pass, x + xo, y - y_off, z + zo)) {
                                if (writable(pass, x + xo, y - y_off, z + zo)) {
                                    write(pass, x + xo, y - y_off, z + zo, feature.state);
                                }
                            }
                        }
                    }
                }
            }
            int pillar_width = std::clamp(width - 1, 0, 1);
            for (int xo = -pillar_width; xo <= pillar_width; ++xo) {
                for (int zo = -pillar_width; zo <= pillar_width; ++zo) {
                    int cursor_y = y - 1;
                    int run_length = 50;
                    if (std::abs(xo) == 1 && std::abs(zo) == 1) {
                        run_length = random.next_legacy_int(5);
                    }
                    while (cursor_y > 50) {
                        const std::int32_t state = current(pass, x + xo, cursor_y, z + zo);
                        if (!is_air_state(pass, state) &&
                            state != feature.state &&
                            !feature.can_replace.matches(pass, x + xo, cursor_y, z + zo)) {
                            break;
                        }
                        if (writable(pass, x + xo, cursor_y, z + zo)) {
                            write(pass, x + xo, cursor_y, z + zo, feature.state);
                        }
                        --cursor_y;
                        if (--run_length <= 0) {
                            cursor_y -= random.next_legacy_int(5) + 1;
                            run_length = random.next_legacy_int(5);
                        }
                    }
                }
            }
        }


        inline bool OreDecoration::iceberg_state(const IcebergFeature& feature, std::int32_t state) const {
            return state == feature.packed_ice || state == feature.blue_ice ||
                state == feature.snow_block;
        }


        inline double OreDecoration::iceberg_ellipse_distance(int xo, int zo, int ox, int oz, int a, int c,
            double angle) const {
            const double dx = static_cast<double>(xo - ox);
            const double dz = static_cast<double>(zo - oz);
            return std::pow((dx * std::cos(angle) - dz * std::sin(angle)) /
                static_cast<double>(a), 2.0) +
                std::pow((dx * std::sin(angle) + dz * std::cos(angle)) /
                    static_cast<double>(c), 2.0) - 1.0;
        }


        inline double OreDecoration::iceberg_circle_distance(int xo, int zo, int radius,
            RandomSource& random) const {
            const float offset = 10.0f * std::clamp(random.next_legacy_float(), 0.2f, 0.8f) /
                static_cast<float>(radius);
            return static_cast<double>(offset) +
                std::pow(static_cast<double>(xo), 2.0) +
                std::pow(static_cast<double>(zo), 2.0) -
                std::pow(static_cast<double>(radius), 2.0);
        }


        inline int OreDecoration::iceberg_radius_round(RandomSource& random, int y_off, int height,
            int width) const {
            const float k = 3.5f - random.next_legacy_float();
            float scale = (1.0f - static_cast<float>(std::pow(
                static_cast<double>(y_off), 2.0)) /
                (static_cast<float>(height) * k)) * static_cast<float>(width);
            if (height > 15 + random.next_legacy_int(5)) {
                const int threshold = 3 + random.next_legacy_int(6);
                const int temp_y = y_off < threshold ? y_off / 2 : y_off;
                scale = (1.0f - static_cast<float>(temp_y) /
                    (static_cast<float>(height) * k * 0.4f)) * static_cast<float>(width);
            }
            return static_cast<int>(std::ceil(scale / 2.0f));
        }


        inline int OreDecoration::iceberg_radius_ellipse(int y_off, int height, int width) const {
            const float k = 1.0f;
            const float scale = (1.0f - static_cast<float>(std::pow(
                static_cast<double>(y_off), 2.0)) /
                (static_cast<float>(height) * k)) * static_cast<float>(width);
            return static_cast<int>(std::ceil(scale / 2.0f));
        }


        inline int OreDecoration::iceberg_radius_steep(RandomSource& random, int y_off, int height,
            int width) const {
            const float k = 1.0f + random.next_legacy_float() / 2.0f;
            const float scale = (1.0f - static_cast<float>(y_off) /
                (static_cast<float>(height) * k)) * static_cast<float>(width);
            return static_cast<int>(std::ceil(scale / 2.0f));
        }


        inline int OreDecoration::iceberg_ellipse_c(int y_off, int height, int shape_c) const {
            int c = shape_c;
            if (y_off > 0 && height - y_off <= 3) {
                c = shape_c - (4 - (height - y_off));
            }
            return c;
        }


        inline void OreDecoration::iceberg_block(Pass& pass, const IcebergFeature& feature, RandomSource& random,
            int ox, int oy, int oz, int height, int xo, int y_off, int zo, int radius, int a,
            bool ellipse, int shape_c, double angle, bool snow_on_top) const {
            const DecorationView& view = *pass.view;
            const double distance = ellipse
                ? iceberg_ellipse_distance(xo, zo, 0, 0, a,
                    iceberg_ellipse_c(y_off, height, shape_c), angle)
                : iceberg_circle_distance(xo, zo, radius, random);
            if (distance >= 0.0) {
                return;
            }
            const int px = ox + xo;
            const int py = oy + y_off;
            const int pz = oz + zo;
            const double compare = ellipse ? -0.5
                : static_cast<double>(-6 - random.next_legacy_int(3));
            if (distance > compare && random.next_legacy_double() > 0.9) {
                return;
            }
            const std::int32_t state = current(pass, px, py, pz);
            if (state != view.air && state != feature.snow_block &&
                state != feature.ice_block && state != view.water) {
                return;
            }
            const bool randomness = !ellipse || random.next_legacy_double() > 0.05;
            const int divisor = ellipse ? 3 : 2;
            const int h_diff = height - y_off;
            if (snow_on_top && state != view.water &&
                static_cast<double>(h_diff) <=
                    static_cast<double>(random.next_legacy_int(std::max(1, height / divisor))) +
                        static_cast<double>(height) * 0.6 &&
                randomness) {
                if (writable(pass, px, py, pz)) {
                    write(pass, px, py, pz, feature.snow_block);
                }
            }
            else if (writable(pass, px, py, pz)) {
                write(pass, px, py, pz, feature.state);
            }
        }


        inline void OreDecoration::iceberg_smooth(Pass& pass, const IcebergFeature& feature, int ox, int oy, int oz,
            int width, int height, bool ellipse, int shape_a) const {
            const DecorationView& view = *pass.view;
            const int a = ellipse ? shape_a : width / 2;
            for (int x = -a; x <= a; ++x) {
                for (int z = -a; z <= a; ++z) {
                    for (int y_off = 0; y_off <= height; ++y_off) {
                        const int px = ox + x;
                        const int py = oy + y_off;
                        const int pz = oz + z;
                        const std::int32_t state = current(pass, px, py, pz);
                        if (!iceberg_state(feature, state) && state != feature.snow_layer) {
                            continue;
                        }
                        if (current(pass, px, py - 1, pz) == view.air) {
                            if (writable(pass, px, py, pz)) {
                                write(pass, px, py, pz, view.air);
                            }
                            if (writable(pass, px, py + 1, pz)) {
                                write(pass, px, py + 1, pz, view.air);
                            }
                        }
                        else if (iceberg_state(feature, state)) {
                            int counter = 0;
                            if (!iceberg_state(feature, current(pass, px - 1, py, pz))) {
                                ++counter;
                            }
                            if (!iceberg_state(feature, current(pass, px + 1, py, pz))) {
                                ++counter;
                            }
                            if (!iceberg_state(feature, current(pass, px, py, pz - 1))) {
                                ++counter;
                            }
                            if (!iceberg_state(feature, current(pass, px, py, pz + 1))) {
                                ++counter;
                            }
                            if (counter >= 3 && writable(pass, px, py, pz)) {
                                write(pass, px, py, pz, view.air);
                            }
                        }
                    }
                }
            }
        }


        inline void OreDecoration::iceberg_carve(Pass& pass, const IcebergFeature& feature, int radius, int y_off,
            int ox, int oy, int oz, bool under_water, double angle, int local_x, int local_z,
            int shape_a, int shape_c) const {
            const DecorationView& view = *pass.view;
            const int a = radius + 1 + shape_a / 3;
            const int c = std::min(radius - 3, 3) + shape_c / 2 - 1;
            for (int xo = -a; xo < a; ++xo) {
                for (int zo = -a; zo < a; ++zo) {
                    const double distance =
                        iceberg_ellipse_distance(xo, zo, local_x, local_z, a, c, angle);
                    if (distance >= 0.0) {
                        continue;
                    }
                    const int px = ox + xo;
                    const int py = oy + y_off;
                    const int pz = oz + zo;
                    const std::int32_t state = current(pass, px, py, pz);
                    if (iceberg_state(feature, state) || state == feature.snow_block) {
                        if (under_water) {
                            if (writable(pass, px, py, pz)) {
                                write(pass, px, py, pz, view.water);
                            }
                        }
                        else {
                            if (writable(pass, px, py, pz)) {
                                write(pass, px, py, pz, view.air);
                            }
                            if (current(pass, px, py + 1, pz) == feature.snow_layer &&
                                writable(pass, px, py + 1, pz)) {
                                write(pass, px, py + 1, pz, view.air);
                            }
                        }
                    }
                }
            }
        }


        inline void OreDecoration::iceberg_cutout(Pass& pass, const IcebergFeature& feature, RandomSource& random,
            int width, int height, int ox, int oy, int oz, bool ellipse, int shape_a,
            double angle, int shape_c) const {
            const DecorationView& view = *pass.view;
            (void)view;
            const int sign_x = random.next_legacy_boolean() ? -1 : 1;
            const int sign_z = random.next_legacy_boolean() ? -1 : 1;
            int x_off = random.next_legacy_int(std::max(width / 2 - 2, 1));
            if (random.next_legacy_boolean()) {
                x_off = width / 2 + 1 - random.next_legacy_int(
                    std::max(width - width / 2 - 1, 1));
            }
            int z_off = random.next_legacy_int(std::max(width / 2 - 2, 1));
            if (random.next_legacy_boolean()) {
                z_off = width / 2 + 1 - random.next_legacy_int(
                    std::max(width - width / 2 - 1, 1));
            }
            if (ellipse) {
                x_off = z_off = random.next_legacy_int(std::max(shape_a - 5, 1));
            }
            const int local_x = sign_x * x_off;
            const int local_z = sign_z * z_off;
            const double carve_angle = ellipse ? angle + 3.141592653589793
                : random.next_legacy_double() * 2.0 * 3.141592653589793;
            for (int y_off = 0; y_off < height - 3; ++y_off) {
                const int radius = iceberg_radius_round(random, y_off, height, width);
                iceberg_carve(pass, feature, radius, y_off, ox, oy, oz, false, carve_angle,
                    local_x, local_z, shape_a, shape_c);
            }
            int y_off = -1;
            while (y_off > -height + random.next_legacy_int(5)) {
                const int radius = iceberg_radius_steep(random, -y_off, height, width);
                iceberg_carve(pass, feature, radius, y_off, ox, oy, oz, true, carve_angle,
                    local_x, local_z, shape_a, shape_c);
                --y_off;
            }
        }


        inline void OreDecoration::iceberg(Pass& pass, const IcebergFeature& feature, RandomSource& random, int x,
            int y, int z) const {
            (void)y;
            const int oy = pass.view->sea_level;
            const bool snow_on_top = random.next_legacy_double() > 0.7;
            const double shape_angle = random.next_legacy_double() * 2.0 * 3.141592653589793;
            const int shape_a = 11 - random.next_legacy_int(5);
            const int shape_c = 3 + random.next_legacy_int(3);
            const bool ellipse = random.next_legacy_double() > 0.7;
            int over_water = ellipse ? random.next_legacy_int(6) + 6
                : random.next_legacy_int(15) + 3;
            if (!ellipse && random.next_legacy_double() > 0.9) {
                over_water += random.next_legacy_int(19) + 7;
            }
            const int under_water = std::min(over_water + random.next_legacy_int(11), 18);
            const int width = std::min(over_water + random.next_legacy_int(7) -
                random.next_legacy_int(5), 11);
            const int a = ellipse ? shape_a : 11;
            for (int xo = -a; xo < a; ++xo) {
                for (int zo = -a; zo < a; ++zo) {
                    for (int y_off = 0; y_off < over_water; ++y_off) {
                        const int radius = ellipse
                            ? iceberg_radius_ellipse(y_off, over_water, width)
                            : iceberg_radius_round(random, y_off, over_water, width);
                        if (ellipse || xo < radius) {
                            iceberg_block(pass, feature, random, x, oy, z, over_water, xo,
                                y_off, zo, radius, a, ellipse, shape_c, shape_angle,
                                snow_on_top);
                        }
                    }
                }
            }
            iceberg_smooth(pass, feature, x, oy, z, width, over_water, ellipse, shape_a);
            for (int xo = -a; xo < a; ++xo) {
                for (int zo = -a; zo < a; ++zo) {
                    for (int y_off = -1; y_off > -under_water; --y_off) {
                        const int new_a = ellipse
                            ? static_cast<int>(std::ceil(static_cast<float>(a) * (1.0f -
                                static_cast<float>(std::pow(static_cast<double>(y_off), 2.0)) /
                                    (static_cast<float>(under_water) * 8.0f))))
                            : a;
                        const int radius = iceberg_radius_steep(random, -y_off, under_water,
                            width);
                        if (xo < radius) {
                            iceberg_block(pass, feature, random, x, oy, z, under_water, xo,
                                y_off, zo, radius, new_a, ellipse, shape_c, shape_angle,
                                snow_on_top);
                        }
                    }
                }
            }
            const bool do_cutout = ellipse ? random.next_legacy_double() > 0.1
                : random.next_legacy_double() > 0.7;
            if (do_cutout) {
                iceberg_cutout(pass, feature, random, width, over_water, x, oy, z, ellipse,
                    shape_a, shape_angle, shape_c);
            }
        }


        inline std::int64_t OreDecoration::column_key(int x, int z) {
            return static_cast<std::int64_t>(
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
                static_cast<std::uint32_t>(z));
        }


        inline const std::array<std::array<int, 2>, 4>& OreDecoration::crevasse_directions() {
            static const std::array<std::array<int, 2>, 4> directions = {
                { { 0, -1 }, { 1, 0 }, { 0, 1 }, { -1, 0 } }
            };
            return directions;
        }


        inline const OreDecoration::CrevasseColumn* OreDecoration::find_crevasse_column(
            const std::unordered_map<std::int64_t, CrevasseColumn>& columns, int x, int z) const {
            const auto found = columns.find(column_key(x, z));
            return found == columns.end() ? nullptr : &found->second;
        }


        inline bool OreDecoration::find_crevasse_surface(const Pass& pass, const CrevasseFeature& feature, int x,
            int center_y, int z, int search_range, CrevasseSurface& out) const {
            const DecorationView& view = *pass.view;
            const int start_y = center_y + search_range / 2;
            bool above_empty = is_air_state(pass, current(pass, x, start_y + 1, z));
            const int min_y = std::max(view.min_y, start_y - search_range);
            for (int y = start_y; y >= min_y; --y) {
                const std::int32_t state = current(pass, x, y, z);
                if (above_empty && feature.carvable_blocks.matches(pass, x, y, z)) {
                    out = { x, y, z, state };
                    return true;
                }
                above_empty = is_air_state(pass, state);
            }
            return false;
        }


        inline bool OreDecoration::crevasse_has_steep_neighbor(
            const std::unordered_map<std::int64_t, CrevasseColumn>& columns,
            const CrevasseColumn& column) const {
            for (const auto& direction : crevasse_directions()) {
                const CrevasseColumn* neighbor =
                    find_crevasse_column(columns, column.x + direction[0], column.z + direction[1]);
                if (neighbor != nullptr && std::abs(column.y - neighbor->y) > 1) {
                    return true;
                }
            }
            return false;
        }


        inline void OreDecoration::crevasse_remove_disconnected(
            std::unordered_map<std::int64_t, CrevasseColumn>& columns, int origin_x,
            int origin_z) const {
            const CrevasseColumn* origin = find_crevasse_column(columns, origin_x, origin_z);
            if (origin != nullptr && !crevasse_has_steep_neighbor(columns, *origin)) {
                std::vector<CrevasseColumn> connected;
                std::unordered_set<std::int64_t> processed;
                connected.push_back(*origin);
                processed.insert(column_key(origin_x, origin_z));
                for (std::size_t index = 0; index < connected.size(); ++index) {
                    const CrevasseColumn column = connected[index];
                    for (const auto& direction : crevasse_directions()) {
                        const int nx = column.x + direction[0];
                        const int nz = column.z + direction[1];
                        const CrevasseColumn* neighbor = find_crevasse_column(columns, nx, nz);
                        if (neighbor == nullptr) {
                            continue;
                        }
                        const std::int64_t key = column_key(nx, nz);
                        if (processed.find(key) == processed.end() &&
                            !crevasse_has_steep_neighbor(columns, *neighbor)) {
                            connected.push_back(*neighbor);
                            processed.insert(key);
                        }
                    }
                }
                columns.clear();
                for (const auto& column : connected) {
                    columns.emplace(column_key(column.x, column.z), column);
                }
            }
            else {
                columns.clear();
            }
        }


        inline void OreDecoration::crevasse_append_branch(const CrevasseFeature& feature,
            std::unordered_map<std::int64_t, CrevasseColumn>& columns, const Pass& pass,
            int origin_x, int origin_y, int origin_z, int branch_length, int carve_depth,
            float yaw, RandomSource& random) const {
            double cursor_x = static_cast<double>(origin_x);
            double cursor_z = static_cast<double>(origin_z);
            int previous_surface_y = origin_y;
            float yaw_acceleration = 0.0f;
            for (int step = 0; step < branch_length; ++step) {
                cursor_x += std::cos(static_cast<double>(yaw));
                cursor_z += std::sin(static_cast<double>(yaw));
                const float turn_direction = static_cast<float>(random.next_gaussian());
                const float turn_magnitude = random.next_legacy_float();
                const float previous_acceleration = yaw_acceleration * 0.5f;
                yaw_acceleration = previous_acceleration +
                    turn_direction * turn_magnitude * feature.twistiness;
                yaw += yaw_acceleration * feature.turn_factor;
                const int block_x = static_cast<int>(std::floor(cursor_x));
                const int block_z = static_cast<int>(std::floor(cursor_z));
                CrevasseSurface surface;
                if (!find_crevasse_surface(pass, feature, block_x, previous_surface_y, block_z,
                        feature.cursor_surface_search_range, surface)) {
                    continue;
                }
                const float progress = static_cast<float>(step) / static_cast<float>(branch_length);
                const float taper = 1.0f - progress * feature.tapering;
                const float radius = std::max(
                    static_cast<float>(feature.max_width) * 0.5f * taper, 0.5f);
                const float radius_squared = radius * radius;
                const int max_depth = std::max(
                    static_cast<int>(static_cast<float>(carve_depth) * taper), 1);
                const int expanded_radius = static_cast<int>(std::ceil(radius));
                for (int x = block_x - expanded_radius; x <= block_x + expanded_radius; ++x) {
                    for (int z = block_z - expanded_radius; z <= block_z + expanded_radius; ++z) {
                        const int dx = x - block_x;
                        const int dz = z - block_z;
                        const float distance = static_cast<float>(dx) * static_cast<float>(dx) +
                            static_cast<float>(dz) * static_cast<float>(dz);
                        if (distance > radius_squared) {
                            continue;
                        }
                        const std::int64_t key = column_key(x, z);
                        if (columns.find(key) != columns.end()) {
                            continue;
                        }
                        CrevasseSurface column_surface;
                        if (!find_crevasse_surface(pass, feature, x, surface.y, z,
                                feature.column_surface_search_range, column_surface)) {
                            continue;
                        }
                        int depth = 1;
                        int test_y = column_surface.y - 1;
                        while (depth < max_depth &&
                            feature.carvable_blocks.matches(pass, x, test_y, z)) {
                            --test_y;
                            ++depth;
                        }
                        columns.emplace(key, CrevasseColumn{ x, column_surface.y, z,
                            column_surface.state, depth - 1 });
                    }
                }
                previous_surface_y = surface.y;
            }
        }


        inline bool OreDecoration::crevasse_exposes_side_liquid(const Pass& pass, int x, int y, int z) const {
            const DecorationView& view = *pass.view;
            for (const auto& direction : crevasse_directions()) {
                const std::int32_t state =
                    current(pass, x + direction[0], y, z + direction[1]);
                if (state == view.water || state == view.lava) {
                    return true;
                }
            }
            return false;
        }


        inline void OreDecoration::crevasse_seal_sides(const CrevasseFeature& feature,
            const std::unordered_map<std::int64_t, CrevasseColumn>& columns,
            const CrevasseColumn& column, Pass& pass, int x, int y, int z,
            std::int32_t placement) const {
            for (const auto& direction : crevasse_directions()) {
                const int nx = x + direction[0];
                const int nz = z + direction[1];
                if (feature.acceptable_barrier.matches(pass, nx, y, nz)) {
                    continue;
                }
                const CrevasseColumn* neighbor = find_crevasse_column(columns, nx, nz);
                if (neighbor != nullptr && neighbor->contains_y(y)) {
                    continue;
                }
                if (current(pass, nx, y, nz) != placement && writable(pass, nx, y, nz)) {
                    write(pass, nx, y, nz, column.original_surface);
                }
            }
        }


        inline void OreDecoration::crevasse_carve_column(const CrevasseFeature& feature,
            const std::unordered_map<std::int64_t, CrevasseColumn>& columns,
            const CrevasseColumn& column, Pass& pass, int fill_level) const {
            const DecorationView& view = *pass.view;
            const int carve_min_y = column.bottom_y();
            bool carved_any = false;
            for (int y = column.y; y >= carve_min_y; --y) {
                const std::int32_t fill = feature.fill_block;
                const bool should_fill = fill >= 0 && y <= fill_level;
                if (!should_fill && crevasse_exposes_side_liquid(pass, column.x, y, column.z)) {
                    break;
                }
                const std::int32_t placement = should_fill ? fill : view.air;
                crevasse_seal_sides(feature, columns, column, pass, column.x, y, column.z,
                    placement);
                if (writable(pass, column.x, y, column.z)) {
                    write(pass, column.x, y, column.z, should_fill ? fill : view.air);
                }
                if (should_fill && y == carve_min_y) {
                    const int below_y = y - 1;
                    if (!feature.acceptable_barrier.matches(pass, column.x, below_y, column.z) &&
                        current(pass, column.x, below_y, column.z) != fill &&
                        writable(pass, column.x, below_y, column.z)) {
                        write(pass, column.x, below_y, column.z, column.original_surface);
                    }
                }
                carved_any = true;
            }
            if (carved_any && feature.surface_block >= 0 &&
                writable(pass, column.x, column.y, column.z)) {
                write(pass, column.x, column.y, column.z, feature.surface_block);
            }
        }


        inline void OreDecoration::crevasse(Pass& pass, const CrevasseFeature& feature, RandomSource& random, int x,
            int y, int z) const {
            const DecorationView& view = *pass.view;
            const int carve_depth = feature.carve_depth.sample(random);
            if (y <= view.min_y + carve_depth) {
                return;
            }
            const int branch_length = feature.max_length / 2;
            float yaw = random.next_legacy_float() * 6.2831855f;
            const int fill_depth = feature.fill_depth.sample(random);
            std::unordered_map<std::int64_t, CrevasseColumn> columns;
            columns.reserve(64);
            for (int direction = 0; direction < 2; ++direction) {
                crevasse_append_branch(feature, columns, pass, x, y, z,
                    branch_length, carve_depth,
                    yaw + static_cast<float>(direction) * 3.1415927f, random);
            }
            crevasse_remove_disconnected(columns, x, z);
            if (static_cast<int>(columns.size()) < feature.min_footprint) {
                return;
            }
            int lowest_y = 0;
            bool first = true;
            for (const auto& entry : columns) {
                if (first || entry.second.y < lowest_y) {
                    lowest_y = entry.second.y;
                    first = false;
                }
            }
            const int fill_level = std::min(y - fill_depth, lowest_y - 1);
            std::vector<CrevasseColumn> ordered;
            ordered.reserve(columns.size());
            for (const auto& entry : columns) {
                ordered.push_back(entry.second);
            }
            std::sort(ordered.begin(), ordered.end(),
                [](const CrevasseColumn& a, const CrevasseColumn& b) {
                    if (a.x != b.x) {
                        return a.x < b.x;
                    }
                    return a.z < b.z;
                });
            for (const auto& column : ordered) {
                crevasse_carve_column(feature, columns, column, pass, fill_level);
            }
        }

