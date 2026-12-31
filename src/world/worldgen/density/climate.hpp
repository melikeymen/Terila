#pragma once

// The multi-noise biome source: the game describes every overworld biome as a box in a
// six-axis climate space (temperature, humidity, continentalness, erosion, depth, weirdness)
// and picks the biome of the first box that contains the sampled point.
//
// The parameter table is large (thousands of boxes), so points are also bucketed along the
// two cheapest axes and a lookup only scans the buckets the point falls into.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

#include "world/worldgen/json_alias.hpp"

namespace terila::world::worldgen {

    struct ClimateRange {
        double min = -1.0;
        double max = 1.0;

        bool contains(double value) const noexcept {
            return value >= min && value <= max;
        }
    };

    struct BiomePoint {
        std::array<ClimateRange, 6> climate{};
        // The same boxes in ten-thousandths, the unit the game compares climate in, plus the
        // entry's offset, which the game charges as a bias.
        std::array<std::pair<std::int64_t, std::int64_t>, 6> quantized{};
        std::int64_t offset = 0;
        std::string biome;
    };

    class BiomeParameters {
    public:
        BiomeParameters() : instance_id_(next_instance_id()) {}

        bool load(std::string_view text, std::string_view preset) {
            points_.clear();
            buckets_.clear();
            ++generation_;

            json::Document document;
            std::string error;
            if (!document.load_text(text, error)) {
                return false;
            }
            const auto root = json::Value{ document.root(), true };
            const auto values = preset_values(root, preset);
            if (!values.valid() || !values["biomes"].is_array()) {
                return false;
            }

            for (const auto& entry : values["biomes"]) {
                if (!entry.contains("biome") || !entry.contains("parameters")) {
                    continue;
                }
                const auto& parameters = entry["parameters"];
                static constexpr const char* kAxes[6] = {
                    "temperature", "humidity", "continentalness", "erosion", "depth",
                    "weirdness"
                };
                BiomePoint point;
                point.biome = entry["biome"].get<std::string>();
                for (std::size_t axis = 0; axis < 6; ++axis) {
                    const auto found = parameters[kAxes[axis]];
                    point.climate[axis] = found.valid()
                        ? range_of(found)
                        : ClimateRange{ -1.0, 1.0 };
                    point.quantized[axis].first = quantize(point.climate[axis].min);
                    point.quantized[axis].second = quantize(point.climate[axis].max);
                }
                point.offset = quantize(parameters.value("offset", 0.0));
                points_.push_back(std::move(point));
            }
            if (points_.empty()) {
                return false;
            }

            buckets_.assign(static_cast<std::size_t>(buckets_per_axis_ * buckets_per_axis_),
                std::vector<std::uint32_t>{});
            for (std::size_t index = 0; index < points_.size(); ++index) {
                const auto& point = points_[index];
                const int first_x = bucket_of(point.climate[0].min);
                const int last_x = bucket_of(point.climate[0].max);
                const int first_z = bucket_of(point.climate[1].min);
                const int last_z = bucket_of(point.climate[1].max);
                for (int bx = first_x; bx <= last_x; ++bx) {
                    for (int bz = first_z; bz <= last_z; ++bz) {
                        buckets_[static_cast<std::size_t>(bx * buckets_per_axis_ + bz)]
                            .push_back(static_cast<std::uint32_t>(index));
                    }
                }
            }
            build_index();
            return true;
        }

        // `climate` is temperature, humidity, continentalness, erosion, depth, weirdness.
        // Null when no box contains the point.
        const std::string* find(const std::array<double, 6>& climate) const {
            const auto& bucket = buckets_[static_cast<std::size_t>(
                bucket_of(climate[0]) * buckets_per_axis_ + bucket_of(climate[1]))];
            for (const auto index : bucket) {
                const auto& point = points_[index];
                bool inside = true;
                for (std::size_t axis = 0; axis < 6; ++axis) {
                    if (!point.climate[axis].contains(climate[axis])) {
                        inside = false;
                        break;
                    }
                }
                if (inside) {
                    return &point.biome;
                }
            }
            return nullptr;
        }

