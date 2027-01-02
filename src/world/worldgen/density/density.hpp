#pragma once

#include "world/worldgen/beardifier.hpp"
#include "world/worldgen/cache_config.hpp"

// The density-function graph the game serialises to worldgen/density_functions.json.
//
// A density function is a small tree of arithmetic and noise nodes: the router names a few
// roots (temperature, vegetation, continents, erosion, depth, ridges, final_density) and the
// terrain is whatever `final_density > 0` says is solid. Evaluating the tree as data keeps the
// world shape the game ships without carrying a line of its code: the node set and the field
// names below are the documented format, the evaluation is ours.

#include "world/worldgen/density/noise.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "world/worldgen/json_alias.hpp"

namespace terila::world::worldgen {

    enum class DfKind : std::uint8_t {
        Constant, Y, Zero,
        Add, Mul, Min, Max, Sub, Div, Negate,
        Abs, Square, Cube, HalfNegative, QuarterNegative, Squeeze,
        Clamp, Gradient, Noise, Shift, ShiftA, ShiftB, Cache,
        Spline, RangeChoice, IntervalSelect, Lerp,
        Interpolated,
        BlendDensity, BlendAlpha, BlendOffset, Beardifier,
        FindTopSurface, OldBlendedNoise, Slice, DistanceToPoint,
    };

    struct DfNode;

    using DfPtr = std::shared_ptr<const DfNode>;

    struct SplinePoint {
        double location = 0.0;
        double derivative = 0.0;
        DfPtr value;
    };

    // The three-fbm blend behind `minecraft:old_blended_noise`: a minimum and a maximum field
    // and a main field whose value chooses between them. The octave shape (16 low octaves for
    // the limits, 8 for the main field, y smearing) is part of the node's definition.
    class BlendedNoise {
    public:
        void init(const PositionalFactory& factory, double xz_scale, double y_scale,
            double xz_factor, double y_factor, double smear_scale) {
            xz_multiplier_ = 684.412 * xz_scale;
            y_multiplier_ = 684.412 * y_scale;
            xz_factor_ = xz_factor;
            y_factor_ = y_factor;
            const double smear_y = y_multiplier_ * smear_scale;

            // The node always draws from the `minecraft:terrain` stream, so every blended
            // noise of a world shares these three fields.
            RandomSource random = factory.from_hash_of("minecraft:terrain");
            build(min_noise_, random, -15, smear_y, 0.99998474);
            build(max_noise_, random, -15, smear_y, 0.99998474);
            build(main_noise_, random, -7, smear_y / y_factor, 12.75);
        }

        double sample(double x, double y, double z) const {
            const double xz = xz_multiplier_;
            const double ym = y_multiplier_;
            const double min_value = sample_stack(min_noise_, x * xz, y * ym, z * xz);
            const double max_value = sample_stack(max_noise_, x * xz, y * ym, z * xz);
            const double main_value = sample_stack(main_noise_, x * xz / xz_factor_,
                y * ym / y_factor_, z * xz / xz_factor_);
            const double t = std::clamp(main_value + 0.5, 0.0, 1.0);
            return min_value + (max_value - min_value) * t;
        }

        // One octave of one of the three stacks. The device path reads the same layers, so
        // the shape of the stack is part of the node's public surface.
        struct Layer {
            Perlin perlin;
            double frequency = 1.0;
            double amplitude = 1.0;
            double smear = 1.0;
        };

        const std::vector<Layer>& min_layers() const noexcept { return min_noise_; }
        const std::vector<Layer>& max_layers() const noexcept { return max_noise_; }
        const std::vector<Layer>& main_layers() const noexcept { return main_noise_; }
        double xz_multiplier() const noexcept { return xz_multiplier_; }
        double y_multiplier() const noexcept { return y_multiplier_; }
        double xz_factor() const noexcept { return xz_factor_; }
        double y_factor() const noexcept { return y_factor_; }

    private:

        static void build(std::vector<Layer>& out, RandomSource& random, int first_octave,
            double smear_y, double value_factor) {
            const int octaves = -first_octave + 1;
            double frequency = 1.0;
            double amplitude = value_factor / (std::pow(2.0, octaves) - 1.0);
            for (int i = octaves - 1; i >= 0; --i) {
                Layer layer;
                layer.perlin.init(random);
                layer.frequency = frequency;
                layer.amplitude = amplitude;
                layer.smear = smear_y * frequency;
                out.push_back(layer);
                frequency /= 2.0;
                amplitude *= 2.0;
            }
        }

        static double sample_stack(const std::vector<Layer>& stack, double x, double y,
            double z) {
            float total = 0.0f;
            for (const auto& layer : stack) {
                const double layer_x = x * layer.frequency;
                const double layer_y = y * layer.frequency;
                const double layer_z = z * layer.frequency;
                total += layer.perlin.get_smeared(layer_x, layer_y, layer_z, layer.smear) *
                    static_cast<float>(layer.amplitude);
            }
            return total;
        }

        std::vector<Layer> min_noise_;
        std::vector<Layer> max_noise_;
        std::vector<Layer> main_noise_;
        double xz_multiplier_ = 684.412;
        double y_multiplier_ = 684.412;
        double xz_factor_ = 80.0;
        double y_factor_ = 160.0;
    };

    struct DfNode {
        DfKind kind = DfKind::Constant;

        // Scalars, meaning depends on the kind:
        //   Constant -> v0, Gradient -> from/to coordinate + values, Clamp -> bounds,
        //   RangeChoice -> range, Slice -> coordinate, DistanceToPoint -> point.
        double v0 = 0.0;
        double v1 = 0.0;
        double v2 = 0.0;
        double v3 = 0.0;
        int axis = 1;

        DfPtr a;
        DfPtr b;
        DfPtr c;
        std::vector<DfPtr> children;

        std::vector<double> numbers;

        std::vector<SplinePoint> points;

        const NormalNoise* noise = nullptr;
        double xz_scale = 1.0;
        double y_scale = 1.0;
        int cell_height = 8;
        int cell_xz = 4;
        // A cell wider along z than along x only shows up in an `upscale` node that names
        // each axis on its own; the plain `interpolated` node keeps the two equal.
        int cell_z = 4;
        // Index into the per-evaluation cache slots, for `minecraft:cache`.
        int cache_index = -1;
        // Index into the per-chunk interpolation lattices, for `minecraft:interpolated`.
        int interp_index = -1;
        // Set for a `cache` node whose input does not read the height: its answer depends on
        // the column only, so one slot per column serves every height of it.
        mutable bool column_wise = false;

        std::shared_ptr<const BlendedNoise> blended;
    };

