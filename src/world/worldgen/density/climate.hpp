#pragma once

// The multi-noise biome source: the game describes every overworld biome as a box in a
// six-axis climate space (temperature, humidity, continentalness, erosion, depth, weirdness)
// and picks the biome of the first box that contains the sampled point.
//
// The parameter table is large (thousands of boxes), so points are also bucketed along the
// two cheapest axes and a lookup only scans the buckets the point falls into.

#include <algorithm>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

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
        bool load(const nlohmann::json& root, std::string_view preset) {
            points_.clear();
            buckets_.clear();

            const nlohmann::json* values = preset_values(root, preset);
            if (values == nullptr || !values->contains("biomes") || !(*values)["biomes"].is_array()) {
                return false;
            }

            for (const auto& entry : (*values)["biomes"]) {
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
                    const auto found = parameters.find(kAxes[axis]);
                    point.climate[axis] = found == parameters.end()
                        ? ClimateRange{ -1.0, 1.0 }
                        : range_of(*found);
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
            std::array<std::int64_t, kAxes> target{};
            for (std::size_t axis = 0; axis < 6; ++axis) {
                target[axis] = quantize(climate[axis]);
            }
            target[kOffsetAxis] = 0;
            std::int64_t best_fitness = 0;
            std::uint32_t best_index = 0;
            bool found = false;
            search(0, target, best_fitness, best_index, found);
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
                const std::int64_t fitness = fitness_of(point, target);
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
        static const nlohmann::json* preset_values(const nlohmann::json& root,
            std::string_view preset) {
            if (!root.contains("data") || !root["data"].is_object()) {
                return nullptr;
            }
            const auto& data = root["data"];
            if (const auto exact = data.find(std::string(preset));
                exact != data.end() && exact->contains("values")) {
                return &(*exact)["values"];
            }
            for (const auto& entry : data.items()) {
                if (entry.value().contains("values")) {
                    return &entry.value()["values"];
                }
            }
            return nullptr;
        }

        static ClimateRange range_of(const nlohmann::json& value) {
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

        // The nearest search walks a tree over the table's boxes instead of the table itself:
        // every node keeps the smallest box that covers its entries, so a node whose box is
        // farther from the query than the best entry so far cannot hold the answer and is
        // skipped. The offset the game charges against a point is the seventh axis, measured
        // from zero like every other distance.
        static constexpr std::size_t kAxes = 7;
        static constexpr std::size_t kOffsetAxis = 6;
        static constexpr std::uint32_t kLeafSize = 8;

        struct KdNode {
            std::array<std::int64_t, kAxes> low{};
            std::array<std::int64_t, kAxes> high{};
            std::uint32_t begin = 0;
            std::uint32_t end = 0;
            std::int32_t left = -1;
            std::int32_t right = -1;
        };

        static std::int64_t fitness_of(const BiomePoint& point,
            const std::array<std::int64_t, kAxes>& target) noexcept {
            std::int64_t fitness = point.offset * point.offset;
            for (std::size_t axis = 0; axis < 6; ++axis) {
                const std::int64_t distance = axis_distance(point.quantized[axis], target[axis]);
                fitness += distance * distance;
            }
            return fitness;
        }

        std::int64_t axis_low(std::uint32_t index, std::size_t axis) const noexcept {
            return axis == kOffsetAxis ? points_[index].offset
                : points_[index].quantized[axis].first;
        }

        std::int64_t axis_high(std::uint32_t index, std::size_t axis) const noexcept {
            return axis == kOffsetAxis ? points_[index].offset
                : points_[index].quantized[axis].second;
        }

        std::int64_t axis_center(std::uint32_t index, std::size_t axis) const noexcept {
            return (axis_low(index, axis) + axis_high(index, axis)) / 2;
        }

        void build_index() {
            nodes_.clear();
            order_.resize(points_.size());
            for (std::size_t index = 0; index < order_.size(); ++index) {
                order_[index] = static_cast<std::uint32_t>(index);
            }
            if (order_.empty()) {
                return;
            }
            nodes_.reserve(order_.size() / kLeafSize * 2 + 2);
            build_node(0, static_cast<std::uint32_t>(order_.size()));
        }

        // Splits the slice at the median of the axis with the widest spread and answers the
        // node it wrote, whose box covers the whole slice.
        std::int32_t build_node(std::uint32_t begin, std::uint32_t end) {
            std::array<std::int64_t, kAxes> low{};
            std::array<std::int64_t, kAxes> high{};
            for (std::size_t axis = 0; axis < kAxes; ++axis) {
                low[axis] = axis_low(order_[begin], axis);
                high[axis] = axis_high(order_[begin], axis);
                for (std::uint32_t slot = begin + 1; slot < end; ++slot) {
                    low[axis] = std::min(low[axis], axis_low(order_[slot], axis));
                    high[axis] = std::max(high[axis], axis_high(order_[slot], axis));
                }
            }

            const std::int32_t node = static_cast<std::int32_t>(nodes_.size());
            nodes_.push_back(KdNode{});
            if (end - begin <= kLeafSize) {
                KdNode& leaf = nodes_[node];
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
            std::nth_element(order_.begin() + begin, order_.begin() + middle,
                order_.begin() + end, [this, split](std::uint32_t first, std::uint32_t second) {
                    return axis_center(first, split) < axis_center(second, split);
                });

            const std::int32_t left = build_node(begin, middle);
            const std::int32_t right = build_node(middle, end);
            KdNode& self = nodes_[node];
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

        void search(std::int32_t node, const std::array<std::int64_t, kAxes>& target,
            std::int64_t& best_fitness, std::uint32_t& best_index, bool& found) const {
            const KdNode& self = nodes_[static_cast<std::size_t>(node)];
            // An equal lower bound is still searched: an entry of this box can tie the best
            // distance with an index the table lists earlier, and only the entries can tell.
            if (found && lower_bound_of(self, target) > best_fitness) {
                return;
            }
            if (self.left < 0) {
                for (std::uint32_t slot = self.begin; slot < self.end; ++slot) {
                    const std::uint32_t index = order_[slot];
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
            const std::int64_t left_bound = lower_bound_of(nodes_[static_cast<std::size_t>(left)],
                target);
            const std::int64_t right_bound = lower_bound_of(nodes_[static_cast<std::size_t>(right)],
                target);
            if (left_bound <= right_bound) {
                search(left, target, best_fitness, best_index, found);
                search(right, target, best_fitness, best_index, found);
            }
            else {
                search(right, target, best_fitness, best_index, found);
                search(left, target, best_fitness, best_index, found);
            }
        }

        int bucket_of(double value) const {
            const double normalized = (value - bucket_min_) / bucket_span_;
            const int index = static_cast<int>(std::floor(normalized *
                static_cast<double>(buckets_per_axis_)));
            return std::clamp(index, 0, buckets_per_axis_ - 1);
        }

        std::vector<BiomePoint> points_;
        std::vector<std::vector<std::uint32_t>> buckets_;
        std::vector<KdNode> nodes_;
        std::vector<std::uint32_t> order_;
        // The width covers the whole climate range with a margin: a box that spills past the
        // edge is still found by the clamped bucket.
        int buckets_per_axis_ = 24;
        double bucket_min_ = -1.25;
        double bucket_span_ = 2.5;
    };

} // namespace terila::world::worldgen