        // The nearest entry: `climate` is temperature, humidity, continentalness, erosion,
        // depth and weirdness. The table writes a surface biome's depth as a single value of
        // zero, so a query never lands inside that box and the game answers by distance rather
        // than by containment. This is the search a biome of the finished world is named by.
        // A tie goes to the entry the table lists first, which is what a scan of the table
        // would answer.
        const std::string* nearest(const std::array<double, 6>& climate) const {
            if (points_.empty()) {
                return nullptr;
            }
            std::array<std::int64_t, 6> columns{};
            for (std::size_t axis = 0; axis < 6; ++axis) {
                columns[axis] = quantize(climate[axis]);
            }
            // The tree of a group holds the depth at zero, so the depth of the query is no
            // part of its answer: the memo is keyed by the five axes that are.
            const std::int64_t depth = columns[kDepthAxis];
            std::array<std::int64_t, 5> key_columns{};
            for (std::size_t axis = 0, slot = 0; axis < 6; ++axis) {
                if (axis != kDepthAxis) {
                    key_columns[slot++] = columns[axis];
                }
            }
            // The depth of the query is answered per group, so the tree itself walks the
            // five climate axes and the offset with the depth held at zero.
            std::array<std::int64_t, kAxes> target{};
            for (std::size_t axis = 0; axis < 6; ++axis) {
                target[axis] = axis == kDepthAxis ? 0 : columns[axis];
            }
            target[kOffsetAxis] = 0;

            ColumnMemo& memo = column_memo();
            ColumnMemo::Slot& slot = memo.slots[
                static_cast<std::size_t>(memo_key(0, key_columns)) &
                (ColumnMemo::kSlots - 1)];
            if (!slot.holds(instance_id_, generation_, key_columns)) {
                if (trees_.size() > ColumnMemo::kGroups) {
                    return nearest_uncached(target, depth);
                }
                slot.table = instance_id_;
                slot.generation = generation_;
                slot.columns = key_columns;
                slot.groups = 0;
                slot.valid = true;
                for (std::uint32_t group = 0; group < trees_.size(); ++group) {
                    const Tree& tree = trees_[group];
                    if (tree.order.empty()) {
                        continue;
                    }
                    ColumnMemo::Answer& answer = slot.answers[slot.groups];
                    bool hit = false;
                    search(tree, 0, target, answer.within, answer.index, hit);
                    if (!hit) {
                        continue;
                    }
                    answer.tree = group;
                    ++slot.groups;
                }
            }
            std::int64_t best_fitness = 0;
            std::uint32_t best_index = 0;
            bool found = false;
            for (std::uint32_t group = 0; group < slot.groups; ++group) {
                const ColumnMemo::Answer& answer = slot.answers[group];
                // How far the group's depth range lies from the query adds the same amount to
                // every entry of the group, so it is added once here.
                const std::array<std::int64_t, 2>& range = trees_[answer.tree].depth;
                const std::int64_t below = range[0] - depth;
                const std::int64_t above = depth - range[1];
                const std::int64_t gap = std::max<std::int64_t>(0, std::max(below, above));
                const std::int64_t total = answer.within + gap * gap;
                if (!found || total < best_fitness ||
                    (total == best_fitness && answer.index < best_index)) {
                    found = true;
                    best_fitness = total;
                    best_index = answer.index;
                }
            }
            return found ? &points_[best_index].biome : nullptr;
        }