    struct EvalContext {
        // A cache node remembers its last position and value. One slot per node, shared by
        // every sample of a chunk, which is what lets the splines ask for the continent field
        // repeatedly without paying for the noise again.
        struct CacheSlot {
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
            double value = 0.0;
            // The pass that wrote the slot. A new pass bumps the counter of the context, so
            // the old contents stop matching without a write per slot.
            std::uint32_t stamp = 0;
        };

        // A noise channel with y_scale 0 answers the same value for every height of a column,
        // and the chunk grid walks fifty seven heights over the same two coordinates. One
        // slot per channel and column turns those into a single evaluation; the value depends
        // only on the world, the channel and the coordinates, so it can never go stale.
        struct ColumnSlot {
            const DfNode* node = nullptr;
            std::uint64_t world = 0;
            double x = 0.0;
            double z = 0.0;
            double value = 0.0;
            bool valid = false;
        };

        std::vector<ColumnSlot> columns =
            std::vector<ColumnSlot>(cache_config().density_column_slots);
        // Identifies the world the evaluation belongs to: two generators on one thread must
        // not read each other's columns.
        std::uint64_t world = 0;
        // The terrain adaptation of the structures of the chunk being generated. Null for a
        // lone column or a chunk no structure shapes.
        const Beardifier* beard = nullptr;

        // Column tops, shared per chunk: material rules ask for the same column many times.
        std::unordered_map<std::uint64_t, double>* column_tops = nullptr;
        std::vector<CacheSlot>* slots = nullptr;
        // An interpolated node blends the eight corners of its cell, and neighbouring blocks
        // share those corners. Keeping the lattice points of the chunk turns that into one
        // evaluation per grid point instead of eight per block. The last cell's corners are
        // kept apart from the map as well: a column walks eight blocks of one cell in a row.
        struct LatticeCell {
            std::uint64_t world = 0;
            double x0 = 0.0;
            double y0 = 0.0;
            double z0 = 0.0;
            bool valid = false;
            double corners[8]{};
        };
        std::vector<LatticeCell> last_cells;
        // The standard interpolated cells of a chunk fit a small dense grid per active node:
        // a cell is a few blocks wide, so the chunk is only a handful of cells across. The
        // dense grids answer the corners without hashing and cover the common case; a node
        // whose cells do not line up with the chunk keeps the sparse map below.
        struct DenseLattice {
            std::uint64_t world = 0;
            int world_x0 = 0;
            int world_z0 = 0;
            int interp = -1;
            int nx = 0;
            int ny = 0;
            int nz = 0;
            double cell_x = 0.0;
            double cell_y = 0.0;
            double cell_z = 0.0;
            std::vector<double> values;
            std::vector<std::uint8_t> computed;
            bool valid = false;
        };
        std::vector<DenseLattice> dense_lattices =
            std::vector<DenseLattice>(cache_config().dense_lattices);
        int dense_next = 0;
        int chunk_origin_x = 0;
        int chunk_origin_z = 0;
        int chunk_origin_y = 0;
        int chunk_height = 0;
        std::vector<std::unordered_map<std::uint64_t, double>>* lattices = nullptr;
        // The world the lattices were filled for. Their keys are coordinates only, so a
        // thread that generates two dimensions would otherwise answer one of them with the
        // field of the other.
        std::uint64_t lattice_world = 0;
        int recursion = 0;
        // The pass number the slots of `owned` belong to.
        std::uint32_t slot_stamp = 0;

        void reset(int slot_count) {
            const CacheConfig& caches = cache_config();
            if (columns.size() != caches.density_column_slots) {
                columns.assign(caches.density_column_slots, ColumnSlot{});
            }
            if (dense_lattices.size() != caches.dense_lattices) {
                dense_lattices.assign(caches.dense_lattices, DenseLattice{});
                dense_next = 0;
            }
            column_tops = nullptr;
            const auto wanted = static_cast<std::size_t>(slot_count);
            if (owned.size() != wanted) {
                owned.assign(wanted, CacheSlot{});
                slot_stamp = 0;
            }
            slots = &owned;
            // One increment retires every slot of the previous pass. A chunk asks for
            // thousands of these, so the array is never written here.
            ++slot_stamp;
            if (slot_stamp == 0) {
                for (CacheSlot& slot : owned) {
                    slot.stamp = 0;
                }
                slot_stamp = 1;
            }
            recursion = 0;
        }

        // Called once per generated chunk: the lattices belong to the chunk's neighbourhood.
        void begin_chunk(int lattice_count, int world_x0 = 0, int world_z0 = 0,
            int world_y0 = 0, int height = 0) {
            if (lattices == nullptr) {
                lattices = &owned_lattices;
            }
            if (owned_lattices.size() < static_cast<std::size_t>(lattice_count)) {
                owned_lattices.resize(static_cast<std::size_t>(lattice_count));
            }
            for (auto& lattice : owned_lattices) {
                lattice.clear();
            }
            chunk_origin_x = world_x0;
            chunk_origin_z = world_z0;
            chunk_origin_y = world_y0;
            chunk_height = height;
        }

    private:
        std::vector<CacheSlot> owned;
        std::vector<std::unordered_map<std::uint64_t, double>> owned_lattices;
    };

    class DensityGraph {
    public:
        bool load(std::uint32_t world_seed, std::string_view functions_text,
            std::string_view noises_text) {
            std::string error;
            if (!functions_document_.load_text(functions_text, error) ||
                !noises_document_.load_text(noises_text, error)) {
                return false;
            }
            const auto noises = json::Value{ noises_document_.root(), true };
            if (!noises_.load(world_seed, noises)) {
                return false;
            }
            raw_.clear();
            resolved_.clear();
            world_seed_ = world_seed;
            factory_ = RandomSource::from_seed(world_seed).fork_positional();

            const auto functions = json::Value{ functions_document_.root(), true };
            const auto entries = entries_of(functions);
            if (!entries.is_array()) {
                return false;
            }
            for (const auto& entry : entries) {
                if (!entry.contains("id") || !entry.contains("data")) {
                    continue;
                }
                raw_[entry["id"].get<std::string>()] = entry["data"];
            }
            return !raw_.empty();
        }

        const NormalNoise* noise(std::string_view id) const { return noises_.find(id); }

        std::size_t noise_count() const noexcept { return noises_.size(); }
        std::size_t function_count() const noexcept { return raw_.size(); }
        int cache_slot_count() const noexcept { return next_cache_index_; }
        int interp_slot_count() const noexcept { return next_interp_index_; }

