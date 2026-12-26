#pragma once

// The terrain adaptation of structures, folded into the density field the way the game
// adds its beardifier to `final_density`. A rigid piece of a structure with an adaptation
// pulls the rock toward its ground plane, and every jigsaw junction smooths the seam
// between two pieces. The contribution is a sum of small kernel terms and only exists in a
// box around the pieces of the chunk.

#include <cmath>
#include <cstdint>
#include <vector>

namespace terila::world::worldgen {

    struct BeardBox {
        int min_x = 0;
        int min_y = 0;
        int min_z = 0;
        int max_x = -1;
        int max_y = -1;
        int max_z = -1;

        bool valid() const { return max_x >= min_x && max_y >= min_y && max_z >= min_z; }
    };

    inline BeardBox beard_union(const BeardBox& a, const BeardBox& b) {
        if (!a.valid()) return b;
        if (!b.valid()) return a;
        BeardBox out;
        out.min_x = a.min_x < b.min_x ? a.min_x : b.min_x;
        out.min_y = a.min_y < b.min_y ? a.min_y : b.min_y;
        out.min_z = a.min_z < b.min_z ? a.min_z : b.min_z;
        out.max_x = a.max_x > b.max_x ? a.max_x : b.max_x;
        out.max_y = a.max_y > b.max_y ? a.max_y : b.max_y;
        out.max_z = a.max_z > b.max_z ? a.max_z : b.max_z;
        return out;
    }

    inline bool beard_contains(const BeardBox& box, int x, int y, int z) {
        return box.valid() && x >= box.min_x && x <= box.max_x && y >= box.min_y &&
            y <= box.max_y && z >= box.min_z && z <= box.max_z;
    }

    class Beardifier {
    public:
        // Adaptation codes follow the order of TerrainAdaptation in sites.h:
        // 0 none, 1 bury, 2 beard_thin, 3 beard_box, 4 encapsulate.
        struct Rigid {
            BeardBox box;
            int adaptation = 0;
            int ground_delta = 0;
        };

        struct Junction {
            int source_x = 0;
            int source_ground_y = 0;
            int source_z = 0;
            int delta_y = 0;
            bool target_rigid = false;
        };

        void add_rigid(const BeardBox& box, int adaptation, int ground_delta) {
            if (adaptation == 0 || !box.valid()) {
                return;
            }
            rigids_.push_back(Rigid{ box, adaptation, ground_delta });
            include(box);
        }

        void add_junction(const Junction& junction) {
            junctions_.push_back(junction);
            BeardBox point;
            point.min_x = point.max_x = junction.source_x;
            point.min_y = point.max_y = junction.source_ground_y;
            point.min_z = point.max_z = junction.source_z;
            include(point);
        }

        bool empty() const { return !affected_.valid(); }

        // The box the chunk asks about; a chunk whose view misses it evaluates zero.
        void finish() {
            if (affected_.valid()) {
                affected_.min_x -= 24;
                affected_.min_y -= 24;
                affected_.min_z -= 24;
                affected_.max_x += 24;
                affected_.max_y += 24;
                affected_.max_z += 24;
            }
        }

        bool affects_box(int min_x, int min_y, int min_z, int max_x, int max_y,
            int max_z) const {
            if (!affected_.valid()) {
                return false;
            }
            return !(max_x < affected_.min_x || min_x > affected_.max_x ||
                max_y < affected_.min_y || min_y > affected_.max_y ||
                max_z < affected_.min_z || min_z > affected_.max_z);
        }

        float sample(int block_x, int block_y, int block_z) const {
            if (!beard_contains(affected_, block_x, block_y, block_z)) {
                return 0.0f;
            }
            float noise_value = 0.0f;
            for (const Rigid& rigid : rigids_) {
                const BeardBox& box = rigid.box;
                const int dx = std::max(0, std::max(box.min_x - block_x, block_x - box.max_x));
                const int dz = std::max(0, std::max(box.min_z - block_z, block_z - box.max_z));
                const int ground_y = box.min_y + rigid.ground_delta;
                const int dy_to_ground = block_y - ground_y;
                int dy = 0;
                switch (rigid.adaptation) {
                    case 1:
                    case 2:
                        dy = dy_to_ground;
                        break;
                    case 3:
                        dy = std::max(0, std::max(ground_y - block_y, block_y - box.max_y));
                        break;
                    case 4:
                        dy = std::max(0, std::max(box.min_y - block_y, block_y - box.max_y));
                        break;
                    default:
                        break;
                }
                switch (rigid.adaptation) {
                    case 1:
                        noise_value += bury_contribution(static_cast<float>(dx),
                            static_cast<float>(dy) / 2.0f, static_cast<float>(dz));
                        break;
                    case 2:
                    case 3:
                        noise_value += beard_contribution(dx, dy, dz, dy_to_ground) * 0.8f;
                        break;
                    case 4:
                        noise_value += bury_contribution(static_cast<float>(dx) / 2.0f,
                            static_cast<float>(dy) / 2.0f, static_cast<float>(dz) / 2.0f) *
                            0.8f;
                        break;
                    default:
                        break;
                }
            }
            for (const Junction& junction : junctions_) {
                const int dx = block_x - junction.source_x;
                const int dy = block_y - junction.source_ground_y;
                const int dz = block_z - junction.source_z;
                noise_value += beard_contribution(dx, dy, dz, dy) * 0.4f;
            }
            return noise_value;
        }

    private:
        void include(const BeardBox& box) {
            affected_ = beard_union(affected_, box);
        }

        static float bury_contribution(float dx, float dy, float dz) {
            const float distance_sq = dx * dx + dy * dy + dz * dz;
            return distance_sq >= 36.0f
                ? 0.0f : 1.0f - std::sqrt(distance_sq) / 6.0f;
        }

        static float beard_contribution(int dx, int dy, int dz, int y_to_ground) {
            const int xi = dx + 12;
            const int yi = dy + 12;
            const int zi = dz + 12;
            if (xi < 0 || xi >= 24 || yi < 0 || yi >= 24 || zi < 0 || zi >= 24) {
                return 0.0f;
            }
            const float dy_with_offset = static_cast<float>(y_to_ground) + 0.5f;
            const float distance_sq =
                static_cast<float>(dx) * static_cast<float>(dx) +
                dy_with_offset * dy_with_offset +
                static_cast<float>(dz) * static_cast<float>(dz);
            const float value = -dy_with_offset *
                (1.0f / std::sqrt(distance_sq / 2.0f)) / 2.0f;
            return value * kernel_value(zi * 24 * 24 + xi * 24 + yi);
        }

        static float kernel_value(int index) {
            static const std::vector<float> kernel = [] {
                std::vector<float> table(24 * 24 * 24, 0.0f);
                for (int zi = 0; zi < 24; ++zi) {
                    for (int xi = 0; xi < 24; ++xi) {
                        for (int yi = 0; yi < 24; ++yi) {
                            const int dx = xi - 12;
                            const double dy = static_cast<double>(yi - 12) + 0.5;
                            const int dz = zi - 12;
                            const double distance_sq = static_cast<double>(dx) * dx +
                                dy * dy + static_cast<double>(dz) * dz;
                            table[zi * 24 * 24 + xi * 24 + yi] =
                                static_cast<float>(std::pow(std::exp(1.0),
                                    -distance_sq / 16.0));
                        }
                    }
                }
                return table;
            }();
            return kernel[static_cast<std::size_t>(index)];
        }

        std::vector<Rigid> rigids_;
        std::vector<Junction> junctions_;
        BeardBox affected_;
    };

} // namespace terila::world::worldgen