        // The same search as a scan of the whole table, kept so a test can prove the tree
        // answers what the scan answers.
        const std::string* nearest_by_scan(const std::array<double, 6>& climate) const {
            if (points_.empty()) {
                return nullptr;
            }
            std::array<std::int64_t, kAxes> target{};
            for (std::size_t axis = 0; axis < 6; ++axis) {
                target[axis] = quantize(climate[axis]);
            }
            target[kOffsetAxis] = 0;
            const BiomePoint* best = nullptr;
            std::int64_t best_fitness = 0;
            for (const BiomePoint& point : points_) {
                const std::int64_t gap =
                    axis_distance(point.quantized[kDepthAxis], target[kDepthAxis]);
                const std::int64_t fitness = fitness_of(point, target) + gap * gap;
                if (best == nullptr || fitness < best_fitness) {
                    best = &point;
                    best_fitness = fitness;
                }
            }
            return &best->biome;
        }

        // The nearest entry, for parameter sets written as single points (the nether).
        const std::string* find_nearest(const std::array<double, 6>& climate) const {
            return nearest(climate);
        }

        // Java's long hash of the world seed: SHA-256 over the eight little endian seed
        // bytes, the first eight digest bytes read back as a little endian long.
        static std::int64_t obfuscate_seed(std::int64_t seed) noexcept {
            static constexpr std::uint32_t kRound[64] = {
                0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu,
                0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
                0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u,
                0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
                0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u,
                0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
                0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
                0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
                0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u,
                0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u,
                0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu,
                0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
                0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
            };
            std::uint32_t state[8] = {
                0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
            };
            std::uint8_t block[64]{};
            const std::uint64_t bits = static_cast<std::uint64_t>(seed);
            for (int i = 0; i < 8; ++i) {
                block[i] = static_cast<std::uint8_t>(bits >> (8 * i));
            }
            block[8] = 0x80u;
            block[63] = 64u;
            std::uint32_t words[64]{};
            for (int i = 0; i < 16; ++i) {
                words[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                    (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                    (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                    static_cast<std::uint32_t>(block[i * 4 + 3]);
            }
            for (int i = 16; i < 64; ++i) {
                const std::uint32_t a = words[i - 15];
                const std::uint32_t b = words[i - 2];
                const std::uint32_t s0 = (a >> 7 | a << 25) ^ (a >> 18 | a << 14) ^ (a >> 3);
                const std::uint32_t s1 = (b >> 17 | b << 15) ^ (b >> 19 | b << 13) ^ (b >> 10);
                words[i] = words[i - 16] + s0 + words[i - 7] + s1;
            }
            std::uint32_t a = state[0];
            std::uint32_t b = state[1];
            std::uint32_t c = state[2];
            std::uint32_t d = state[3];
            std::uint32_t e = state[4];
            std::uint32_t f = state[5];
            std::uint32_t g = state[6];
            std::uint32_t h = state[7];
            for (int i = 0; i < 64; ++i) {
                const std::uint32_t s1 = (e >> 6 | e << 26) ^ (e >> 11 | e << 21) ^ (e >> 25 | e << 7);
                const std::uint32_t ch = (e & f) ^ (~e & g);
                const std::uint32_t temp1 = h + s1 + ch + kRound[i] + words[i];
                const std::uint32_t s0 = (a >> 2 | a << 30) ^ (a >> 13 | a << 19) ^ (a >> 22 | a << 10);
                const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
                const std::uint32_t temp2 = s0 + maj;
                h = g;
                g = f;
                f = e;
                e = d + temp1;
                d = c;
                c = b;
                b = a;
                a = temp1 + temp2;
            }
            state[0] += a;
            state[1] += b;
            state[2] += c;
            state[3] += d;
            state[4] += e;
            state[5] += f;
            state[6] += g;
            state[7] += h;
            std::uint8_t digest[32]{};
            for (int i = 0; i < 8; ++i) {
                digest[i * 4] = static_cast<std::uint8_t>(state[i] >> 24);
                digest[i * 4 + 1] = static_cast<std::uint8_t>(state[i] >> 16);
                digest[i * 4 + 2] = static_cast<std::uint8_t>(state[i] >> 8);
                digest[i * 4 + 3] = static_cast<std::uint8_t>(state[i]);
            }
            std::uint64_t first = 0;
            for (int i = 7; i >= 0; --i) {
                first = (first << 8) | digest[i];
            }
            return static_cast<std::int64_t>(first);
        }

        // The biome zoom: each 4x4x4 cell names a box on the quart grid by drawing a
        // fiddle offset for each of the eight corners around it and taking the closest.
        // It is the same zoom the game runs when it fills a chunk's biome palette.
        static void zoom_corner(std::int64_t zoom_seed, std::int32_t qx, std::int32_t qy,
            std::int32_t qz, std::int32_t& dx, std::int32_t& dy, std::int32_t& dz) noexcept {
            double best = std::numeric_limits<double>::infinity();
            dx = 0;
            dy = 0;
            dz = 0;
            for (int i = 0; i < 8; ++i) {
                const bool even_x = (i & 4) == 0;
                const bool even_y = (i & 2) == 0;
                const bool even_z = (i & 1) == 0;
                const std::int32_t cx = qx + (even_x ? 0 : 1);
                const std::int32_t cy = qy + (even_y ? 0 : 1);
                const std::int32_t cz = qz + (even_z ? 0 : 1);
                std::int64_t fiddle = prepare_fiddle(zoom_seed, cx, cy, cz);
                const double fx = fiddle_of(fiddle);
                fiddle = next_fiddle(zoom_seed, fiddle);
                const double fy = fiddle_of(fiddle);
                fiddle = next_fiddle(zoom_seed, fiddle);
                const double fz = fiddle_of(fiddle);
                const double xx = (even_x ? 0.0 : -1.0) + fx;
                const double yy = (even_y ? 0.0 : -1.0) + fy;
                const double zz = (even_z ? 0.0 : -1.0) + fz;
                const double distance = xx * xx + yy * yy + zz * zz;
                if (distance < best) {
                    best = distance;
                    dx = even_x ? 0 : 1;
                    dy = even_y ? 0 : 1;
                    dz = even_z ? 0 : 1;
                }
            }
        }

        // The biome zoom at block resolution: a block draws the same eight corner fiddle
        // offsets with the fractional position inside its quart cell and answers the corner
        // that wins. The game tests blocks against this zoomed biome when a feature asks
        // whether its biome holds it.
        static void zoom_block(std::int64_t zoom_seed, std::int32_t x, int y,
            std::int32_t z, std::int32_t& qx, int& qy, std::int32_t& qz) noexcept {
            const std::int32_t ax = x - 2;
            const int ay = y - 2;
            const std::int32_t az = z - 2;
            const std::int32_t px = ax >> 2;
            const int py = ay >> 2;
            const std::int32_t pz = az >> 2;
            const double fx = static_cast<double>(ax & 3) / 4.0;
            const double fy = static_cast<double>(ay & 3) / 4.0;
            const double fz = static_cast<double>(az & 3) / 4.0;
            double best = std::numeric_limits<double>::infinity();
            int winner = 0;
            for (int i = 0; i < 8; ++i) {
                const bool even_x = (i & 4) == 0;
                const bool even_y = (i & 2) == 0;
                const bool even_z = (i & 1) == 0;
                const std::int32_t cx = even_x ? px : px + 1;
                const int cy = even_y ? py : py + 1;
                const std::int32_t cz = even_z ? pz : pz + 1;
                std::int64_t fiddle = prepare_fiddle(zoom_seed, cx, cy, cz);
                const double gx = fiddle_of(fiddle);
                fiddle = next_fiddle(zoom_seed, fiddle);
                const double gy = fiddle_of(fiddle);
                fiddle = next_fiddle(zoom_seed, fiddle);
                const double gz = fiddle_of(fiddle);
                const double dx = (even_x ? fx : fx - 1.0) + gx;
                const double dy = (even_y ? fy : fy - 1.0) + gy;
                const double dz = (even_z ? fz : fz - 1.0) + gz;
                const double distance = dx * dx + dy * dy + dz * dz;
                if (distance < best) {
                    best = distance;
                    winner = i;
                }
            }
            qx = (winner & 4) == 0 ? px : px + 1;
            qy = (winner & 2) == 0 ? py : py + 1;
            qz = (winner & 1) == 0 ? pz : pz + 1;
        }

        // The three fiddle offsets of one quart corner: the biome zoom uses them to pull a
        // query point towards or away from the corner's raw biome. A whole chunk computes
        // them once per corner and reuses them for every block it covers.
        static void fiddle_offsets(std::int64_t zoom_seed, std::int32_t qx, int qy,
            std::int32_t qz, double& fx, double& fy, double& fz) noexcept {
            std::int64_t fiddle = prepare_fiddle(zoom_seed, qx, qy, qz);
            fx = fiddle_of(fiddle);
            fiddle = next_fiddle(zoom_seed, fiddle);
            fy = fiddle_of(fiddle);
            fiddle = next_fiddle(zoom_seed, fiddle);
            fz = fiddle_of(fiddle);
        }

        static std::int64_t lcg_next(std::int64_t rval, std::int64_t add) noexcept {
            const std::uint64_t r = static_cast<std::uint64_t>(rval);
            const std::uint64_t value =
                r * (r * 6364136223846793005ULL + 1442695040888963407ULL);
            return static_cast<std::int64_t>(value + static_cast<std::uint64_t>(add));
        }

        static std::int64_t prepare_fiddle(std::int64_t seed, std::int32_t x,
            std::int32_t y, std::int32_t z) noexcept {
            std::int64_t value = lcg_next(seed, x);
            value = lcg_next(value, y);
            value = lcg_next(value, z);
            value = lcg_next(value, x);
            value = lcg_next(value, y);
            return lcg_next(value, z);
        }

        static std::int64_t next_fiddle(std::int64_t seed, std::int64_t value) noexcept {
            return lcg_next(value, seed);
        }

        static double fiddle_of(std::int64_t value) noexcept {
            std::int64_t shifted = value >> 24;
            shifted = ((shifted % 1024) + 1024) % 1024;
            const double uniform = static_cast<double>(shifted) / 1024.0;
            return (uniform - 0.5) * 0.9;
        }

        // A column keeps its five non-depth axes fixed, so the bucket scan can be done once
        // per column and the height samples only test the depth range of what survived.
        struct DepthCandidates {
            const BiomeParameters* table = nullptr;
            std::vector<const BiomePoint*> matches;

            void prepare(const BiomeParameters& source, const std::array<double, 6>& climate) {
                table = &source;
                matches.clear();
                const auto& bucket = source.buckets_[static_cast<std::size_t>(
                    source.bucket_of(climate[0]) * source.buckets_per_axis_ +
                    source.bucket_of(climate[1]))];
                for (const auto index : bucket) {
                    const auto& point = source.points_[index];
                    bool inside = true;
                    for (std::size_t axis = 0; axis < 6; ++axis) {
                        if (axis == kDepthAxis) {
                            continue;
                        }
                        if (!point.climate[axis].contains(climate[axis])) {
                            inside = false;
                            break;
                        }
                    }
                    if (inside) {
                        matches.push_back(&point);
                    }
                }
            }

            const std::string* resolve(double depth) const {
                for (const BiomePoint* point : matches) {
                    if (point->climate[kDepthAxis].contains(depth)) {
                        return &point->biome;
                    }
                }
                return nullptr;
            }
        };

        // Climate is compared in ten-thousandths, computed in single precision the way the
        // game does, so a bound written as 0.7 quantises to 6999 rather than 7000.
        static std::int64_t quantize(double value) noexcept {
            return static_cast<std::int64_t>(static_cast<float>(value) * 10000.0f);
        }

        static std::int64_t axis_distance(const std::pair<std::int64_t, std::int64_t>& range,
            std::int64_t value) noexcept {
            const std::int64_t below = range.first - value;
            const std::int64_t above = value - range.second;
            return std::max<std::int64_t>(0, std::max(below, above));
        }

        std::size_t size() const noexcept { return points_.size(); }
        std::size_t bucket_count() const noexcept { return buckets_.size(); }

    private:
        static json::Value preset_values(const json::Value& root, std::string_view preset) {
            const auto data = root["data"];
            if (!data.is_object()) {
                return json::Value{};
            }
            const auto exact = data[preset];
            if (exact.contains("values")) {
                return exact["values"];
            }
            for (const auto& [key, entry] : data.members()) {
                if (entry.contains("values")) {
                    return entry["values"];
                }
            }
            return json::Value{};
        }

        static ClimateRange range_of(const json::Value& value) {
            ClimateRange range;
            if (value.is_array() && value.size() == 2) {
                range.min = value[0].get<double>();
                range.max = value[1].get<double>();
            }
            else if (value.is_number()) {
                range.min = value.get<double>();
                range.max = range.min;
            }
            return range;
        }

        static constexpr std::size_t kAxes = 7;
        static constexpr std::size_t kDepthAxis = 4;
        static constexpr std::size_t kOffsetAxis = 6;
        static constexpr std::uint32_t kLeafSize = 8;

        // The table splits into groups by the depth range its entries carry, and every entry
        // of one group lies the same distance from the depth of a query: that distance adds
        // the same number to all of them, so it cannot pick the winner inside the group and is
        // added once at the end. A group is searched on the five climate axes and the offset.
        // The table writes one range for the surface biomes and a few for the caves.
        static std::int64_t axis_low(const BiomePoint& point, std::size_t axis) noexcept {
            if (axis == kDepthAxis) {
                return 0;
            }
            return axis == kOffsetAxis ? point.offset : point.quantized[axis].first;
        }

        static std::int64_t axis_high(const BiomePoint& point, std::size_t axis) noexcept {
            if (axis == kDepthAxis) {
                return 0;
            }
            return axis == kOffsetAxis ? point.offset : point.quantized[axis].second;
        }

        static std::int64_t axis_center(const BiomePoint& point, std::size_t axis) noexcept {
            return (axis_low(point, axis) + axis_high(point, axis)) / 2;
        }

        struct KdNode {
            std::array<std::int64_t, kAxes> low{};
            std::array<std::int64_t, kAxes> high{};
            std::uint32_t begin = 0;
            std::uint32_t end = 0;
            std::int32_t left = -1;
            std::int32_t right = -1;
        };

        struct Tree {
            std::array<std::int64_t, 2> depth{};
            std::vector<std::uint32_t> order;
            std::vector<KdNode> nodes;
        };

        static std::int64_t fitness_of(const BiomePoint& point,
            const std::array<std::int64_t, kAxes>& target) noexcept {
            std::int64_t fitness = point.offset * point.offset;
            for (std::size_t axis = 0; axis < 6; ++axis) {
                if (axis == kDepthAxis) {
                    continue;
                }
                const std::int64_t distance = axis_distance(point.quantized[axis], target[axis]);
                fitness += distance * distance;
            }
            return fitness;
        }

        void build_index() {
            trees_.clear();
            for (std::size_t index = 0; index < points_.size(); ++index) {
                const BiomePoint& point = points_[index];
                const std::array<std::int64_t, 2> depth = { point.quantized[kDepthAxis].first,
                    point.quantized[kDepthAxis].second };
                Tree* tree = nullptr;
                for (Tree& candidate : trees_) {
                    if (candidate.depth == depth) {
                        tree = &candidate;
                        break;
                    }
                }
                if (tree == nullptr) {
                    trees_.emplace_back();
                    tree = &trees_.back();
                    tree->depth = depth;
                }
                tree->order.push_back(static_cast<std::uint32_t>(index));
            }
            for (Tree& tree : trees_) {
                if (tree.order.empty()) {
                    continue;
                }
                tree.nodes.reserve(tree.order.size() / kLeafSize * 2 + 2);
                build_node(tree, 0, static_cast<std::uint32_t>(tree.order.size()));
            }
        }

        // Splits the slice at the median of the axis with the widest spread and answers the
        // node it wrote, whose box covers the whole slice.
        std::int32_t build_node(Tree& tree, std::uint32_t begin, std::uint32_t end) {
            std::array<std::int64_t, kAxes> low{};
            std::array<std::int64_t, kAxes> high{};
            for (std::size_t axis = 0; axis < kAxes; ++axis) {
                const BiomePoint& first = points_[tree.order[begin]];
                low[axis] = axis_low(first, axis);
                high[axis] = axis_high(first, axis);
                for (std::uint32_t slot = begin + 1; slot < end; ++slot) {
                    const BiomePoint& point = points_[tree.order[slot]];
                    low[axis] = std::min(low[axis], axis_low(point, axis));
                    high[axis] = std::max(high[axis], axis_high(point, axis));
                }
            }

            const std::int32_t node = static_cast<std::int32_t>(tree.nodes.size());
            tree.nodes.push_back(KdNode{});
            if (end - begin <= kLeafSize) {
                KdNode& leaf = tree.nodes[static_cast<std::size_t>(node)];
                leaf.low = low;
                leaf.high = high;
                leaf.begin = begin;
                leaf.end = end;
                return node;
            }

            std::size_t split = 0;
            for (std::size_t axis = 1; axis < kAxes; ++axis) {
                if (high[axis] - low[axis] > high[split] - low[split]) {
                    split = axis;
                }
            }
            const std::uint32_t middle = begin + (end - begin) / 2;
            std::nth_element(tree.order.begin() + begin, tree.order.begin() + middle,
                tree.order.begin() + end,
                [this, split](std::uint32_t first, std::uint32_t second) {
                    return axis_center(points_[first], split) <
                        axis_center(points_[second], split);
                });

            const std::int32_t left = build_node(tree, begin, middle);
            const std::int32_t right = build_node(tree, middle, end);
            KdNode& self = tree.nodes[static_cast<std::size_t>(node)];
            self.low = low;
            self.high = high;
            self.left = left;
            self.right = right;
            return node;
        }

        // The smallest distance any entry of the node's box can have to the query.
        std::int64_t lower_bound_of(const KdNode& node,
            const std::array<std::int64_t, kAxes>& target) const noexcept {
            std::int64_t total = 0;
            for (std::size_t axis = 0; axis < kAxes; ++axis) {
                std::int64_t distance = 0;
                if (target[axis] < node.low[axis]) {
                    distance = node.low[axis] - target[axis];
                }
                else if (target[axis] > node.high[axis]) {
                    distance = target[axis] - node.high[axis];
                }
                total += distance * distance;
            }
            return total;
        }

        void search(const Tree& tree, std::int32_t node,
            const std::array<std::int64_t, kAxes>& target, std::int64_t& best_fitness,
            std::uint32_t& best_index, bool& found) const {
            const KdNode& self = tree.nodes[static_cast<std::size_t>(node)];
            // An equal lower bound is still searched: an entry of this box can tie the best
            // distance with an index the table lists earlier, and only the entries can tell.
            if (found && lower_bound_of(self, target) > best_fitness) {
                return;
            }
            if (self.left < 0) {
                for (std::uint32_t slot = self.begin; slot < self.end; ++slot) {
                    const std::uint32_t index = tree.order[slot];
                    const std::int64_t fitness = fitness_of(points_[index], target);
                    if (!found || fitness < best_fitness ||
                        (fitness == best_fitness && index < best_index)) {
                        best_fitness = fitness;
                        best_index = index;
                        found = true;
                    }
                }
                return;
            }
            const std::int32_t left = self.left;
            const std::int32_t right = self.right;
            const std::int64_t left_bound =
                lower_bound_of(tree.nodes[static_cast<std::size_t>(left)], target);
            const std::int64_t right_bound =
                lower_bound_of(tree.nodes[static_cast<std::size_t>(right)], target);
            if (left_bound <= right_bound) {
                search(tree, left, target, best_fitness, best_index, found);
                search(tree, right, target, best_fitness, best_index, found);
            }
            else {
                search(tree, right, target, best_fitness, best_index, found);
                search(tree, left, target, best_fitness, best_index, found);
            }
        }

        // The answer of every depth group for one set of climate columns. A column keeps its
        // five climate axes fixed, so the tree walk behind the first height serves every height
        // of it and a later query only adds the depth gap of each group.
        struct ColumnMemo {
            static constexpr std::size_t kSlots = 1024;
            static constexpr std::size_t kGroups = 6;

            struct Answer {
                std::uint32_t index = 0;
                std::uint32_t tree = 0;
                std::int64_t within = 0;
            };

            struct Slot {
                // A process-wide id, not the object address: a table destroyed and rebuilt
                // at the same address would otherwise match a slot written by its
                // predecessor and serve tree indices from a different table.
                std::uint64_t table = 0;
                std::uint64_t generation = 0;
                std::array<std::int64_t, 5> columns{};
                std::uint32_t groups = 0;
                bool valid = false;
                Answer answers[kGroups]{};

                bool holds(std::uint64_t want_table, std::uint64_t want_generation,
                    const std::array<std::int64_t, 5>& want) const {
                    return valid && table == want_table &&
                        generation == want_generation && columns == want;
                }
            };

            Slot slots[kSlots]{};
        };

        static ColumnMemo& column_memo() {
            static thread_local ColumnMemo memo;
            return memo;
        }

        const std::string* nearest_uncached(const std::array<std::int64_t, kAxes>& target,
            std::int64_t depth) const {
            std::int64_t best_fitness = 0;
            std::uint32_t best_index = 0;
            bool found = false;
            for (const Tree& tree : trees_) {
                if (tree.order.empty()) {
                    continue;
                }
                std::int64_t within = 0;
                std::uint32_t index = 0;
                bool hit = false;
                search(tree, 0, target, within, index, hit);
                if (!hit) {
                    continue;
                }
                const std::int64_t below = tree.depth[0] - depth;
                const std::int64_t above = depth - tree.depth[1];
                const std::int64_t gap = std::max<std::int64_t>(0, std::max(below, above));
                const std::int64_t total = within + gap * gap;
                if (!found || total < best_fitness ||
                    (total == best_fitness && index < best_index)) {
                    found = true;
                    best_fitness = total;
                    best_index = index;
                }
            }
            return found ? &points_[best_index].biome : nullptr;
        }

        static std::uint64_t memo_key(std::size_t group,
            const std::array<std::int64_t, 5>& columns) {
            std::uint64_t mixed = 0x9E3779B97F4A7C15ull * static_cast<std::uint64_t>(group + 1);
            for (const std::int64_t value : columns) {
                mixed = (mixed ^ static_cast<std::uint64_t>(value)) * 0x100000001B3ull;
            }
            return mixed;
        }

        int bucket_of(double value) const {
            const double normalized = (value - bucket_min_) / bucket_span_;
            const int index = static_cast<int>(std::floor(normalized *
                static_cast<double>(buckets_per_axis_)));
            return std::clamp(index, 0, buckets_per_axis_ - 1);
        }

        std::vector<BiomePoint> points_;
        std::vector<std::vector<std::uint32_t>> buckets_;
        std::vector<Tree> trees_;
        std::uint64_t generation_ = 0;
        std::uint64_t instance_id_ = 0;

        static std::uint64_t next_instance_id() {
            static std::atomic<std::uint64_t> counter{ 0 };
            return ++counter;
        }
        // The width covers the whole climate range with a margin: a box that spills past the
        // edge is still found by the clamped bucket.
        int buckets_per_axis_ = 24;
        double bucket_min_ = -1.25;
        double bucket_span_ = 2.5;
    };

} // namespace terila::world::worldgen