        DfPtr find(std::string_view id) {
            const std::string key(id);
            if (const auto hit = resolved_.find(key); hit != resolved_.end()) {
                return hit->second;
            }
            if (key == "minecraft:y") {
                auto node = std::make_shared<DfNode>();
                node->kind = DfKind::Y;
                resolved_[key] = node;
                return node;
            }
            if (key == "minecraft:zero") {
                auto node = std::make_shared<DfNode>();
                node->kind = DfKind::Zero;
                resolved_[key] = node;
                return node;
            }
            const auto raw = raw_.find(key);
            if (raw == raw_.end()) {
                return nullptr;
            }
            // Mark before descending: a self-referential definition would otherwise recurse
            // until the stack runs out. A cycle is a broken registry, so the inner reference
            // simply becomes a constant zero.
            const auto placeholder = std::make_shared<DfNode>();
            placeholder->kind = DfKind::Zero;
            resolved_[key] = placeholder;
            const DfPtr parsed = parse(raw->second, 0);
            resolved_[key] = parsed;
            return parsed;
        }

        // A density node written inline in the noise settings (the nether's temperature and
        // vegetation fields are spelled out there instead of being named) compiles through
        // the same parser as the registry entries.
        DfPtr compile(const json::Value& value) { return parse(value, 0); }

        double sample(const DfPtr& node, double x, double y, double z,
            EvalContext& context) const {
            if (!node) {
                return 0.0;
            }
            return eval(*node, x, y, z, context);
        }

        // Splits an add of a column-only part and a height-only part, so a caller that asks
        // the same column at many heights evaluates the column part once. The sum keeps the
        // order of the add node, so both ways round to the same value.
        bool split_column_height(const DfPtr& node, DfPtr& column_part, DfPtr& height_part,
            bool& column_first) const {
            if (!node || node->kind != DfKind::Add) {
                return false;
            }
            if (column_only(node->a, 0) && height_only(node->b, 0)) {
                column_part = node->a;
                height_part = node->b;
                column_first = true;
                return true;
            }
            if (column_only(node->b, 0) && height_only(node->a, 0)) {
                column_part = node->b;
                height_part = node->a;
                column_first = false;
                return true;
            }
            return false;
        }

        // Marks the `cache` nodes that only read the column. Call once after the router has
        // resolved its roots and before any sample runs; the flag is read-only afterwards.
        void prepare_column_caches(const std::vector<DfPtr>& roots) const {
            std::vector<const DfNode*> stack;
            std::unordered_set<const DfNode*> seen;
            const auto push = [&](const DfPtr& child) {
                if (child) {
                    stack.push_back(child.get());
                }
            };
            for (const DfPtr& root : roots) {
                push(root);
            }
            while (!stack.empty()) {
                const DfNode* node = stack.back();
                stack.pop_back();
                if (!seen.insert(node).second) {
                    continue;
                }
                if (node->kind == DfKind::Cache) {
                    node->column_wise = column_only(node->a, 0);
                }
                push(node->a);
                push(node->b);
                push(node->c);
                for (const DfPtr& child : node->children) {
                    push(child);
                }
                for (const SplinePoint& point : node->points) {
                    push(point.value);
                }
            }
        }

    private:
        static json::Value entries_of(const json::Value& root) {
            if (root["data"].is_array()) {
                return root["data"];
            }
            return root["registries"]["entries"];
        }

        DfPtr parse(const json::Value& value, int depth) {
            if (depth > 64) {
                auto zero = std::make_shared<DfNode>();
                zero->kind = DfKind::Zero;
                return zero;
            }
            if (value.is_number()) {
                auto node = std::make_shared<DfNode>();
                node->kind = DfKind::Constant;
                node->v0 = value.get<double>();
                return node;
            }
            if (value.is_string()) {
                const std::string id = value.get<std::string>();
                if (id == "minecraft:y") {
                    auto node = std::make_shared<DfNode>();
                    node->kind = DfKind::Y;
                    return node;
                }
                if (id == "minecraft:zero") {
                    auto node = std::make_shared<DfNode>();
                    node->kind = DfKind::Zero;
                    return node;
                }
                if (const auto hit = resolved_.find(id); hit != resolved_.end() &&
                    hit->second->kind != DfKind::Zero) {
                    return hit->second;
                }
                return find(id);
            }
            if (!value.is_object()) {
                auto zero = std::make_shared<DfNode>();
                zero->kind = DfKind::Zero;
                return zero;
            }

            const std::string type = value.value("type", std::string());
            auto node = std::make_shared<DfNode>();

            // A spline nested inside another spline's points is written without its type
            // wrapper, so the shape is the only thing that identifies it.
            if (type.empty() && value.contains("points") && value.contains("coordinate")) {
                node->kind = DfKind::Spline;
                parse_spline(value, *node, depth + 1);
                return node;
            }

            node->kind = kind_of(type);
            node->axis = axis_of(value.value("axis", std::string("y")));

            switch (node->kind) {
            case DfKind::Constant:
                node->v0 = value.value("value", 0.0);
                break;
            case DfKind::Add:
            case DfKind::Mul:
            case DfKind::Min:
            case DfKind::Max:
            case DfKind::Sub:
            case DfKind::Div:
                node->a = parse_field(value, "left", depth + 1);
                node->b = parse_field(value, "right", depth + 1);
                break;
            case DfKind::Negate:
            case DfKind::Abs:
            case DfKind::Square:
            case DfKind::Cube:
            case DfKind::HalfNegative:
            case DfKind::QuarterNegative:
            case DfKind::Squeeze:
                break;
            case DfKind::Clamp:
                node->a = parse_field(value, "input", depth + 1);
                node->v0 = value.value("min", 0.0);
                node->v1 = value.value("max", 1.0);
                break;
            case DfKind::Gradient:
                node->v0 = value.value("from_coordinate", 0.0);
                node->v1 = value.value("to_coordinate", 1.0);
                node->v2 = value.value("from_value", 0.0);
                node->v3 = value.value("to_value", 1.0);
                break;
            case DfKind::Noise:
                node->noise = noises_.find(value.value("noise", std::string()));
                node->xz_scale = value.value("xz_scale", 1.0);
                node->y_scale = value.value("y_scale", 1.0);
                if (value.contains("shift_x") && !value["shift_x"].is_null()) {
                    node->a = parse(value["shift_x"], depth + 1);
                }
                if (value.contains("shift_z") && !value["shift_z"].is_null()) {
                    node->b = parse(value["shift_z"], depth + 1);
                }
                break;
            case DfKind::Shift:
            case DfKind::ShiftA:
            case DfKind::ShiftB:
                node->noise = noises_.find(value.value("noise", std::string()));
                break;
            case DfKind::BlendDensity:
                node->a = parse_field(value, "input", depth + 1);
                break;
            case DfKind::Cache:
                node->cache_index = next_cache_index_++;
                break;
            case DfKind::Interpolated: {
                node->interp_index = next_interp_index_++;
                node->a = parse_field(value, "input", depth + 1);
                node->cell_xz = std::max(1, value.value("cell_size_xz", 4));
                node->cell_height = std::max(1, value.value("cell_size_y", 8));
                node->cell_z = node->cell_xz;
                // An `upscale` node names the cell of each axis in its own object, so the
                // two horizontal sizes have to be read apart from the vertical one.
                const auto axis_cell = [&value](const char* axis, int fallback) {
                    if (!value.contains(axis) || !value[axis].is_object()) {
                        return fallback;
                    }
                    return std::max(1, value[axis].value("cell_size", fallback));
                };
                node->cell_xz = axis_cell("x", node->cell_xz);
                node->cell_z = axis_cell("z", node->cell_z);
                node->cell_height = axis_cell("y", node->cell_height);
                break;
            }
            case DfKind::Spline:
                parse_spline(value["spline"], *node, depth + 1);
                break;
            case DfKind::RangeChoice:
                node->a = parse_field(value, "input", depth + 1);
                node->v0 = value.value("min_inclusive", -std::numeric_limits<double>::max());
                node->v1 = value.value("max_exclusive", std::numeric_limits<double>::max());
                node->b = parse_field(value, "when_in_range", depth + 1);
                node->c = parse_field(value, "when_out_of_range", depth + 1);
                break;
            case DfKind::IntervalSelect:
                node->a = parse_field(value, "input", depth + 1);
                if (value.contains("thresholds") && value["thresholds"].is_array()) {
                    for (const auto& threshold : value["thresholds"]) {
                        if (threshold.is_number()) {
                            node->numbers.push_back(threshold.get<double>());
                        }
                    }
                }
                if (value.contains("functions") && value["functions"].is_array()) {
                    for (const auto& function : value["functions"]) {
                        node->children.push_back(parse(function, depth + 1));
                    }
                }
                break;
            case DfKind::Lerp:
                node->a = parse_field(value, "alpha", depth + 1);
                node->b = parse_field(value, "first", depth + 1);
                node->c = parse_field(value, "second", depth + 1);
                break;
            case DfKind::FindTopSurface:
                node->a = parse_field(value, "density", depth + 1);
                node->b = parse_field(value, "upper_bound", depth + 1);
                node->v0 = value.value("lower_bound", -64.0);
                node->cell_height = std::max(1, value.value("cell_height", 8));
                break;
            case DfKind::OldBlendedNoise: {
                auto blended = std::make_shared<BlendedNoise>();
                blended->init(factory_, value.value("xz_scale", 1.0),
                    value.value("y_scale", 1.0), value.value("xz_factor", 80.0),
                    value.value("y_factor", 160.0),
                    value.value("smear_scale_multiplier", 8.0));
                node->blended = blended;
                break;
            }
            case DfKind::Slice:
                node->a = parse_field(value, "input", depth + 1);
                node->v0 = value.value("coordinate", 0.0);
                break;
            case DfKind::DistanceToPoint:
                if (value.contains("point") && value["point"].is_array()) {
                    for (const auto& coordinate : value["point"]) {
                        if (coordinate.is_number()) {
                            node->numbers.push_back(coordinate.get<double>());
                        }
                    }
                }
                node->v0 = value.value("metric", std::string("euclidean")) == "manhattan" ? 1.0 : 0.0;
                break;
            default:
                break;
            }

            // Unary nodes all read `input`; doing it here keeps the switch above readable.
            if (node->a == nullptr && (node->kind == DfKind::Negate || node->kind == DfKind::Abs ||
                node->kind == DfKind::Square || node->kind == DfKind::Cube ||
                node->kind == DfKind::HalfNegative || node->kind == DfKind::QuarterNegative ||
                node->kind == DfKind::Squeeze || node->kind == DfKind::BlendDensity ||
                node->kind == DfKind::Cache)) {
                node->a = parse_field(value, "input", depth + 1);
            }
            return node;
        }

