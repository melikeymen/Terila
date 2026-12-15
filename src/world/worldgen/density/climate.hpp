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

            NearestMemo& memo = nearest_memo();
            std::int64_t best_fitness = 0;
            std::uint32_t best_index = 0;
            bool found = false;
            for (std::size_t group = 0; group < trees_.size(); ++group) {
                const Tree& tree = trees_[group];
                if (tree.order.empty()) {
                    continue;
                }
                NearestMemo::Slot& slot = memo.slots[
                    static_cast<std::size_t>(memo_key(group, key_columns)) &
                    (NearestMemo::kSlots - 1)];
                std::int64_t within = 0;
                std::uint32_t index = 0;
                bool hit = false;
                if (slot.holds(this, generation_, group, key_columns)) {
                    within = slot.fitness;
                    index = slot.index;
                    hit = true;
                }
                else {
                    search(tree, 0, target, within, index, hit);
                    if (hit) {
                        slot.table = this;
                        slot.generation = generation_;
                        slot.group = static_cast<std::uint32_t>(group);
                        slot.columns = key_columns;
                        slot.fitness = within;
                        slot.index = index;
                        slot.valid = true;
                    }
                }
                if (!hit) {
                    continue;
                }
                // What the group carries beyond the tree's answer: how far its depth range
                // lies from the query, which is the same distance for every entry of it.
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

        // The answer of one group for one set of climate columns. The pass that asks about a
        // column of cells sends the same five columns for every depth of it, so the tree walk
        // behind the first cell serves all of them.
        struct NearestMemo {
            static constexpr std::size_t kSlots = 1024;

            struct Slot {
                const BiomeParameters* table = nullptr;
                std::uint64_t generation = 0;
                std::uint32_t group = 0;
                std::array<std::int64_t, 5> columns{};
                bool valid = false;
                std::uint32_t index = 0;
                std::int64_t fitness = 0;

                bool holds(const BiomeParameters* want_table, std::uint64_t want_generation,
                    std::size_t want_group, const std::array<std::int64_t, 5>& want) const {
                    return valid && table == want_table &&
                        generation == want_generation && group == want_group &&
                        columns == want;
                }
            };

            Slot slots[kSlots]{};
        };

        static NearestMemo& nearest_memo() {
            static thread_local NearestMemo memo;
            return memo;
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
        // The width covers the whole climate range with a margin: a box that spills past the
        // edge is still found by the clamped bucket.
        int buckets_per_axis_ = 24;
        double bucket_min_ = -1.25;
        double bucket_span_ = 2.5;
    };

} // namespace terila::world::worldgen