        DfPtr parse_field(const json::Value& object, const char* name, int depth) {
            if (!object.contains(name) || object[name].is_null()) {
                return nullptr;
            }
            return parse(object[name], depth);
        }

        void parse_spline(const json::Value& spline, DfNode& node, int depth) {
            if (!spline.is_object() || depth > 64) {
                return;
            }
            if (spline.contains("coordinate")) {
                node.a = parse(spline["coordinate"], depth + 1);
            }
            if (!spline.contains("points") || !spline["points"].is_array()) {
                return;
            }
            for (const auto& point : spline["points"]) {
                SplinePoint parsed;
                parsed.location = point.value("location", 0.0);
                parsed.derivative = point.value("derivative", 0.0);
                if (point.contains("value")) {
                    parsed.value = parse(point["value"], depth + 1);
                }
                node.points.push_back(std::move(parsed));
            }
        }

        static DfKind kind_of(std::string_view type) {
            if (type == "minecraft:y") return DfKind::Y;
            if (type == "minecraft:add") return DfKind::Add;
            if (type == "minecraft:mul") return DfKind::Mul;
            if (type == "minecraft:min") return DfKind::Min;
            if (type == "minecraft:max") return DfKind::Max;
            if (type == "minecraft:sub") return DfKind::Sub;
            if (type == "minecraft:div") return DfKind::Div;
            if (type == "minecraft:negate") return DfKind::Negate;
            if (type == "minecraft:abs") return DfKind::Abs;
            if (type == "minecraft:square") return DfKind::Square;
            if (type == "minecraft:cube") return DfKind::Cube;
            if (type == "minecraft:half_negative") return DfKind::HalfNegative;
            if (type == "minecraft:quarter_negative") return DfKind::QuarterNegative;
            if (type == "minecraft:squeeze") return DfKind::Squeeze;
            if (type == "minecraft:clamp") return DfKind::Clamp;
            if (type == "minecraft:gradient" || type == "minecraft:y_clamped_gradient") {
                return DfKind::Gradient;
            }
            if (type == "minecraft:noise") return DfKind::Noise;
            if (type == "minecraft:shift") return DfKind::Shift;
            if (type == "minecraft:shift_a") return DfKind::ShiftA;
            if (type == "minecraft:shift_b") return DfKind::ShiftB;
            if (type == "minecraft:spline") return DfKind::Spline;
            if (type == "minecraft:range_choice") return DfKind::RangeChoice;
            if (type == "minecraft:interval_select") return DfKind::IntervalSelect;
            if (type == "minecraft:lerp") return DfKind::Lerp;
            if (type == "minecraft:blend_density") return DfKind::BlendDensity;
            if (type == "minecraft:blend_alpha") return DfKind::BlendAlpha;
            if (type == "minecraft:blend_offset") return DfKind::BlendOffset;
            if (type == "minecraft:beardifier") return DfKind::Beardifier;
            if (type == "minecraft:find_top_surface") return DfKind::FindTopSurface;
            if (type == "minecraft:old_blended_noise") return DfKind::OldBlendedNoise;
            if (type == "minecraft:slice") return DfKind::Slice;
            if (type == "minecraft:distance_to_point") return DfKind::DistanceToPoint;
            if (type == "minecraft:cache") return DfKind::Cache;
            if (type == "minecraft:interpolated") return DfKind::Interpolated;
            if (type == "minecraft:upscale") return DfKind::Interpolated;
            if (type == "minecraft:constant") return DfKind::Constant;
            if (type == "minecraft:zero") return DfKind::Zero;
            return DfKind::Zero;
        }

        static int axis_of(std::string_view axis) {
            if (axis == "x") return 0;
            if (axis == "z") return 2;
            return 1;
        }

        double eval(const DfNode& node, double x, double y, double z,
            EvalContext& context) const {
            switch (node.kind) {
            case DfKind::Constant: return node.v0;
            case DfKind::Y: return y;
            case DfKind::Zero: return 0.0;
            case DfKind::Add: return eval_of(node.a, x, y, z, context) +
                eval_of(node.b, x, y, z, context);
            case DfKind::Mul: return eval_of(node.a, x, y, z, context) *
                eval_of(node.b, x, y, z, context);
            case DfKind::Min: return std::min(eval_of(node.a, x, y, z, context),
                eval_of(node.b, x, y, z, context));
            case DfKind::Max: return std::max(eval_of(node.a, x, y, z, context),
                eval_of(node.b, x, y, z, context));
            case DfKind::Sub: return eval_of(node.a, x, y, z, context) -
                eval_of(node.b, x, y, z, context);
            case DfKind::Div: {
                const double divisor = eval_of(node.b, x, y, z, context);
                return divisor == 0.0 ? 0.0 : eval_of(node.a, x, y, z, context) / divisor;
            }
            case DfKind::Negate: return -eval_of(node.a, x, y, z, context);
            case DfKind::Abs: return std::abs(eval_of(node.a, x, y, z, context));
            case DfKind::Square: {
                const double value = eval_of(node.a, x, y, z, context);
                return value * value;
            }
            case DfKind::Cube: {
                const double value = eval_of(node.a, x, y, z, context);
                return value * value * value;
            }
            case DfKind::HalfNegative: {
                const double value = eval_of(node.a, x, y, z, context);
                return value < 0.0 ? value * 0.5 : value;
            }
            case DfKind::QuarterNegative: {
                const double value = eval_of(node.a, x, y, z, context);
                return value < 0.0 ? value * 0.25 : value;
            }
            case DfKind::Squeeze: {
                const double clamped = std::clamp(eval_of(node.a, x, y, z, context), -1.0, 1.0);
                return clamped / 2.0 - clamped * clamped * clamped / 24.0;
            }
            case DfKind::Clamp:
                return std::clamp(eval_of(node.a, x, y, z, context), node.v0, node.v1);
            case DfKind::Gradient: {
                const double coordinate = node.axis == 0 ? x : (node.axis == 2 ? z : y);
                const double span = node.v1 - node.v0;
                const double t = span == 0.0 ? 0.0 : std::clamp((coordinate - node.v0) / span,
                    0.0, 1.0);
                return node.v2 + (node.v3 - node.v2) * t;
            }
            case DfKind::Noise: {
                if (node.noise == nullptr || node.noise->empty()) {
                    return 0.0;
                }
                // A channel without a vertical scale, whose shifts are the game's own shift
                // functions, answers the same value for every height of a column.
                const bool column_wise = node.y_scale == 0.0 && is_shift_like(node.a) &&
                    is_shift_like(node.b);
                EvalContext::ColumnSlot* slot = nullptr;
                if (column_wise) {
                    slot = &context.columns[column_slot_of(node, x, z, context)];
                    if (slot->valid && slot->node == &node && slot->world == context.world &&
                        slot->x == x && slot->z == z) {
                        return slot->value;
                    }
                }
                const double shift_x = node.a ? eval_of(node.a, x, y, z, context) : 0.0;
                const double shift_z = node.b ? eval_of(node.b, x, y, z, context) : 0.0;
                const double value_out = node.noise->sample(x * node.xz_scale + shift_x,
                    y * node.y_scale, z * node.xz_scale + shift_z);
                if (slot != nullptr) {
                    slot->node = &node;
                    slot->world = context.world;
                    slot->x = x;
                    slot->z = z;
                    slot->value = value_out;
                    slot->valid = true;
                }
                return value_out;
            }
            case DfKind::Shift:
                return node.noise == nullptr ? 0.0
                    : node.noise->sample(x * 0.25, y * 0.25, z * 0.25) * 4.0;
            case DfKind::ShiftA:
                return node.noise == nullptr ? 0.0
                    : node.noise->sample(x * 0.25, 0.0, z * 0.25) * 4.0;
            case DfKind::ShiftB:
                return node.noise == nullptr ? 0.0
                    : node.noise->sample(z * 0.25, x * 0.25, 0.0) * 4.0;
            case DfKind::BlendDensity:
            case DfKind::Cache: {
                if (node.kind == DfKind::Cache && node.column_wise) {
                    EvalContext::ColumnSlot& slot = context.columns[column_slot_of(node, x, z,
                        context)];
                    if (slot.valid && slot.node == &node && slot.world == context.world &&
                        slot.x == x && slot.z == z) {
                        return slot.value;
                    }
                    const double value = eval_of(node.a, x, y, z, context);
                    slot.node = &node;
                    slot.world = context.world;
                    slot.x = x;
                    slot.z = z;
                    slot.value = value;
                    slot.valid = true;
                    return value;
                }
                if (node.kind == DfKind::BlendDensity || node.cache_index < 0 ||
                    context.slots == nullptr ||
                    context.slots->size() <= static_cast<std::size_t>(node.cache_index)) {
                    return eval_of(node.a, x, y, z, context);
                }
                auto& slot = (*context.slots)[static_cast<std::size_t>(node.cache_index)];
                if (slot.stamp == context.slot_stamp && slot.x == x && slot.y == y &&
                    slot.z == z) {
                    return slot.value;
                }
                const double value = eval_of(node.a, x, y, z, context);
                slot = EvalContext::CacheSlot{ x, y, z, value, context.slot_stamp };
                return value;
            }
            // Nothing is blended while a chunk is generated from scratch, so the weight is
            // one and the offset zero: the second branch is taken verbatim.
            case DfKind::BlendAlpha:
                return 1.0;
            case DfKind::BlendOffset:
                return 0.0;
            case DfKind::Beardifier:
                return context.beard == nullptr ? 0.0
                    : static_cast<double>(context.beard->sample(
                          static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)),
                          static_cast<int>(std::floor(z))));
            case DfKind::Interpolated:
                return interpolated(node, x, y, z, context);
            case DfKind::Spline:
                return spline(node, x, y, z, context);
            case DfKind::RangeChoice: {
                const double value = eval_of(node.a, x, y, z, context);
                const bool inside = value >= node.v0 && value < node.v1;
                return eval_of(inside ? node.b : node.c, x, y, z, context);
            }
            case DfKind::IntervalSelect: {
                const double value = eval_of(node.a, x, y, z, context);
                std::size_t index = 0;
                while (index < node.numbers.size() && value >= node.numbers[index]) {
                    ++index;
                }
                if (index >= node.children.size()) {
                    return 0.0;
                }
                return eval_of(node.children[index], x, y, z, context);
            }
            case DfKind::Lerp: {
                const double alpha = std::clamp(eval_of(node.a, x, y, z, context), 0.0, 1.0);
                const double first = eval_of(node.b, x, y, z, context);
                const double second = eval_of(node.c, x, y, z, context);
                return first + (second - first) * alpha;
            }
            case DfKind::FindTopSurface:
                return top_surface(node, x, z, context);
            case DfKind::OldBlendedNoise:
                return node.blended ? node.blended->sample(x, y, z) : 0.0;
            case DfKind::Slice: {
                const double coordinate = node.v0;
                return eval_of(node.a,
                    node.axis == 0 ? coordinate : x,
                    node.axis == 1 ? coordinate : y,
                    node.axis == 2 ? coordinate : z, context);
            }
            case DfKind::DistanceToPoint: {
                const double px = node.numbers.size() > 0 ? node.numbers[0] : 0.0;
                const double py = node.numbers.size() > 1 ? node.numbers[1] : 0.0;
                const double pz = node.numbers.size() > 2 ? node.numbers[2] : 0.0;
                const double dx = x - px;
                const double dy = y - py;
                const double dz = z - pz;
                if (node.v0 != 0.0) {
                    return std::abs(dx) + std::abs(dy) + std::abs(dz);
                }
                return std::sqrt(dx * dx + dy * dy + dz * dz);
            }
            default:
                return 0.0;
            }
        }

        double eval_of(const DfPtr& node, double x, double y, double z,
            EvalContext& context) const {
            return node ? eval(*node, x, y, z, context) : 0.0;
        }

        // Whether evaluating this subtree can ever read the height argument. The answer is
        // conservative: anything the walk does not account for counts as height-dependent.
        bool column_only(const DfPtr& node, int depth) const {
            if (!node) {
                return true;
            }
            if (depth > 64) {
                return false;
            }
            const auto child = [&](const DfPtr& value) {
                return column_only(value, depth + 1);
            };
            switch (node->kind) {
            case DfKind::Constant:
            case DfKind::Zero:
            case DfKind::BlendAlpha:
            case DfKind::BlendOffset:
            case DfKind::ShiftA:
            case DfKind::ShiftB:
                return true;
            case DfKind::Beardifier:
                return false;
            case DfKind::Y:
            case DfKind::Shift:
            case DfKind::Interpolated:
            case DfKind::FindTopSurface:
            case DfKind::OldBlendedNoise:
            case DfKind::DistanceToPoint:
                return false;
            case DfKind::Gradient:
                return node->axis != 1;
            case DfKind::Noise:
                return node->y_scale == 0.0 && is_shift_like(node->a) &&
                    is_shift_like(node->b);
            case DfKind::Add:
            case DfKind::Mul:
            case DfKind::Min:
            case DfKind::Max:
            case DfKind::Sub:
            case DfKind::Div:
                return child(node->a) && child(node->b);
            case DfKind::Negate:
            case DfKind::Abs:
            case DfKind::Square:
            case DfKind::Cube:
            case DfKind::HalfNegative:
            case DfKind::QuarterNegative:
            case DfKind::Squeeze:
            case DfKind::Clamp:
            case DfKind::BlendDensity:
            case DfKind::Cache:
                return child(node->a);
            case DfKind::RangeChoice:
                return child(node->a) && child(node->b) && child(node->c);
            case DfKind::IntervalSelect:
                if (!child(node->a)) {
                    return false;
                }
                for (const DfPtr& value : node->children) {
                    if (!child(value)) {
                        return false;
                    }
                }
                return true;
            case DfKind::Lerp:
                return child(node->a) && child(node->b) && child(node->c);
            case DfKind::Spline:
                if (!child(node->a)) {
                    return false;
                }
                for (const SplinePoint& point : node->points) {
                    if (!child(point.value)) {
                        return false;
                    }
                }
                return true;
            case DfKind::Slice:
                return node->axis == 1 || child(node->a);
            default:
                return false;
            }
        }

        // Whether the subtree reads only the height. Conservative: an unlisted node counts as
        // height-dependent, which only costs a split.
        bool height_only(const DfPtr& node, int depth) const {
            if (!node) {
                return true;
            }
            if (depth > 64) {
                return false;
            }
            const auto child = [&](const DfPtr& value) {
                return height_only(value, depth + 1);
            };
            switch (node->kind) {
            case DfKind::Constant:
            case DfKind::Zero:
            case DfKind::Y:
                return true;
            case DfKind::Gradient:
                return node->axis == 1;
            case DfKind::Add:
            case DfKind::Mul:
            case DfKind::Min:
            case DfKind::Max:
            case DfKind::Sub:
            case DfKind::Div:
                return child(node->a) && child(node->b);
            case DfKind::Negate:
            case DfKind::Abs:
            case DfKind::Square:
            case DfKind::Cube:
            case DfKind::HalfNegative:
            case DfKind::QuarterNegative:
            case DfKind::Squeeze:
            case DfKind::Clamp:
                return child(node->a);
            default:
                return false;
            }
        }

        // The shift channels of the game ignore the height — except Shift itself, which
        // samples its noise at y * 0.25 — which is what lets a noise node that only carries
        // the flat channels be answered once per column.
        static bool is_shift_like(const DfPtr& node) {
            if (!node) {
                return true;
            }
            // The preset wraps the shift channels in a cache node, so look through it.
            if (node->kind == DfKind::Cache) {
                return is_shift_like(node->a);
            }
            return node->kind == DfKind::ShiftA || node->kind == DfKind::ShiftB;
        }

        static std::uint64_t double_bits(double value) {
            std::uint64_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            return bits;
        }

        static std::size_t column_slot_of(const DfNode& node, double x, double z,
            const EvalContext& context) {
            std::uint64_t mixed = reinterpret_cast<std::uint64_t>(&node);
            mixed ^= double_bits(x) * 0x9E3779B97F4A7C15ull;
            mixed ^= double_bits(z) * 0xC2B2AE3D27D4EB4Full;
            mixed ^= context.world;
            mixed ^= mixed >> 33;
            mixed *= 0xff51afd7ed558ccdull;
            mixed ^= mixed >> 29;
            return static_cast<std::size_t>(mixed) & (context.columns.size() - 1);
        }

        // Piecewise cubic Hermite through the control points, extended linearly past the
        // ends: the shape the game's splines are built from.
        double spline(const DfNode& node, double x, double y, double z,
            EvalContext& context) const {
            if (node.points.empty()) {
                return 0.0;
            }
            const double input = eval_of(node.a, x, y, z, context);

            if (input <= node.points.front().location) {
                const auto& point = node.points.front();
                const double value = eval_of(point.value, x, y, z, context);
                return value + point.derivative * (input - point.location);
            }
            if (input >= node.points.back().location) {
                const auto& point = node.points.back();
                const double value = eval_of(point.value, x, y, z, context);
                return value + point.derivative * (input - point.location);
            }

            std::size_t index = 0;
            while (index + 1 < node.points.size() &&
                input >= node.points[index + 1].location) {
                ++index;
            }
            const auto& first = node.points[index];
            const auto& second = node.points[index + 1];
            const double span = second.location - first.location;
            if (span <= 0.0) {
                return eval_of(first.value, x, y, z, context);
            }
            const double t = (input - first.location) / span;
            const double y1 = eval_of(first.value, x, y, z, context);
            const double y2 = eval_of(second.value, x, y, z, context);
            const double a = first.derivative * span - (y2 - y1);
            const double b = -second.derivative * span + (y2 - y1);
            const double result = (y1 + (y2 - y1) * t) + t * (1.0 - t) * (a + (b - a) * t);
            return result;
        }

        static std::uint64_t lattice_key(double x, double y, double z) {
            const auto ix = static_cast<std::int64_t>(x);
            const auto iy = static_cast<std::int64_t>(y);
            const auto iz = static_cast<std::int64_t>(z);
            return (static_cast<std::uint64_t>(ix & 0x1FFFFF) << 42) |
                (static_cast<std::uint64_t>(iy & 0x1FFFFF) << 21) |
                static_cast<std::uint64_t>(iz & 0x1FFFFF);
        }

        // Reads the eight corners of an interpolation cell, keeping every lattice point the
        // chunk has already asked for. Returns false when no chunk lattice is open, in which
        // case the caller samples the corners directly.
        bool lattice_corners(const DfNode& node, EvalContext& context, double x0, double y0,
            double z0, double cell_x, double cell_y, double cell_z, double corners[8]) const {
            if (context.lattices == nullptr || node.interp_index < 0) {
                return false;
            }
            if (static_cast<std::size_t>(node.interp_index) >= context.lattices->size()) {
                return false;
            }
            if (context.lattice_world != context.world) {
                for (auto& stale : *context.lattices) {
                    stale.clear();
                }
                context.lattice_world = context.world;
            }
            const auto interp_index = static_cast<std::size_t>(node.interp_index);
            if (context.last_cells.size() <= interp_index) {
                context.last_cells.resize(interp_index + 1);
            }
            EvalContext::LatticeCell& last = context.last_cells[interp_index];
            if (last.valid && last.world == context.world && last.x0 == x0 &&
                last.y0 == y0 && last.z0 == z0) {
                for (int corner = 0; corner < 8; ++corner) {
                    corners[corner] = last.corners[corner];
                }
                return true;
            }
            if (context.chunk_height > 0 && node.cell_xz > 0 && node.cell_height > 0 &&
                node.cell_z > 0 && node.cell_xz == node.cell_z &&
                16 % node.cell_xz == 0 && context.chunk_height % node.cell_height == 0 &&
                context.chunk_origin_x % node.cell_xz == 0 &&
                context.chunk_origin_z % node.cell_z == 0 &&
                context.chunk_origin_y % node.cell_height == 0) {
                const int nx = 16 / node.cell_xz + 1;
                const int nz = 16 / node.cell_z + 1;
                const int ny = context.chunk_height / node.cell_height + 1;
                EvalContext::DenseLattice* dense = nullptr;
                for (auto& candidate : context.dense_lattices) {
                    if (candidate.valid && candidate.interp == node.interp_index) {
                        dense = &candidate;
                        break;
                    }
                }
                if (dense == nullptr && context.dense_next <
                    static_cast<int>(context.dense_lattices.size())) {
                    dense = &context.dense_lattices[
                        static_cast<std::size_t>(context.dense_next++)];
                    dense->interp = node.interp_index;
                    dense->valid = true;
                }
                if (dense != nullptr && (dense->world != context.world ||
                    dense->world_x0 != context.chunk_origin_x ||
                    dense->world_z0 != context.chunk_origin_z ||
                    dense->nx != nx || dense->ny != ny || dense->nz != nz)) {
                    dense->world = context.world;
                    dense->world_x0 = context.chunk_origin_x;
                    dense->world_z0 = context.chunk_origin_z;
                    dense->nx = nx;
                    dense->ny = ny;
                    dense->nz = nz;
                    dense->cell_x = static_cast<double>(node.cell_xz);
                    dense->cell_y = static_cast<double>(node.cell_height);
                    dense->cell_z = static_cast<double>(node.cell_z);
                    dense->values.assign(static_cast<std::size_t>(nx * ny * nz), 0.0);
                    dense->computed.assign(static_cast<std::size_t>(nx * ny * nz), 0);
                }
                if (dense != nullptr) {
                const int ix = static_cast<int>(
                    (x0 - static_cast<double>(context.chunk_origin_x)) / dense->cell_x);
                const int iz = static_cast<int>(
                    (z0 - static_cast<double>(context.chunk_origin_z)) / dense->cell_z);
                const int iy = static_cast<int>(
                    (y0 - static_cast<double>(context.chunk_origin_y)) / dense->cell_y);
                // All eight corners must live inside the dense grid: the corner indices
                // are ix+1/iy+1/iz+1, so a cell on the far edge would read past the end
                // (and X/Z overflow would alias the next row). Edge cells take the sparse
                // lattice path instead.
                if (ix >= 0 && ix + 1 < nx && iz >= 0 && iz + 1 < nz &&
                    iy >= 0 && iy + 1 < ny) {
                    const int cx = static_cast<int>(node.cell_xz);
                    const int cy = node.cell_height;
                    const int cz = node.cell_z;
                    for (int corner = 0; corner < 8; ++corner) {
                        const int ox = (corner & 1) != 0 ? 1 : 0;
                        const int oz = (corner & 2) != 0 ? 1 : 0;
                        const int oy = (corner & 4) != 0 ? 1 : 0;
                        const int qx = ix + ox;
                        const int qy = iy + oy;
                        const int qz = iz + oz;
                        const std::size_t at_index =
                            (static_cast<std::size_t>(qy) * static_cast<std::size_t>(nz) +
                             static_cast<std::size_t>(qz)) * static_cast<std::size_t>(nx) +
                            static_cast<std::size_t>(qx);
                        if (dense->computed[at_index] == 0) {
                            dense->values[at_index] = eval_of(node.a,
                                static_cast<double>(context.chunk_origin_x + qx * cx),
                                static_cast<double>(context.chunk_origin_y + qy * cy),
                                static_cast<double>(context.chunk_origin_z + qz * cz),
                                context);
                            dense->computed[at_index] = 1;
                        }
                        corners[corner] = dense->values[at_index];
                    }
                    // eval_of above can recurse into another interpolation node and grow
                    // last_cells, so the reference taken before the recursion is stale.
                    EvalContext::LatticeCell& fresh = context.last_cells[interp_index];
                    fresh.world = context.world;
                    fresh.x0 = x0;
                    fresh.y0 = y0;
                    fresh.z0 = z0;
                    fresh.valid = true;
                    for (int corner = 0; corner < 8; ++corner) {
                        fresh.corners[corner] = corners[corner];
                    }
                    return true;
                }
                }
            }
            auto& lattice = (*context.lattices)[interp_index];
            if (lattice.size() > (1u << 18)) {
                lattice.clear();
            }
            for (int corner = 0; corner < 8; ++corner) {
                const double cx = x0 + ((corner & 1) != 0 ? cell_x : 0.0);
                const double cy = y0 + ((corner & 4) != 0 ? cell_y : 0.0);
                const double cz = z0 + ((corner & 2) != 0 ? cell_z : 0.0);
                const std::uint64_t key = lattice_key(cx, cy, cz);
                const auto hit = lattice.find(key);
                if (hit != lattice.end()) {
                    corners[corner] = hit->second;
                    continue;
                }
                const double value = eval_of(node.a, cx, cy, cz, context);
                lattice.emplace(key, value);
                corners[corner] = value;
            }
            // Same stale-reference hazard as the dense path: the corner evals above can
            // resize last_cells through a nested interpolation node.
            EvalContext::LatticeCell& fresh = context.last_cells[interp_index];
            fresh.world = context.world;
            fresh.x0 = x0;
            fresh.y0 = y0;
            fresh.z0 = z0;
            fresh.valid = true;
            for (int corner = 0; corner < 8; ++corner) {
                fresh.corners[corner] = corners[corner];
            }
            return true;
        }

        // A nested interpolated node has its own cell grid, coarser than the block it is
        // asked about. Sampling the eight corners of that cell and blending them is what the
        // game does when it prefills the grid a spline is evaluated on.
        double interpolated(const DfNode& node, double x, double y, double z,
            EvalContext& context) const {
            const double cell_x = static_cast<double>(node.cell_xz);
            const double cell_y = static_cast<double>(node.cell_height);
            const double cell_z = static_cast<double>(node.cell_z);
            const double x0 = std::floor(x / cell_x) * cell_x;
            const double y0 = std::floor(y / cell_y) * cell_y;
            const double z0 = std::floor(z / cell_z) * cell_z;
            if (x0 == x && y0 == y && z0 == z) {
                return eval_of(node.a, x, y, z, context);
            }
            const double tx = (x - x0) / cell_x;
            const double ty = (y - y0) / cell_y;
            const double tz = (z - z0) / cell_z;

            double corners[8] = {};
            if (!lattice_corners(node, context, x0, y0, z0, cell_x, cell_y, cell_z, corners)) {
                corners[0] = eval_of(node.a, x0, y0, z0, context);
                corners[1] = eval_of(node.a, x0 + cell_x, y0, z0, context);
                corners[2] = eval_of(node.a, x0, y0, z0 + cell_z, context);
                corners[3] = eval_of(node.a, x0 + cell_x, y0, z0 + cell_z, context);
                corners[4] = eval_of(node.a, x0, y0 + cell_y, z0, context);
                corners[5] = eval_of(node.a, x0 + cell_x, y0 + cell_y, z0, context);
                corners[6] = eval_of(node.a, x0, y0 + cell_y, z0 + cell_z, context);
                corners[7] = eval_of(node.a, x0 + cell_x, y0 + cell_y, z0 + cell_z, context);
            }
            const double c000 = corners[0];
            const double c100 = corners[1];
            const double c010 = corners[2];
            const double c110 = corners[3];
            const double c001 = corners[4];
            const double c101 = corners[5];
            const double c011 = corners[6];
            const double c111 = corners[7];
            const double bottom = (c000 + (c100 - c000) * tx) +
                ((c010 + (c110 - c010) * tx) - (c000 + (c100 - c000) * tx)) * tz;
            const double top = (c001 + (c101 - c001) * tx) +
                ((c011 + (c111 - c011) * tx) - (c001 + (c101 - c001) * tx)) * tz;
            return bottom + (top - bottom) * ty;
        }

        // The top of the noise surface: probe the density at cell lattice heights from the
        // upper bound down and answer the first cell that is solid, as the game does. Aquifer
        // surface levels and material rules ask this per column, so the answer is kept.
        double top_surface(const DfNode& node, double x, double z, EvalContext& context) const {
            const std::uint64_t key = (static_cast<std::uint64_t>(
                static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor(x)))) << 32) |
                static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor(z)));
            if (context.column_tops != nullptr) {
                if (const auto hit = context.column_tops->find(key);
                    hit != context.column_tops->end()) {
                    return hit->second;
                }
            }
            if (context.recursion > 0) {
                return node.v0;
            }

            ++context.recursion;
            const float upper = node.b
                ? static_cast<float>(eval_of(node.b, x, 0.0, z, context)) : 320.0f;
            const int lower = static_cast<int>(node.v0);
            const int top_y = static_cast<int>(std::floor(
                upper / static_cast<float>(node.cell_height))) * node.cell_height;
            int result = lower;
            if (top_y > lower) {
                for (int probe_y = top_y; probe_y >= lower; probe_y -= node.cell_height) {
                    const float density = static_cast<float>(eval_of(node.a, x, probe_y, z, context));
                    if (density > 0.0f) {
                        result = probe_y;
                        break;
                    }
                }
            }
            --context.recursion;

            if (context.column_tops != nullptr) {
                (*context.column_tops)[key] = static_cast<double>(result);
            }
            return static_cast<double>(result);
        }

        NoiseRegistry noises_;
        json::Document functions_document_;
        json::Document noises_document_;
        std::unordered_map<std::string, json::Value> raw_;
        mutable         std::unordered_map<std::string, DfPtr> resolved_;
        int next_cache_index_ = 0;
        int next_interp_index_ = 0;
        std::uint32_t world_seed_ = 0;
        PositionalFactory factory_;
    };

} // namespace terila::world::worldgen
