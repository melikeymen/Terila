#pragma once

// The chunk's ore and stone veins, drawn the way the game draws them. A vein is not something
// the terrain knows while it paints rock: the game finishes the chunk first and then walks the
// biome's decoration steps, giving every placed feature a stream of its own that starts from
// the chunk's decoration seed, the feature's position in its step and the step number. This
// header rebuilds that chain for the ore features: the seed chain, the order the game sorts the
// features into, the placement modifiers that pick a spot in the chunk, and the vein body
// itself, so a vein lands on the block it lands on in the game instead of wherever a hash puts
// it.
//
// Ores, disks, cave patches and the sea-floor vegetation (kelp and seagrass) are grown here.
// Every other feature keeps its own shortcut in the rest of the generator; they still take
// part in the feature order, because that order decides a feature's index and therefore its
// seed.

#include "data/input_store.hpp"
#include "world/terrain_biomes.hpp"
#include "world/worldgen/cache_config.hpp"
#include "world/worldgen/density/noise.hpp"
#include "world/worldgen/java_random.hpp"
#include "world/worldgen/structures/template.hpp"
#include "log/logger.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "world/worldgen/json_alias.hpp"

namespace terila::world::worldgen {

    // The pristine terrain of the three by three chunk ring around the chunk being
    // decorated, indexed by chunk offset plus one. The generator fills it so a feature
    // reading a neighbour block indexes the array directly instead of calling back out
    // through a function for every block.
    struct TerrainRing {
        const std::int32_t* blocks[3][3]{};
    };

    // One chunk as the decoration pass sees it: the finished rock, and the biome of a column.
    // A block read outside the chunk answers nothing, which is what the vein's target test
    // needs to know about a cell it cannot write anyway.
    struct DecorationView {
        std::int32_t cx = 0;
        std::int32_t cz = 0;
        std::int32_t min_y = -64;
        std::int32_t world_top = 320;
        int sea_level = 63;
        std::vector<std::int32_t>* blocks = nullptr;
        std::int32_t air = 0;
        std::int32_t water = 0;
        std::int32_t lava = 0;
        std::function<int(std::int32_t, int, std::int32_t)> biome_at;
        // The blocks of a chunk outside the one being generated, or -1 when the pass has
        // none: a feature rooted in a neighbour chunk still sees the cave it grows in.
        std::function<std::int32_t(std::int32_t, int, std::int32_t)> terrain_at;
        const TerrainRing* terrain_ring = nullptr;
        // Identifies the generator that owns the terrain ring, so per-origin results can
        // survive from one chunk to the next without mixing two worlds.
        std::uint64_t ring_salt = 0;
        // The overworld generator sets this so features whose biome list has no overworld
        // biome are skipped before their placement chain runs.
        bool overworld_only = false;
        std::int32_t solid = 0;
        // The top solid block of a column outside the neighbour ring: the density walk the
        // generator already makes, used only to keep a feature stream in step for a position
        // that cannot write into this chunk anyway.
        std::function<int(std::int32_t, std::int32_t)> column_top;
    };

    namespace detail {
        // The game's old LCG stream: the biome info noise is seeded through it.
        class LegacyLcg {
        public:
            explicit LegacyLcg(std::int64_t seed) {
                seed_ = (static_cast<std::uint64_t>(seed) ^ 25214903917ull) &
                    ((1ull << 48) - 1);
            }

            int next(int bits) {
                seed_ = (seed_ * 25214903917ull + 11ull) & ((1ull << 48) - 1);
                return static_cast<int>(seed_ >> (48 - bits));
            }

            int next_int(int bound) {
                if ((bound & -bound) == bound) {
                    return static_cast<int>((static_cast<std::int64_t>(bound) * next(31)) >> 31);
                }
                int value = 0;
                int remainder = 0;
                do {
                    value = next(31);
                    remainder = value % bound;
                } while (value - remainder + (bound - 1) < 0);
                return remainder;
            }

            double next_double() {
                const std::int64_t high = static_cast<std::int64_t>(next(26)) << 27;
                const std::int64_t low = next(27);
                return static_cast<double>(high + low) * 1.1102230246251565e-16;
            }

        private:
            std::uint64_t seed_ = 0;
        };

        // The 2D simplex noise the kelp density reads. The permutation table comes from the
        // old LCG seeded at 2345 and the offset is discarded, so the field is fixed for the
        // whole process.
        class BiomeInfoNoise {
        public:
            BiomeInfoNoise() {
                LegacyLcg random(2345);
                (void)random.next_double();
                (void)random.next_double();
                (void)random.next_double();
                for (int i = 0; i < 256; ++i) {
                    perms_[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i);
                }
                for (int i = 0; i < 256; ++i) {
                    const int offset = random.next_int(256 - i);
                    const std::uint8_t temporary = perms_[static_cast<std::size_t>(i)];
                    perms_[static_cast<std::size_t>(i)] =
                        perms_[static_cast<std::size_t>(offset + i)];
                    perms_[static_cast<std::size_t>(offset + i)] = temporary;
                }
            }

            float get(double x_in, double y_in) const {
                constexpr double kSqrt3 = 1.7320508075688772;
                constexpr double kF2 = 0.5 * (kSqrt3 - 1.0);
                constexpr double kG2 = (3.0 - kSqrt3) / 6.0;
                const double s = (x_in + y_in) * kF2;
                const int i = static_cast<int>(std::floor(x_in + s));
                const int j = static_cast<int>(std::floor(y_in + s));
                const double t = static_cast<double>(i + j) * kG2;
                const double x0 = x_in - (static_cast<double>(i) - t);
                const double y0 = y_in - (static_cast<double>(j) - t);
                int i1 = 0;
                int j1 = 0;
                if (x0 > y0) {
                    i1 = 1;
                }
                else {
                    j1 = 1;
                }
                const double x1 = x0 - static_cast<double>(i1) + kG2;
                const double y1 = y0 - static_cast<double>(j1) + kG2;
                const double x2 = x0 - 1.0 + 2.0 * kG2;
                const double y2 = y0 - 1.0 + 2.0 * kG2;
                const int ii = i & 0xFF;
                const int jj = j & 0xFF;
                const int gi0 = permute(ii + permute(jj)) % 12;
                const int gi1 = permute(ii + i1 + permute(jj + j1)) % 12;
                const int gi2 = permute(ii + 1 + permute(jj + 1)) % 12;
                const double n0 = corner(gi0, x0, y0);
                const double n1 = corner(gi1, x1, y1);
                const double n2 = corner(gi2, x2, y2);
                return static_cast<float>(70.0 * (n0 + n1 + n2));
            }

        private:
            int permute(int x) const {
                return perms_[static_cast<std::size_t>(x & 0xFF)];
            }

            static double corner(int index, double x, double y) {
                double t = 0.5 - x * x - y * y;
                if (t < 0.0) {
                    return 0.0;
                }
                t *= t;
                t *= t;
                static constexpr int kGradients[12][2] = {
                    { 1, 1 }, { -1, 1 }, { 1, -1 }, { -1, -1 },
                    { 1, 0 }, { -1, 0 }, { 1, 0 }, { -1, 0 },
                    { 0, 1 }, { 0, -1 }, { 0, 1 }, { 0, -1 },
                };
                const int gradient = index & 15;
                const int gx = kGradients[gradient][0];
                const int gy = kGradients[gradient][1];
                return t * (static_cast<double>(gx) * x + static_cast<double>(gy) * y);
            }

            std::uint8_t perms_[256]{};
        };

        // A simplex noise field drawn from a legacy stream, with the two dimensional lookup
        // the game's temperature noise uses.
        class LegacySimplex {
        public:
            void init(LegacyLcg& random, bool discard_offset) {
                const double scale = discard_offset ? 0.0 : 256.0;
                offset_x_ = random.next_double() * scale;
                offset_y_ = random.next_double() * scale;
                (void)random.next_double();
                for (int i = 0; i < 256; ++i) {
                    perms_[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i);
                }
                for (int i = 0; i < 256; ++i) {
                    const int offset = random.next_int(256 - i);
                    const std::uint8_t temporary = perms_[static_cast<std::size_t>(i)];
                    perms_[static_cast<std::size_t>(i)] =
                        perms_[static_cast<std::size_t>(offset + i)];
                    perms_[static_cast<std::size_t>(offset + i)] = temporary;
                }
            }

            float get(double x_in, double y_in) const {
                constexpr double kSqrt3 = 1.7320508075688772;
                constexpr double kF2 = 0.5 * (kSqrt3 - 1.0);
                constexpr double kG2 = (3.0 - kSqrt3) / 6.0;
                const double x = x_in + offset_x_;
                const double y = y_in + offset_y_;
                const double s = (x + y) * kF2;
                const int i = static_cast<int>(std::floor(x + s));
                const int j = static_cast<int>(std::floor(y + s));
                const double t = static_cast<double>(i + j) * kG2;
                const double x0 = x - (static_cast<double>(i) - t);
                const double y0 = y - (static_cast<double>(j) - t);
                int i1 = 0;
                int j1 = 0;
                if (x0 > y0) {
                    i1 = 1;
                }
                else {
                    j1 = 1;
                }
                const double x1 = x0 - static_cast<double>(i1) + kG2;
                const double y1 = y0 - static_cast<double>(j1) + kG2;
                const double x2 = x0 - 1.0 + 2.0 * kG2;
                const double y2 = y0 - 1.0 + 2.0 * kG2;
                const int ii = i & 0xFF;
                const int jj = j & 0xFF;
                const int gi0 = permute(ii + permute(jj)) % 12;
                const int gi1 = permute(ii + i1 + permute(jj + j1)) % 12;
                const int gi2 = permute(ii + 1 + permute(jj + 1)) % 12;
                const double n0 = corner(gi0, x0, y0);
                const double n1 = corner(gi1, x1, y1);
                const double n2 = corner(gi2, x2, y2);
                return static_cast<float>(70.0 * (n0 + n1 + n2));
            }

        private:
            int permute(int x) const {
                return perms_[static_cast<std::size_t>(x & 0xFF)];
            }

            static double corner(int index, double x, double y) {
                double t = 0.5 - x * x - y * y;
                if (t < 0.0) {
                    return 0.0;
                }
                t *= t;
                t *= t;
                static constexpr int kGradients[12][2] = {
                    { 1, 1 }, { -1, 1 }, { 1, -1 }, { -1, -1 },
                    { 1, 0 }, { -1, 0 }, { 1, 0 }, { -1, 0 },
                    { 0, 1 }, { 0, -1 }, { 0, 1 }, { 0, -1 },
                };
                const int gradient = index & 15;
                return t * (static_cast<double>(kGradients[gradient][0]) * x +
                    static_cast<double>(kGradients[gradient][1]) * y);
            }

            std::uint8_t perms_[256]{};
            double offset_x_ = 0.0;
            double offset_y_ = 0.0;
        };
    } // namespace detail

    // Open addressed map for the cells a decoration pass changes. One chunk writes tens of
    // thousands of cells and a layer lives past the chunk, so the table keeps one flat array
    // and clears by moving an epoch instead of walking nodes.
    class OverlayMap {
    public:
        struct Entry {
            std::uint64_t first = 0;
            std::int32_t second = 0;
        };

        class const_iterator {
        public:
            const_iterator(const OverlayMap* map, std::size_t index)
                : map_(map), index_(index) {
                skip();
            }

            const Entry& operator*() const { return map_->slots_[index_]; }
            const Entry* operator->() const { return &map_->slots_[index_]; }

            const_iterator& operator++() {
                ++index_;
                skip();
                return *this;
            }

            bool operator==(const const_iterator& other) const {
                return index_ == other.index_ && map_ == other.map_;
            }
            bool operator!=(const const_iterator& other) const { return !(*this == other); }

        private:
            void skip() {
                const std::size_t limit = map_->slots_.size();
                while (index_ < limit && map_->stamps_[index_] != map_->epoch_) {
                    ++index_;
                }
            }

            const OverlayMap* map_ = nullptr;
            std::size_t index_ = 0;
        };

        using iterator = const_iterator;

        iterator begin() const { return const_iterator(this, 0); }
        iterator end() const { return const_iterator(this, slots_.size()); }
        iterator find(std::uint64_t key) const {
            if (slots_.empty()) {
                return end();
            }
            const std::size_t mask = slots_.size() - 1;
            std::size_t slot = hash(key) & mask;
            for (std::size_t probe = 0; probe <= mask; ++probe) {
                const std::size_t index = (slot + probe) & mask;
                if (stamps_[index] != epoch_) {
                    break;
                }
                if (slots_[index].first == key) {
                    return const_iterator(this, index);
                }
            }
            return end();
        }

        std::int32_t& operator[](std::uint64_t key) {
            if (slots_.empty() || (count_ + 1) * 10 >= slots_.size() * 7) {
                grow();
            }
            const std::size_t mask = slots_.size() - 1;
            std::size_t slot = hash(key) & mask;
            for (std::size_t probe = 0; probe <= mask; ++probe) {
                const std::size_t index = (slot + probe) & mask;
                if (stamps_[index] != epoch_) {
                    slots_[index].first = key;
                    slots_[index].second = 0;
                    stamps_[index] = epoch_;
                    ++count_;
                    return slots_[index].second;
                }
                if (slots_[index].first == key) {
                    return slots_[index].second;
                }
            }
            return slots_[slot].second;
        }

        void emplace(std::uint64_t key, std::int32_t value) {
            if (slots_.empty() || (count_ + 1) * 10 >= slots_.size() * 7) {
                grow();
            }
            const std::size_t mask = slots_.size() - 1;
            std::size_t slot = hash(key) & mask;
            for (std::size_t probe = 0; probe <= mask; ++probe) {
                const std::size_t index = (slot + probe) & mask;
                if (stamps_[index] != epoch_) {
                    slots_[index].first = key;
                    slots_[index].second = value;
                    stamps_[index] = epoch_;
                    ++count_;
                    return;
                }
                if (slots_[index].first == key) {
                    return;
                }
            }
        }

        bool empty() const { return count_ == 0; }
        std::size_t size() const { return count_; }

        void clear() {
            if (++epoch_ == 0) {
                std::fill(stamps_.begin(), stamps_.end(), 0u);
                epoch_ = 1;
            }
            count_ = 0;
        }

    private:
        static std::size_t hash(std::uint64_t key) {
            const std::uint64_t mixed = (key ^ (key >> 32)) * 0x9E3779B97F4A7C15ull;
            return static_cast<std::size_t>(mixed ^ (mixed >> 32));
        }

        void grow() {
            const std::size_t next = slots_.empty() ? 1024 : slots_.size() * 2;
            std::vector<Entry> old = std::move(slots_);
            std::vector<std::uint32_t> old_stamps = std::move(stamps_);
            const std::uint32_t old_epoch = epoch_;
            slots_.assign(next, Entry{});
            stamps_.assign(next, 0u);
            epoch_ = 1;
            count_ = 0;
            const std::size_t mask = slots_.size() - 1;
            for (std::size_t index = 0; index < old.size(); ++index) {
                if (old_stamps[index] != old_epoch) {
                    continue;
                }
                std::size_t slot = hash(old[index].first) & mask;
                for (std::size_t probe = 0; probe <= mask; ++probe) {
                    const std::size_t target = (slot + probe) & mask;
                    if (stamps_[target] != epoch_) {
                        slots_[target] = old[index];
                        stamps_[target] = epoch_;
                        ++count_;
                        break;
                    }
                }
            }
        }

        std::vector<Entry> slots_;
        std::vector<std::uint32_t> stamps_;
        std::uint32_t epoch_ = 1;
        std::size_t count_ = 0;
    };

    class OreDecoration {
    public:
        using Json = json::Value;
        using Overlay = OverlayMap;

        // The registered biomes in the order the source hands them out, which is the order the
        // ore features are indexed by.
        void build_biomes() {
            biome_names_ = biome_order();
            for (const auto& name : biome_names_) {
                biome_ids_.emplace(name, static_cast<int>(biome_ids_.size()));
            }
            for (const auto& [name, data] : biomes_) {
                (void)data;
                biome_ids_.emplace(name, static_cast<int>(biome_ids_.size()));
            }
            biome_names_.clear();
            biome_names_.reserve(biome_ids_.size());
            biome_names_.resize(biome_ids_.size());
            for (const auto& [name, id] : biome_ids_) {
                biome_names_[static_cast<std::size_t>(id)] = name;
            }
        }

        bool load(std::uint64_t seed, const terrain::IdResolver& block,
            const std::function<std::int32_t(std::string_view)>& state = {}) {
            seed_ = seed;
            geode_noise_.init(seed);
            block_ = block;
            state_ = state;
            configured_doc_ = read_json("worldgen/features.json");
            processor_doc_ = read_json("worldgen/processor_lists.json");
            placed_doc_ = read_json("worldgen/placed_features.json");
            biome_doc_ = read_json("worldgen/biomes.json");
            tag_doc_ = read_json("tags/blocks.json");
            parameter_doc_ = read_json("worldgen/biome_parameters.json");
            provider_doc_ = read_json(
                "registries/dump/minecraft/worldgen/block_state_provider.json");
            load_providers();
            if (!index(configured_doc_, "features", configured_) ||
                !index(placed_doc_, "placed", placed_) ||
                !index(biome_doc_, "biomes", biomes_)) {
                return false;
            }
            build_biomes();
            load_weather();
            load_tags();
            if (const auto bedrock = block_("minecraft:bedrock")) {
                bedrock_ = *bedrock;
            }
            const auto floor = tags_.find("minecraft:blocks_motion_in_heightmap");
            if (floor != tags_.end()) {
                floor_tag_ = floor->second;
            }
            const auto no_leaves = tags_.find("minecraft:blocks_motion_in_heightmap_no_leaves");
            if (no_leaves != tags_.end()) {
                no_leaves_tag_ = no_leaves->second;
            }
            build_tag_tables();
            build_features();
            for (OreFeature& feature : features_) {
                build_simple_targets(feature);
            }
            build_order();
            loaded_ = !features_.empty() && !steps_.empty();
            if (!loaded_) {
                LOG_WARN(Chunk, "worldgen: the ore features cannot be read from the data");
            }
            return loaded_;
        }

        bool loaded() const noexcept { return loaded_; }

        // The id a biome name has in this pass, or -1 for a name the data does not list.
        int biome_id(const std::string& name) const {
            const auto found = biome_ids_.find(name);
            return found == biome_ids_.end() ? -1 : found->second;
        }

        // Runs every ore feature of this chunk into `overlay`, and writes the same blocks into
        // the chunk the view points at. The game places features after the carvers, so the view
        // is the carved chunk and a vein sees the caves around it.
        void decorate(const DecorationView& view, Overlay& overlay,
            bool include_freeze = true) const {
            if (!loaded_ || view.blocks == nullptr) {
                return;
            }
            Pass pass;
            pass.view = &view;
            pass.overlay = &overlay;
            pass.run_freeze = include_freeze;
            pass.heights.resize(256);
            pass.motion_heights.resize(256);
            pass.no_leaves_heights.resize(256);
            pass.floor_tag = &floor_tag_;
            pass.no_leaves_tag = &no_leaves_tag_;
            pass.floor_dense = &floor_dense_;
            static thread_local RegionTable region_storage;
            region_storage.clear(view.cx, view.cz, view.min_y);
            pass.region = &region_storage;
            for (auto& cache : pass.height_cache) {
                cache.assign(cache_config().ore_height_slots, std::make_pair(0ull, 0));
            }
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    ensure_heights(pass, (view.cx + dx) * 16, (view.cz + dz) * 16);
                    if (const HeightMemo::Slot* slot = find_origin_heights(view,
                        view.cx + dx, view.cz + dz)) {
                        pass.ring_heights[0][dz + 1][dx + 1] = slot->floor.data();
                        pass.ring_heights[1][dz + 1][dx + 1] = slot->motion.data();
                        pass.ring_heights[2][dz + 1][dx + 1] = slot->no_leaves.data();
                    }
                }
            }
            pass.probe_base_x = view.cx * 16 - 32;
            pass.probe_base_z = view.cz * 16 - 32;
            std::fill(pass.probe_floors.begin(), pass.probe_floors.end(),
                Pass::kProbeUnknown);
            for (int dz = -2; dz <= 2; ++dz) {
                for (int dx = -2; dx <= 2; ++dx) {
                    const bool inner = dx >= -1 && dx <= 1 && dz >= -1 && dz <= 1;
                    const int* table = inner ? pass.ring_heights[0][dz + 1][dx + 1]
                        : nullptr;
                    const int chunk_x = (view.cx + dx) * 16;
                    const int chunk_z = (view.cz + dz) * 16;
                    int chunk_max = Pass::kProbeUnknown;
                    for (int lz = 0; lz < 16; ++lz) {
                        const int row = (chunk_z + lz - pass.probe_base_z) *
                            Pass::kProbeSide + (chunk_x - pass.probe_base_x);
                        for (int lx = 0; lx < 16; ++lx) {
                            int floor = Pass::kProbeUnknown;
                            if (table != nullptr) {
                                floor = table[lz * 16 + lx];
                            }
                            else if (view.column_top) {
                                floor = view.column_top(chunk_x + lx, chunk_z + lz);
                            }
                            pass.probe_floors[row + lx] = floor;
                            if (floor != Pass::kProbeUnknown) {
                                chunk_max = std::max(chunk_max, floor);
                            }
                        }
                    }
                    pass.probe_chunk_max[(dz + 2) * 5 + (dx + 2)] = chunk_max;
                }
            }

            // Features can write past their own chunk, so blocks from a surrounding
            // origin can land here. Walk the ring in chunk order and keep the cells
            // that belong to this chunk.
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    decorate_from(pass, (view.cx + dx) * 16, (view.cz + dz) * 16);
                }
            }
        }

        // Runs the freeze layer on its own, after the trees and plants of the chunk exist.
        // The feature draws no random numbers, so it can wait until the chunk is complete.
        void freeze_top_layer(const DecorationView& view, Overlay& overlay) const {
            if (!loaded_ || view.blocks == nullptr || freezes_.empty()) {
                return;
            }
            Pass pass;
            pass.view = &view;
            pass.overlay = &overlay;
            pass.floor_tag = &floor_tag_;
            pass.no_leaves_tag = &no_leaves_tag_;
            pass.floor_dense = &floor_dense_;
            pass.origin_x = view.cx * 16;
            pass.origin_z = view.cz * 16;
            for (const FreezeFeature& feature : freezes_) {
                bool allowed = true;
                if (view.biome_at) {
                    const int biome = view.biome_at(pass.origin_x, view.min_y, pass.origin_z);
                    allowed = biome >= 0 &&
                        static_cast<std::size_t>(biome) < feature.biomes.size() &&
                        feature.biomes[static_cast<std::size_t>(biome)] != 0;
                }
                if (allowed) {
                    freeze_layer(pass, feature, pass.origin_x, pass.origin_z);
                }
            }
        }

    private:
        class RegionTable;

        // Everything one chunk needs while the pass runs, carried explicitly so two threads
        // generating two chunks cannot see each other's chunk.
        struct Pass {
            const DecorationView* view = nullptr;
            Overlay* overlay = nullptr;
            std::vector<int> heights;
            std::vector<int> motion_heights;
            std::vector<int> no_leaves_heights;
            std::int32_t origin_x = 0;
            std::int32_t origin_z = 0;
            bool run_freeze = true;
            const std::unordered_set<std::int32_t>* floor_tag = nullptr;
            const std::unordered_set<std::int32_t>* no_leaves_tag = nullptr;
            const std::vector<std::uint8_t>* floor_dense = nullptr;
            std::array<std::vector<std::pair<std::uint64_t, int>>, 3> height_cache;
            // Height arrays of the nine chunks around the view, resolved once per pass so a
            // ring column skips the cache probe and the memo search.
            const int* ring_heights[3][3][3]{};
            // Floor heights of the five by five chunk ring around the view, so a vein's
            // reach test reads a small dense table instead of probing per column. An entry
            // stays unknown when the column height has not been resolved yet.
            static constexpr int kProbeSide = 80;
            static constexpr int kProbeUnknown = std::numeric_limits<int>::min();
            std::array<int, kProbeSide * kProbeSide> probe_floors{};
            std::array<int, 25> probe_chunk_max{};
            int probe_base_x = 0;
            int probe_base_z = 0;
            // Writes from every origin in the ring, including the cells of neighbouring
            // chunks that a later origin can read again.
            RegionTable* region = nullptr;
        };

        // The cells the origins write in neighbouring chunks, split per chunk so a probe
        // stays in a small table close to the cache. Clear is a stamp bump per chunk.
        class RegionTable {
        public:
            bool get(int x, int y, int z, std::int32_t& value) const {
                const int tx = (x >> 4) - cx_ + 2;
                const int tz = (z >> 4) - cz_ + 2;
                if (static_cast<unsigned>(tx) >= 5 || static_cast<unsigned>(tz) >= 5) {
                    return false;
                }
                const Chunk& chunk = chunks_[static_cast<std::size_t>(tx * 5 + tz)];
                if (chunk.slots.empty()) {
                    return false;
                }
                return chunk.get(make_key(x, y, z), value);
            }

            void set(int x, int y, int z, std::int32_t value) {
                const int tx = (x >> 4) - cx_ + 2;
                const int tz = (z >> 4) - cz_ + 2;
                if (static_cast<unsigned>(tx) >= 5 || static_cast<unsigned>(tz) >= 5) {
                    return;
                }
                chunks_[static_cast<std::size_t>(tx * 5 + tz)].set(make_key(x, y, z), value);
            }

            void clear(int cx, int cz, int min_y) {
                cx_ = cx;
                cz_ = cz;
                min_y_ = min_y;
                for (Chunk& chunk : chunks_) {
                    chunk.clear();
                }
            }

            std::size_t size() const {
                std::size_t total = 0;
                for (const Chunk& chunk : chunks_) {
                    total += chunk.count;
                }
                return total;
            }

        private:
            struct Slot {
                std::uint32_t key = 0;
                std::int32_t value = 0;
                std::uint32_t stamp = 0;
            };

            struct Chunk {
                std::vector<Slot> slots;
                std::uint32_t epoch = 0;
                std::size_t count = 0;

                static std::size_t hash(std::uint32_t key) {
                    std::uint32_t mixed = key * 0x9E3779B1u;
                    mixed ^= mixed >> 16;
                    return static_cast<std::size_t>(mixed);
                }

                bool get(std::uint32_t key, std::int32_t& value) const {
                    const std::size_t mask = slots.size() - 1;
                    std::size_t slot = hash(key) & mask;
                    for (std::size_t probe = 0; probe <= mask; ++probe) {
                        const Slot& entry = slots[(slot + probe) & mask];
                        if (entry.stamp != epoch) {
                            return false;
                        }
                        if (entry.key == key) {
                            value = entry.value;
                            return true;
                        }
                    }
                    return false;
                }

                void set(std::uint32_t key, std::int32_t value) {
                    if (slots.empty() || (count + 1) * 10 >= slots.size() * 7) {
                        grow();
                    }
                    insert(key, value);
                }

                void clear() {
                    if (++epoch == 0) {
                        for (Slot& entry : slots) {
                            entry.stamp = 0;
                        }
                        epoch = 1;
                    }
                    count = 0;
                }

            private:
                void insert(std::uint32_t key, std::int32_t value) {
                    const std::size_t mask = slots.size() - 1;
                    std::size_t slot = hash(key) & mask;
                    for (std::size_t probe = 0; probe <= mask; ++probe) {
                        Slot& entry = slots[(slot + probe) & mask];
                        if (entry.stamp != epoch) {
                            entry.stamp = epoch;
                            entry.key = key;
                            entry.value = value;
                            ++count;
                            return;
                        }
                        if (entry.key == key) {
                            entry.value = value;
                            return;
                        }
                    }
                }

                void grow() {
                    const std::size_t next = slots.empty() ? 1024 : slots.size() * 2;
                    std::vector<Slot> old = std::move(slots);
                    const std::uint32_t old_epoch = epoch;
                    slots.assign(next, Slot{});
                    epoch = 1;
                    count = 0;
                    for (const Slot& entry : old) {
                        if (entry.stamp == old_epoch) {
                            insert(entry.key, entry.value);
                        }
                    }
                }
            };

            std::uint32_t make_key(int x, int y, int z) const {
                return (static_cast<std::uint32_t>(y - min_y_) << 8) |
                    static_cast<std::uint32_t>((z & 15) << 4 | (x & 15));
            }

            std::array<Chunk, 25> chunks_;
            int cx_ = 0;
            int cz_ = 0;
            int min_y_ = 0;
        };

        // Every step of the decoration order for one chunk origin, seeded the way the game
        // seeds a chunk's features so the same seed always grows the same blocks.
        void decorate_from(Pass& pass, std::int32_t origin_x, std::int32_t origin_z) const {
            pass.origin_x = origin_x;
            pass.origin_z = origin_z;
            if (!load_heights(pass, origin_x, origin_z)) {
                fill_heights(pass, origin_x, origin_z);
                store_heights(pass, origin_x, origin_z);
            }
            const std::int64_t decoration = decoration_seed(origin_x, origin_z);
            for (std::size_t step = 0; step < steps_.size(); ++step) {
                const std::vector<Entry>& order = steps_[step];
                for (std::size_t position = 0; position < order.size(); ++position) {
                    const Entry& entry = order[position];
                    if (!entry.active_in_overworld && pass.view->overworld_only) {
                        continue;
                    }
                    if (entry.freeze >= 0 && !pass.run_freeze) {
                        continue;
                    }
                    if (entry.ore < 0 && entry.disk < 0 && entry.patch < 0 &&
                        entry.kelp < 0 && entry.seagrass < 0 && entry.multiface < 0 &&
                        entry.spring < 0 && entry.blob < 0 && entry.spread < 0 &&
                        entry.room < 0 && entry.magma < 0 && entry.vines < 0 &&
                        entry.lake < 0 && entry.forest < 0 && entry.ice < 0 &&
                        entry.selector < 0 && entry.cluster < 0 && entry.large < 0 &&
                        entry.spike < 0 && entry.iceberg < 0 && entry.crevasse < 0 &&
                        entry.freeze < 0 && entry.delta < 0 && entry.fungus < 0 &&
                        entry.geode < 0 && entry.mushroom_selector < 0 &&
                        entry.overlay < 0 && entry.sequence < 0 && entry.fossil < 0) {
                        continue;
                    }
                    RandomSource random = RandomSource::from_seed(static_cast<std::uint64_t>(
                        decoration + static_cast<std::int64_t>(position) +
                        static_cast<std::int64_t>(10000) * static_cast<std::int64_t>(step)));
                    if (entry.ore >= 0) {
                        const OreFeature& feature = features_[static_cast<std::size_t>(
                            entry.ore)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                if (feature.scattered) {
                                    scattered_ore(pass, feature, random, x, y, z);
                                }
                                else {
                                    vein(pass, feature, random, x, y, z);
                                }
                            });
                    }
                    else if (entry.disk >= 0) {
                        const DiskFeature& feature = disks_[static_cast<std::size_t>(
                            entry.disk)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                disk(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.patch >= 0) {
                        const PatchFeature& feature = patches_[static_cast<std::size_t>(
                            entry.patch)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                patch(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.kelp >= 0) {
                        const KelpFeature& feature = kelps_[static_cast<std::size_t>(
                            entry.kelp)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                kelp_column(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.multiface >= 0) {
                        const MultifaceFeature& feature = multifaces_[static_cast<std::size_t>(
                            entry.multiface)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                multiface(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.spring >= 0) {
                        const SpringFeature& feature = springs_[static_cast<std::size_t>(
                            entry.spring)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                spring(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.blob >= 0) {
                        const BlobFeature& feature = blobs_[static_cast<std::size_t>(
                            entry.blob)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                blob(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.spread >= 0) {
                        const NeighborSpreadFeature& feature = spreads_[static_cast<std::size_t>(
                            entry.spread)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                neighbor_spread(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.room >= 0) {
                        const RoomFeature& feature = rooms_[static_cast<std::size_t>(
                            entry.room)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                monster_room(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.magma >= 0) {
                        const MagmaFeature& feature = magmas_[static_cast<std::size_t>(
                            entry.magma)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                underwater_magma(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.vines >= 0) {
                        const VineFeature& feature = vines_[static_cast<std::size_t>(
                            entry.vines)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                vine(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.lake >= 0) {
                        const LakeFeature& feature = lakes_[static_cast<std::size_t>(
                            entry.lake)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                lake(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.forest >= 0) {
                        const ForestFeature& feature = forests_[static_cast<std::size_t>(
                            entry.forest)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                forest_rock(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.ice >= 0) {
                        const IceFeature& feature = ices_[static_cast<std::size_t>(
                            entry.ice)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                blue_ice(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.selector >= 0) {
                        const SelectorFeature& feature = selectors_[static_cast<std::size_t>(
                            entry.selector)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                speleothem_selector(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.cluster >= 0) {
                        const SpeleothemClusterFeature& feature =
                            clusters_[static_cast<std::size_t>(entry.cluster)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                speleothem_cluster(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.large >= 0) {
                        const LargeSpeleothemFeature& feature =
                            larges_[static_cast<std::size_t>(entry.large)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                large_speleothem(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.spike >= 0) {
                        const SpikeFeature& feature =
                            spikes_[static_cast<std::size_t>(entry.spike)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                spike(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.iceberg >= 0) {
                        const IcebergFeature& feature =
                            icebergs_[static_cast<std::size_t>(entry.iceberg)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                iceberg(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.crevasse >= 0) {
                        const CrevasseFeature& feature =
                            crevasses_[static_cast<std::size_t>(entry.crevasse)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                crevasse(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.delta >= 0) {
                        const DeltaFeature& feature =
                            deltas_[static_cast<std::size_t>(entry.delta)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                delta(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.fungus >= 0) {
                        const HugeFungusFeature& feature =
                            funguses_[static_cast<std::size_t>(entry.fungus)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                huge_fungus(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.geode >= 0) {
                        const GeodeFeature& feature =
                            geodes_[static_cast<std::size_t>(entry.geode)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                geode(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.mushroom_selector >= 0) {
                        const MushroomSelectorFeature& feature =
                            mushroom_selectors_[static_cast<std::size_t>(
                                entry.mushroom_selector)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                huge_mushroom_selector(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.overlay >= 0) {
                        const OverlayFeature& feature =
                            overlays_[static_cast<std::size_t>(entry.overlay)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                overlay_feature(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.fossil >= 0) {
                        const FossilFeature& feature =
                            fossils_[static_cast<std::size_t>(entry.fossil)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                fossil_feature(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.sequence >= 0) {
                        const SequenceFeature& feature =
                            sequences_[static_cast<std::size_t>(entry.sequence)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                sequence_feature(pass, feature, random, x, y, z);
                            });
                    }
                    else if (entry.freeze >= 0) {
                        const FreezeFeature& feature =
                            freezes_[static_cast<std::size_t>(entry.freeze)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                freeze_layer(pass, feature, x, z);
                            });
                    }
                    else {
                        const SeagrassFeature& feature = seagrasses_[static_cast<std::size_t>(
                            entry.seagrass)];
                        place_feature(pass, feature.modifiers, feature.biomes, random, origin_x,
                            origin_z, [&](int x, int y, int z) {
                                seagrass_column(pass, feature, random, x, y, z);
                            });
                    }
                }
            }
        }

        static bool flat_contains(const std::vector<std::int32_t>& flat, std::int32_t value) {
            if (flat.size() <= 8) {
                for (const std::int32_t entry : flat) {
                    if (entry == value) {
                        return true;
                    }
                }
                return false;
            }
            return std::binary_search(flat.begin(), flat.end(), value);
        }

        // One rule of a target: the game tests the block a vein is about to replace against a
        // small tree of predicates rather than against a single block.
        struct Predicate {
            enum class Kind : std::uint8_t { Never, Tag, Height, All, Any, Not, Block };

            Kind kind = Kind::Never;
            std::unordered_set<std::int32_t> states;
            // The same states as a sorted flat list, filled once after load; the hot match
            // path scans it instead of hashing every vein cell.
            std::vector<std::int32_t> flat;
            int min_y = 0;
            int max_y = 0;
            std::vector<Predicate> children;

            void finalize() {
                flat.assign(states.begin(), states.end());
                std::sort(flat.begin(), flat.end());
                states.clear();
                for (Predicate& child : children) {
                    child.finalize();
                }
            }

            bool matches(std::int32_t state, int y) const {
                switch (kind) {
                case Kind::Tag:
                case Kind::Block:
                    if (!flat.empty()) {
                        return flat_contains(flat, state);
                    }
                    return states.find(state) != states.end();
                case Kind::Height:
                    return y >= min_y && y <= max_y;
                case Kind::All:
                    for (const auto& child : children) {
                        if (!child.matches(state, y)) {
                            return false;
                        }
                    }
                    return true;
                case Kind::Any:
                    for (const auto& child : children) {
                        if (child.matches(state, y)) {
                            return true;
                        }
                    }
                    return false;
                case Kind::Not:
                    return children.empty() ? true : !children.front().matches(state, y);
                case Kind::Never:
                    break;
                }
                return false;
            }
        };

        struct Target {
            Predicate where;
            std::int32_t state = 0;
        };

        // The predicate a placement modifier or a disk target tests: the same small tree as a
        // vein target, plus the offset every read can carry and the fluid and solid tests a
        // disk asks about.
        struct BlockPredicate {
            enum class Kind : std::uint8_t {
                Never, Block, Fluid, Solid, Tag, Always, All, Any, Not, SturdyFace,
                InsideWorldBounds,
            };

            Kind kind = Kind::Never;
            std::unordered_set<std::int32_t> states;
            // Sorted copy of the states, built once after load so a match scans a flat
            // range instead of hashing the cell state.
            std::vector<std::int32_t> flat;
            int dx = 0;
            int dy = 0;
            int dz = 0;
            std::vector<BlockPredicate> children;

            bool matches(const Pass& pass, int x, int y, int z) const;
        };

        static bool floor_state(const Pass& pass, std::int32_t state) {
            if (state < 0) {
                return false;
            }
            if (pass.floor_dense != nullptr && !pass.floor_dense->empty()) {
                return static_cast<std::size_t>(state) < pass.floor_dense->size() &&
                    (*pass.floor_dense)[static_cast<std::size_t>(state)] != 0;
            }
            return pass.floor_tag != nullptr && pass.floor_tag->find(state) != pass.floor_tag->end();
        }

        // One placement modifier. The order the data lists them in is the order the game runs
        // them, and every one of them may draw from the feature's stream.
        struct Modifier {
            enum class Kind : std::uint8_t {
                Count, CountOnEveryLayer, Rarity, InSquare, HeightRange, Biome, Heightmap,
                Filter, Offset, EnvironmentScan, NoiseBasedCount, SurfaceThreshold,
            };

            struct Anchor {
                enum class Kind : std::uint8_t { Absolute, AboveBottom, BelowTop, SeaLevel };
                Kind kind = Kind::Absolute;
                int value = 0;
            };

            // The integer ranges the placement data carries: one value, a uniform range or a
            // trapezoid distribution. Every sample draws the way the game's provider draws.
            struct IntProvider {
                enum class Kind : std::uint8_t {
                    Constant, Uniform, Trapezoid, BiasedToBottom, Clamped, ClampedNormal,
                };
                Kind kind = Kind::Constant;
                int min = 0;
                int max = 0;
                int plateau = 0;
                float mean = 0.0f;
                float deviation = 0.0f;
                Kind source_kind = Kind::Constant;
                int source_min = 0;
                int source_max = 0;
                int source_plateau = 0;
                float source_mean = 0.0f;
                float source_deviation = 0.0f;

                static int draw(Kind kind, int min, int max, int plateau, float mean,
                    float deviation, RandomSource& random) {
                    switch (kind) {
                    case Kind::Uniform:
                        return max <= min ? min
                            : min + random.next_legacy_int(max - min + 1);
                    case Kind::BiasedToBottom:
                        return min + random.next_legacy_int(
                            random.next_legacy_int(max - min + 1) + 1);
                    case Kind::Trapezoid: {
                        if (plateau == 0 && max == -min) {
                            return random.next_legacy_int(max + 1) -
                                random.next_legacy_int(max + 1);
                        }
                        const int range = max - min;
                        if (plateau == range) {
                            return min + random.next_legacy_int(range + 1);
                        }
                        const int plateau_start = (range - plateau) / 2;
                        const int plateau_end = range - plateau_start;
                        return min + random.next_legacy_int(plateau_end + 1) +
                            random.next_legacy_int(plateau_start + 1);
                    }
                    case Kind::ClampedNormal: {
                        const float gauss = mean + static_cast<float>(
                            random.next_gaussian()) * deviation;
                        const float clamped = std::clamp(gauss,
                            static_cast<float>(min), static_cast<float>(max));
                        return static_cast<int>(clamped);
                    }
                    case Kind::Constant:
                    default:
                        return min;
                    }
                }

                int sample(RandomSource& random) const {
                    if (kind == Kind::Clamped) {
                        const int value = draw(source_kind, source_min, source_max,
                            source_plateau, source_mean, source_deviation, random);
                        return std::clamp(value, min, max);
                    }
                    return draw(kind, min, max, plateau, mean, deviation, random);
                }
            };

            Kind kind = Kind::Count;
            int heightmap = 0;
            int surface_min = std::numeric_limits<int>::min();
            int surface_max = std::numeric_limits<int>::max();
            int chance = 1;
            IntProvider count;
            bool trapezoid = false;
            int plateau = 0;
            bool biased_bottom = false;
            int inner = 1;
            IntProvider offset_x;
            IntProvider offset_y;
            IntProvider offset_z;
            double noise_factor = 80.0;
            double noise_to_count_ratio = 0.0;
            double noise_offset = 0.0;
            BlockPredicate filter;
            BlockPredicate target;
            BlockPredicate allowed;
            int max_steps = 0;
            int step_y = 0;
            Anchor min_anchor;
            Anchor max_anchor;
        };

        // A float range the speleothem data carries: one constant, a uniform range over
        // [min, max) or a clamped normal draw.
        struct FloatProvider {
            enum class Kind : std::uint8_t { Constant, Uniform, ClampedNormal };
            Kind kind = Kind::Constant;
            float value = 0.0f;
            float min = 0.0f;
            float max = 0.0f;
            float mean = 0.0f;
            float deviation = 0.0f;

            float sample(RandomSource& random) const {
                switch (kind) {
                case Kind::Uniform:
                    return min >= max ? min
                        : random.next_legacy_float() * (max - min) + min;
                case Kind::ClampedNormal: {
                    const float gauss = mean + static_cast<float>(
                        random.next_gaussian()) * deviation;
                    return std::clamp(gauss, min, max);
                }
                case Kind::Constant:
                default:
                    return value;
                }
            }
        };

        struct OreFeature {
            std::string name;
            int size = 0;
            float discard = 0.0f;
            bool scattered = false;
            std::vector<Target> targets;
            // When every target is a plain block or tag rule, this sorted table maps a block
            // state straight to the vein's output state, keeping the target order for ties.
            std::vector<std::pair<std::int32_t, std::int32_t>> simple;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A disk is a flat blob of one block painted into a round patch of the sea floor. The
        // state provider is a short rule list, so a sand disk lays sandstone where it sits on
        // top of a cave opening.
        struct DiskFeature {
            std::string name;
            std::vector<std::pair<BlockPredicate, std::int32_t>> rules;
            std::int32_t fallback = -1;
            BlockPredicate target;
            int radius_min = 0;
            int radius_max = 0;
            int half_height = 0;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // One cave vegetation patch: a carpet of moss or clay spread over a cave floor or
        // ceiling. The data gives the replaceable blocks, the ground state and the depth or
        // radius ranges; a boolean selector feature carries two of these and rolls which one
        // runs.
        struct IntRange {
            int min = 0;
            int max = 0;
            bool uniform = false;
        };

        // One branch of a patch's vegetation feature: the block it places, the support
        // set its survival test reads, and the upper half when the block is a double plant.
        struct PatchPlant {
            int weight = 0;
            int support = 0;
            bool double_height = false;
            std::int32_t state = -1;
            std::int32_t upper = -1;
            std::array<std::int32_t, 16> wall_states{};
        };

        // One weighted choice of a column layer state provider: the state it puts down and
        // the resolved variants a randomized provider can stamp the named property onto.
        struct PatchColumnChoice {
            int weight = 0;
            std::int32_t base = -1;
            std::vector<std::int32_t> variants;
        };

        // One layer of a patch column: how tall it grows and the states it puts down. A
        // weighted height picks one distribution first, and a randomized provider rolls one
        // base state before it draws the named property value.
        struct PatchColumnLayer {
            struct HeightChoice {
                int weight = 0;
                int min = 0;
                int max = 0;
                bool uniform = false;
            };

            bool weighted_height = false;
            int total_height_weight = 0;
            std::vector<HeightChoice> heights;
            bool weighted_state = false;
            int total_weight = 0;
            std::vector<PatchColumnChoice> choices;
            bool randomize = false;
            std::string randomize_property;
            int value_min = 0;
            int value_max = 0;
            bool value_uniform = false;
        };

        struct PatchColumn {
            int direction = -1;
            bool prioritize_tip = false;
            BlockPredicate allowed;
            std::vector<PatchColumnLayer> layers;
        };

        struct PatchVegetation {
            bool column_mode = false;
            std::vector<PatchPlant> choices;
            int total_weight = 0;
            PatchColumn column;
        };

        struct PatchBody {
            bool waterlogged = false;
            bool ceiling = false;
            std::unordered_set<std::int32_t> replaceable;
            std::int32_t ground = -1;
            IntRange depth;
            IntRange radius;
            int vertical_range = 0;
            float extra_bottom = 0.0f;
            float extra_edge = 0.0f;
            float vegetation_chance = 0.0f;
            PatchVegetation vegetation;
        };

        struct PatchFeature {
            std::string name;
            bool random_boolean = false;
            std::vector<PatchBody> bodies;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // One layer of a block column: a height and the provider of the blocks it writes.
        // A provider is either one fixed state or the tip whose integer property is rolled
        // over a range, with every possible state resolved once while the data is read.
        struct KelpLayer {
            Modifier::IntProvider height;
            std::int32_t state = -1;
            bool randomize = false;
            Modifier::IntProvider values;
            int value_min = 0;
            std::vector<std::int32_t> variant_states;
            std::int32_t fallback = -1;
        };

        // The kelp stalk: a column of body blocks under one tip, truncated when the water
        // above it ends.
        struct KelpFeature {
            std::string name;
            std::vector<KelpLayer> layers;
            BlockPredicate allowed;
            bool prioritize_tip = false;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // One branch of the weighted selector a sea-grass patch rolls: the single block it
        // places, or both halves of a tall plant, with the inner filters that gate it.
        struct SeagrassBranch {
            int weight = 0;
            bool tall = false;
            bool valid = false;
            std::int32_t lower = -1;
            std::int32_t upper = -1;
            std::vector<Modifier> inner;
        };

        struct SeagrassFeature {
            std::string name;
            std::vector<SeagrassBranch> branches;
            int total_weight = 0;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A multiface growth such as glow lichen: faces painted on the solid blocks around a
        // cave cell. Every face mask and its waterlogged form is resolved once while the data
        // is read, so placement only looks up the state the current mask asks for. The slot in
        // the face mask follows the game's direction order: down, up, north, south, west, east.
        struct MultifaceFeature {
            std::string name;
            std::int32_t block = -1;
            int search_range = 10;
            bool can_place_on_floor = false;
            bool can_place_on_ceiling = false;
            bool can_place_on_wall = false;
            float spread_chance = 0.5f;
            std::unordered_set<std::int32_t> can_be_placed_on;
            std::array<std::int32_t, 64> face_states{};
            std::array<std::int32_t, 64> waterlogged_states{};
            std::unordered_map<std::int32_t, int> state_mask;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A spring: a fluid source placed in a small pocket of valid rock. The rock and hole
        // counts around the anchor must match the data exactly.
        struct SpringFeature {
            std::string name;
            std::int32_t state = -1;
            bool requires_block_below = true;
            int rock_count = 4;
            int hole_count = 1;
            std::unordered_set<std::int32_t> valid;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A blob: one block kind replaced by another inside a small box around a target cell
        // found below the anchor.
        struct BlobFeature {
            std::string name;
            std::int32_t target = -1;
            std::int32_t replace = -1;
            Modifier::IntProvider radius;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A neighbor spread: a block stamped at the origin and spread to cells that touch
        // exactly one accepted neighbor and pass the replace predicate.
        struct NeighborSpreadFeature {
            std::string name;
            std::int32_t state = -1;
            std::unordered_set<std::int32_t> accepted;
            BlockPredicate can_replace;
            Modifier::IntProvider attempts;
            Modifier::IntProvider xz_offset;
            Modifier::IntProvider y_offset;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A monster room: a mossy cobblestone room with a spawner and up to two chests,
        // built only where an existing cave opening supplies one to five wall holes.
        struct RoomFeature {
            std::string name;
            std::int32_t cave_air = -1;
            std::int32_t cobblestone = -1;
            std::int32_t mossy_cobblestone = -1;
            std::int32_t spawner = -1;
            std::array<std::int32_t, 4> chests{};
            std::unordered_set<std::int32_t> cannot_replace;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // Underwater magma: finds the floor below a water column and fills solid cells in a
        // small box around it with magma when their faces are hidden from the water.
        struct MagmaFeature {
            std::string name;
            int floor_search_range = 5;
            int placement_radius = 1;
            float probability_per_valid_position = 0.5f;
            std::int32_t magma = -1;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // Vines: an air cell grows a vine facing the first acceptable neighbour in the
        // game's direction order, skipping down.
        struct VineFeature {
            std::string name;
            std::array<std::int32_t, 6> states{};
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A lava lake: a grid of overlapping ellipsoid spots carved into the rock, filled with
        // lava in the lower half and cave air above, and wrapped in a stone barrier.
        struct LakeFeature {
            std::string name;
            std::int32_t fluid = -1;
            std::int32_t barrier = -1;
            std::int32_t cave_air = 0;
            std::int32_t ice = -1;
            bool barrier_air = false;
            bool water_fluid = false;
            BlockPredicate can_place_feature;
            BlockPredicate can_replace_with_air_or_fluid;
            BlockPredicate can_replace_with_barrier;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A forest rock: a small mossy cobblestone mound grown down from the surface until
        // its base sits on grass, dirt or rock.
        struct ForestFeature {
            std::string name;
            std::int32_t state = -1;
            BlockPredicate can_place_on;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A blue ice blob: a frozen ocean spire that grows only where water meets packed ice.
        struct IceFeature {
            std::string name;
            std::int32_t blue_ice = -1;
            std::int32_t packed_ice = -1;
            std::int32_t ice = -1;
            std::int32_t water = -1;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // The pointed block variants a speleothem grows with: tip direction, thickness,
        // waterlogging and, for the icicle, whether the first block is attached to its base.
        struct PointedStates {
            std::int32_t base = -1;
            bool has_attached = false;
            std::array<std::int32_t, 40> states{};

            static std::size_t index(bool up, int thickness, bool waterlogged, bool attached) {
                return (((static_cast<std::size_t>(up ? 1 : 0) * 5 +
                    static_cast<std::size_t>(thickness)) * 2 +
                    static_cast<std::size_t>(waterlogged ? 1 : 0)) * 2 +
                    static_cast<std::size_t>(attached ? 1 : 0));
            }

            std::int32_t get(bool up, int thickness, bool waterlogged, bool attached) const {
                const std::int32_t first = states[index(up, thickness, waterlogged,
                    has_attached && attached)];
                if (first > 0) {
                    return first;
                }
                return states[index(up, thickness, waterlogged, false)];
            }
        };

        // A single pointed speleothem: the block it grows from, the pointed block states and
        // the chances that widen the base patch and make the column two blocks tall.
        struct SpeleothemFeature {
            PointedStates pointed;
            std::unordered_set<std::int32_t> replaceable;
            float chance_taller = 0.2f;
            float chance_directional = 0.7f;
            float chance_radius2 = 0.5f;
            float chance_radius3 = 0.5f;
        };

        // One branch of the simple selector: an inline placed speleothem with its own
        // placement chain, run around the chosen origin.
        struct SelectorBranch {
            SpeleothemFeature feature;
            std::vector<Modifier> modifiers;
        };

        struct SelectorFeature {
            std::string name;
            std::vector<SelectorBranch> branches;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A cluster of pointed speleothems: a round patch of columns grown from the cave
        // floor and ceiling around the origin, with optional water pools on the floor.
        struct SpeleothemClusterFeature {
            std::string name;
            PointedStates pointed;
            std::unordered_set<std::int32_t> replaceable;
            int search_range = 12;
            Modifier::IntProvider height;
            Modifier::IntProvider radius;
            Modifier::IntProvider layer_thickness;
            int max_height_diff = 1;
            int height_deviation = 3;
            FloatProvider density;
            FloatProvider wetness;
            float chance_at_max = 0.1f;
            int max_dist_edge = 3;
            int max_dist_center = 8;
            int placement_mode = 0;
            bool transform_attached = false;
            bool allow_water = true;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A large dripstone or icicle: a cone hanging from the cave ceiling and a cone rising
        // from the floor, bent by a wind vector that pushes the blocks sideways with depth.
        struct LargeSpeleothemFeature {
            std::string name;
            PointedStates pointed;
            std::unordered_set<std::int32_t> replaceable;
            int search_range = 30;
            Modifier::IntProvider column_radius;
            FloatProvider height_scale;
            float max_radius_ratio = 0.33f;
            FloatProvider stalactite_bluntness;
            FloatProvider stalagmite_bluntness;
            FloatProvider wind_speed;
            int min_radius_for_wind = 4;
            float min_bluntness_for_wind = 0.6f;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // An ice spike: a tapering packed ice spire built on a snow block, with the same
        // profile mirrored below the base and a thin support pillar dropping toward y 50.
        struct SpikeFeature {
            std::string name;
            std::int32_t state = -1;
            BlockPredicate can_place_on;
            BlockPredicate can_replace;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // An iceberg: a rounded or elliptical body of packed or blue ice with a snowy cap
        // and the shape carved out of one flank, built around the sea level height.
        struct IcebergFeature {
            std::string name;
            std::int32_t state = -1;
            std::int32_t packed_ice = -1;
            std::int32_t blue_ice = -1;
            std::int32_t snow_block = -1;
            std::int32_t snow_layer = -1;
            std::int32_t ice_block = -1;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A crevasse: two twisting branches of columns carved out of brittle ice or rock,
        // with the lower cells filled by water and the top cell replaced by surface ice.
        struct CrevasseFeature {
            std::string name;
            int max_width = 4;
            int max_length = 16;
            int min_footprint = 1;
            int cursor_surface_search_range = 8;
            int column_surface_search_range = 8;
            float twistiness = 4.0f;
            float tapering = 0.6f;
            float turn_factor = 0.05f;
            Modifier::IntProvider carve_depth;
            Modifier::IntProvider fill_depth;
            std::int32_t surface_block = -1;
            std::int32_t fill_block = -1;
            BlockPredicate carvable_blocks;
            BlockPredicate acceptable_barrier;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        struct CrevasseColumn {
            int x = 0;
            int y = 0;
            int z = 0;
            std::int32_t original_surface = -1;
            int depth = 0;

            int bottom_y() const { return y - depth; }

            bool contains_y(int value) const {
                return value >= bottom_y() && value <= y;
            }
        };

        struct CrevasseSurface {
            int x = 0;
            int y = 0;
            int z = 0;
            std::int32_t state = -1;
        };

        // A delta: a lava or block sheet set into a closed pocket under an air column, with
        // an optional magma rim shifted by its own offset.
        struct DeltaFeature {
            std::string name;
            std::int32_t contents = -1;
            std::int32_t rim = -1;
            Modifier::IntProvider size;
            Modifier::IntProvider rim_size;
            std::unordered_set<std::int32_t> cannot_replace;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A huge fungus: a stem pillar on nylium under a broad hat. The crimson variant
        // hangs weeping vines under its nether wart hat; the planted variant grows every
        // stem cell and skips the height limit.
        struct HugeFungusFeature {
            std::string name;
            std::int32_t valid_base = -1;
            std::int32_t stem = -1;
            std::int32_t hat = -1;
            std::int32_t decor = -1;
            std::int32_t weeping_head[3] = { -1, -1, -1 };
            std::int32_t weeping_plant = -1;
            BlockPredicate replaceable;
            bool place_vines = false;
            bool planted = false;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // One huge mushroom: a stem pillar and a cap block whose faces are set from the
        // cap shape. The brown cap sets its four sides; the red cap sets its top and sides.
        struct MushroomFeature {
            std::string name;
            bool brown = false;
            int foliage_radius = 2;
            std::int32_t stem = -1;
            std::int32_t cap[32] = {};
            BlockPredicate can_place_on;
        };

        // One branch of the mushroom boolean selector: an inline huge mushroom with its own
        // placement chain.
        struct MushroomBranch {
            MushroomFeature feature;
            std::vector<Modifier> modifiers;
        };

        struct MushroomSelectorFeature {
            std::string name;
            MushroomBranch when_true;
            MushroomBranch when_false;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // One component of an overlay: an inline feature body with its own placement chain.
        struct OverlayStep {
            enum class Kind : std::uint8_t { Spread, Column };

            Kind kind = Kind::Spread;
            NeighborSpreadFeature spread;
            PatchColumn column;
            std::vector<Modifier> modifiers;
        };

        // An overlay: the inline placed features it lists, run in order at one origin.
        struct OverlayFeature {
            std::string name;
            std::vector<OverlayStep> steps;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // One component of a sequence: an inline feature with its own placement chain, an
        // ore body, a lake or a single block provider.
        struct SequenceStep {
            enum class Kind : std::uint8_t { Ore, Lake, SimpleBlock };

            Kind kind = Kind::Ore;
            OreFeature ore;
            LakeFeature lake;
            std::int32_t state = -1;
            std::vector<Modifier> modifiers;
        };

        // A sequence: inline placed features run in order at the same origin, and the first
        // one that places nothing stops the rest.
        struct SequenceFeature {
            std::string name;
            std::vector<SequenceStep> steps;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // One cell of a fossil template with the four quarter turn forms of its state.
        struct FossilCell {
            int x = 0;
            int y = 0;
            int z = 0;
            std::int32_t state = 0;
            std::array<std::int32_t, 4> states{};
        };

        // A fossil template in the order its cells are processed and written: y, x, z.
        struct FossilTemplate {
            int size_x = 0;
            int size_y = 0;
            int size_z = 0;
            std::vector<FossilCell> cells;
        };

        // One processor step of a fossil template: an integrity roll, a protected block
        // test on the world cell, or a block match rule that swaps the template state.
        struct FossilStep {
            enum class Kind : std::uint8_t { Integrity, Protected, Rule };

            Kind kind = Kind::Integrity;
            float integrity = 1.0f;
            std::unordered_set<std::int32_t> states;
            std::int32_t input = -1;
            std::array<std::int32_t, 4> output{};
        };

        // A fossil: two matching template lists for the base and overlay pieces, the
        // processor steps of each, and the corner rule that rejects a buried or open site.
        struct FossilFeature {
            std::string name;
            std::vector<FossilTemplate> bases;
            std::vector<FossilTemplate> overlays;
            std::vector<FossilStep> base_steps;
            std::vector<FossilStep> overlay_steps;
            int max_empty_corners = 4;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // The freeze layer: ice on exposed water, a thin snow layer on cold ground and the
        // snowy flag on the blocks that carry one under that snow.
        struct FreezeFeature {
            std::string name;
            std::int32_t ice_state = -1;
            std::int32_t snow_state = -1;
            std::int32_t snow_full_state = -1;
            std::unordered_set<std::int32_t> snow_states;
            std::unordered_map<std::int32_t, std::int32_t> snowy_states;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // What a biome's sky says about the freeze: its base temperature, whether anything
        // falls out of it and whether the frozen modifier replaces the temperature in patches.
        struct BiomeWeather {
            float temperature = 0.5f;
            bool precipitation = true;
            bool frozen = false;
        };

        // One amethyst bud orientation: six facings, each dry or waterlogged.
        struct GeodeBud {
            std::int32_t states[6][2] = {};
        };

        // An amethyst geode: a hollow shell of smooth basalt, calcite and amethyst around a
        // noise shaped cluster of points, with an optional crack and crystal buds inside.
        struct GeodeFeature {
            std::string name;
            std::int32_t filling = -1;
            std::int32_t inner = -1;
            std::int32_t alternate_inner = -1;
            std::int32_t middle = -1;
            std::int32_t outer = -1;
            std::vector<GeodeBud> buds;
            std::unordered_set<std::int32_t> cannot_replace;
            std::unordered_set<std::int32_t> invalid_blocks;
            double filling_layer = 1.7;
            double inner_layer = 2.2;
            double middle_layer = 3.2;
            double outer_layer = 4.2;
            double generate_crack_chance = 1.0;
            double base_crack_size = 2.0;
            int crack_point_offset = 2;
            double potential_placements_chance = 0.35;
            double alternate_layer0_chance = 0.0;
            bool placements_require_alternate = true;
            Modifier::IntProvider outer_wall_distance;
            Modifier::IntProvider distribution_points;
            Modifier::IntProvider point_offset;
            int min_gen_offset = -16;
            int max_gen_offset = 16;
            double noise_multiplier = 0.05;
            int invalid_blocks_threshold = 0;
            std::vector<Modifier> modifiers;
            std::vector<std::uint8_t> biomes;
        };

        // A placed feature in the game's order: its name for the log, and the body it grows
        // when this checkout grows one.
        struct Entry {
            std::string name;
            int ore = -1;
            int disk = -1;
            int patch = -1;
            int kelp = -1;
            int seagrass = -1;
            int multiface = -1;
            int spring = -1;
            int blob = -1;
            int spread = -1;
            int room = -1;
            int magma = -1;
            int vines = -1;
            int lake = -1;
            int forest = -1;
            int ice = -1;
            int selector = -1;
            int cluster = -1;
            int large = -1;
            int spike = -1;
            int iceberg = -1;
            int crevasse = -1;
            int freeze = -1;
            int delta = -1;
            int fungus = -1;
            int geode = -1;
            int mushroom_selector = -1;
            int overlay = -1;
            int sequence = -1;
            int fossil = -1;
            // A feature whose biome list has no overworld biome can never pass its biome
            // filter here, so the overworld pass skips it before the placement chain runs.
            bool active_in_overworld = true;
        };

        // The parsed registries stay for the life of the server, so the parse keeps its
        // document in the shared list.
        static Json read_json(const std::string& relative) {
            std::string text;
            if (!data::input::read_text_anywhere(relative, text)) {
                LOG_WARN(Chunk, "worldgen: cannot find {}", relative);
                return Json{};
            }
            std::string error;
            if (const Json parsed = json::parse_shared(text, error); parsed.valid()) {
                return parsed;
            }
            LOG_WARN(Chunk, "worldgen: cannot parse {}: {}", relative, error);
            return Json{};
        }

        // The parsed registries stay for the life of the server, so the documents that own
        // their buffers live here as well.
        static Json parse_document(const std::string& text, const std::string& name) {
            static std::vector<std::unique_ptr<json::Document>> documents;
            auto document = std::make_unique<json::Document>();
            if (std::string error; !document->load_text(text, error)) {
                LOG_WARN(Chunk, "worldgen: cannot parse {}: {}", name, error);
                return Json{};
            }
            documents.push_back(std::move(document));
            return Json{ documents.back()->root(), true };
        }

        static bool index(const Json& root, const char* name,
            std::unordered_map<std::string, Json>& out) {
            if (!root.contains("data") || !root["data"].is_array()) {
                LOG_WARN(Chunk, "worldgen: the {} registry has no entries", name);
                return false;
            }
            for (const auto& entry : root["data"]) {
                const std::string id = entry.value("id", std::string());
                if (!id.empty() && entry.contains("data")) {
                    out[id] = entry["data"];
                }
            }
            return true;
        }

        // The tags a vein tests its host against, resolved to the state ids this checkout
        // stores. A tag value names a block and the resolver hands back its default state,
        // which is what the generator paints for that block.
        void load_providers() {
            const Json registries = provider_doc_["registries"];
            if (!registries.is_object() || !registries.contains("entries") ||
                !registries["entries"].is_array()) {
                return;
            }
            for (const auto& entry : registries["entries"]) {
                const std::string id = entry.value("id", std::string());
                if (!id.empty() && entry.contains("data")) {
                    providers_[id] = entry["data"];
                }
            }
        }

        void load_tags() {
            if (!tag_doc_.contains("data") || !tag_doc_["data"].is_array()) {
                return;
            }
            for (const auto& entry : tag_doc_["data"]) {
                const std::string id = entry.value("id", std::string());
                if (id.empty() || !entry.contains("values") || !entry["values"].is_array()) {
                    continue;
                }
                std::unordered_set<std::int32_t>& states = tags_[id];
                for (const auto& value : entry["values"]) {
                    if (!value.is_string()) {
                        continue;
                    }
                    if (const auto state = block_(value.get<std::string>())) {
                        states.insert(*state);
                    }
                }
            }
        }

        void load_weather() {
            weather_.assign(biome_names_.size(), BiomeWeather{});
            for (std::size_t index = 0; index < biome_names_.size(); ++index) {
                const auto found = biomes_.find(biome_names_[index]);
                if (found == biomes_.end()) {
                    continue;
                }
                BiomeWeather weather;
                weather.temperature = static_cast<float>(found->second.value("temperature", 0.5));
                weather.precipitation = found->second.value("has_precipitation", true);
                weather.frozen = found->second.value("temperature_modifier", std::string()) ==
                    "frozen";
                weather_[index] = weather;
            }
        }

        static std::string property_key(const std::string& block,
            const std::vector<std::pair<std::string, std::string>>& properties) {
            if (properties.empty()) {
                return block;
            }
            std::string text = block + "[";
            for (std::size_t i = 0; i < properties.size(); ++i) {
                if (i != 0) {
                    text.push_back(',');
                }
                text += properties[i].first;
                text.push_back('=');
                text += properties[i].second;
            }
            text.push_back(']');
            return text;
        }

        // The state id of a block with its properties: the registry's own table answers
        // through the caller's resolver; a caller without one keeps the default state.
        std::int32_t resolve_state(const std::string& name,
            const std::vector<std::pair<std::string, std::string>>& properties) const {
            if (properties.empty()) {
                const auto state = block_(name);
                return state ? *state : -1;
            }
            if (state_) {
                const std::int32_t id = state_(property_key(name, properties));
                if (id > 0) {
                    return id;
                }
            }
            const auto base = block_(name);
            return base ? *base : -1;
        }

        struct StateSpec {
            std::string block;
            std::vector<std::pair<std::string, std::string>> properties;
        };

        static bool parse_state_spec(const Json& value, StateSpec& out) {
            if (value.is_string()) {
                out.block = value.get<std::string>();
                return !out.block.empty();
            }
            if (!value.is_object()) {
                return false;
            }
            out.block = value.value("id", std::string());
            if (out.block.empty()) {
                return false;
            }
            if (value.contains("properties") && value["properties"].is_object()) {
                for (const auto& [key, property] : value["properties"].members()) {
                    if (property.is_string()) {
                        out.properties.emplace_back(key, property.get<std::string>());
                    }
                }
            }
            return true;
        }

        static bool parse_int_provider(const Json& value, Modifier::IntProvider& out,
            int depth = 0) {
            if (value.is_number()) {
                out = Modifier::IntProvider{};
                out.min = out.max = static_cast<int>(value.get<double>());
                return true;
            }
            if (!value.is_object()) {
                return false;
            }
            const std::string type = value.value("type", std::string());
            if (type == "minecraft:constant") {
                out = Modifier::IntProvider{};
                out.min = out.max = value.value("value", 0);
                return true;
            }
            if (type == "minecraft:uniform") {
                out = Modifier::IntProvider{};
                out.kind = Modifier::IntProvider::Kind::Uniform;
                out.min = value.value("min_inclusive", 0);
                out.max = value.value("max_inclusive", 0);
                return out.max >= out.min;
            }
            if (type == "minecraft:trapezoid") {
                out = Modifier::IntProvider{};
                out.kind = Modifier::IntProvider::Kind::Trapezoid;
                out.min = value.value("min", 0);
                out.max = value.value("max", 0);
                out.plateau = value.value("plateau", 0);
                return out.max >= out.min && out.plateau >= 0 &&
                    out.plateau <= out.max - out.min;
            }
            if (type == "minecraft:biased_to_bottom") {
                out = Modifier::IntProvider{};
                out.kind = Modifier::IntProvider::Kind::BiasedToBottom;
                out.min = value.value("min_inclusive", 0);
                out.max = value.value("max_inclusive", 0);
                return out.max >= out.min;
            }
            if (type == "minecraft:clamped") {
                if (depth > 0) {
                    return false;
                }
                Modifier::IntProvider source;
                if (!parse_int_provider(value.value("source", Json()), source, depth + 1) ||
                    source.kind == Modifier::IntProvider::Kind::Clamped ||
                    source.kind == Modifier::IntProvider::Kind::ClampedNormal) {
                    return false;
                }
                out = Modifier::IntProvider{};
                out.kind = Modifier::IntProvider::Kind::Clamped;
                out.min = value.value("min_inclusive", 0);
                out.max = value.value("max_inclusive", 0);
                if (out.max < out.min) {
                    return false;
                }
                out.source_kind = source.kind;
                out.source_min = source.min;
                out.source_max = source.max;
                out.source_plateau = source.plateau;
                out.source_mean = source.mean;
                out.source_deviation = source.deviation;
                return true;
            }
            if (type == "minecraft:clamped_normal") {
                out = Modifier::IntProvider{};
                out.kind = Modifier::IntProvider::Kind::ClampedNormal;
                out.mean = static_cast<float>(value.value("mean", 0.0));
                out.deviation = static_cast<float>(value.value("deviation", 0.0));
                out.min = value.value("min_inclusive", 0);
                out.max = value.value("max_inclusive", 0);
                return out.max >= out.min && out.deviation >= 0.0f;
            }
            return false;
        }

        static bool parse_float_provider(const Json& value, FloatProvider& out) {
            if (value.is_number()) {
                out = FloatProvider{};
                out.value = static_cast<float>(value.get<double>());
                return true;
            }
            if (!value.is_object()) {
                return false;
            }
            const std::string type = value.value("type", std::string());
            if (type == "minecraft:constant") {
                out = FloatProvider{};
                out.value = static_cast<float>(value.value("value", 0.0));
                return true;
            }
            if (type == "minecraft:uniform") {
                out = FloatProvider{};
                out.kind = FloatProvider::Kind::Uniform;
                out.min = static_cast<float>(value.value("min_inclusive", 0.0));
                out.max = static_cast<float>(value.value("max_exclusive", 0.0));
                return out.max >= out.min;
            }
            if (type == "minecraft:clamped_normal") {
                out = FloatProvider{};
                out.kind = FloatProvider::Kind::ClampedNormal;
                out.mean = static_cast<float>(value.value("mean", 0.0));
                out.deviation = static_cast<float>(value.value("deviation", 0.0));
                out.min = static_cast<float>(value.value("min", 0.0));
                out.max = static_cast<float>(value.value("max", 0.0));
                return out.max >= out.min && out.deviation >= 0.0f;
            }
            return false;
        }

        Predicate parse_predicate(const Json& value) const {
            Predicate predicate;
            if (!value.is_object()) {
                return predicate;
            }
            const std::string type = value.value("predicate_type", std::string());
            if (type == "minecraft:tag_match") {
                predicate.kind = Predicate::Kind::Tag;
                const auto found = tags_.find(value.value("tag", std::string()));
                if (found != tags_.end()) {
                    predicate.states = found->second;
                }
                if (predicate.states.empty()) {
                    predicate.kind = Predicate::Kind::Never;
                }
            }
            else if (type == "minecraft:block_match") {
                predicate.kind = Predicate::Kind::Block;
                if (const auto state = block_(value.value("block", std::string()))) {
                    predicate.states.insert(*state);
                }
                if (predicate.states.empty()) {
                    predicate.kind = Predicate::Kind::Never;
                }
            }
            else if (type == "minecraft:height_match") {
                predicate.kind = Predicate::Kind::Height;
                predicate.min_y = value.value("min_inclusive",
                    std::numeric_limits<int>::min());
                predicate.max_y = value.value("max_inclusive",
                    std::numeric_limits<int>::max());
            }
            else if (type == "minecraft:all_of" || type == "minecraft:any_of") {
                predicate.kind = type == "minecraft:all_of" ? Predicate::Kind::All
                    : Predicate::Kind::Any;
                const Json rules = value.contains("rules") ? value["rules"] : value["predicates"];
                if (rules.is_array()) {
                    for (const auto& rule : rules) {
                        predicate.children.push_back(parse_predicate(rule));
                    }
                }
            }
            else if (type == "minecraft:not") {
                predicate.kind = Predicate::Kind::Not;
                if (value.contains("rule")) {
                    predicate.children.push_back(parse_predicate(value["rule"]));
                }
                else if (value.contains("predicate")) {
                    predicate.children.push_back(parse_predicate(value["predicate"]));
                }
            }
            return predicate;
        }

        BlockPredicate parse_block_predicate(const Json& value) const {
            BlockPredicate predicate;
            if (!value.is_object()) {
                return predicate;
            }
            if (value.contains("offset") && value["offset"].is_array() &&
                value["offset"].size() == 3) {
                predicate.dx = value["offset"][0].get<int>();
                predicate.dy = value["offset"][1].get<int>();
                predicate.dz = value["offset"][2].get<int>();
            }
            const std::string type = value.value("type", std::string());
            if (type == "minecraft:matching_blocks") {
                const Json& blocks = value.contains("blocks") ? value["blocks"]
                    : value.value("block", Json());
                const auto add = [&](const Json& entry) {
                    if (!entry.is_string()) {
                        return;
                    }
                    if (const auto state = block_(entry.get<std::string>())) {
                        predicate.states.insert(*state);
                    }
                };
                if (blocks.is_array()) {
                    for (const auto& entry : blocks) {
                        add(entry);
                    }
                }
                else {
                    add(blocks);
                }
                predicate.kind = predicate.states.empty() ? BlockPredicate::Kind::Never
                    : BlockPredicate::Kind::Block;
            }
            else if (type == "minecraft:matching_fluids") {
                const Json& fluids = value.contains("fluids") ? value["fluids"]
                    : value.value("fluid", Json());
                const auto add = [&](const Json& entry) {
                    if (entry.is_string()) {
                        if (const auto state = block_(entry.get<std::string>())) {
                            predicate.states.insert(*state);
                        }
                    }
                };
                if (fluids.is_array()) {
                    for (const auto& entry : fluids) {
                        add(entry);
                    }
                }
                else {
                    add(fluids);
                }
                predicate.kind = predicate.states.empty() ? BlockPredicate::Kind::Never
                    : BlockPredicate::Kind::Fluid;
            }
            else if (type == "minecraft:solid") {
                predicate.kind = BlockPredicate::Kind::Solid;
            }
            else if (type == "minecraft:has_sturdy_face") {
                predicate.kind = BlockPredicate::Kind::SturdyFace;
            }
            else if (type == "minecraft:matching_block_tag") {
                const auto found = tags_.find(value.value("tag", std::string()));
                if (found != tags_.end()) {
                    predicate.states = found->second;
                }
                predicate.kind = predicate.states.empty() ? BlockPredicate::Kind::Never
                    : BlockPredicate::Kind::Tag;
            }
            else if (type == "minecraft:all_of" || type == "minecraft:any_of") {
                predicate.kind = type == "minecraft:all_of" ? BlockPredicate::Kind::All
                    : BlockPredicate::Kind::Any;
                const Json rules =
                    value.contains("predicates") ? value["predicates"] : value["rules"];
                if (rules.is_array()) {
                    for (const auto& rule : rules) {
                        predicate.children.push_back(parse_block_predicate(rule));
                    }
                }
            }
            else if (type == "minecraft:not") {
                predicate.kind = BlockPredicate::Kind::Not;
                const Json& rule = value.contains("predicate") ? value["predicate"]
                    : value.value("rule", Json());
                predicate.children.push_back(parse_block_predicate(rule));
            }
            else if (type == "minecraft:true") {
                predicate.kind = BlockPredicate::Kind::Always;
            }
            else if (type == "minecraft:inside_world_bounds") {
                predicate.kind = BlockPredicate::Kind::InsideWorldBounds;
            }
            predicate.flat.assign(predicate.states.begin(), predicate.states.end());
            std::sort(predicate.flat.begin(), predicate.flat.end());
            return predicate;
        }

        // A block state provider is either one block or a rule list with a fallback; a rule
        // whose predicate holds wins before the fallback is asked.
        bool parse_state_provider(const Json& value, DiskFeature& feature) const {
            if (!value.is_object()) {
                return false;
            }
            if (value.contains("id")) {
                const auto state = block_(value.value("id", std::string()));
                if (!state) {
                    return false;
                }
                feature.fallback = *state;
                return true;
            }
            if (value.value("type", std::string()) != "minecraft:rule_based") {
                return false;
            }
            const Json& fallback = value.value("fallback", Json());
            if (fallback.is_object() && fallback.contains("id")) {
                if (const auto state = block_(fallback.value("id", std::string()))) {
                    feature.fallback = *state;
                }
            }
            const Json rules = value["rules"];
            if (rules.valid() && !rules.is_array()) {
                return false;
            }
            for (const auto& rule : rules) {
                if (!rule.is_object()) {
                    return false;
                }
                const Json& then_block = rule.value("then", Json());
                if (!then_block.is_object() || !then_block.contains("id")) {
                    return false;
                }
                const auto state = block_(then_block.value("id", std::string()));
                if (!state) {
                    return false;
                }
                BlockPredicate condition = parse_block_predicate(rule.value("if_true", Json()));
                feature.rules.emplace_back(std::move(condition), *state);
            }
            return feature.fallback >= 0 || !feature.rules.empty();
        }

        static bool parse_int_range(const Json& value, IntRange& out) {
            if (value.is_number()) {
                out.min = out.max = static_cast<int>(value.get<double>());
                out.uniform = false;
                return true;
            }
            if (!value.is_object()) {
                return false;
            }
            const std::string type = value.value("type", std::string());
            if (type == "minecraft:uniform") {
                out.min = value.value("min_inclusive", 0);
                out.max = value.value("max_inclusive", 0);
                out.uniform = true;
                return out.max >= out.min;
            }
            if (type == "minecraft:constant") {
                out.min = out.max = value.value("value", 0);
                out.uniform = false;
                return true;
            }
            return false;
        }

        // A vegetation patch lays a ground state over replaceable cave blocks. Its fields are
        // the provider of the block, the replaceable set (a tag or a list), the surface it
        // hugs, the depth and radius ranges and the chances that widen the patch.
        bool parse_patch_body(const Json& config, PatchBody& body) const {
            if (!config.is_object()) {
                return false;
            }
            const std::string type = config.value("type", std::string());
            if (type != "minecraft:vegetation_patch" &&
                type != "minecraft:waterlogged_vegetation_patch") {
                return false;
            }
            body.waterlogged = type == "minecraft:waterlogged_vegetation_patch";
            const std::string surface = config.value("surface", std::string());
            if (surface == "ceiling") {
                body.ceiling = true;
            }
            else if (surface != "floor") {
                return false;
            }
            if (!config.contains("replaceable")) {
                return false;
            }
            const Json& replaceable = config["replaceable"];
            const auto add_state = [&](const std::string& id) {
                if (const auto state = block_(id)) {
                    body.replaceable.insert(*state);
                }
            };
            if (replaceable.is_string()) {
                const std::string id = replaceable.get<std::string>();
                if (!id.empty() && id.front() == '#') {
                    const auto tag = tags_.find(id.substr(1));
                    if (tag == tags_.end()) {
                        return false;
                    }
                    body.replaceable.insert(tag->second.begin(), tag->second.end());
                }
                else {
                    add_state(id);
                }
            }
            else if (replaceable.is_array()) {
                for (const auto& entry : replaceable) {
                    if (entry.is_string()) {
                        add_state(entry.get<std::string>());
                    }
                }
            }
            else {
                return false;
            }
            if (body.replaceable.empty()) {
                return false;
            }
            const Json& ground = config.value("ground_state", Json());
            std::optional<std::int32_t> ground_state;
            if (ground.is_string()) {
                ground_state = block_(ground.get<std::string>());
            }
            else if (ground.is_object() && ground.contains("id") &&
                ground["id"].is_string()) {
                ground_state = block_(ground["id"].get<std::string>());
            }
            if (!ground_state) {
                return false;
            }
            body.ground = *ground_state;
            if (!parse_int_range(config.value("depth", Json()), body.depth) ||
                !parse_int_range(config.value("xz_radius", Json()), body.radius)) {
                return false;
            }
            if (body.depth.max < 1 || body.radius.max < 0) {
                return false;
            }
            body.vertical_range = config.value("vertical_range", 0);
            if (body.vertical_range < 1) {
                return false;
            }
            body.extra_bottom = config.value("extra_bottom_block_chance", 0.0f);
            body.extra_edge = config.value("extra_edge_column_chance", 0.0f);
            body.vegetation_chance = config.value("vegetation_chance", 0.0f);
            if (config.contains("vegetation_feature") &&
                !parse_patch_vegetation(config["vegetation_feature"], body)) {
                body.vegetation = PatchVegetation{};
            }
            return true;
        }

        static bool parse_column_height(const Json& value, PatchColumnLayer& layer) {
            if (value.is_number()) {
                PatchColumnLayer::HeightChoice choice;
                choice.min = choice.max = static_cast<int>(value.get<double>());
                layer.heights.push_back(choice);
                return true;
            }
            if (!value.is_object()) {
                return false;
            }
            const std::string type = value.value("type", std::string());
            if (type == "minecraft:constant") {
                PatchColumnLayer::HeightChoice choice;
                choice.min = choice.max = value.value("value", 0);
                if (choice.min < 0) {
                    return false;
                }
                layer.heights.push_back(choice);
                return true;
            }
            if (type == "minecraft:uniform") {
                PatchColumnLayer::HeightChoice choice;
                choice.uniform = true;
                choice.min = value.value("min_inclusive", 0);
                choice.max = value.value("max_inclusive", 0);
                if (choice.min < 0 || choice.max < choice.min) {
                    return false;
                }
                layer.heights.push_back(choice);
                return true;
            }
            if (type == "minecraft:weighted_list") {
                const Json& distribution = value.value("distribution", Json());
                if (!distribution.is_array() || distribution.size() == 0) {
                    return false;
                }
                layer.weighted_height = true;
                for (const auto& entry : distribution) {
                    if (!entry.is_object()) {
                        return false;
                    }
                    const int weight = entry.value("weight", 1);
                    if (weight <= 0) {
                        return false;
                    }
                    PatchColumnLayer scratch;
                    if (!parse_column_height(entry.value("data", Json()), scratch) ||
                        scratch.heights.size() != 1 || scratch.weighted_height) {
                        return false;
                    }
                    PatchColumnLayer::HeightChoice choice = scratch.heights.front();
                    choice.weight = weight;
                    layer.total_height_weight += weight;
                    layer.heights.push_back(choice);
                }
                return layer.total_height_weight > 0;
            }
            return false;
        }

        bool parse_column_source(const Json& source, std::vector<std::pair<int, StateSpec>>& raw,
            int depth = 0) const {
            if (depth > 6) {
                return false;
            }
            if (source.is_string()) {
                const std::string name = source.get<std::string>();
                if (const auto known = providers_.find(name); known != providers_.end()) {
                    return parse_column_source(known->second, raw, depth + 1);
                }
                StateSpec spec;
                if (!parse_state_spec(source, spec)) {
                    return false;
                }
                raw.emplace_back(0, std::move(spec));
                return true;
            }
            if (!source.is_object()) {
                return false;
            }
            const std::string type = source.value("type", std::string());
            if (type == "minecraft:weighted" || type == "minecraft:weighted_state_provider") {
                const Json& entries = source.value("entries", Json());
                if (!entries.is_array() || entries.size() == 0) {
                    return false;
                }
                for (const auto& entry : entries) {
                    if (!entry.is_object()) {
                        return false;
                    }
                    const int weight = entry.value("weight", 1);
                    if (weight <= 0) {
                        return false;
                    }
                    const Json& data = entry.value("data", Json());
                    if (data.is_string()) {
                        if (!parse_column_source(data, raw, depth + 1)) {
                            return false;
                        }
                        raw.back().first = weight;
                    }
                    else {
                        StateSpec spec;
                        if (!parse_state_spec(data, spec)) {
                            return false;
                        }
                        raw.emplace_back(weight, std::move(spec));
                    }
                }
                return !raw.empty();
            }
            StateSpec spec;
            if (!parse_state_spec(source, spec)) {
                return false;
            }
            raw.emplace_back(0, std::move(spec));
            return true;
        }

        bool parse_column_state(const Json& provider, PatchColumnLayer& layer) const {
            Json source = provider;
            for (int hop = 0; hop < 6 && source.is_string(); ++hop) {
                const auto known = providers_.find(source.get<std::string>());
                if (known == providers_.end()) {
                    break;
                }
                source = known->second;
            }
            if (source.is_object()) {
                const std::string type = source.value("type", std::string());
                if (type == "minecraft:randomized_int" ||
                    type == "minecraft:randomized_int_state_provider") {
                    const std::string property = source.value("property", std::string());
                    if (property.empty()) {
                        return false;
                    }
                    Modifier::IntProvider values;
                    if (!parse_int_provider(source.value("values", Json()), values)) {
                        return false;
                    }
                    layer.randomize = true;
                    layer.randomize_property = property;
                    layer.value_min = values.min;
                    layer.value_max = values.max;
                    layer.value_uniform = values.kind == Modifier::IntProvider::Kind::Uniform;
                    source = source.value("source", Json());
                }
            }
            std::vector<std::pair<int, StateSpec>> raw;
            if (!parse_column_source(source, raw)) {
                return false;
            }
            if (raw.empty()) {
                return false;
            }
            const bool weighted = raw.size() != 1 || raw.front().first != 0;
            if (weighted) {
                layer.weighted_state = true;
                for (const auto& entry : raw) {
                    if (entry.first <= 0) {
                        return false;
                    }
                    layer.total_weight += entry.first;
                }
            }
            else {
                raw.front().first = 1;
            }
            for (const auto& [weight, spec] : raw) {
                PatchColumnChoice choice;
                choice.weight = weight;
                choice.base = resolve_state(spec.block, spec.properties);
                if (choice.base < 0) {
                    return false;
                }
                if (layer.randomize) {
                    const int span = layer.value_max - layer.value_min;
                    if (span < 0 || span > 64) {
                        return false;
                    }
                    choice.variants.assign(static_cast<std::size_t>(span) + 1, choice.base);
                    for (int offset = 0; offset <= span; ++offset) {
                        auto props = spec.properties;
                        const std::string value = std::to_string(layer.value_min + offset);
                        bool replaced = false;
                        for (auto& entry : props) {
                            if (entry.first == layer.randomize_property) {
                                entry.second = value;
                                replaced = true;
                            }
                        }
                        if (!replaced) {
                            props.emplace_back(layer.randomize_property, value);
                        }
                        const std::int32_t id = resolve_state(spec.block, props);
                        if (id > 0) {
                            choice.variants[static_cast<std::size_t>(offset)] = id;
                        }
                    }
                }
                layer.choices.push_back(std::move(choice));
            }
            return !layer.choices.empty();
        }

        bool parse_patch_column(const Json& config, PatchColumn& column) const {
            const std::string direction = config.value("direction", std::string());
            if (direction != "down" && direction != "up") {
                return false;
            }
            column.direction = direction == "down" ? -1 : 1;
            column.allowed = parse_block_predicate(config.value("allowed_placement", Json()));
            if (column.allowed.kind == BlockPredicate::Kind::Never) {
                return false;
            }
            column.prioritize_tip = config.value("prioritize_tip", false);
            const Json& layers = config.value("layers", Json());
            if (!layers.is_array() || layers.size() == 0) {
                return false;
            }
            for (const auto& entry : layers) {
                if (!entry.is_object()) {
                    return false;
                }
                PatchColumnLayer layer;
                if (!parse_column_height(entry.value("height", Json()), layer) ||
                    !parse_column_state(entry.value("provider", Json()), layer)) {
                    return false;
                }
                column.layers.push_back(std::move(layer));
            }
            return !column.layers.empty();
        }

        // The vegetation a patch grows on its ground: a simple block feature with a weighted
        // list of plants, or a block column feature such as the cave vines of a moss ceiling.
        // Each plant keeps the support set its survival test reads. A feature with a block
        // this pass does not grow leaves the patch ground-only.
        bool parse_patch_vegetation(const Json& placed, PatchBody& body) const {
            if (!placed.is_object()) {
                return false;
            }
            const Json& feature = placed.value("feature", Json());
            if (!feature.is_string()) {
                return false;
            }
            const auto found = configured_.find(feature.get<std::string>());
            if (found == configured_.end()) {
                return false;
            }
            const Json& config = found->second;
            if (config.value("type", std::string()) == "minecraft:block_column") {
                body.vegetation = PatchVegetation{};
                body.vegetation.column_mode = true;
                return parse_patch_column(config, body.vegetation.column);
            }
            if (config.value("type", std::string()) != "minecraft:simple_block") {
                return false;
            }
            const Json& to_place = config.value("to_place", Json());
            if (!to_place.is_object()) {
                return false;
            }
            const auto add_choice = [&](const Json& data, int weight) -> bool {
                if (weight <= 0) {
                    return false;
                }
                StateSpec spec;
                if (!parse_state_spec(data, spec)) {
                    return false;
                }
                PatchPlant plant;
                plant.weight = weight;
                if (spec.block == "minecraft:short_grass" || spec.block == "minecraft:fern") {
                    plant.support = 0;
                    plant.state = resolve_state(spec.block, spec.properties);
                }
                else if (spec.block == "minecraft:azalea" ||
                    spec.block == "minecraft:flowering_azalea") {
                    plant.support = 1;
                    plant.state = resolve_state(spec.block, spec.properties);
                }
                else if (spec.block == "minecraft:moss_carpet") {
                    plant.support = 2;
                    plant.state = resolve_state(spec.block, spec.properties);
                }
                else if (spec.block == "minecraft:pale_moss_carpet") {
                    plant.support = 3;
                    plant.state = resolve_state(spec.block, spec.properties);
                    static const char* sides[4] = { "north", "east", "south", "west" };
                    for (int mask = 0; mask < 16; ++mask) {
                        auto props = spec.properties;
                        const auto put = [&props](const std::string& key,
                            const std::string& value) {
                            for (auto& entry : props) {
                                if (entry.first == key) {
                                    entry.second = value;
                                    return;
                                }
                            }
                            props.emplace_back(key, value);
                        };
                        put("bottom", "true");
                        for (int side = 0; side < 4; ++side) {
                            put(sides[side], (mask & (1 << side)) != 0 ? "low" : "none");
                        }
                        const std::int32_t id = resolve_state(spec.block, props);
                        plant.wall_states[static_cast<std::size_t>(mask)] =
                            id > 0 ? id : plant.state;
                    }
                }
                else if (spec.block == "minecraft:tall_grass" ||
                    spec.block == "minecraft:large_fern") {
                    plant.support = 0;
                    plant.double_height = true;
                    plant.state = resolve_state(spec.block, { { "half", "lower" } });
                    plant.upper = resolve_state(spec.block, { { "half", "upper" } });
                    if (plant.upper < 0) {
                        return false;
                    }
                }
                else {
                    return false;
                }
                if (plant.state < 0) {
                    return false;
                }
                body.vegetation.total_weight += plant.weight;
                body.vegetation.choices.push_back(plant);
                return true;
            };
            const std::string provider = to_place.value("type", std::string());
            if (provider == "minecraft:weighted") {
                const Json& entries = to_place.value("entries", Json());
                if (!entries.is_array()) {
                    return false;
                }
                for (const auto& entry : entries) {
                    if (!entry.is_object()) {
                        return false;
                    }
                    const int weight = entry.value("weight", 1);
                    const Json& data = entry.value("data", Json());
                    if (!add_choice(data, weight)) {
                        return false;
                    }
                }
            }
            else if (to_place.contains("id")) {
                if (!add_choice(to_place, 1)) {
                    return false;
                }
            }
            else {
                return false;
            }
            return !body.vegetation.choices.empty() && body.vegetation.total_weight > 0;
        }

        static Modifier::Anchor parse_anchor(const Json& value) {
            Modifier::Anchor anchor;
            if (!value.is_object()) {
                return anchor;
            }
            if (value.contains("absolute")) {
                anchor.kind = Modifier::Anchor::Kind::Absolute;
                anchor.value = value.value("absolute", 0);
            }
            else if (value.contains("above_bottom")) {
                anchor.kind = Modifier::Anchor::Kind::AboveBottom;
                anchor.value = value.value("above_bottom", 0);
            }
            else if (value.contains("below_top")) {
                anchor.kind = Modifier::Anchor::Kind::BelowTop;
                anchor.value = value.value("below_top", 0);
            }
            else if (value.contains("relative_to_sea_level")) {
                anchor.kind = Modifier::Anchor::Kind::SeaLevel;
                anchor.value = value.value("relative_to_sea_level", 0);
            }
            return anchor;
        }

        static int resolve(const Modifier::Anchor& anchor, const DecorationView& view) {
            switch (anchor.kind) {
            case Modifier::Anchor::Kind::Absolute:
                return anchor.value;
            case Modifier::Anchor::Kind::AboveBottom:
                return view.min_y + anchor.value;
            case Modifier::Anchor::Kind::BelowTop:
                return view.world_top - 1 - anchor.value;
            case Modifier::Anchor::Kind::SeaLevel:
                return view.sea_level + anchor.value;
            }
            return anchor.value;
        }

        // Only the modifiers a feature of this checkout uses are understood; a feature that
        // asks for anything else is dropped whole rather than placed somewhere the game would
        // not have put it.
        bool parse_modifiers(const Json& placement, std::vector<Modifier>& out) const {
            // A feature without a placement list has nothing to apply and is kept.
            if (placement.valid() && !placement.is_array()) {
                return false;
            }
            for (const auto& entry : placement) {
                if (!entry.is_object()) {
                    return false;
                }
                const std::string type = entry.value("type", std::string());
                Modifier modifier;
                if (type == "minecraft:count") {
                    modifier.kind = Modifier::Kind::Count;
                    if (!parse_int_provider(entry.value("count", Json()), modifier.count)) {
                        return false;
                    }
                }
                else if (type == "minecraft:count_on_every_layer") {
                    modifier.kind = Modifier::Kind::CountOnEveryLayer;
                    if (!parse_int_provider(entry.value("count", Json()), modifier.count) ||
                        modifier.count.min < 0 || modifier.count.max > 256) {
                        return false;
                    }
                }
                else if (type == "minecraft:noise_based_count") {
                    modifier.kind = Modifier::Kind::NoiseBasedCount;
                    modifier.noise_factor =
                        static_cast<double>(entry.value("noise_factor", 80.0));
                    modifier.noise_to_count_ratio =
                        static_cast<double>(entry.value("noise_to_count_ratio", 0));
                    modifier.noise_offset =
                        static_cast<double>(entry.value("noise_offset", 0.0));
                    if (modifier.noise_factor == 0.0) {
                        return false;
                    }
                }
                else if (type == "minecraft:rarity_filter") {
                    modifier.kind = Modifier::Kind::Rarity;
                    modifier.chance = std::max(1, entry.value("chance", 1));
                }
                else if (type == "minecraft:in_square") {
                    modifier.kind = Modifier::Kind::InSquare;
                }
                else if (type == "minecraft:height_range") {
                    modifier.kind = Modifier::Kind::HeightRange;
                    const Json& height = entry.value("height", Json());
                    if (!height.is_object()) {
                        return false;
                    }
                    const std::string provider = height.value("type", std::string());
                    if (provider == "minecraft:trapezoid") {
                        modifier.trapezoid = true;
                        modifier.plateau = height.value("plateau", 0);
                    }
                    else if (provider == "minecraft:very_biased_to_bottom") {
                        modifier.biased_bottom = true;
                        modifier.inner = height.value("inner", 1);
                        if (modifier.inner < 1) {
                            return false;
                        }
                    }
                    else if (provider != "minecraft:uniform") {
                        return false;
                    }
                    modifier.min_anchor = parse_anchor(height.value("min_inclusive", Json()));
                    modifier.max_anchor = parse_anchor(height.value("max_inclusive", Json()));
                }
                else if (type == "minecraft:biome") {
                    modifier.kind = Modifier::Kind::Biome;
                }
                else if (type == "minecraft:heightmap") {
                    // The ocean-floor heightmaps ignore fluids; the motion-blocking ones
                    // count a fluid cell as the top of the column.
                    modifier.kind = Modifier::Kind::Heightmap;
                    const std::string heightmap =
                        entry.value("heightmap", std::string("MOTION_BLOCKING"));
                    if (heightmap == "MOTION_BLOCKING") {
                        modifier.heightmap = 1;
                    }
                    else if (heightmap == "MOTION_BLOCKING_NO_LEAVES") {
                        modifier.heightmap = 2;
                    }
                    else {
                        modifier.heightmap = 0;
                    }
                }
                else if (type == "minecraft:offset") {
                    modifier.kind = Modifier::Kind::Offset;
                    for (const auto& [name, provider] : {
                        std::pair{ "x", &modifier.offset_x },
                        std::pair{ "y", &modifier.offset_y },
                        std::pair{ "z", &modifier.offset_z } }) {
                        *provider = Modifier::IntProvider{};
                        if (entry.contains(name) &&
                            !parse_int_provider(entry[name], *provider)) {
                            return false;
                        }
                    }
                }
                else if (type == "minecraft:block_predicate_filter") {
                    modifier.kind = Modifier::Kind::Filter;
                    modifier.filter = parse_block_predicate(entry.value("predicate", Json()));
                }
                else if (type == "minecraft:environment_scan") {
                    modifier.kind = Modifier::Kind::EnvironmentScan;
                    const std::string direction =
                        entry.value("direction_of_search", std::string());
                    if (direction == "up") {
                        modifier.step_y = 1;
                    }
                    else if (direction == "down") {
                        modifier.step_y = -1;
                    }
                    else {
                        return false;
                    }
                    modifier.max_steps = entry.value("max_steps", 12);
                    if (modifier.max_steps < 1 || modifier.max_steps > 32) {
                        return false;
                    }
                    modifier.target = parse_block_predicate(entry.value("target_condition", Json()));
                    modifier.allowed = entry.contains("allowed_search_condition")
                        ? parse_block_predicate(entry["allowed_search_condition"])
                        : BlockPredicate{ BlockPredicate::Kind::Always };
                }
                else if (type == "minecraft:surface_relative_threshold_filter") {
                    modifier.kind = Modifier::Kind::SurfaceThreshold;
                    const std::string heightmap =
                        entry.value("heightmap", std::string("MOTION_BLOCKING"));
                    if (heightmap == "MOTION_BLOCKING") {
                        modifier.heightmap = 1;
                    }
                    else if (heightmap == "MOTION_BLOCKING_NO_LEAVES") {
                        modifier.heightmap = 2;
                    }
                    else {
                        modifier.heightmap = 0;
                    }
                    modifier.surface_min = entry.value("min_inclusive",
                        std::numeric_limits<int>::min());
                    modifier.surface_max = entry.value("max_inclusive",
                        std::numeric_limits<int>::max());
                }
                else {
                    return false;
                }
                out.push_back(modifier);
            }
            return true;
        }

        // A multiface growth places a face on a solid block next to the anchor and then may
        // spread from that face to the neighbouring faces of the same block and the blocks
        // around it. Only the default spreader (glow lichen) is grown here: the sculk vein
        // has its own spreader with sculk replacement rules, so its placed feature keeps its
        // slot in the order but is not read.
        bool parse_multiface_feature(const Json& config, MultifaceFeature& feature) const {
            if (config.value("block", std::string()) != "minecraft:glow_lichen") {
                return false;
            }
            const auto block = block_("minecraft:glow_lichen");
            if (!block) {
                return false;
            }
            feature.block = *block;
            feature.search_range = config.value("search_range", 10);
            if (feature.search_range < 1 || feature.search_range > 64) {
                return false;
            }
            feature.can_place_on_floor = config.value("can_place_on_floor", false);
            feature.can_place_on_ceiling = config.value("can_place_on_ceiling", false);
            feature.can_place_on_wall = config.value("can_place_on_wall", false);
            feature.spread_chance = config.value("chance_of_spreading", 0.5f);
            if (feature.spread_chance < 0.0f || feature.spread_chance > 1.0f) {
                return false;
            }
            const Json placed_on = config.value("can_be_placed_on", Json());
            if (!placed_on.is_array()) {
                return false;
            }
            for (const auto& entry : placed_on) {
                if (!entry.is_string()) {
                    return false;
                }
                if (const auto state = block_(entry.get<std::string>())) {
                    feature.can_be_placed_on.insert(*state);
                }
            }
            if (feature.can_be_placed_on.empty()) {
                return false;
            }
            static constexpr const char* kFaces[6] = {
                "down", "up", "north", "south", "west", "east" };
            for (int mask = 0; mask < 64; ++mask) {
                for (int logged = 0; logged < 2; ++logged) {
                    std::vector<std::pair<std::string, std::string>> properties;
                    properties.reserve(7);
                    for (int face = 0; face < 6; ++face) {
                        properties.emplace_back(kFaces[face],
                            (mask & (1 << face)) != 0 ? "true" : "false");
                    }
                    properties.emplace_back("waterlogged", logged != 0 ? "true" : "false");
                    const std::int32_t state = resolve_state("minecraft:glow_lichen", properties);
                    if (state <= 0) {
                        return false;
                    }
                    if (logged == 0) {
                        feature.face_states[static_cast<std::size_t>(mask)] = state;
                    }
                    else {
                        feature.waterlogged_states[static_cast<std::size_t>(mask)] = state;
                    }
                    feature.state_mask[state] = (mask << 1) | logged;
                }
            }
            // A resolver without the block state table answers every property list with the
            // default state. That would paint a faceless block, so the table must tell the
            // first faces apart before the feature is kept.
            if (feature.face_states[1] == feature.face_states[0] ||
                feature.face_states[1] == feature.face_states[2]) {
                return false;
            }
            return true;
        }

        // A spring feature: a fluid source placed in a small pocket of valid blocks. The data
        // names the fluid state and the blocks that count as rock around the pocket.
        bool parse_spring_feature(const Json& config, SpringFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:spring_feature") {
                return false;
            }
            StateSpec fluid;
            if (!parse_state_spec(config.value("state", Json()), fluid)) {
                return false;
            }
            feature.state = resolve_state(fluid.block, fluid.properties);
            if (feature.state < 0) {
                return false;
            }
            feature.requires_block_below = config.value("requires_block_below", true);
            feature.rock_count = config.value("rock_count", 4);
            feature.hole_count = config.value("hole_count", 1);
            if (feature.rock_count < 0 || feature.rock_count > 5 ||
                feature.hole_count < 0 || feature.hole_count > 5) {
                return false;
            }
            const auto add_block = [&](const std::string& id) {
                if (id.empty()) {
                    return;
                }
                if (id.front() == '#') {
                    const auto tag = tags_.find(id.substr(1));
                    if (tag != tags_.end()) {
                        feature.valid.insert(tag->second.begin(), tag->second.end());
                    }
                    return;
                }
                if (const auto state = block_(id)) {
                    feature.valid.insert(*state);
                }
            };
            const Json& valid = config.value("valid_blocks", Json());
            if (valid.is_string()) {
                add_block(valid.get<std::string>());
            }
            else if (valid.is_array()) {
                for (const auto& entry : valid) {
                    if (entry.is_string()) {
                        add_block(entry.get<std::string>());
                    }
                }
            }
            return !feature.valid.empty();
        }

        // A nether blob: one block kind replaced by another inside a small box around a
        // target found below the anchor.
        bool parse_blob_feature(const Json& config, BlobFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:netherrack_replace_blobs") {
                return false;
            }
            StateSpec target;
            StateSpec replace;
            if (!parse_state_spec(config.value("target", Json()), target) ||
                !parse_state_spec(config.value("state", Json()), replace)) {
                return false;
            }
            feature.target = resolve_state(target.block, target.properties);
            feature.replace = resolve_state(replace.block, replace.properties);
            if (feature.target < 0 || feature.replace < 0 ||
                !parse_int_provider(config.value("radius", Json()), feature.radius)) {
                return false;
            }
            return feature.radius.min >= 0 && feature.radius.max <= 12;
        }

        // A neighbor spread: a block stamped at the origin and spread to cells that touch
        // exactly one accepted neighbor and pass the replace predicate.
        bool parse_spread_feature(const Json& config, NeighborSpreadFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:random_neighbor_spread") {
                return false;
            }
            StateSpec block;
            if (!parse_state_spec(config.value("block", Json()), block)) {
                return false;
            }
            feature.state = resolve_state(block.block, block.properties);
            if (feature.state < 0) {
                return false;
            }
            const auto add_block = [&](const Json& entry) {
                if (!entry.is_string()) {
                    return;
                }
                if (const auto state = block_(entry.get<std::string>())) {
                    feature.accepted.insert(*state);
                }
            };
            const Json& accepted = config.value("accepted_neighbors", Json());
            if (accepted.is_string()) {
                add_block(accepted);
            }
            else if (accepted.is_array()) {
                for (const auto& entry : accepted) {
                    add_block(entry);
                }
            }
            if (feature.accepted.empty()) {
                return false;
            }
            feature.can_replace = parse_block_predicate(config.value("can_replace", Json()));
            if (feature.can_replace.kind == BlockPredicate::Kind::Never ||
                !parse_int_provider(config.value("attempts", Json()), feature.attempts) ||
                !parse_int_provider(config.value("xz_offset", Json()), feature.xz_offset) ||
                !parse_int_provider(config.value("y_offset", Json()), feature.y_offset)) {
                return false;
            }
            return true;
        }

        // A monster room: the block states it builds with and the tag that protects the
        // blocks it may not replace.
        bool parse_room_feature(const Json& config, RoomFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:monster_room") {
                return false;
            }
            const auto cave_air = block_("minecraft:cave_air");
            const auto fallback_air = block_("minecraft:air");
            feature.cave_air = cave_air ? *cave_air : (fallback_air ? *fallback_air : 0);
            const auto cobble = block_("minecraft:cobblestone");
            const auto mossy = block_("minecraft:mossy_cobblestone");
            const auto spawner = block_("minecraft:spawner");
            if (!cobble || !mossy || !spawner) {
                return false;
            }
            feature.cobblestone = *cobble;
            feature.mossy_cobblestone = *mossy;
            feature.spawner = *spawner;
            static constexpr const char* kFacing[4] = { "north", "east", "south", "west" };
            for (int index = 0; index < 4; ++index) {
                feature.chests[static_cast<std::size_t>(index)] = resolve_state(
                    "minecraft:chest", { { "facing", kFacing[index] }, { "type", "single" },
                        { "waterlogged", "false" } });
                if (feature.chests[static_cast<std::size_t>(index)] < 0) {
                    return false;
                }
            }
            const auto tag = tags_.find("minecraft:features_cannot_replace");
            if (tag != tags_.end()) {
                feature.cannot_replace = tag->second;
            }
            else {
                feature.cannot_replace.insert(*spawner);
                for (const std::int32_t chest : feature.chests) {
                    feature.cannot_replace.insert(chest);
                }
            }
            return true;
        }

        // Underwater magma: the search range, the radius around the floor and the chance
        // each cell of the box is tested.
        bool parse_magma_feature(const Json& config, MagmaFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:underwater_magma") {
                return false;
            }
            feature.floor_search_range = config.value("floor_search_range", 5);
            feature.placement_radius = config.value("placement_radius_around_floor", 1);
            feature.probability_per_valid_position =
                config.value("placement_probability_per_valid_position", 0.5f);
            if (feature.floor_search_range < 0 || feature.floor_search_range > 512 ||
                feature.placement_radius < 0 || feature.placement_radius > 64 ||
                feature.probability_per_valid_position < 0.0f ||
                feature.probability_per_valid_position > 1.0f) {
                return false;
            }
            const auto magma = block_("minecraft:magma_block");
            if (!magma) {
                return false;
            }
            feature.magma = *magma;
            return true;
        }

        // Vines: one state per supported face, with the face property of that neighbour
        // set and every other face property clear.
        bool parse_vine_feature(const Json& config, VineFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:vines") {
                return false;
            }
            static constexpr const char* kFaceProperty[6] = {
                "", "up", "north", "south", "west", "east" };
            for (int face = 1; face < 6; ++face) {
                std::vector<std::pair<std::string, std::string>> properties = {
                    { "east", "false" }, { "north", "false" }, { "south", "false" },
                    { "up", "false" }, { "west", "false" } };
                for (auto& property : properties) {
                    if (property.first == kFaceProperty[face]) {
                        property.second = "true";
                    }
                }
                feature.states[static_cast<std::size_t>(face)] =
                    resolve_state("minecraft:vine", properties);
                if (feature.states[static_cast<std::size_t>(face)] < 0) {
                    return false;
                }
            }
            return feature.states[1] != feature.states[2];
        }

        // A lake: the fluid and barrier states are single blocks in the data, and the three
        // predicates decide where a lake may sit and what it may replace.
        bool parse_lake_feature(const Json& config, LakeFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:lake") {
                return false;
            }
            StateSpec fluid;
            StateSpec barrier;
            if (!parse_state_spec(config.value("fluid", Json()), fluid) ||
                !parse_state_spec(config.value("barrier", Json()), barrier)) {
                return false;
            }
            if (fluid.block != "minecraft:lava" && fluid.block != "minecraft:water") {
                return false;
            }
            feature.water_fluid = fluid.block == "minecraft:water";
            feature.fluid = resolve_state(fluid.block, fluid.properties);
            feature.barrier = resolve_state(barrier.block, barrier.properties);
            if (feature.fluid < 0 || feature.barrier < 0) {
                return false;
            }
            feature.barrier_air = barrier.block == "minecraft:air";
            if (feature.water_fluid) {
                const auto ice = block_("minecraft:ice");
                if (!ice) {
                    return false;
                }
                feature.ice = *ice;
            }
            const auto cave_air = block_("minecraft:cave_air");
            const auto fallback_air = block_("minecraft:air");
            feature.cave_air = cave_air ? *cave_air : (fallback_air ? *fallback_air : 0);
            feature.can_place_feature =
                parse_block_predicate(config.value("can_place_feature", Json()));
            feature.can_replace_with_air_or_fluid =
                parse_block_predicate(config.value("can_replace_with_air_or_fluid", Json()));
            feature.can_replace_with_barrier =
                parse_block_predicate(config.value("can_replace_with_barrier", Json()));
            if (feature.can_place_feature.kind == BlockPredicate::Kind::Never ||
                feature.can_replace_with_air_or_fluid.kind == BlockPredicate::Kind::Never) {
                return false;
            }
            if (!feature.barrier_air &&
                feature.can_replace_with_barrier.kind == BlockPredicate::Kind::Never) {
                return false;
            }
            return true;
        }

        // A forest rock: the mossy cobblestone state and the ground it may rest on.
        bool parse_forest_feature(const Json& config, ForestFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:block_blob") {
                return false;
            }
            StateSpec state;
            if (!parse_state_spec(config.value("state", Json()), state)) {
                return false;
            }
            feature.state = resolve_state(state.block, state.properties);
            if (feature.state < 0) {
                return false;
            }
            feature.can_place_on = parse_block_predicate(config.value("can_place_on", Json()));
            return feature.can_place_on.kind != BlockPredicate::Kind::Never;
        }

        // A blue ice blob: the four block states its validity checks and fills read.
        bool parse_ice_feature(const Json& config, IceFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:blue_ice") {
                return false;
            }
            const auto blue = block_("minecraft:blue_ice");
            const auto packed = block_("minecraft:packed_ice");
            const auto ice = block_("minecraft:ice");
            const auto water = block_("minecraft:water");
            if (!blue || !packed || !ice || !water) {
                return false;
            }
            feature.blue_ice = *blue;
            feature.packed_ice = *packed;
            feature.ice = *ice;
            feature.water = *water;
            return true;
        }

        bool parse_replaceable(const Json& value,
            std::unordered_set<std::int32_t>& out, bool allow_empty) const {
            if (value.is_string()) {
                const std::string id = value.get<std::string>();
                if (!id.empty() && id.front() == '#') {
                    const auto tag = tags_.find(id.substr(1));
                    if (tag == tags_.end()) {
                        return false;
                    }
                    out.insert(tag->second.begin(), tag->second.end());
                }
                else if (const auto state = block_(id)) {
                    out.insert(*state);
                }
                else {
                    return false;
                }
            }
            else if (value.is_array()) {
                for (const auto& entry : value) {
                    if (!entry.is_string()) {
                        return false;
                    }
                    const std::string id = entry.get<std::string>();
                    if (!id.empty() && id.front() == '#') {
                        const auto tag = tags_.find(id.substr(1));
                        if (tag == tags_.end()) {
                            return false;
                        }
                        out.insert(tag->second.begin(), tag->second.end());
                    }
                    else if (const auto state = block_(id)) {
                        out.insert(*state);
                    }
                    else {
                        return false;
                    }
                }
            }
            else {
                return false;
            }
            return allow_empty || !out.empty();
        }

        bool parse_pointed_states(const Json& base_value, const Json& pointed_value,
            PointedStates& out) const {
            StateSpec base;
            StateSpec pointed;
            if (!parse_state_spec(base_value, base) ||
                !parse_state_spec(pointed_value, pointed)) {
                return false;
            }
            out.base = resolve_state(base.block, base.properties);
            if (out.base < 0) {
                return false;
            }
            if (pointed.block != "minecraft:pointed_dripstone" &&
                pointed.block != "minecraft:icicle" &&
                pointed.block != "minecraft:sulfur_spike") {
                return false;
            }
            out.has_attached = pointed.block == "minecraft:icicle";
            static constexpr const char* kDirs[2] = { "down", "up" };
            static constexpr const char* kThickness[5] = {
                "base", "middle", "frustum", "tip", "tip_merge" };
            for (int direction = 0; direction < 2; ++direction) {
                for (int thickness = 0; thickness < 5; ++thickness) {
                    for (int waterlogged = 0; waterlogged < 2; ++waterlogged) {
                        const int attached_count = out.has_attached ? 2 : 1;
                        for (int attached = 0; attached < attached_count; ++attached) {
                            std::vector<std::pair<std::string, std::string>> properties = {
                                { "vertical_direction", kDirs[direction] },
                                { "thickness", kThickness[thickness] },
                                { "waterlogged", waterlogged != 0 ? "true" : "false" } };
                            if (out.has_attached) {
                                properties.emplace_back("attached",
                                    attached != 0 ? "true" : "false");
                            }
                            const std::int32_t state = resolve_state(pointed.block, properties);
                            if (state < 0) {
                                return false;
                            }
                            out.states[PointedStates::index(direction == 1, thickness,
                                waterlogged != 0, attached != 0)] = state;
                        }
                    }
                }
            }
            return out.states[PointedStates::index(false, 3, false, false)] > 0;
        }

        bool parse_speleothem_config(const Json& config, SpeleothemFeature& out) const {
            if (config.value("type", std::string()) != "minecraft:speleothem") {
                return false;
            }
            if (!parse_pointed_states(config.value("base_block", Json()),
                config.value("pointed_block", Json()), out.pointed)) {
                return false;
            }
            if (!parse_replaceable(config.value("replaceable_blocks", Json()),
                out.replaceable, false)) {
                return false;
            }
            out.chance_taller = static_cast<float>(
                config.value("chance_of_taller_generation", 0.2));
            out.chance_directional = static_cast<float>(
                config.value("chance_of_directional_spread", 0.7));
            out.chance_radius2 = static_cast<float>(
                config.value("chance_of_spread_radius2", 0.5));
            out.chance_radius3 = static_cast<float>(
                config.value("chance_of_spread_radius3", 0.5));
            return true;
        }

        bool parse_selector_feature(const Json& config, SelectorFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:simple_random_selector" ||
                !config.contains("features") || !config["features"].is_array() ||
                config["features"].size() == 0) {
                return false;
            }
            for (const auto& entry : config["features"]) {
                if (!entry.is_object()) {
                    return false;
                }
                const Json& inner = entry.value("feature", Json());
                if (!inner.is_object()) {
                    return false;
                }
                const Json& configured =
                    inner.contains("feature") && inner["feature"].is_object()
                    ? inner["feature"] : inner;
                SelectorBranch branch;
                if (!parse_speleothem_config(configured, branch.feature) ||
                    !parse_modifiers(entry.value("placement", Json()), branch.modifiers)) {
                    return false;
                }
                feature.branches.push_back(std::move(branch));
            }
            return !feature.branches.empty();
        }

        bool parse_cluster_feature(const Json& config,
            SpeleothemClusterFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:speleothem_cluster") {
                return false;
            }
            if (!parse_pointed_states(config.value("base_block", Json()),
                config.value("pointed_block", Json()), feature.pointed)) {
                return false;
            }
            if (!parse_replaceable(config.value("replaceable_blocks", Json()),
                feature.replaceable, true)) {
                return false;
            }
            feature.search_range = config.value("floor_to_ceiling_search_range", 12);
            if (feature.search_range < 1 || feature.search_range > 512) {
                return false;
            }
            if (!parse_int_provider(config.value("height", Json()), feature.height) ||
                !parse_int_provider(config.value("radius", Json()), feature.radius) ||
                !parse_int_provider(config.value("speleothem_block_layer_thickness", Json()),
                    feature.layer_thickness)) {
                return false;
            }
            feature.max_height_diff =
                config.value("max_stalagmite_stalactite_height_diff", 1);
            feature.height_deviation = config.value("height_deviation", 3);
            if (feature.max_height_diff < 0 || feature.max_height_diff > 64 ||
                feature.height_deviation < 1 || feature.height_deviation > 64) {
                return false;
            }
            if (!parse_float_provider(config.value("density", Json()), feature.density) ||
                !parse_float_provider(config.value("wetness", Json()), feature.wetness)) {
                return false;
            }
            feature.chance_at_max = static_cast<float>(
                config.value("chance_of_speleothem_at_max_distance_from_center", 0.1));
            feature.max_dist_edge =
                config.value("max_distance_from_edge_affecting_chance_of_speleothem", 3);
            feature.max_dist_center =
                config.value("max_distance_from_center_affecting_height_bias", 8);
            if (feature.max_dist_edge < 1 || feature.max_dist_center < 1) {
                return false;
            }
            if (config.contains("placement_options") &&
                config["placement_options"].is_object()) {
                const Json& options = config["placement_options"];
                const std::string mode =
                    options.value("placement_mode", std::string("floor_and_ceiling"));
                if (mode == "floor_and_ceiling") {
                    feature.placement_mode = 0;
                }
                else if (mode == "floor_only") {
                    feature.placement_mode = 1;
                }
                else if (mode == "ceiling_only") {
                    feature.placement_mode = 2;
                }
                else {
                    return false;
                }
                const std::string transformer =
                    options.value("base_block_transformer", std::string("none"));
                if (transformer == "set_attached") {
                    feature.transform_attached = true;
                }
                else if (transformer != "none") {
                    return false;
                }
                feature.allow_water = options.value("allow_water_placement", true);
            }
            return true;
        }

        bool parse_large_feature(const Json& config, LargeSpeleothemFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:large_speleothem") {
                return false;
            }
            StateSpec base;
            if (!parse_state_spec(config.value("base_block", Json()), base)) {
                return false;
            }
            feature.pointed.base = resolve_state(base.block, base.properties);
            if (feature.pointed.base < 0) {
                return false;
            }
            if (!parse_replaceable(config.value("replaceable_blocks", Json()),
                feature.replaceable, false)) {
                return false;
            }
            feature.search_range = config.value("floor_to_ceiling_search_range", 30);
            if (feature.search_range < 1 || feature.search_range > 512) {
                return false;
            }
            feature.max_radius_ratio = static_cast<float>(
                config.value("max_column_radius_to_cave_height_ratio", 0.33));
            feature.min_radius_for_wind = config.value("min_radius_for_wind", 4);
            feature.min_bluntness_for_wind = static_cast<float>(
                config.value("min_bluntness_for_wind", 0.6));
            if (!parse_int_provider(config.value("column_radius", Json()),
                    feature.column_radius) ||
                !parse_float_provider(config.value("height_scale", Json()),
                    feature.height_scale) ||
                !parse_float_provider(config.value("stalactite_bluntness", Json()),
                    feature.stalactite_bluntness) ||
                !parse_float_provider(config.value("stalagmite_bluntness", Json()),
                    feature.stalagmite_bluntness) ||
                !parse_float_provider(config.value("wind_speed", Json()),
                    feature.wind_speed)) {
                return false;
            }
            return feature.column_radius.min >= 1 && feature.column_radius.max <= 16;
        }

        // The kelp column: only the stalk the ocean grows is read here, so the columns of
        // sugar cane, cactus and the cave vines keep their own existing rules.
        bool parse_kelp_feature(const Json& config, KelpFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:block_column" ||
                config.value("direction", std::string()) != "up") {
                return false;
            }
            if (!config.contains("layers") || !config["layers"].is_array()) {
                return false;
            }
            feature.allowed = parse_block_predicate(config.value("allowed_placement", Json()));
            if (feature.allowed.kind == BlockPredicate::Kind::Never) {
                return false;
            }
            feature.prioritize_tip = config.value("prioritize_tip", false);
            bool kelp_only = true;
            for (const auto& layer : config["layers"]) {
                if (!layer.is_object()) {
                    return false;
                }
                KelpLayer parsed;
                if (!parse_int_provider(layer.value("height", Json()), parsed.height)) {
                    return false;
                }
                const Json& provider = layer.value("provider", Json());
                if (!provider.is_object()) {
                    return false;
                }
                const std::string ptype = provider.value("type", std::string());
                if (ptype == "minecraft:randomized_int" ||
                    ptype == "minecraft:randomized_int_state_provider") {
                    StateSpec source;
                    if (!parse_state_spec(provider.value("source", Json()), source)) {
                        return false;
                    }
                    if (source.block != "minecraft:kelp") {
                        kelp_only = false;
                    }
                    const std::string property = provider.value("property", std::string());
                    if (property.empty() ||
                        !parse_int_provider(provider.value("values", Json()), parsed.values)) {
                        return false;
                    }
                    parsed.randomize = true;
                    parsed.value_min = parsed.values.min;
                    parsed.fallback = resolve_state(source.block, source.properties);
                    if (parsed.fallback < 0) {
                        return false;
                    }
                    const int span = parsed.values.max - parsed.values.min;
                    if (span < 0 || span > 64) {
                        return false;
                    }
                    parsed.variant_states.assign(
                        static_cast<std::size_t>(span) + 1, parsed.fallback);
                    for (int i = 0; i <= span; ++i) {
                        const std::int32_t id = resolve_state(source.block,
                            { { property, std::to_string(parsed.values.min + i) } });
                        if (id > 0) {
                            parsed.variant_states[static_cast<std::size_t>(i)] = id;
                        }
                    }
                }
                else {
                    StateSpec single;
                    if (!parse_state_spec(provider, single)) {
                        return false;
                    }
                    if (single.block != "minecraft:kelp_plant" &&
                        single.block != "minecraft:kelp") {
                        kelp_only = false;
                    }
                    parsed.state = resolve_state(single.block, single.properties);
                    if (parsed.state < 0) {
                        return false;
                    }
                }
                feature.layers.push_back(std::move(parsed));
            }
            return kelp_only && !feature.layers.empty();
        }

        // The weighted selector of a sea-grass patch: every branch places a single block or
        // a tall plant from an inline placed feature. The branch weights stay in the list
        // even when a branch's state is missing from a small registry, so the roll keeps the
        // stream of the feature in step.
        bool parse_seagrass_feature(const Json& config, SeagrassFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:weighted_random_selector" ||
                !config.contains("features") || !config["features"].is_array()) {
                return false;
            }
            bool seagrass_only = false;
            for (const auto& entry : config["features"]) {
                if (!entry.is_object()) {
                    return false;
                }
                const Json& data = entry.contains("data") ? entry["data"] : entry;
                if (!data.is_object()) {
                    return false;
                }
                const int weight = entry.value("weight", 1);
                if (weight <= 0) {
                    return false;
                }
                SeagrassBranch branch;
                branch.weight = weight;
                const Json& inner_feature = data.value("feature", Json());
                if (!inner_feature.is_object()) {
                    return false;
                }
                const Json& configured = inner_feature.contains("feature")
                    ? inner_feature["feature"] : inner_feature;
                if (!configured.is_object() ||
                    configured.value("type", std::string()) != "minecraft:simple_block") {
                    return false;
                }
                StateSpec spec;
                if (!parse_state_spec(configured.value("to_place", Json()), spec)) {
                    return false;
                }
                if (spec.block != "minecraft:tall_seagrass" &&
                    spec.block != "minecraft:seagrass") {
                    return false;
                }
                seagrass_only = true;
                if (!parse_modifiers(data.value("placement", Json()), branch.inner)) {
                    return false;
                }
                for (const Modifier& modifier : branch.inner) {
                    if (modifier.kind != Modifier::Kind::Filter) {
                        return false;
                    }
                }
                std::string half;
                for (const auto& [key, value] : spec.properties) {
                    if (key == "half") {
                        half = value;
                    }
                }
                if (spec.block == "minecraft:tall_seagrass" || !half.empty()) {
                    if (spec.block != "minecraft:tall_seagrass" ||
                        (!half.empty() && half != "lower")) {
                        return false;
                    }
                    branch.tall = true;
                    branch.lower = resolve_state(spec.block, { { "half", "lower" } });
                    branch.upper = resolve_state(spec.block, { { "half", "upper" } });
                    branch.valid = branch.lower > 0 && branch.upper > 0;
                }
                else {
                    branch.lower = resolve_state(spec.block, spec.properties);
                    branch.valid = branch.lower > 0;
                }
                feature.total_weight += weight;
                feature.branches.push_back(std::move(branch));
            }
            return seagrass_only && !feature.branches.empty() && feature.total_weight > 0;
        }

        bool parse_spike_feature(const Json& config, SpikeFeature& feature) const {
            StateSpec spec;
            if (!parse_state_spec(config.value("state", Json()), spec)) {
                return false;
            }
            feature.state = resolve_state(spec.block, spec.properties);
            feature.can_place_on =
                parse_block_predicate(config.value("can_place_on", Json()));
            feature.can_replace =
                parse_block_predicate(config.value("can_replace", Json()));
            return feature.state >= 0;
        }

        bool parse_iceberg_feature(const Json& config, IcebergFeature& feature) const {
            StateSpec spec;
            if (!parse_state_spec(config.value("state", Json()), spec)) {
                return false;
            }
            feature.state = resolve_state(spec.block, spec.properties);
            const auto block = [&](const char* name) -> std::int32_t {
                const auto state = block_(name);
                return state ? *state : -1;
            };
            feature.packed_ice = block("minecraft:packed_ice");
            feature.blue_ice = block("minecraft:blue_ice");
            feature.snow_block = block("minecraft:snow_block");
            feature.snow_layer = block("minecraft:snow");
            feature.ice_block = block("minecraft:ice");
            return feature.state >= 0 && feature.packed_ice >= 0 && feature.blue_ice >= 0 &&
                feature.snow_block >= 0 && feature.snow_layer >= 0 && feature.ice_block >= 0;
        }

        bool parse_crevasse_feature(const Json& config, CrevasseFeature& feature) const {
            feature.max_width = config.value("max_width", 0);
            feature.max_length = config.value("max_length", 0);
            feature.min_footprint = config.value("min_footprint", 0);
            feature.cursor_surface_search_range =
                config.value("cursor_surface_search_range", 0);
            feature.column_surface_search_range =
                config.value("column_surface_search_range", 0);
            feature.twistiness = config.value("twistiness", 0.0f);
            feature.tapering = config.value("tapering", 0.0f);
            feature.turn_factor = config.value("turn_factor", 0.0f);
            if (feature.max_width < 2 || feature.max_width > 8 || feature.max_length < 4 ||
                feature.max_length > 16 || feature.min_footprint < 1 ||
                feature.min_footprint > 32 ||
                feature.cursor_surface_search_range < 0 ||
                feature.column_surface_search_range < 0 || feature.twistiness < 0.0f ||
                feature.twistiness > 16.0f || feature.tapering < 0.0f ||
                feature.tapering > 1.0f || feature.turn_factor < 0.0f ||
                feature.turn_factor > 1.0f) {
                return false;
            }
            if (!parse_int_provider(config.value("carve_depth", Json()), feature.carve_depth) ||
                !parse_int_provider(config.value("fill_depth", Json()), feature.fill_depth)) {
                return false;
            }
            StateSpec surface;
            StateSpec fill;
            if (!parse_state_spec(config.value("surface_block", Json()), surface) ||
                !parse_state_spec(config.value("fill_block", Json()), fill)) {
                return false;
            }
            feature.surface_block = resolve_state(surface.block, surface.properties);
            feature.fill_block = resolve_state(fill.block, fill.properties);
            if (feature.surface_block < 0 || feature.fill_block < 0) {
                return false;
            }
            feature.carvable_blocks =
                parse_block_predicate(config.value("carvable_blocks", Json()));
            feature.acceptable_barrier =
                parse_block_predicate(config.value("acceptable_barrier", Json()));
            return feature.carvable_blocks.kind != BlockPredicate::Kind::Never &&
                feature.acceptable_barrier.kind != BlockPredicate::Kind::Never;
        }

        // A delta: the contents and rim states, the two size ranges and the blocks the delta
        // never replaces.
        bool parse_delta_feature(const Json& config, DeltaFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:delta_feature") {
                return false;
            }
            StateSpec contents;
            StateSpec rim;
            if (!parse_state_spec(config.value("contents", Json()), contents) ||
                !parse_state_spec(config.value("rim", Json()), rim)) {
                return false;
            }
            feature.contents = resolve_state(contents.block, contents.properties);
            feature.rim = resolve_state(rim.block, rim.properties);
            if (feature.contents < 0 || feature.rim < 0 ||
                !parse_int_provider(config.value("size", Json()), feature.size) ||
                !parse_int_provider(config.value("rim_size", Json()), feature.rim_size)) {
                return false;
            }
            if (feature.size.min < 0 || feature.size.max > 16 ||
                feature.rim_size.min < 0 || feature.rim_size.max > 16) {
                return false;
            }
            for (const char* name : { "minecraft:bedrock", "minecraft:nether_bricks",
                     "minecraft:nether_brick_fence", "minecraft:nether_brick_stairs",
                     "minecraft:nether_wart", "minecraft:chest", "minecraft:spawner" }) {
                if (const auto state = block_(name)) {
                    feature.cannot_replace.insert(*state);
                }
            }
            return true;
        }

        // A huge fungus: the base, stem, hat and decor states, the predicate over blocks the
        // stem may grow through, the planted flag and the weeping vine head ages.
        bool parse_huge_fungus_feature(const Json& config, HugeFungusFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:huge_fungus") {
                return false;
            }
            StateSpec base;
            StateSpec stem;
            StateSpec hat;
            StateSpec decor;
            if (!parse_state_spec(config.value("valid_base_block", Json()), base) ||
                !parse_state_spec(config.value("stem_state", Json()), stem) ||
                !parse_state_spec(config.value("hat_state", Json()), hat) ||
                !parse_state_spec(config.value("decor_state", Json()), decor)) {
                return false;
            }
            feature.valid_base = resolve_state(base.block, base.properties);
            feature.stem = resolve_state(stem.block, stem.properties);
            feature.hat = resolve_state(hat.block, hat.properties);
            feature.decor = resolve_state(decor.block, decor.properties);
            feature.planted = config.value("planted", false);
            feature.replaceable = parse_block_predicate(config.value("replaceable_blocks", Json()));
            if (feature.valid_base < 0 || feature.stem < 0 || feature.hat < 0 ||
                feature.decor < 0 ||
                feature.replaceable.kind == BlockPredicate::Kind::Never) {
                return false;
            }
            feature.place_vines = hat.block == "minecraft:nether_wart_block";
            if (feature.place_vines) {
                for (int age = 0; age < 3; ++age) {
                    feature.weeping_head[age] = resolve_state("minecraft:weeping_vines",
                        { { "age", std::to_string(23 + age) } });
                    if (feature.weeping_head[age] < 0) {
                        return false;
                    }
                }
                const auto plant = block_("minecraft:weeping_vines_plant");
                if (!plant) {
                    return false;
                }
                feature.weeping_plant = *plant;
            }
            return true;
        }

        // A huge mushroom: the fixed stem state, the cap state for each combination of the
        // five faces the game sets, the foliage radius and the predicate on the block below.
        bool parse_mushroom_feature(const Json& config, MushroomFeature& feature) const {
            const std::string type = config.value("type", std::string());
            if (type != "minecraft:huge_brown_mushroom" &&
                type != "minecraft:huge_red_mushroom") {
                return false;
            }
            StateSpec cap;
            StateSpec stem;
            if (!parse_state_spec(config.value("cap_provider", Json()), cap) ||
                !parse_state_spec(config.value("stem_provider", Json()), stem)) {
                return false;
            }
            feature.brown = type == "minecraft:huge_brown_mushroom";
            feature.stem = resolve_state(stem.block, stem.properties);
            feature.foliage_radius = config.value("foliage_radius", 2);
            feature.can_place_on = parse_block_predicate(config.value("can_place_on", Json()));
            if (feature.stem < 0 || feature.foliage_radius < 0 ||
                feature.foliage_radius > 8 ||
                feature.can_place_on.kind == BlockPredicate::Kind::Never) {
                return false;
            }
            static constexpr const char* kFaces[5] = {
                "up", "west", "east", "north", "south" };
            for (int mask = 0; mask < 32; ++mask) {
                std::vector<std::pair<std::string, std::string>> properties;
                for (const auto& [key, value] : cap.properties) {
                    bool overridden = false;
                    for (int face = 0; face < 5; ++face) {
                        if (key == kFaces[face]) {
                            properties.emplace_back(key,
                                (mask & (1 << face)) != 0 ? "true" : "false");
                            overridden = true;
                            break;
                        }
                    }
                    if (!overridden) {
                        properties.emplace_back(key, value);
                    }
                }
                const std::int32_t state = resolve_state(cap.block, properties);
                if (state < 0) {
                    return false;
                }
                feature.cap[mask] = state;
            }
            return true;
        }

        // The boolean selector the mushroom islands use: two inline placed huge mushrooms
        // picked by one coin flip.
        bool parse_mushroom_selector(const Json& config,
            MushroomSelectorFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:random_boolean_selector") {
                return false;
            }
            const auto branch = [&](const Json& entry, MushroomBranch& out) -> bool {
                if (!entry.is_object()) {
                    return false;
                }
                const Json& ref = entry.contains("feature") ? entry["feature"] : entry;
                const Json* target = nullptr;
                if (ref.is_string()) {
                    const auto found = configured_.find(ref.get<std::string>());
                    if (found == configured_.end()) {
                        return false;
                    }
                    target = &found->second;
                }
                else if (ref.is_object()) {
                    target = &ref;
                }
                else {
                    return false;
                }
                return parse_mushroom_feature(*target, out.feature) &&
                    parse_modifiers(entry.value("placement", Json()), out.modifiers);
            };
            if (!branch(config.value("feature_true", Json()), feature.when_true) ||
                !branch(config.value("feature_false", Json()), feature.when_false)) {
                return false;
            }
            return true;
        }

        // The overlay feature the nether blobs use: every inline component runs in order at
        // the same origin through its own placement chain. A component type this pass does not
        // grow rejects the whole overlay so the remaining components never run out of step.
        bool parse_overlay_feature(const Json& config, OverlayFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:overlay" ||
                !config.contains("features") || !config["features"].is_array() ||
                config["features"].size() == 0) {
                return false;
            }
            for (const auto& entry : config["features"]) {
                if (!entry.is_object()) {
                    return false;
                }
                const Json& ref = entry.contains("feature") ? entry["feature"] : entry;
                const Json* target = nullptr;
                if (ref.is_string()) {
                    const auto found = configured_.find(ref.get<std::string>());
                    if (found == configured_.end()) {
                        return false;
                    }
                    target = &found->second;
                }
                else if (ref.is_object()) {
                    target = &ref;
                }
                else {
                    return false;
                }
                if (!target->is_object()) {
                    return false;
                }
                OverlayStep step;
                const std::string type = target->value("type", std::string());
                if (type == "minecraft:random_neighbor_spread") {
                    step.kind = OverlayStep::Kind::Spread;
                    if (!parse_spread_feature(*target, step.spread)) {
                        return false;
                    }
                }
                else if (type == "minecraft:block_column") {
                    step.kind = OverlayStep::Kind::Column;
                    if (!parse_patch_column(*target, step.column)) {
                        return false;
                    }
                }
                else {
                    return false;
                }
                if (!parse_modifiers(entry.value("placement", Json()), step.modifiers)) {
                    return false;
                }
                feature.steps.push_back(std::move(step));
            }
            return !feature.steps.empty();
        }

        // An ore or scattered ore body: the target rules, the size and the discard chance.
        bool parse_ore_feature(const Json& config, const std::string& name,
            OreFeature& feature) const {
            const std::string type = config.value("type", std::string());
            if (type != "minecraft:ore" && type != "minecraft:scattered_ore") {
                return false;
            }
            feature.name = name;
            feature.scattered = type == "minecraft:scattered_ore";
            feature.size = config.value("size", 0);
            feature.discard = config.value("discard_chance_on_air_exposure", 0.0f);
            if (feature.size <= 0 || feature.size > 64 || !config.contains("targets") ||
                !config["targets"].is_array()) {
                return false;
            }
            for (const auto& target : config["targets"]) {
                if (!target.is_object()) {
                    continue;
                }
                Target parsed;
                parsed.where = parse_predicate(target.value("target", Json()));
                const auto state = block_(target.value("state", std::string()));
                if (!state || parsed.where.kind == Predicate::Kind::Never) {
                    continue;
                }
                parsed.state = *state;
                feature.targets.push_back(std::move(parsed));
            }
            return !feature.targets.empty();
        }

        // Finalizes the target predicates and builds the flat state table when every rule is
        // a plain block or tag test.
        static void build_simple_targets(OreFeature& feature) {
            bool simple = !feature.targets.empty();
            for (Target& target : feature.targets) {
                target.where.finalize();
                if ((target.where.kind != Predicate::Kind::Tag &&
                    target.where.kind != Predicate::Kind::Block) ||
                    target.where.flat.empty()) {
                    simple = false;
                }
            }
            feature.simple.clear();
            if (!simple) {
                return;
            }
            for (const Target& target : feature.targets) {
                for (const std::int32_t state : target.where.flat) {
                    feature.simple.emplace_back(state, target.state);
                }
            }
            std::stable_sort(feature.simple.begin(), feature.simple.end(),
                [](const auto& a, const auto& b) { return a.first < b.first; });
        }

        static std::int32_t simple_target(const OreFeature& feature, std::int32_t state) {
            const auto& simple = feature.simple;
            const auto it = std::lower_bound(simple.begin(), simple.end(), state,
                [](const std::pair<std::int32_t, std::int32_t>& entry, std::int32_t value) {
                    return entry.first < value;
                });
            return it != simple.end() && it->first == state ? it->second : -1;
        }

        // The sequence feature: a non-empty list of inline placed features. Only ore,
        // scattered ore and single block components are grown here; a sequence with any other
        // component is rejected whole so the remaining components never run out of step.
        bool parse_sequence_feature(const Json& config, SequenceFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:sequence" ||
                !config.contains("features") || !config["features"].is_array() ||
                config["features"].size() == 0) {
                return false;
            }
            for (const auto& entry : config["features"]) {
                if (!entry.is_object()) {
                    return false;
                }
                const Json& ref = entry.contains("feature") ? entry["feature"] : entry;
                const Json* target = nullptr;
                if (ref.is_string()) {
                    const auto found = configured_.find(ref.get<std::string>());
                    if (found == configured_.end()) {
                        return false;
                    }
                    target = &found->second;
                }
                else if (ref.is_object()) {
                    target = &ref;
                }
                else {
                    return false;
                }
                if (!target->is_object()) {
                    return false;
                }
                const std::string type = target->value("type", std::string());
                SequenceStep step;
                if (type == "minecraft:ore" || type == "minecraft:scattered_ore") {
                    step.kind = SequenceStep::Kind::Ore;
                    if (!parse_ore_feature(*target, feature.name, step.ore)) {
                        return false;
                    }
                    build_simple_targets(step.ore);
                }
                else if (type == "minecraft:lake") {
                    step.kind = SequenceStep::Kind::Lake;
                    if (!parse_lake_feature(*target, step.lake)) {
                        return false;
                    }
                }
                else if (type == "minecraft:simple_block") {
                    StateSpec spec;
                    if (!parse_state_spec(target->value("to_place", Json()), spec)) {
                        return false;
                    }
                    step.kind = SequenceStep::Kind::SimpleBlock;
                    step.state = resolve_state(spec.block, spec.properties);
                    if (step.state < 0) {
                        return false;
                    }
                }
                else {
                    return false;
                }
                if (!parse_modifiers(entry.value("placement", Json()), step.modifiers)) {
                    return false;
                }
                feature.steps.push_back(std::move(step));
            }
            return !feature.steps.empty();
        }

        // Splits a template palette state text into its block name and properties.
        static bool parse_template_state(std::string_view text, StateSpec& out) {
            const std::size_t bracket = text.find('[');
            const std::string_view name =
                bracket == std::string_view::npos ? text : text.substr(0, bracket);
            if (name.empty()) {
                return false;
            }
            out = StateSpec{};
            out.block = std::string(name);
            if (bracket == std::string_view::npos) {
                return true;
            }
            std::size_t at = bracket + 1;
            while (at < text.size()) {
                const std::size_t end = text.find_first_of(",]", at);
                if (end == std::string_view::npos) {
                    break;
                }
                const std::string_view pair = text.substr(at, end - at);
                const std::size_t equals = pair.find('=');
                if (equals != std::string_view::npos) {
                    out.properties.emplace_back(std::string(pair.substr(0, equals)),
                        std::string(pair.substr(equals + 1)));
                }
                at = end + 1;
            }
            return true;
        }

        // The four quarter turn forms of a template state: a horizontal pillar axis swaps
        // x and z on odd turns, the vertical axis stays, and a horizontal facing steps
        // clockwise.
        std::array<std::int32_t, 4> rotated_states(const StateSpec& spec) const {
            std::array<std::int32_t, 4> out{};
            out.fill(-1);
            for (int quarter = 0; quarter < 4; ++quarter) {
                auto properties = spec.properties;
                for (auto& [key, value] : properties) {
                    if (key == "axis" && (quarter & 1) == 1) {
                        if (value == "x") {
                            value = "z";
                        }
                        else if (value == "z") {
                            value = "x";
                        }
                    }
                    else if (key == "facing") {
                        for (int turn = 0; turn < quarter; ++turn) {
                            if (value == "north") value = "east";
                            else if (value == "east") value = "south";
                            else if (value == "south") value = "west";
                            else if (value == "west") value = "north";
                        }
                    }
                }
                const std::int32_t state = resolve_state(spec.block, properties);
                if (state < 0) {
                    return out;
                }
                out[static_cast<std::size_t>(quarter)] = state;
            }
            return out;
        }

        // The processor steps of one processor list: only the rot, protected block and
        // block match rule processors are read; a list with another one is rejected whole.
        bool parse_fossil_processors(const std::string& id,
            std::vector<FossilStep>& out) const {
            out.clear();
            if (id.empty() || !processor_doc_.contains("data") ||
                !processor_doc_["data"].is_array()) {
                return false;
            }
            for (const auto& entry : processor_doc_["data"]) {
                if (entry.value("id", std::string()) != id) {
                    continue;
                }
                if (!entry.contains("data") || !entry["data"].is_object() ||
                    !entry["data"].contains("processors") ||
                    !entry["data"]["processors"].is_array()) {
                    return false;
                }
                for (const auto& processor : entry["data"]["processors"]) {
                    if (!processor.is_object()) {
                        return false;
                    }
                    const std::string type = processor.value("processor_type", std::string());
                    if (type == "minecraft:block_rot") {
                        if (processor.contains("rottable_blocks")) {
                            return false;
                        }
                        FossilStep step;
                        step.kind = FossilStep::Kind::Integrity;
                        step.integrity = static_cast<float>(processor.value("integrity", 1.0));
                        out.push_back(step);
                    }
                    else if (type == "minecraft:protected_blocks") {
                        std::string tag = processor.value("value", std::string());
                        if (!tag.empty() && tag.front() == '#') {
                            tag.erase(0, 1);
                        }
                        const auto found = tags_.find(tag);
                        if (found == tags_.end()) {
                            return false;
                        }
                        FossilStep step;
                        step.kind = FossilStep::Kind::Protected;
                        step.states = found->second;
                        out.push_back(std::move(step));
                    }
                    else if (type == "minecraft:rule") {
                        if (!processor.contains("rules") ||
                            !processor["rules"].is_array()) {
                            return false;
                        }
                        for (const auto& rule : processor["rules"]) {
                            if (!rule.is_object()) {
                                return false;
                            }
                            if (rule.contains("location_predicate") &&
                                rule["location_predicate"].is_object() &&
                                rule["location_predicate"].value("predicate_type",
                                    std::string()) != "minecraft:always_true") {
                                return false;
                            }
                            if (rule.contains("position_predicate")) {
                                return false;
                            }
                            const Json pred = rule.contains("input_predicate")
                                ? rule["input_predicate"] : Json();
                            if (!pred.is_object() ||
                                pred.value("predicate_type", std::string()) !=
                                    "minecraft:block_match") {
                                return false;
                            }
                            StateSpec in;
                            if (!parse_state_spec(pred.value("block", Json()), in)) {
                                return false;
                            }
                            FossilStep step;
                            step.kind = FossilStep::Kind::Rule;
                            step.input = resolve_state(in.block, in.properties);
                            if (step.input < 0) {
                                return false;
                            }
                            StateSpec output;
                            if (!parse_state_spec(rule.value("output_state", Json()), output)) {
                                return false;
                            }
                            step.output = rotated_states(output);
                            if (step.output[0] < 0) {
                                return false;
                            }
                            out.push_back(step);
                        }
                    }
                    else {
                        return false;
                    }
                }
                return true;
            }
            return false;
        }

        // One fossil template: the size and the cells sorted by y, x, z. A state that cannot
        // be resolved in all four turns rejects the template.
        bool parse_fossil_template(const std::string& id, FossilTemplate& out) const {
            out = FossilTemplate{};
            const Json parsed = read_json(template_path(id));
            if (!parsed.valid() || !parsed.contains("size") || !parsed["size"].is_object() ||
                !parsed.contains("blocks") || !parsed["blocks"].is_object()) {
                return false;
            }
            out.size_x = parsed["size"].value("x", 0);
            out.size_y = parsed["size"].value("y", 0);
            out.size_z = parsed["size"].value("z", 0);
            if (out.size_x <= 0 || out.size_y <= 0 || out.size_z <= 0) {
                return false;
            }
            for (const auto& [key, positions] : parsed["blocks"].members()) {
                StateSpec spec;
                if (!parse_template_state(key, spec)) {
                    return false;
                }
                const std::array<std::int32_t, 4> states = rotated_states(spec);
                if (states[0] < 0) {
                    return false;
                }
                if (!positions.is_array()) {
                    continue;
                }
                for (const auto& position : positions) {
                    if (!position.is_array() || position.size() < 3) {
                        continue;
                    }
                    FossilCell cell;
                    cell.x = static_cast<int>(position[0].get<double>());
                    cell.y = static_cast<int>(position[1].get<double>());
                    cell.z = static_cast<int>(position[2].get<double>());
                    cell.state = states[0];
                    cell.states = states;
                    out.cells.push_back(cell);
                }
            }
            std::sort(out.cells.begin(), out.cells.end(),
                [](const FossilCell& a, const FossilCell& b) {
                    if (a.y != b.y) return a.y < b.y;
                    if (a.x != b.x) return a.x < b.x;
                    return a.z < b.z;
                });
            return !out.cells.empty();
        }

        // A fossil: the two equal template lists, the processor lists of base and overlay,
        // and the allowed empty corner count.
        bool parse_fossil_feature(const Json& config, FossilFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:fossil" ||
                !config.contains("fossil_structures") ||
                !config["fossil_structures"].is_array() ||
                !config.contains("overlay_structures") ||
                !config["overlay_structures"].is_array() ||
                config["fossil_structures"].size() == 0 ||
                config["fossil_structures"].size() != config["overlay_structures"].size()) {
                return false;
            }
            feature.max_empty_corners = config.value("max_empty_corners_allowed", 4);
            if (feature.max_empty_corners < 0 || feature.max_empty_corners > 7) {
                return false;
            }
            if (!parse_fossil_processors(config.value("fossil_processors", std::string()),
                    feature.base_steps) ||
                !parse_fossil_processors(config.value("overlay_processors", std::string()),
                    feature.overlay_steps)) {
                return false;
            }
            for (std::size_t i = 0; i < config["fossil_structures"].size(); ++i) {
                const Json& base_id = config["fossil_structures"][i];
                const Json& overlay_id = config["overlay_structures"][i];
                if (!base_id.is_string() || !overlay_id.is_string()) {
                    return false;
                }
                FossilTemplate base;
                FossilTemplate overlay;
                if (!parse_fossil_template(base_id.get<std::string>(), base) ||
                    !parse_fossil_template(overlay_id.get<std::string>(), overlay)) {
                    return false;
                }
                feature.bases.push_back(std::move(base));
                feature.overlays.push_back(std::move(overlay));
            }
            return !feature.bases.empty();
        }

        // An amethyst geode: the layer states, the bud placements, the cannot-replace and
        // invalid block sets, the layer distances, the crack settings and the generation
        // offsets, with the defaults the game reads for every missing key.
        bool parse_geode_feature(const Json& config, GeodeFeature& feature) const {
            if (config.value("type", std::string()) != "minecraft:geode") {
                return false;
            }
            const Json& blocks = config.contains("blocks") ? config["blocks"] : Json();
            if (!blocks.is_object()) {
                return false;
            }
            const auto provider = [&](const char* key, std::int32_t& out) -> bool {
                StateSpec spec;
                if (!parse_state_spec(blocks.value(key, Json()), spec)) {
                    return false;
                }
                out = resolve_state(spec.block, spec.properties);
                return out >= 0;
            };
            if (!provider("filling_provider", feature.filling) ||
                !provider("inner_layer_provider", feature.inner) ||
                !provider("alternate_inner_layer_provider", feature.alternate_inner) ||
                !provider("middle_layer_provider", feature.middle) ||
                !provider("outer_layer_provider", feature.outer)) {
                return false;
            }
            if (!blocks.contains("inner_placements") || !blocks["inner_placements"].is_array()) {
                return false;
            }
            static constexpr const char* kFacings[6] = {
                "down", "up", "north", "south", "west", "east" };
            for (const auto& entry : blocks["inner_placements"]) {
                StateSpec spec;
                if (!parse_state_spec(entry, spec)) {
                    return false;
                }
                GeodeBud bud;
                for (int face = 0; face < 6; ++face) {
                    for (int waterlogged = 0; waterlogged < 2; ++waterlogged) {
                        const std::int32_t state = resolve_state(spec.block,
                            { { "facing", kFacings[face] },
                                { "waterlogged", waterlogged != 0 ? "true" : "false" } });
                        if (state < 0) {
                            return false;
                        }
                        bud.states[face][waterlogged] = state;
                    }
                }
                feature.buds.push_back(bud);
            }
            if (feature.buds.empty() ||
                !parse_replaceable(blocks.value("cannot_replace", Json()),
                    feature.cannot_replace, false) ||
                !parse_replaceable(blocks.value("invalid_blocks", Json()),
                    feature.invalid_blocks, false)) {
                return false;
            }
            const Json& layers = config.contains("layers") ? config["layers"] : Json();
            if (layers.is_object()) {
                feature.filling_layer = layers.value("filling", 1.7);
                feature.inner_layer = layers.value("inner_layer", 2.2);
                feature.middle_layer = layers.value("middle_layer", 3.2);
                feature.outer_layer = layers.value("outer_layer", 4.2);
            }
            if (feature.filling_layer < 0.01 || feature.filling_layer > 50.0 ||
                feature.inner_layer < 0.01 || feature.inner_layer > 50.0 ||
                feature.middle_layer < 0.01 || feature.middle_layer > 50.0 ||
                feature.outer_layer < 0.01 || feature.outer_layer > 50.0) {
                return false;
            }
            const Json& crack = config.contains("crack") ? config["crack"] : Json();
            if (crack.is_object()) {
                feature.generate_crack_chance = crack.value("generate_crack_chance", 1.0);
                feature.base_crack_size = crack.value("base_crack_size", 2.0);
                feature.crack_point_offset = crack.value("crack_point_offset", 2);
            }
            if (feature.generate_crack_chance < 0.0 || feature.generate_crack_chance > 1.0 ||
                feature.base_crack_size < 0.0 || feature.base_crack_size > 5.0 ||
                feature.crack_point_offset < 0 || feature.crack_point_offset > 10) {
                return false;
            }
            feature.potential_placements_chance =
                config.value("use_potential_placements_chance", 0.35);
            feature.alternate_layer0_chance =
                config.value("use_alternate_layer0_chance", 0.0);
            feature.placements_require_alternate =
                config.value("placements_require_layer0_alternate", true);
            feature.noise_multiplier = config.value("noise_multiplier", 0.05);
            feature.min_gen_offset = config.value("min_gen_offset", -16);
            feature.max_gen_offset = config.value("max_gen_offset", 16);
            if (!config.contains("invalid_blocks_threshold")) {
                return false;
            }
            feature.invalid_blocks_threshold = config.value("invalid_blocks_threshold", 0);
            if (feature.potential_placements_chance < 0.0 ||
                feature.potential_placements_chance > 1.0 ||
                feature.alternate_layer0_chance < 0.0 ||
                feature.alternate_layer0_chance > 1.0 ||
                feature.noise_multiplier < 0.0 || feature.noise_multiplier > 1.0 ||
                feature.crack_point_offset < 0) {
                return false;
            }
            const auto range = [&](const char* key, Modifier::IntProvider& out,
                int low, int high) -> bool {
                if (!config.contains(key)) {
                    out = Modifier::IntProvider{};
                    out.kind = Modifier::IntProvider::Kind::Uniform;
                    out.min = low;
                    out.max = high;
                    return true;
                }
                return parse_int_provider(config[key], out) && out.min >= 1 && out.max <= 20;
            };
            return range("outer_wall_distance", feature.outer_wall_distance, 4, 5) &&
                range("distribution_points", feature.distribution_points, 3, 4) &&
                range("point_offset", feature.point_offset, 1, 2);
        }

        bool parse_freeze_feature(FreezeFeature& feature) const {
            const auto block = [&](const char* name) -> std::int32_t {
                const auto state = block_(name);
                return state ? *state : -1;
            };
            feature.ice_state = block("minecraft:ice");
            feature.snow_state = block("minecraft:snow");
            feature.snow_full_state = resolve_state("minecraft:snow", { { "layers", "8" } });
            for (int layers = 1; layers <= 8; ++layers) {
                const std::int32_t state = resolve_state("minecraft:snow",
                    { { "layers", std::to_string(layers) } });
                if (state >= 0) {
                    feature.snow_states.insert(state);
                }
            }
            for (const char* name : { "minecraft:grass_block", "minecraft:mycelium",
                     "minecraft:podzol" }) {
                const std::int32_t base = block(name);
                const std::int32_t snowy = resolve_state(name, { { "snowy", "true" } });
                if (base >= 0 && snowy >= 0) {
                    feature.snowy_states[base] = snowy;
                }
            }
            return feature.ice_state >= 0 && feature.snow_state >= 0 &&
                feature.snow_full_state >= 0 && !feature.snow_states.empty();
        }

        void build_features() {
            std::unordered_map<std::string, int> index_of;
            std::unordered_map<std::string, int> disk_index_of;
            std::unordered_map<std::string, int> kelp_index_of;
            std::unordered_map<std::string, int> seagrass_index_of;
            std::unordered_map<std::string, int> multiface_index_of;
            std::unordered_map<std::string, int> spring_index_of;
            std::unordered_map<std::string, int> blob_index_of;
            std::unordered_map<std::string, int> spread_index_of;
            std::unordered_map<std::string, int> room_index_of;
            std::unordered_map<std::string, int> magma_index_of;
            std::unordered_map<std::string, int> vine_index_of;
            std::unordered_map<std::string, int> lake_index_of;
            std::unordered_map<std::string, int> forest_index_of;
            std::unordered_map<std::string, int> ice_index_of;
            std::unordered_map<std::string, int> selector_index_of;
            std::unordered_map<std::string, int> cluster_index_of;
            std::unordered_map<std::string, int> large_index_of;
            std::unordered_map<std::string, int> spike_index_of;
            std::unordered_map<std::string, int> iceberg_index_of;
            std::unordered_map<std::string, int> crevasse_index_of;
            std::unordered_map<std::string, int> freeze_index_of;
            std::unordered_map<std::string, int> delta_index_of;
            std::unordered_map<std::string, int> fungus_index_of;
            std::unordered_map<std::string, int> geode_index_of;
            std::unordered_map<std::string, int> mushroom_selector_index_of;
            std::unordered_map<std::string, int> overlay_index_of;
            std::unordered_map<std::string, int> sequence_index_of;
            std::unordered_map<std::string, int> fossil_index_of;
            for (const auto& [id, data] : placed_) {
                const std::string configured = data.value("feature", std::string());
                const auto found = configured_.find(configured);
                if (found == configured_.end()) {
                    continue;
                }
                const Json& config = found->second;
                if (config.value("type", std::string()) == "minecraft:disk") {
                    DiskFeature disk;
                    disk.name = id;
                    disk.half_height = config.value("half_height", 0);
                    const Json& radius = config.value("radius", Json());
                    if (!radius.is_object()) {
                        continue;
                    }
                    disk.radius_min = radius.value("min_inclusive", 0);
                    disk.radius_max = radius.value("max_inclusive", 0);
                    if (disk.radius_max < disk.radius_min || disk.radius_max > 8 ||
                        disk.half_height < 0 || disk.half_height > 4) {
                        continue;
                    }
                    disk.target = parse_block_predicate(config.value("target", Json()));
                    if (!parse_state_provider(config.value("state_provider", Json()), disk) ||
                        !parse_modifiers(data["placement"], disk.modifiers)) {
                        continue;
                    }
                    disk.biomes.assign(biome_names_.size(), 0);
                    disk_index_of[id] = static_cast<int>(disks_.size());
                    disks_.push_back(std::move(disk));
                    continue;
                }
                const std::string configured_type = config.value("type", std::string());
                if (configured_type == "minecraft:block_column") {
                    KelpFeature kelp;
                    kelp.name = id;
                    if (!parse_kelp_feature(config, kelp) ||
                        !parse_modifiers(data["placement"], kelp.modifiers)) {
                        continue;
                    }
                    kelp.biomes.assign(biome_names_.size(), 0);
                    kelp_index_of[id] = static_cast<int>(kelps_.size());
                    kelps_.push_back(std::move(kelp));
                    continue;
                }
                if (configured_type == "minecraft:weighted_random_selector") {
                    SeagrassFeature seagrass;
                    seagrass.name = id;
                    if (!parse_seagrass_feature(config, seagrass) ||
                        !parse_modifiers(data["placement"], seagrass.modifiers)) {
                        continue;
                    }
                    seagrass.biomes.assign(biome_names_.size(), 0);
                    seagrass_index_of[id] = static_cast<int>(seagrasses_.size());
                    seagrasses_.push_back(std::move(seagrass));
                    continue;
                }
                if (configured_type == "minecraft:multiface_growth") {
                    MultifaceFeature growth;
                    growth.name = id;
                    if (!parse_multiface_feature(config, growth) ||
                        !parse_modifiers(data["placement"], growth.modifiers)) {
                        continue;
                    }
                    growth.biomes.assign(biome_names_.size(), 0);
                    multiface_index_of[id] = static_cast<int>(multifaces_.size());
                    multifaces_.push_back(std::move(growth));
                    continue;
                }
                if (configured_type == "minecraft:spring_feature") {
                    SpringFeature spring_feature;
                    spring_feature.name = id;
                    if (!parse_spring_feature(config, spring_feature) ||
                        !parse_modifiers(data["placement"], spring_feature.modifiers)) {
                        continue;
                    }
                    spring_feature.biomes.assign(biome_names_.size(), 0);
                    spring_index_of[id] = static_cast<int>(springs_.size());
                    springs_.push_back(std::move(spring_feature));
                    continue;
                }
                if (configured_type == "minecraft:netherrack_replace_blobs") {
                    BlobFeature blob;
                    blob.name = id;
                    if (!parse_blob_feature(config, blob) ||
                        !parse_modifiers(data["placement"], blob.modifiers)) {
                        continue;
                    }
                    blob.biomes.assign(biome_names_.size(), 0);
                    blob_index_of[id] = static_cast<int>(blobs_.size());
                    blobs_.push_back(std::move(blob));
                    continue;
                }
                if (configured_type == "minecraft:random_neighbor_spread") {
                    NeighborSpreadFeature spread;
                    spread.name = id;
                    if (!parse_spread_feature(config, spread) ||
                        !parse_modifiers(data["placement"], spread.modifiers)) {
                        continue;
                    }
                    spread.biomes.assign(biome_names_.size(), 0);
                    spread_index_of[id] = static_cast<int>(spreads_.size());
                    spreads_.push_back(std::move(spread));
                    continue;
                }
                if (configured_type == "minecraft:monster_room") {
                    RoomFeature room_feature;
                    room_feature.name = id;
                    if (!parse_room_feature(config, room_feature) ||
                        !parse_modifiers(data["placement"], room_feature.modifiers)) {
                        continue;
                    }
                    room_feature.biomes.assign(biome_names_.size(), 0);
                    room_index_of[id] = static_cast<int>(rooms_.size());
                    rooms_.push_back(std::move(room_feature));
                    continue;
                }
                if (configured_type == "minecraft:underwater_magma") {
                    MagmaFeature magma_feature;
                    magma_feature.name = id;
                    if (!parse_magma_feature(config, magma_feature) ||
                        !parse_modifiers(data["placement"], magma_feature.modifiers)) {
                        continue;
                    }
                    magma_feature.biomes.assign(biome_names_.size(), 0);
                    magma_index_of[id] = static_cast<int>(magmas_.size());
                    magmas_.push_back(std::move(magma_feature));
                    continue;
                }
                if (configured_type == "minecraft:vines") {
                    VineFeature vine_feature;
                    vine_feature.name = id;
                    if (!parse_vine_feature(config, vine_feature) ||
                        !parse_modifiers(data["placement"], vine_feature.modifiers)) {
                        continue;
                    }
                    vine_feature.biomes.assign(biome_names_.size(), 0);
                    vine_index_of[id] = static_cast<int>(vines_.size());
                    vines_.push_back(std::move(vine_feature));
                    continue;
                }
                if (configured_type == "minecraft:lake") {
                    LakeFeature lake_feature;
                    lake_feature.name = id;
                    if (!parse_lake_feature(config, lake_feature) ||
                        !parse_modifiers(data["placement"], lake_feature.modifiers)) {
                        continue;
                    }
                    lake_feature.biomes.assign(biome_names_.size(), 0);
                    lake_index_of[id] = static_cast<int>(lakes_.size());
                    lakes_.push_back(std::move(lake_feature));
                    continue;
                }
                if (configured_type == "minecraft:block_blob") {
                    ForestFeature forest_feature;
                    forest_feature.name = id;
                    if (!parse_forest_feature(config, forest_feature) ||
                        !parse_modifiers(data["placement"], forest_feature.modifiers)) {
                        continue;
                    }
                    forest_feature.biomes.assign(biome_names_.size(), 0);
                    forest_index_of[id] = static_cast<int>(forests_.size());
                    forests_.push_back(std::move(forest_feature));
                    continue;
                }
                if (configured_type == "minecraft:blue_ice") {
                    IceFeature ice_feature;
                    ice_feature.name = id;
                    if (!parse_ice_feature(config, ice_feature) ||
                        !parse_modifiers(data["placement"], ice_feature.modifiers)) {
                        continue;
                    }
                    ice_feature.biomes.assign(biome_names_.size(), 0);
                    ice_index_of[id] = static_cast<int>(ices_.size());
                    ices_.push_back(std::move(ice_feature));
                    continue;
                }
                if (configured_type == "minecraft:simple_random_selector") {
                    SelectorFeature selector_feature;
                    selector_feature.name = id;
                    if (!parse_selector_feature(config, selector_feature) ||
                        !parse_modifiers(data["placement"], selector_feature.modifiers)) {
                        continue;
                    }
                    selector_feature.biomes.assign(biome_names_.size(), 0);
                    selector_index_of[id] = static_cast<int>(selectors_.size());
                    selectors_.push_back(std::move(selector_feature));
                    continue;
                }
                if (configured_type == "minecraft:speleothem_cluster") {
                    SpeleothemClusterFeature cluster_feature;
                    cluster_feature.name = id;
                    if (!parse_cluster_feature(config, cluster_feature) ||
                        !parse_modifiers(data["placement"], cluster_feature.modifiers)) {
                        continue;
                    }
                    cluster_feature.biomes.assign(biome_names_.size(), 0);
                    cluster_index_of[id] = static_cast<int>(clusters_.size());
                    clusters_.push_back(std::move(cluster_feature));
                    continue;
                }
                if (configured_type == "minecraft:large_speleothem") {
                    LargeSpeleothemFeature large_feature;
                    large_feature.name = id;
                    if (!parse_large_feature(config, large_feature) ||
                        !parse_modifiers(data["placement"], large_feature.modifiers)) {
                        continue;
                    }
                    large_feature.biomes.assign(biome_names_.size(), 0);
                    large_index_of[id] = static_cast<int>(larges_.size());
                    larges_.push_back(std::move(large_feature));
                    continue;
                }
                if (configured_type == "minecraft:spike") {
                    SpikeFeature spike_feature;
                    spike_feature.name = id;
                    if (!parse_spike_feature(config, spike_feature) ||
                        !parse_modifiers(data["placement"], spike_feature.modifiers)) {
                        continue;
                    }
                    spike_feature.biomes.assign(biome_names_.size(), 0);
                    spike_index_of[id] = static_cast<int>(spikes_.size());
                    spikes_.push_back(std::move(spike_feature));
                    continue;
                }
                if (configured_type == "minecraft:iceberg") {
                    IcebergFeature iceberg_feature;
                    iceberg_feature.name = id;
                    if (!parse_iceberg_feature(config, iceberg_feature) ||
                        !parse_modifiers(data["placement"], iceberg_feature.modifiers)) {
                        continue;
                    }
                    iceberg_feature.biomes.assign(biome_names_.size(), 0);
                    iceberg_index_of[id] = static_cast<int>(icebergs_.size());
                    icebergs_.push_back(std::move(iceberg_feature));
                    continue;
                }
                if (configured_type == "minecraft:crevasse") {
                    CrevasseFeature crevasse_feature;
                    crevasse_feature.name = id;
                    if (!parse_crevasse_feature(config, crevasse_feature) ||
                        !parse_modifiers(data["placement"], crevasse_feature.modifiers)) {
                        continue;
                    }
                    crevasse_feature.biomes.assign(biome_names_.size(), 0);
                    crevasse_index_of[id] = static_cast<int>(crevasses_.size());
                    crevasses_.push_back(std::move(crevasse_feature));
                    continue;
                }
                if (configured_type == "minecraft:delta_feature") {
                    DeltaFeature delta_feature;
                    delta_feature.name = id;
                    if (!parse_delta_feature(config, delta_feature) ||
                        !parse_modifiers(data["placement"], delta_feature.modifiers)) {
                        continue;
                    }
                    delta_feature.biomes.assign(biome_names_.size(), 0);
                    delta_index_of[id] = static_cast<int>(deltas_.size());
                    deltas_.push_back(std::move(delta_feature));
                    continue;
                }
                if (configured_type == "minecraft:huge_fungus") {
                    HugeFungusFeature fungus_feature;
                    fungus_feature.name = id;
                    if (!parse_huge_fungus_feature(config, fungus_feature) ||
                        !parse_modifiers(data["placement"], fungus_feature.modifiers)) {
                        continue;
                    }
                    fungus_feature.biomes.assign(biome_names_.size(), 0);
                    fungus_index_of[id] = static_cast<int>(funguses_.size());
                    funguses_.push_back(std::move(fungus_feature));
                    continue;
                }
                if (configured_type == "minecraft:geode") {
                    GeodeFeature geode_feature;
                    geode_feature.name = id;
                    if (!parse_geode_feature(config, geode_feature) ||
                        !parse_modifiers(data["placement"], geode_feature.modifiers)) {
                        continue;
                    }
                    geode_feature.biomes.assign(biome_names_.size(), 0);
                    geode_index_of[id] = static_cast<int>(geodes_.size());
                    geodes_.push_back(std::move(geode_feature));
                    continue;
                }
                if (configured_type == "minecraft:random_boolean_selector") {
                    MushroomSelectorFeature selector_feature;
                    selector_feature.name = id;
                    if (!parse_mushroom_selector(config, selector_feature) ||
                        !parse_modifiers(data["placement"], selector_feature.modifiers)) {
                        continue;
                    }
                    selector_feature.biomes.assign(biome_names_.size(), 0);
                    mushroom_selector_index_of[id] =
                        static_cast<int>(mushroom_selectors_.size());
                    mushroom_selectors_.push_back(std::move(selector_feature));
                    continue;
                }
                if (configured_type == "minecraft:overlay") {
                    OverlayFeature overlay_feature;
                    overlay_feature.name = id;
                    if (!parse_overlay_feature(config, overlay_feature) ||
                        !parse_modifiers(data["placement"], overlay_feature.modifiers)) {
                        continue;
                    }
                    overlay_feature.biomes.assign(biome_names_.size(), 0);
                    overlay_index_of[id] = static_cast<int>(overlays_.size());
                    overlays_.push_back(std::move(overlay_feature));
                    continue;
                }
                if (configured_type == "minecraft:freeze_top_layer") {
                    FreezeFeature freeze_feature;
                    freeze_feature.name = id;
                    if (!parse_freeze_feature(freeze_feature) ||
                        !parse_modifiers(data["placement"], freeze_feature.modifiers)) {
                        continue;
                    }
                    freeze_feature.biomes.assign(biome_names_.size(), 0);
                    freeze_index_of[id] = static_cast<int>(freezes_.size());
                    freezes_.push_back(std::move(freeze_feature));
                    continue;
                }
                if (configured_type == "minecraft:fossil") {
                    FossilFeature fossil_feature;
                    fossil_feature.name = id;
                    if (!parse_fossil_feature(config, fossil_feature) ||
                        !parse_modifiers(data["placement"], fossil_feature.modifiers)) {
                        continue;
                    }
                    fossil_feature.biomes.assign(biome_names_.size(), 0);
                    fossil_index_of[id] = static_cast<int>(fossils_.size());
                    fossils_.push_back(std::move(fossil_feature));
                    continue;
                }
                if (configured_type == "minecraft:sequence") {
                    SequenceFeature sequence_feature;
                    sequence_feature.name = id;
                    if (!parse_sequence_feature(config, sequence_feature) ||
                        !parse_modifiers(data["placement"], sequence_feature.modifiers)) {
                        continue;
                    }
                    sequence_feature.biomes.assign(biome_names_.size(), 0);
                    sequence_index_of[id] = static_cast<int>(sequences_.size());
                    sequences_.push_back(std::move(sequence_feature));
                    continue;
                }
                if (configured_type != "minecraft:ore" &&
                    configured_type != "minecraft:scattered_ore") {
                    continue;
                }
                OreFeature feature;
                if (!parse_ore_feature(config, id, feature) ||
                    !parse_modifiers(data["placement"], feature.modifiers)) {
                    continue;
                }
                feature.biomes.assign(biome_names_.size(), 0);
                index_of[id] = static_cast<int>(features_.size());
                features_.push_back(std::move(feature));
            }

            std::unordered_map<std::string, int> patch_index_of;
            for (const auto& [id, data] : placed_) {
                const std::string configured = data.value("feature", std::string());
                const auto found = configured_.find(configured);
                if (found == configured_.end()) {
                    continue;
                }
                const Json& config = found->second;
                const std::string type = config.value("type", std::string());
                PatchFeature patch;
                patch.name = id;
                if (type == "minecraft:vegetation_patch" ||
                    type == "minecraft:waterlogged_vegetation_patch") {
                    PatchBody body;
                    if (!parse_patch_body(config, body)) {
                        continue;
                    }
                    patch.bodies.push_back(std::move(body));
                }
                else if (type == "minecraft:random_boolean_selector") {
                    const auto branch = [&](const Json& entry, PatchBody& out) -> bool {
                        std::string target;
                        if (entry.is_string()) {
                            target = entry.get<std::string>();
                        }
                        else if (entry.is_object()) {
                            const Json& feature = entry.contains("feature")
                                ? entry["feature"] : entry;
                            if (feature.is_string()) {
                                target = feature.get<std::string>();
                            }
                            else if (feature.is_object() && feature.contains("feature") &&
                                feature["feature"].is_string()) {
                                target = feature["feature"].get<std::string>();
                            }
                        }
                        if (target.empty()) {
                            return false;
                        }
                        const auto branch_config = configured_.find(target);
                        return branch_config != configured_.end() &&
                            parse_patch_body(branch_config->second, out);
                    };
                    PatchBody when_true;
                    PatchBody when_false;
                    if (!branch(config.value("feature_true", Json()), when_true) ||
                        !branch(config.value("feature_false", Json()), when_false)) {
                        continue;
                    }
                    patch.random_boolean = true;
                    patch.bodies.push_back(std::move(when_true));
                    patch.bodies.push_back(std::move(when_false));
                }
                else {
                    continue;
                }
                if (!parse_modifiers(data["placement"], patch.modifiers)) {
                    continue;
                }
                patch.biomes.assign(biome_names_.size(), 0);
                patch_index_of[id] = static_cast<int>(patches_.size());
                patches_.push_back(std::move(patch));
            }

            // Which biome grows which ore, so the biome modifier answers the way the game's
            // biome generation settings do.
            for (const auto& [biome_id, data] : biomes_) {
                const int biome = this->biome_id(biome_id);
                if (biome < 0 || !data["features"].is_array()) {
                    continue;
                }
                for (const auto& step : data["features"]) {
                    if (!step.is_array()) {
                        continue;
                    }
                    for (const auto& entry : step) {
                        if (!entry.is_string()) {
                            continue;
                        }
                        const auto found = index_of.find(entry.get<std::string>());
                        if (found != index_of.end()) {
                            OreFeature& feature = features_[static_cast<std::size_t>(
                                found->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto disk = disk_index_of.find(entry.get<std::string>());
                        if (disk != disk_index_of.end()) {
                            DiskFeature& feature = disks_[static_cast<std::size_t>(
                                disk->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto patch = patch_index_of.find(entry.get<std::string>());
                        if (patch != patch_index_of.end()) {
                            PatchFeature& feature = patches_[static_cast<std::size_t>(
                                patch->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto kelp = kelp_index_of.find(entry.get<std::string>());
                        if (kelp != kelp_index_of.end()) {
                            KelpFeature& feature = kelps_[static_cast<std::size_t>(
                                kelp->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto seagrass = seagrass_index_of.find(entry.get<std::string>());
                        if (seagrass != seagrass_index_of.end()) {
                            SeagrassFeature& feature = seagrasses_[static_cast<std::size_t>(
                                seagrass->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto multiface = multiface_index_of.find(entry.get<std::string>());
                        if (multiface != multiface_index_of.end()) {
                            MultifaceFeature& feature = multifaces_[static_cast<std::size_t>(
                                multiface->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto spring = spring_index_of.find(entry.get<std::string>());
                        if (spring != spring_index_of.end()) {
                            SpringFeature& feature = springs_[static_cast<std::size_t>(
                                spring->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto blob = blob_index_of.find(entry.get<std::string>());
                        if (blob != blob_index_of.end()) {
                            BlobFeature& feature = blobs_[static_cast<std::size_t>(
                                blob->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto spread = spread_index_of.find(entry.get<std::string>());
                        if (spread != spread_index_of.end()) {
                            NeighborSpreadFeature& feature = spreads_[static_cast<std::size_t>(
                                spread->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto room = room_index_of.find(entry.get<std::string>());
                        if (room != room_index_of.end()) {
                            RoomFeature& feature = rooms_[static_cast<std::size_t>(
                                room->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto magma = magma_index_of.find(entry.get<std::string>());
                        if (magma != magma_index_of.end()) {
                            MagmaFeature& feature = magmas_[static_cast<std::size_t>(
                                magma->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto vines = vine_index_of.find(entry.get<std::string>());
                        if (vines != vine_index_of.end()) {
                            VineFeature& feature = vines_[static_cast<std::size_t>(
                                vines->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto lake = lake_index_of.find(entry.get<std::string>());
                        if (lake != lake_index_of.end()) {
                            LakeFeature& feature = lakes_[static_cast<std::size_t>(
                                lake->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto forest = forest_index_of.find(entry.get<std::string>());
                        if (forest != forest_index_of.end()) {
                            ForestFeature& feature = forests_[static_cast<std::size_t>(
                                forest->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto ice = ice_index_of.find(entry.get<std::string>());
                        if (ice != ice_index_of.end()) {
                            IceFeature& feature = ices_[static_cast<std::size_t>(
                                ice->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto selector = selector_index_of.find(entry.get<std::string>());
                        if (selector != selector_index_of.end()) {
                            SelectorFeature& feature = selectors_[static_cast<std::size_t>(
                                selector->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto cluster = cluster_index_of.find(entry.get<std::string>());
                        if (cluster != cluster_index_of.end()) {
                            SpeleothemClusterFeature& feature =
                                clusters_[static_cast<std::size_t>(cluster->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto large = large_index_of.find(entry.get<std::string>());
                        if (large != large_index_of.end()) {
                            LargeSpeleothemFeature& feature =
                                larges_[static_cast<std::size_t>(large->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto spike = spike_index_of.find(entry.get<std::string>());
                        if (spike != spike_index_of.end()) {
                            SpikeFeature& feature = spikes_[static_cast<std::size_t>(spike->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto iceberg = iceberg_index_of.find(entry.get<std::string>());
                        if (iceberg != iceberg_index_of.end()) {
                            IcebergFeature& feature =
                                icebergs_[static_cast<std::size_t>(iceberg->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto crevasse = crevasse_index_of.find(entry.get<std::string>());
                        if (crevasse != crevasse_index_of.end()) {
                            CrevasseFeature& feature =
                                crevasses_[static_cast<std::size_t>(crevasse->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto freeze = freeze_index_of.find(entry.get<std::string>());
                        if (freeze != freeze_index_of.end()) {
                            FreezeFeature& feature =
                                freezes_[static_cast<std::size_t>(freeze->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto delta_index = delta_index_of.find(entry.get<std::string>());
                        if (delta_index != delta_index_of.end()) {
                            DeltaFeature& feature =
                                deltas_[static_cast<std::size_t>(delta_index->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto fungus_index = fungus_index_of.find(entry.get<std::string>());
                        if (fungus_index != fungus_index_of.end()) {
                            HugeFungusFeature& feature =
                                funguses_[static_cast<std::size_t>(fungus_index->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto geode_index = geode_index_of.find(entry.get<std::string>());
                        if (geode_index != geode_index_of.end()) {
                            GeodeFeature& feature =
                                geodes_[static_cast<std::size_t>(geode_index->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto mushroom_index =
                            mushroom_selector_index_of.find(entry.get<std::string>());
                        if (mushroom_index != mushroom_selector_index_of.end()) {
                            MushroomSelectorFeature& feature =
                                mushroom_selectors_[static_cast<std::size_t>(
                                    mushroom_index->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto overlay_index = overlay_index_of.find(entry.get<std::string>());
                        if (overlay_index != overlay_index_of.end()) {
                            OverlayFeature& feature =
                                overlays_[static_cast<std::size_t>(overlay_index->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto sequence_index =
                            sequence_index_of.find(entry.get<std::string>());
                        if (sequence_index != sequence_index_of.end()) {
                            SequenceFeature& feature =
                                sequences_[static_cast<std::size_t>(sequence_index->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                        const auto fossil_index = fossil_index_of.find(entry.get<std::string>());
                        if (fossil_index != fossil_index_of.end()) {
                            FossilFeature& feature =
                                fossils_[static_cast<std::size_t>(fossil_index->second)];
                            if (static_cast<std::size_t>(biome) < feature.biomes.size()) {
                                feature.biomes[static_cast<std::size_t>(biome)] = 1;
                            }
                        }
                    }
                }
            }
        }

        // The order the game sorts the placed features of every biome into. A feature's place
        // in its step is part of its seed, so the order has to be the game's: one node per biome
        // list entry at its step, an edge from each feature to the next one of the same biome,
        // then a depth first walk that emits a node after everything it leads to, reversed at
        // the end. The walk visits nodes by (step, first appearance of the feature), which is
        // also the order the ties are broken in.
        struct Node {
            int step = 0;
            int feature = 0;
            std::string name;
            int ore = -1;
            int disk = -1;
            int patch = -1;
            int kelp = -1;
            int seagrass = -1;
            int multiface = -1;
            int spring = -1;
            int blob = -1;
            int spread = -1;
            int room = -1;
            int magma = -1;
            int vines = -1;
            int lake = -1;
            int forest = -1;
            int ice = -1;
            int selector = -1;
            int cluster = -1;
            int large = -1;
            int spike = -1;
            int iceberg = -1;
            int crevasse = -1;
            int freeze = -1;
            int delta = -1;
            int fungus = -1;
            int geode = -1;
            int mushroom_selector = -1;
            int overlay = -1;
            int sequence = -1;
            int fossil = -1;
        };

        void build_order() {
            std::vector<std::string> sources = overworld_biome_order();
            if (sources.empty()) {
                sources = biome_order();
            }
            overworld_mask_.assign(biome_names_.size(), 0);
            for (const std::string& name : sources) {
                const auto found = biome_ids_.find(name);
                if (found != biome_ids_.end()) {
                    overworld_mask_[static_cast<std::size_t>(found->second)] = 1;
                }
            }
            std::unordered_map<std::string, int> feature_index;
            std::unordered_map<std::string, int> node_index;
            std::vector<Node> nodes;
            std::vector<std::vector<int>> edges;
            std::vector<std::vector<int>> per_biome;

            for (const auto& biome : sources) {
                const auto found = biomes_.find(biome);
                if (found == biomes_.end() || !found->second.contains("features") ||
                    !(found->second)["features"].is_array()) {
                    continue;
                }
                int step = 0;
                std::vector<int> list;
                for (const auto& bucket : (found->second)["features"]) {
                    if (bucket.is_array()) {
                        for (const auto& entry : bucket) {
                            if (!entry.is_string()) {
                                continue;
                            }
                            const std::string name = entry.get<std::string>();
                            auto feature = feature_index.find(name);
                            if (feature == feature_index.end()) {
                                feature = feature_index.emplace(name,
                                    static_cast<int>(feature_index.size())).first;
                            }
                            const std::string key = name + "#" + std::to_string(step);
                            auto seen = node_index.find(key);
                            if (seen == node_index.end()) {
                                Node node;
                                node.step = step;
                                node.feature = feature->second;
                                node.name = name;
                                node.ore = find_ore(name);
                                node.disk = find_disk(name);
                                node.patch = find_patch(name);
                                node.kelp = find_kelp(name);
                                node.seagrass = find_seagrass(name);
                                node.multiface = find_multiface(name);
                                node.spring = find_spring(name);
                                node.blob = find_blob(name);
                                node.spread = find_spread(name);
                                node.room = find_room(name);
                                node.magma = find_magma(name);
                                node.vines = find_vines(name);
                                node.lake = find_lake(name);
                                node.forest = find_forest(name);
                                node.ice = find_ice(name);
                                node.selector = find_selector(name);
                                node.cluster = find_cluster(name);
                                node.large = find_large(name);
                                node.spike = find_spike(name);
                                node.iceberg = find_iceberg(name);
                                node.crevasse = find_crevasse(name);
                                node.freeze = find_freeze(name);
                                node.delta = find_delta(name);
                            node.fungus = find_fungus(name);
                            node.geode = find_geode(name);
                            node.mushroom_selector = find_mushroom_selector(name);
                            node.overlay = find_overlay(name);
                            node.sequence = find_sequence(name);
                            node.fossil = find_fossil(name);
                                seen = node_index.emplace(key,
                                    static_cast<int>(nodes.size())).first;
                                nodes.push_back(std::move(node));
                            }
                            list.push_back(seen->second);
                        }
                    }
                    ++step;
                }
                if (!list.empty()) {
                    per_biome.push_back(std::move(list));
                }
            }

            edges.assign(nodes.size(), {});
            for (const auto& list : per_biome) {
                for (std::size_t i = 0; i + 1 < list.size(); ++i) {
                    std::vector<int>& out = edges[static_cast<std::size_t>(list[i])];
                    if (std::find(out.begin(), out.end(), list[i + 1]) == out.end()) {
                        out.push_back(list[i + 1]);
                    }
                }
            }

            const auto before = [&nodes](int a, int b) {
                const Node& left = nodes[static_cast<std::size_t>(a)];
                const Node& right = nodes[static_cast<std::size_t>(b)];
                if (left.step != right.step) {
                    return left.step < right.step;
                }
                return left.feature < right.feature;
            };
            std::vector<int> order(nodes.size());
            for (std::size_t i = 0; i < order.size(); ++i) {
                order[i] = static_cast<int>(i);
            }
            std::sort(order.begin(), order.end(), before);
            for (auto& out : edges) {
                std::sort(out.begin(), out.end(), before);
            }

            std::vector<char> visited(nodes.size(), 0);
            std::vector<char> visiting(nodes.size(), 0);
            std::vector<int> post;
            post.reserve(nodes.size());
            for (int start : order) {
                std::vector<std::pair<int, std::size_t>> stack;
                stack.emplace_back(start, 0);
                while (!stack.empty()) {
                    int node = stack.back().first;
                    std::size_t edge = stack.back().second;
                    if (edge == 0) {
                        if (visited[static_cast<std::size_t>(node)] != 0) {
                            stack.pop_back();
                            continue;
                        }
                        if (visiting[static_cast<std::size_t>(node)] != 0) {
                            LOG_WARN(Chunk, "worldgen: the feature order of the data holds a "
                                "cycle at {}", nodes[static_cast<std::size_t>(node)].name);
                            stack.pop_back();
                            continue;
                        }
                        visiting[static_cast<std::size_t>(node)] = 1;
                    }
                    const std::vector<int>& out = edges[static_cast<std::size_t>(node)];
                    if (edge < out.size()) {
                        stack.back().second = edge + 1;
                        const int next = out[edge];
                        if (visited[static_cast<std::size_t>(next)] == 0) {
                            stack.emplace_back(next, 0);
                        }
                        continue;
                    }
                    visiting[static_cast<std::size_t>(node)] = 0;
                    visited[static_cast<std::size_t>(node)] = 1;
                    post.push_back(node);
                    stack.pop_back();
                }
            }
            std::reverse(post.begin(), post.end());

            int max_step = 0;
            for (const auto& node : nodes) {
                max_step = std::max(max_step, node.step);
            }
            steps_.assign(static_cast<std::size_t>(max_step) + 1, {});
            for (int node : post) {
                const Node& entry = nodes[static_cast<std::size_t>(node)];
                steps_[static_cast<std::size_t>(entry.step)].push_back({ entry.name,
                    entry.ore, entry.disk, entry.patch, entry.kelp, entry.seagrass,
                    entry.multiface, entry.spring, entry.blob, entry.spread, entry.room,
                    entry.magma, entry.vines, entry.lake, entry.forest, entry.ice,
                    entry.selector, entry.cluster, entry.large, entry.spike, entry.iceberg,
                    entry.crevasse, entry.freeze, entry.delta, entry.fungus,
                    entry.geode, entry.mushroom_selector, entry.overlay, entry.sequence,
                    entry.fossil, node_active_in_overworld(entry) });
            }

            // The features only the other dimensions place still need a slot in the
            // pass. They are scheduled after the overworld order, so the position each
            // overworld feature already holds — and with it the stream it draws from —
            // stays exactly where it was.
            std::unordered_set<std::string> overworld_set(sources.begin(), sources.end());
            std::vector<std::string> others;
            std::unordered_set<std::string> scheduled_keys;
            for (const auto& [key, index] : node_index) {
                (void)index;
                scheduled_keys.insert(key);
            }
            std::unordered_set<std::string> seen_biome;
            const auto add_biome = [&others, &seen_biome, &overworld_set](
                const std::string& name) {
                if (!overworld_set.count(name) && seen_biome.insert(name).second) {
                    others.push_back(name);
                }
            };
            for (const std::string& name : biome_order()) {
                add_biome(name);
            }
            std::vector<std::string> leftover;
            for (const auto& [name, data] : biomes_) {
                (void)data;
                if (!overworld_set.count(name) && !seen_biome.count(name)) {
                    leftover.push_back(name);
                }
            }
            std::sort(leftover.begin(), leftover.end());
            for (const std::string& name : leftover) {
                add_biome(name);
            }

            std::vector<int> extra;
            for (const std::string& biome : others) {
                const auto found = biomes_.find(biome);
                if (found == biomes_.end() || !found->second.contains("features") ||
                    !(found->second)["features"].is_array()) {
                    continue;
                }
                int step = 0;
                for (const auto& bucket : (found->second)["features"]) {
                    if (bucket.is_array()) {
                        for (const auto& entry : bucket) {
                            if (!entry.is_string()) {
                                continue;
                            }
                            const std::string name = entry.get<std::string>();
                            const std::string key = name + "#" + std::to_string(step);
                            if (!scheduled_keys.insert(key).second) {
                                continue;
                            }
                            auto feature = feature_index.find(name);
                            if (feature == feature_index.end()) {
                                feature = feature_index.emplace(name,
                                    static_cast<int>(feature_index.size())).first;
                            }
                            Node node;
                            node.step = step;
                            node.feature = feature->second;
                            node.name = name;
                            node.ore = find_ore(name);
                            node.disk = find_disk(name);
                            node.patch = find_patch(name);
                            node.kelp = find_kelp(name);
                            node.seagrass = find_seagrass(name);
                            node.multiface = find_multiface(name);
                            node.spring = find_spring(name);
                            node.blob = find_blob(name);
                            node.spread = find_spread(name);
                            node.room = find_room(name);
                            node.magma = find_magma(name);
                            node.vines = find_vines(name);
                            node.lake = find_lake(name);
                            node.forest = find_forest(name);
                            node.ice = find_ice(name);
                            node.selector = find_selector(name);
                            node.cluster = find_cluster(name);
                            node.large = find_large(name);
                            node.spike = find_spike(name);
                            node.iceberg = find_iceberg(name);
                            node.crevasse = find_crevasse(name);
                            node.freeze = find_freeze(name);
                            node.delta = find_delta(name);
                            node.fungus = find_fungus(name);
                            node.geode = find_geode(name);
                            node.mushroom_selector = find_mushroom_selector(name);
                            node.overlay = find_overlay(name);
                            node.sequence = find_sequence(name);
                            node.fossil = find_fossil(name);
                            extra.push_back(static_cast<int>(nodes.size()));
                            nodes.push_back(std::move(node));
                        }
                    }
                    ++step;
                }
            }
            if (!extra.empty()) {
                std::stable_sort(extra.begin(), extra.end(),
                    [&nodes](int a, int b) {
                        return nodes[static_cast<std::size_t>(a)].step <
                            nodes[static_cast<std::size_t>(b)].step;
                    });
                for (const int index : extra) {
                    const Node& node = nodes[static_cast<std::size_t>(index)];
                    // Every feature keeps its slot in the step, parsed or not, so a new
                    // feature body cannot move the seed position of an older one.
                    if (steps_.size() <= static_cast<std::size_t>(node.step)) {
                        steps_.resize(static_cast<std::size_t>(node.step) + 1);
                    }
                    steps_[static_cast<std::size_t>(node.step)].push_back({ node.name,
                        node.ore, node.disk, node.patch, node.kelp, node.seagrass,
                        node.multiface, node.spring, node.blob, node.spread, node.room,
                        node.magma, node.vines, node.lake, node.forest, node.ice,
                        node.selector, node.cluster, node.large, node.spike, node.iceberg,
                        node.crevasse, node.freeze, node.delta, node.fungus, node.geode,
                        node.mushroom_selector, node.overlay, node.sequence, node.fossil,
                        node_active_in_overworld(node) });
                }
            }
        }

        template <typename Feature>
        bool feature_active_in_overworld(const Feature& feature) const {
            if (feature.biomes.empty() || overworld_mask_.empty()) {
                return true;
            }
            bool biome_filtered = false;
            for (const Modifier& modifier : feature.modifiers) {
                if (modifier.kind == Modifier::Kind::Biome) {
                    biome_filtered = true;
                    break;
                }
            }
            if (!biome_filtered) {
                return true;
            }
            for (std::size_t i = 0; i < feature.biomes.size() &&
                i < overworld_mask_.size(); ++i) {
                if (feature.biomes[i] != 0 && overworld_mask_[i] != 0) {
                    return true;
                }
            }
            return false;
        }

        bool node_active_in_overworld(const Node& node) const {
            if (node.ore >= 0) return feature_active_in_overworld(features_[static_cast<std::size_t>(node.ore)]);
            if (node.disk >= 0) return feature_active_in_overworld(disks_[static_cast<std::size_t>(node.disk)]);
            if (node.patch >= 0) return feature_active_in_overworld(patches_[static_cast<std::size_t>(node.patch)]);
            if (node.kelp >= 0) return feature_active_in_overworld(kelps_[static_cast<std::size_t>(node.kelp)]);
            if (node.seagrass >= 0) return feature_active_in_overworld(seagrasses_[static_cast<std::size_t>(node.seagrass)]);
            if (node.multiface >= 0) return feature_active_in_overworld(multifaces_[static_cast<std::size_t>(node.multiface)]);
            if (node.spring >= 0) return feature_active_in_overworld(springs_[static_cast<std::size_t>(node.spring)]);
            if (node.blob >= 0) return feature_active_in_overworld(blobs_[static_cast<std::size_t>(node.blob)]);
            if (node.spread >= 0) return feature_active_in_overworld(spreads_[static_cast<std::size_t>(node.spread)]);
            if (node.room >= 0) return feature_active_in_overworld(rooms_[static_cast<std::size_t>(node.room)]);
            if (node.magma >= 0) return feature_active_in_overworld(magmas_[static_cast<std::size_t>(node.magma)]);
            if (node.vines >= 0) return feature_active_in_overworld(vines_[static_cast<std::size_t>(node.vines)]);
            if (node.lake >= 0) return feature_active_in_overworld(lakes_[static_cast<std::size_t>(node.lake)]);
            if (node.forest >= 0) return feature_active_in_overworld(forests_[static_cast<std::size_t>(node.forest)]);
            if (node.ice >= 0) return feature_active_in_overworld(ices_[static_cast<std::size_t>(node.ice)]);
            if (node.selector >= 0) return feature_active_in_overworld(selectors_[static_cast<std::size_t>(node.selector)]);
            if (node.cluster >= 0) return feature_active_in_overworld(clusters_[static_cast<std::size_t>(node.cluster)]);
            if (node.large >= 0) return feature_active_in_overworld(larges_[static_cast<std::size_t>(node.large)]);
            if (node.spike >= 0) return feature_active_in_overworld(spikes_[static_cast<std::size_t>(node.spike)]);
            if (node.iceberg >= 0) return feature_active_in_overworld(icebergs_[static_cast<std::size_t>(node.iceberg)]);
            if (node.crevasse >= 0) return feature_active_in_overworld(crevasses_[static_cast<std::size_t>(node.crevasse)]);
            if (node.freeze >= 0) return feature_active_in_overworld(freezes_[static_cast<std::size_t>(node.freeze)]);
            if (node.delta >= 0) return feature_active_in_overworld(deltas_[static_cast<std::size_t>(node.delta)]);
            if (node.fungus >= 0) return feature_active_in_overworld(funguses_[static_cast<std::size_t>(node.fungus)]);
            if (node.geode >= 0) return feature_active_in_overworld(geodes_[static_cast<std::size_t>(node.geode)]);
            if (node.mushroom_selector >= 0) return feature_active_in_overworld(mushroom_selectors_[static_cast<std::size_t>(node.mushroom_selector)]);
            if (node.overlay >= 0) return feature_active_in_overworld(overlays_[static_cast<std::size_t>(node.overlay)]);
            if (node.sequence >= 0) return feature_active_in_overworld(sequences_[static_cast<std::size_t>(node.sequence)]);
            if (node.fossil >= 0) return feature_active_in_overworld(fossils_[static_cast<std::size_t>(node.fossil)]);
            return true;
        }

        int find_ore(const std::string& name) const {
            for (std::size_t index = 0; index < features_.size(); ++index) {
                if (features_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_disk(const std::string& name) const {
            for (std::size_t index = 0; index < disks_.size(); ++index) {
                if (disks_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_patch(const std::string& name) const {
            for (std::size_t index = 0; index < patches_.size(); ++index) {
                if (patches_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_kelp(const std::string& name) const {
            for (std::size_t index = 0; index < kelps_.size(); ++index) {
                if (kelps_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_seagrass(const std::string& name) const {
            for (std::size_t index = 0; index < seagrasses_.size(); ++index) {
                if (seagrasses_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_multiface(const std::string& name) const {
            for (std::size_t index = 0; index < multifaces_.size(); ++index) {
                if (multifaces_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_spring(const std::string& name) const {
            for (std::size_t index = 0; index < springs_.size(); ++index) {
                if (springs_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_blob(const std::string& name) const {
            for (std::size_t index = 0; index < blobs_.size(); ++index) {
                if (blobs_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_spread(const std::string& name) const {
            for (std::size_t index = 0; index < spreads_.size(); ++index) {
                if (spreads_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_room(const std::string& name) const {
            for (std::size_t index = 0; index < rooms_.size(); ++index) {
                if (rooms_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_magma(const std::string& name) const {
            for (std::size_t index = 0; index < magmas_.size(); ++index) {
                if (magmas_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_vines(const std::string& name) const {
            for (std::size_t index = 0; index < vines_.size(); ++index) {
                if (vines_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_lake(const std::string& name) const {
            for (std::size_t index = 0; index < lakes_.size(); ++index) {
                if (lakes_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_forest(const std::string& name) const {
            for (std::size_t index = 0; index < forests_.size(); ++index) {
                if (forests_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_ice(const std::string& name) const {
            for (std::size_t index = 0; index < ices_.size(); ++index) {
                if (ices_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_selector(const std::string& name) const {
            for (std::size_t index = 0; index < selectors_.size(); ++index) {
                if (selectors_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_cluster(const std::string& name) const {
            for (std::size_t index = 0; index < clusters_.size(); ++index) {
                if (clusters_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_large(const std::string& name) const {
            for (std::size_t index = 0; index < larges_.size(); ++index) {
                if (larges_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_spike(const std::string& name) const {
            for (std::size_t index = 0; index < spikes_.size(); ++index) {
                if (spikes_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_iceberg(const std::string& name) const {
            for (std::size_t index = 0; index < icebergs_.size(); ++index) {
                if (icebergs_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_crevasse(const std::string& name) const {
            for (std::size_t index = 0; index < crevasses_.size(); ++index) {
                if (crevasses_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_delta(const std::string& name) const {
            for (std::size_t index = 0; index < deltas_.size(); ++index) {
                if (deltas_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_fungus(const std::string& name) const {
            for (std::size_t index = 0; index < funguses_.size(); ++index) {
                if (funguses_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_geode(const std::string& name) const {
            for (std::size_t index = 0; index < geodes_.size(); ++index) {
                if (geodes_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_mushroom_selector(const std::string& name) const {
            for (std::size_t index = 0; index < mushroom_selectors_.size(); ++index) {
                if (mushroom_selectors_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_overlay(const std::string& name) const {
            for (std::size_t index = 0; index < overlays_.size(); ++index) {
                if (overlays_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_sequence(const std::string& name) const {
            for (std::size_t index = 0; index < sequences_.size(); ++index) {
                if (sequences_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_fossil(const std::string& name) const {
            for (std::size_t index = 0; index < fossils_.size(); ++index) {
                if (fossils_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        int find_freeze(const std::string& name) const {
            for (std::size_t index = 0; index < freezes_.size(); ++index) {
                if (freezes_[index].name == name) {
                    return static_cast<int>(index);
                }
            }
            return -1;
        }

        // The order the biome source hands its biomes to the sorter. The parameter list of the
        // source is that order; a checkout without it falls back to the registry order.
        // The overworld biome list on its own, the way the pass has always read it: the
        // feature order built from it must not move when the other dimensions join.
        std::vector<std::string> overworld_biome_order() const {
            std::vector<std::string> out;
            Json overworld;
            if (parameter_doc_["data"].is_object()) {
                for (const auto& [key, value] : parameter_doc_["data"].members()) {
                    if (key.find("overworld") != std::string::npos) {
                        overworld = value;
                        break;
                    }
                }
            }
            if (overworld.valid() && overworld["values"].contains("biomes") &&
                overworld["values"]["biomes"].is_array()) {
                for (const auto& entry : overworld["values"]["biomes"]) {
                    const std::string name = entry.value("biome", std::string());
                    if (!name.empty()) {
                        out.push_back(name);
                    }
                }
            }
            return out;
        }

        std::vector<std::string> biome_order() const {
            std::vector<std::string> out;
            std::unordered_set<std::string> seen;
            const auto add_from = [&out, &seen](const Json& parameters) {
                if (parameters["values"].contains("biomes") &&
                    parameters["values"]["biomes"].is_array()) {
                    for (const auto& entry : parameters["values"]["biomes"]) {
                        const std::string name = entry.value("biome", std::string());
                        if (!name.empty() && seen.insert(name).second) {
                            out.push_back(name);
                        }
                    }
                }
            };
            if (parameter_doc_["data"].is_object()) {
                Json overworld;
                for (const auto& [key, value] : parameter_doc_["data"].members()) {
                    if (key.find("overworld") != std::string::npos) {
                        overworld = value;
                        break;
                    }
                }
                add_from(overworld);
                for (const auto& [key, value] : parameter_doc_["data"].members()) {
                    if (key.find("overworld") == std::string::npos) {
                        add_from(value);
                    }
                }
            }
            if (!out.empty()) {
                return out;
            }
            for (const auto& [id, data] : biomes_) {
                (void)data;
                out.push_back(id);
            }
            std::sort(out.begin(), out.end());
            return out;
        }

        // The chunk's decoration seed: two odd longs from a stream seeded with the level seed,
        // mixed with the chunk's origin and seeded again.
        std::int64_t decoration_seed(std::int64_t origin_x, std::int64_t origin_z) const {
            RandomSource random = RandomSource::from_seed(seed_);
            // These two scales come through a `WorldgenRandom` as well, so each long is two
            // thirty two bit halves instead of one draw of the generator.
            const std::uint64_t x_scale = random.next_legacy_long() | 1ull;
            const std::uint64_t z_scale = random.next_legacy_long() | 1ull;
            const std::uint64_t mixed = static_cast<std::uint64_t>(origin_x) * x_scale +
                static_cast<std::uint64_t>(origin_z) * z_scale;
            return static_cast<std::int64_t>(mixed ^ seed_);
        }

        // The game's sine lookup table over 65536 steps.
        static const std::array<float, 65536>& mth_sine_table() {
            static const std::array<float, 65536> table = [] {
                std::array<float, 65536> values{};
                for (int i = 0; i < 65536; ++i) {
                    values[static_cast<std::size_t>(i)] =
                        static_cast<float>(std::sin(static_cast<double>(i) /
                            10430.378350470453));
                }
                values[0] = 0.0f;
                values[16384] = 1.0f;
                values[32768] = 0.0f;
                values[49152] = -1.0f;
                return values;
            }();
            return table;
        }

        static float mth_sin_exact(double value) {
            const auto& table = mth_sine_table();
            if (value >= 0.0) {
                const long index = static_cast<long>(value * 10430.378350470453 + 0.5) &
                    65535L;
                return table[static_cast<std::size_t>(index)];
            }
            const long index = static_cast<long>(-value * 10430.378350470453 + 0.5) &
                65535L;
            return -table[static_cast<std::size_t>(index)];
        }

        static float mth_cos_exact(double value) {
            const auto& table = mth_sine_table();
            if (value >= 0.0) {
                const long index = static_cast<long>(value * 10430.378350470453 + 16384.0 +
                    0.5) & 65535L;
                return table[static_cast<std::size_t>(index)];
            }
            const long index = static_cast<long>(-value * 10430.378350470453 + 16384.0 +
                0.5) & 65535L;
            return table[static_cast<std::size_t>(index)];
        }

        static const detail::BiomeInfoNoise& biome_info_noise() {
            static const detail::BiomeInfoNoise noise;
            return noise;
        }

        static const detail::LegacySimplex& temperature_noise() {
            static const detail::LegacySimplex noise = [] {
                detail::LegacyLcg random(1234);
                detail::LegacySimplex value;
                value.init(random, true);
                return value;
            }();
            return noise;
        }

        class FrozenTemperatureNoise {
        public:
            FrozenTemperatureNoise() {
                detail::LegacyLcg random(3456);
                for (auto& layer : layers_) {
                    layer.init(random, true);
                }
            }

            float get(double x, double y) const {
                float value = 0.0f;
                value += 0.14285715f * layers_[0].get(x, y);
                value += 0.2857143f * layers_[1].get(x * 0.5, y * 0.5);
                value += 0.5714286f * layers_[2].get(x * 0.25, y * 0.25);
                return value;
            }

        private:
            std::array<detail::LegacySimplex, 3> layers_{};
        };

        static const FrozenTemperatureNoise& frozen_temperature_noise() {
            static const FrozenTemperatureNoise noise;
            return noise;
        }

        float freeze_temperature(int biome, int x, int y, int z, int sea_level) const {
            if (biome < 0 || static_cast<std::size_t>(biome) >= weather_.size()) {
                return 1.0f;
            }
            const BiomeWeather& weather = weather_[static_cast<std::size_t>(biome)];
            float base = weather.temperature;
            if (weather.frozen) {
                const float large = frozen_temperature_noise().get(
                    static_cast<double>(x) * 0.05, static_cast<double>(z) * 0.05) * 7.0f;
                const double patches = static_cast<double>(large) +
                    static_cast<double>(biome_info_noise().get(
                        static_cast<double>(x) * 0.2, static_cast<double>(z) * 0.2));
                if (patches < 0.3) {
                    const float small = biome_info_noise().get(
                        static_cast<double>(x) * 0.09, static_cast<double>(z) * 0.09);
                    if (small < 0.8) {
                        base = 0.2f;
                    }
                }
            }
            const int snow_line = sea_level + 17;
            if (y > snow_line) {
                const float noise = temperature_noise().get(
                    static_cast<double>(static_cast<float>(x) / 8.0f),
                    static_cast<double>(static_cast<float>(z) / 8.0f)) * 8.0f;
                return base - (noise + static_cast<float>(y) -
                    static_cast<float>(snow_line)) * 0.05f / 40.0f;
            }
            return base;
        }

        bool freeze_warm_enough_to_rain(int biome, int x, int y, int z,
            const DecorationView& view) const {
            return freeze_temperature(biome, x, y, z, view.sea_level) >= 0.15f;
        }

        bool snow_can_survive(const Pass& pass, int x, int below_y, int z,
            const FreezeFeature& feature) const {
            if (below_y < pass.view->min_y) {
                return false;
            }
            const std::int32_t state = current(pass, x, below_y, z);
            if (state < 0) {
                return false;
            }
            if (state_in_tag("minecraft:cannot_support_snow_layer", state)) {
                return false;
            }
            if (state_in_tag("minecraft:support_override_snow_layer", state)) {
                return true;
            }
            if (state == feature.snow_full_state) {
                return true;
            }
            return pass.floor_tag != nullptr &&
                pass.floor_tag->find(state) != pass.floor_tag->end();
        }

        void freeze_layer(Pass& pass, const FreezeFeature& feature, int origin_x,
            int origin_z) const {
            const DecorationView& view = *pass.view;
            for (int dx = 0; dx < 16; ++dx) {
                for (int dz = 0; dz < 16; ++dz) {
                    const int x = origin_x + dx;
                    const int z = origin_z + dz;
                    int top = view.min_y;
                    for (int y = view.world_top - 1; y >= view.min_y; --y) {
                        const std::int32_t state = current(pass, x, y, z);
                        if (state == view.water || state == view.lava ||
                            (pass.floor_tag != nullptr &&
                                pass.floor_tag->find(state) != pass.floor_tag->end())) {
                            top = y + 1;
                            break;
                        }
                    }
                    if (top >= view.world_top) {
                        continue;
                    }
                    const int below = top - 1;
                    const int biome = view.biome_at ? view.biome_at(x, top, z) : -1;
                    if (biome >= 0 && below >= view.min_y && below < view.world_top &&
                        current(pass, x, below, z) == view.water &&
                        !freeze_warm_enough_to_rain(biome, x, below, z, view)) {
                        if (writable(pass, x, below, z)) {
                            write(pass, x, below, z, feature.ice_state);
                        }
                    }
                    if (biome < 0 || static_cast<std::size_t>(biome) >= weather_.size() ||
                        !weather_[static_cast<std::size_t>(biome)].precipitation ||
                        freeze_warm_enough_to_rain(biome, x, top, z, view)) {
                        continue;
                    }
                    const std::int32_t top_state = current(pass, x, top, z);
                    if (top_state != view.air &&
                        feature.snow_states.find(top_state) == feature.snow_states.end()) {
                        continue;
                    }
                    if (!snow_can_survive(pass, x, below, z, feature)) {
                        continue;
                    }
                    if (writable(pass, x, top, z)) {
                        write(pass, x, top, z, feature.snow_state);
                    }
                    const std::int32_t under = current(pass, x, below, z);
                    const auto snowy = feature.snowy_states.find(under);
                    if (snowy != feature.snowy_states.end() &&
                        writable(pass, x, below, z)) {
                        write(pass, x, below, z, snowy->second);
                    }
                }
            }
        }

        bool state_in_tag(const char* name, std::int32_t state) const {
            const auto tag = tags_.find(name);
            return state >= 0 && tag != tags_.end() &&
                tag->second.find(state) != tag->second.end();
        }

        // Whether a block counts as a motion-blocking floor block for the ocean-floor
        // heightmap the kelp and sea-grass features are placed on.
        void build_tag_tables() {
            floor_dense_.clear();
            no_leaves_dense_.clear();
            std::int32_t max_state = -1;
            for (const std::int32_t state : floor_tag_) {
                max_state = std::max(max_state, state);
            }
            for (const std::int32_t state : no_leaves_tag_) {
                max_state = std::max(max_state, state);
            }
            if (max_state < 0 || max_state > (1 << 20)) {
                return;
            }
            if (!floor_tag_.empty()) {
                floor_dense_.assign(static_cast<std::size_t>(max_state) + 1, 0);
                for (const std::int32_t state : floor_tag_) {
                    if (state >= 0) {
                        floor_dense_[static_cast<std::size_t>(state)] = 1;
                    }
                }
            }
            if (!no_leaves_tag_.empty()) {
                no_leaves_dense_.assign(static_cast<std::size_t>(max_state) + 1, 0);
                for (const std::int32_t state : no_leaves_tag_) {
                    if (state >= 0) {
                        no_leaves_dense_[static_cast<std::size_t>(state)] = 1;
                    }
                }
            }
        }

        bool floor_tag_contains(std::int32_t state) const {
            if (state < 0) {
                return false;
            }
            if (!floor_dense_.empty()) {
                return static_cast<std::size_t>(state) < floor_dense_.size() &&
                    floor_dense_[static_cast<std::size_t>(state)] != 0;
            }
            return floor_tag_.find(state) != floor_tag_.end();
        }

        bool no_leaves_tag_contains(std::int32_t state) const {
            if (state < 0) {
                return false;
            }
            if (!no_leaves_dense_.empty()) {
                return static_cast<std::size_t>(state) < no_leaves_dense_.size() &&
                    no_leaves_dense_[static_cast<std::size_t>(state)] != 0;
            }
            return no_leaves_tag_.find(state) != no_leaves_tag_.end();
        }

        bool is_floor_state(std::int32_t state) const {
            return floor_tag_contains(state);
        }

        // The top floor block of a column for one heightmap kind: 0 is the ocean floor
        // without fluids, 1 is motion blocking with fluids, 2 is the no-leaves variant.
        // Reads come from the origin chunk's snapshot, a scanned column of the neighbour
        // ring, or the generator's cheap density top far outside the ring.
        static std::size_t height_slot(std::uint64_t key, std::size_t mask) {
            const std::uint64_t mixed = (key ^ (key >> 32)) * 0x9E3779B97F4A7C15ull;
            return static_cast<std::size_t>(mixed ^ (mixed >> 32)) & mask;
        }

        int floor_height(Pass& pass, int x, int z, int kind) const {
            const DecorationView& view = *pass.view;
            const std::size_t kind_index = static_cast<std::size_t>(std::clamp(kind, 0, 2));
            if (x >= pass.origin_x && x < pass.origin_x + 16 && z >= pass.origin_z &&
                z < pass.origin_z + 16) {
                const std::vector<int>& table = kind_index == 1 ? pass.motion_heights
                    : kind_index == 2 ? pass.no_leaves_heights : pass.heights;
                return table[static_cast<std::size_t>(z & 15) * 16 +
                    static_cast<std::size_t>(x & 15)];
            }
            const int ring_x = (x >> 4) - view.cx + 1;
            const int ring_z = (z >> 4) - view.cz + 1;
            if (view.terrain_ring != nullptr && ring_x >= 0 && ring_x <= 2 &&
                ring_z >= 0 && ring_z <= 2) {
                const int* table = pass.ring_heights[kind_index][ring_z][ring_x];
                if (table != nullptr) {
                    return table[static_cast<std::size_t>(z & 15) * 16 +
                        static_cast<std::size_t>(x & 15)];
                }
            }
            const std::uint64_t key = (static_cast<std::uint64_t>(
                static_cast<std::uint32_t>(x)) << 32) |
                static_cast<std::uint32_t>(z);
            std::vector<std::pair<std::uint64_t, int>>& cache =
                pass.height_cache[kind_index];
            const std::size_t mask = cache.size() - 1;
            const std::size_t slot = height_slot(key, mask);
            for (std::size_t probe = 0; probe <= mask; ++probe) {
                const auto& entry = cache[(slot + probe) & mask];
                if (entry.second == 0) {
                    break;
                }
                if (entry.first == key) {
                    return entry.second - 2;
                }
            }
            int height = view.min_y - 1;
            const int chunk_x = x >> 4;
            const int chunk_z = z >> 4;
            bool resolved = false;
            if (view.terrain_ring != nullptr && std::abs(chunk_x - view.cx) <= 1 &&
                std::abs(chunk_z - view.cz) <= 1) {
                if (const HeightMemo::Slot* slot = find_origin_heights(view, chunk_x,
                    chunk_z)) {
                    const std::size_t index = static_cast<std::size_t>(z & 15) * 16 +
                        static_cast<std::size_t>(x & 15);
                    const int* table = kind_index == 1 ? slot->motion.data()
                        : kind_index == 2 ? slot->no_leaves.data() : slot->floor.data();
                    height = table[index];
                    resolved = true;
                }
            }
            if (!resolved) {
                const std::int32_t* ring_blocks = nullptr;
                if (view.terrain_ring != nullptr && std::abs(chunk_x - view.cx) <= 1 &&
                    std::abs(chunk_z - view.cz) <= 1) {
                    ring_blocks = view.terrain_ring->blocks[
                        chunk_z - view.cz + 1][chunk_x - view.cx + 1];
                }
                if ((ring_blocks != nullptr || view.terrain_at) &&
                    std::abs(chunk_x - view.cx) <= 1 && std::abs(chunk_z - view.cz) <= 1) {
                    const bool fluids = kind_index != 0;
                    const bool no_leaves = kind_index == 2 && !no_leaves_tag_.empty();
                    for (int y = view.world_top - 1; y >= view.min_y; --y) {
                        const std::int32_t state = ring_blocks != nullptr
                            ? ring_blocks[static_cast<std::size_t>(y - view.min_y) * 256 +
                                static_cast<std::size_t>(z & 15) * 16 +
                                static_cast<std::size_t>(x & 15)]
                            : view.terrain_at(x, y, z);
                        if (state < 0) {
                            continue;
                        }
                        if ((no_leaves ? no_leaves_tag_contains(state) : floor_tag_contains(state)) ||
                            (fluids && (state == view.water || state == view.lava))) {
                            height = y;
                            break;
                        }
                    }
                }
                else if (view.column_top) {
                    height = view.column_top(x, z);
                }
            }
            for (std::size_t probe = 0; probe <= mask; ++probe) {
                auto& entry = cache[(slot + probe) & mask];
                if (entry.second == 0) {
                    entry.first = key;
                    entry.second = height + 2;
                    break;
                }
                if (entry.first == key) {
                    break;
                }
            }
            return height;
        }

        // The modifier chain, walked the way the game walks it: one pending position is taken
        // at a time, the next modifier turns it into zero or more positions, and every
        // resulting position runs through the rest of the chain before the next one is taken.
        template <typename Body>
        void place_feature(Pass& pass, const std::vector<Modifier>& modifiers,
            const std::vector<std::uint8_t>& biomes, RandomSource& random,
            std::int32_t origin_x, std::int32_t origin_z, Body&& body) const {
            place_from(pass, modifiers, biomes, random, origin_x, pass.view->min_y,
                origin_z, std::forward<Body>(body));
        }

        template <typename Body>
        void place_from(Pass& pass, const std::vector<Modifier>& modifiers,
            const std::vector<std::uint8_t>& biomes, RandomSource& random,
            std::int32_t origin_x, std::int32_t origin_y, std::int32_t origin_z,
            Body&& body) const {
            struct Pending {
                std::int32_t x = 0;
                std::int32_t y = 0;
                std::int32_t z = 0;
                std::size_t modifier = 0;
            };
            if (modifiers.empty()) {
                body(origin_x, origin_y, origin_z);
                return;
            }
            // The chain runs for every feature of every origin, so its two working lists
            // live past the call. A nested place_from takes the next depth slot, which keeps
            // the produced list being iterated by the outer call untouched.
            struct Scratch {
                std::vector<Pending> stack;
                std::vector<Pending> produced;
            };
            static thread_local Scratch scratches[8];
            static thread_local int scratch_depth = 0;
            Scratch& scratch = scratches[scratch_depth];
            ++scratch_depth;
            struct DepthGuard {
                ~DepthGuard() { --scratch_depth; }
            } guard;
            std::vector<Pending>& stack = scratch.stack;
            std::vector<Pending>& produced = scratch.produced;
            if (stack.capacity() < 128) {
                stack.reserve(128);
            }
            if (produced.capacity() < 128) {
                produced.reserve(128);
            }
            stack.clear();
            produced.clear();
            stack.push_back({ origin_x, origin_y, origin_z, 0 });
            while (!stack.empty()) {
                const Pending current_pos = stack.back();
                stack.pop_back();
                const Modifier& modifier = modifiers[current_pos.modifier];
                produced.clear();
                switch (modifier.kind) {
                case Modifier::Kind::Count: {
                    const int count = modifier.count.sample(random);
                    for (int i = 0; i < count; ++i) {
                        produced.push_back(current_pos);
                    }
                    break;
                }
                case Modifier::Kind::CountOnEveryLayer: {
                    int layer = 0;
                    while (true) {
                        bool found_any = false;
                        for (int i = 0; i < modifier.count.sample(random); ++i) {
                            const int px = current_pos.x + random.next_legacy_int(16);
                            const int pz = current_pos.z + random.next_legacy_int(16);
                            const int start_y = floor_height(pass, px, pz, 1) + 1;
                            const int py = layer_ground_y(pass, px, start_y, pz, layer);
                            if (py != std::numeric_limits<int>::max()) {
                                Pending next = current_pos;
                                next.x = px;
                                next.y = py;
                                next.z = pz;
                                produced.push_back(next);
                                found_any = true;
                            }
                        }
                        if (!found_any) {
                            break;
                        }
                        ++layer;
                    }
                    break;
                }
                case Modifier::Kind::NoiseBasedCount: {
                    const double noise = static_cast<double>(biome_info_noise().get(
                        static_cast<double>(current_pos.x) / modifier.noise_factor,
                        static_cast<double>(current_pos.z) / modifier.noise_factor));
                    const int count = static_cast<int>(std::ceil(
                        (noise + modifier.noise_offset) * modifier.noise_to_count_ratio));
                    for (int i = 0; i < count; ++i) {
                        produced.push_back(current_pos);
                    }
                    break;
                }
                case Modifier::Kind::Rarity:
                    if (random.next_legacy_float() <
                        1.0f / static_cast<float>(modifier.chance)) {
                        produced.push_back(current_pos);
                    }
                    break;
                case Modifier::Kind::InSquare: {
                    Pending next = current_pos;
                    next.x += random.next_legacy_int(16);
                    next.z += random.next_legacy_int(16);
                    produced.push_back(next);
                    break;
                }
                case Modifier::Kind::HeightRange: {
                    Pending next = current_pos;
                    const int low = resolve(modifier.min_anchor, *pass.view);
                    const int high = resolve(modifier.max_anchor, *pass.view);
                    if (low > high) {
                        next.y = low;
                    }
                    else if (modifier.biased_bottom) {
                        if (high - low - modifier.inner + 1 <= 0) {
                            next.y = low;
                        }
                        else {
                            const int upper = low + modifier.inner +
                                random.next_legacy_int(
                                    high - (low + modifier.inner) + 1);
                            const int biased = low +
                                random.next_legacy_int(upper - low);
                            next.y = low + random.next_legacy_int(
                                biased - 1 + modifier.inner - low + 1);
                        }
                    }
                    else if (modifier.trapezoid) {
                        const int range = high - low;
                        if (modifier.plateau >= range) {
                            next.y = low + random.next_legacy_int(range + 1);
                        }
                        else {
                            const int plateau_start = (range - modifier.plateau) / 2;
                            const int plateau_end = range - plateau_start;
                            next.y = low + random.next_legacy_int(plateau_end + 1) +
                                random.next_legacy_int(plateau_start + 1);
                        }
                    }
                    else {
                        next.y = low + random.next_legacy_int(high - low + 1);
                    }
                    produced.push_back(next);
                    break;
                }
                case Modifier::Kind::Biome: {
                    bool allowed_here = true;
                    if (pass.view->biome_at) {
                        const int biome = pass.view->biome_at(current_pos.x,
                            current_pos.y, current_pos.z);
                        allowed_here = biome >= 0 &&
                            static_cast<std::size_t>(biome) < biomes.size() &&
                            biomes[static_cast<std::size_t>(biome)] != 0;
                    }
                    if (allowed_here) {
                        produced.push_back(current_pos);
                    }
                    break;
                }
                case Modifier::Kind::Heightmap: {
                    Pending next = current_pos;
                    next.y = floor_height(pass, current_pos.x, current_pos.z,
                        modifier.heightmap) + 1;
                    if (next.y > pass.view->min_y) {
                        produced.push_back(next);
                    }
                    break;
                }
                case Modifier::Kind::Filter:
                    if (modifier.filter.matches(pass, current_pos.x, current_pos.y,
                        current_pos.z)) {
                        produced.push_back(current_pos);
                    }
                    break;
                case Modifier::Kind::Offset: {
                    Pending next = current_pos;
                    next.x += modifier.offset_x.sample(random);
                    next.y += modifier.offset_y.sample(random);
                    next.z += modifier.offset_z.sample(random);
                    produced.push_back(next);
                    break;
                }
                case Modifier::Kind::EnvironmentScan: {
                    Pending next = current_pos;
                    bool found = false;
                    bool out_of_world = false;
                    if (modifier.allowed.matches(pass, next.x, next.y, next.z)) {
                        for (int step = 0; step < modifier.max_steps; ++step) {
                            if (modifier.target.matches(pass, next.x, next.y, next.z)) {
                                found = true;
                                break;
                            }
                            next.y += modifier.step_y;
                            if (next.y < pass.view->min_y || next.y >= pass.view->world_top) {
                                out_of_world = true;
                                break;
                            }
                            if (!modifier.allowed.matches(pass, next.x, next.y, next.z)) {
                                break;
                            }
                        }
                        if (!out_of_world && !found &&
                            modifier.target.matches(pass, next.x, next.y, next.z)) {
                            found = true;
                        }
                    }
                    if (found) {
                        produced.push_back(next);
                    }
                    break;
                }
                case Modifier::Kind::SurfaceThreshold: {
                    // The game's getHeight answer is the first free cell above the top block,
                    // so the threshold is measured from one above the floor height.
                    const std::int64_t surface =
                        static_cast<std::int64_t>(floor_height(pass, current_pos.x,
                            current_pos.z, modifier.heightmap)) + 1;
                    const std::int64_t lowest = surface + modifier.surface_min;
                    const std::int64_t highest = surface + modifier.surface_max;
                    if (current_pos.y >= lowest && current_pos.y <= highest) {
                        produced.push_back(current_pos);
                    }
                    break;
                }
                }
                if (current_pos.modifier + 1 < modifiers.size()) {
                    for (auto it = produced.rbegin(); it != produced.rend(); ++it) {
                        Pending next = *it;
                        next.modifier = current_pos.modifier + 1;
                        stack.push_back(next);
                    }
                }
                else {
                    for (const Pending& next : produced) {
                        body(next.x, next.y, next.z);
                    }
                }
            }
        }

        // The six faces in the game's direction order: down, up, north, south, west, east.
        static constexpr int kFaceDx[6] = { 0, 0, 0, 0, -1, 1 };
        static constexpr int kFaceDy[6] = { -1, 1, 0, 0, 0, 0 };
        static constexpr int kFaceDz[6] = { 0, 0, -1, 1, 0, 0 };

        static int face_axis(int face) { return face < 2 ? 0 : (face < 4 ? 2 : 1); }

        static void shuffle_faces(std::vector<int>& faces, RandomSource& random) {
            for (std::size_t i = faces.size(); i > 1; --i) {
                const std::size_t swap_to = static_cast<std::size_t>(
                    random.next_legacy_int(static_cast<int>(i)));
                std::swap(faces[i - 1], faces[swap_to]);
            }
        }

        // The mask of a state of the growth block and whether it is waterlogged, or -1 for a
        // block that is not the growth.
        static int multiface_mask(const MultifaceFeature& feature, std::int32_t state,
            bool& waterlogged) {
            const auto found = feature.state_mask.find(state);
            if (found == feature.state_mask.end()) {
                return -1;
            }
            waterlogged = (found->second & 1) != 0;
            return found->second >> 1;
        }

        // A face can be carried by a block whose face toward the growth is full. The pass has
        // no block shapes, so the motion-blocking tag of the terrain stands in for a full face.
        bool multiface_can_attach(const Pass& pass, int x, int y, int z) const {
            const std::int32_t state = current(pass, x, y, z);
            return state >= 0 && floor_tag_contains(state);
        }

        bool multiface_valid_placement(const Pass& pass, const MultifaceFeature& feature,
            std::int32_t old_state, int x, int y, int z, int face) const {
            bool logged = false;
            const int mask = multiface_mask(feature, old_state, logged);
            if (old_state != pass.view->air && old_state != pass.view->water && mask < 0) {
                return false;
            }
            if (mask >= 0 && (mask & (1 << face)) != 0) {
                return false;
            }
            return multiface_can_attach(pass, x + kFaceDx[face], y + kFaceDy[face],
                z + kFaceDz[face]);
        }

        std::int32_t multiface_state_for(const MultifaceFeature& feature,
            std::int32_t old_state, const DecorationView& view, int face) const {
            int mask = 0;
            bool logged = false;
            const int existing = multiface_mask(feature, old_state, logged);
            if (existing >= 0) {
                mask = existing;
            }
            else if (old_state == view.water) {
                logged = true;
            }
            mask |= 1 << face;
            const std::size_t index = static_cast<std::size_t>(mask);
            return logged ? feature.waterlogged_states[index] : feature.face_states[index];
        }

        bool multiface_can_spread_into(const Pass& pass, const MultifaceFeature& feature,
            int x, int y, int z, int face) const {
            const std::int32_t existing = current(pass, x, y, z);
            if (existing < 0) {
                return false;
            }
            bool logged = false;
            const bool own = multiface_mask(feature, existing, logged) >= 0;
            if (existing != pass.view->air && existing != pass.view->water && !own) {
                return false;
            }
            return multiface_valid_placement(pass, feature, existing, x, y, z, face);
        }

        // One spread step from a face toward a direction: same block, same plane, then around
        // the edge, and the first cell that accepts a face gets it.
        bool multiface_spread_toward(Pass& pass, const MultifaceFeature& feature,
            int x, int y, int z, std::int32_t state, int from_face, int spread) const {
            if (face_axis(spread) == face_axis(from_face)) {
                return false;
            }
            bool logged = false;
            const int mask = multiface_mask(feature, state, logged);
            if (mask < 0 || (mask & (1 << from_face)) == 0 ||
                (mask & (1 << spread)) != 0) {
                return false;
            }
            for (int type = 0; type < 3; ++type) {
                int px = x;
                int py = y;
                int pz = z;
                int face = spread;
                if (type == 1) {
                    px += kFaceDx[spread];
                    py += kFaceDy[spread];
                    pz += kFaceDz[spread];
                    face = from_face;
                }
                else if (type == 2) {
                    px += kFaceDx[spread] + kFaceDx[from_face];
                    py += kFaceDy[spread] + kFaceDy[from_face];
                    pz += kFaceDz[spread] + kFaceDz[from_face];
                    face = spread ^ 1;
                }
                if (!multiface_can_spread_into(pass, feature, px, py, pz, face)) {
                    continue;
                }
                const std::int32_t old = current(pass, px, py, pz);
                const std::int32_t placed = multiface_state_for(feature, old, *pass.view, face);
                if (placed < 0) {
                    return false;
                }
                if (!writable(pass, px, py, pz)) {
                    return false;
                }
                write(pass, px, py, pz, placed);
                return true;
            }
            return false;
        }

        void multiface_spread(Pass& pass, const MultifaceFeature& feature, RandomSource& random,
            int x, int y, int z, std::int32_t state, int from_face) const {
            std::vector<int> order = { 0, 1, 2, 3, 4, 5 };
            shuffle_faces(order, random);
            for (int spread : order) {
                if (multiface_spread_toward(pass, feature, x, y, z, state, from_face, spread)) {
                    return;
                }
            }
        }

        // The growth at one cell: the first face direction whose neighbour can carry it gets
        // the face, then the spread chance rolls and the spreader steps out once.
        bool multiface_place_at(Pass& pass, const MultifaceFeature& feature, RandomSource& random,
            int x, int y, int z, std::int32_t old_state, const std::vector<int>& directions) const {
            for (int face : directions) {
                const std::int32_t neighbour = current(pass, x + kFaceDx[face],
                    y + kFaceDy[face], z + kFaceDz[face]);
                if (neighbour < 0 || feature.can_be_placed_on.find(neighbour) ==
                    feature.can_be_placed_on.end()) {
                    continue;
                }
                if (!multiface_valid_placement(pass, feature, old_state, x, y, z, face)) {
                    return false;
                }
                const std::int32_t placed = multiface_state_for(feature, old_state, *pass.view,
                    face);
                if (placed < 0) {
                    return false;
                }
                if (writable(pass, x, y, z)) {
                    write(pass, x, y, z, placed);
                }
                if (random.next_legacy_float() < feature.spread_chance) {
                    multiface_spread(pass, feature, random, x, y, z, placed, face);
                }
                return true;
            }
            return false;
        }

        void multiface(Pass& pass, const MultifaceFeature& feature, RandomSource& random,
            int x, int y, int z) const {
            const std::int32_t origin_state = current(pass, x, y, z);
            if (origin_state != pass.view->air && origin_state != pass.view->water) {
                return;
            }
            std::vector<int> directions;
            if (feature.can_place_on_ceiling) {
                directions.push_back(1);
            }
            if (feature.can_place_on_floor) {
                directions.push_back(0);
            }
            if (feature.can_place_on_wall) {
                directions.push_back(2);
                directions.push_back(5);
                directions.push_back(3);
                directions.push_back(4);
            }
            if (directions.empty()) {
                return;
            }
            std::vector<int> shuffled = directions;
            shuffle_faces(shuffled, random);
            if (multiface_place_at(pass, feature, random, x, y, z, origin_state, shuffled)) {
                return;
            }
            for (int search : shuffled) {
                std::vector<int> placement;
                for (int face : directions) {
                    if (face != (search ^ 1)) {
                        placement.push_back(face);
                    }
                }
                shuffle_faces(placement, random);
                // The 26.4 source tests the cell one step along the search direction on each
                // round of the search range, so the range only bounds the repeats.
                for (int step = 0; step < feature.search_range; ++step) {
                    const int px = x + kFaceDx[search];
                    const int py = y + kFaceDy[search];
                    const int pz = z + kFaceDz[search];
                    const std::int32_t state = current(pass, px, py, pz);
                    bool logged = false;
                    const bool own = multiface_mask(feature, state, logged) >= 0;
                    if (state != pass.view->air && state != pass.view->water && !own) {
                        break;
                    }
                    if (multiface_place_at(pass, feature, random, px, py, pz, state,
                        placement)) {
                        return;
                    }
                }
            }
        }

        bool room_state_solid(const Pass& pass, int x, int y, int z) const {
            const std::int32_t state = current(pass, x, y, z);
            return state >= 0 && pass.floor_tag != nullptr &&
                pass.floor_tag->find(state) != pass.floor_tag->end();
        }

        static bool room_is_chest(const RoomFeature& feature, std::int32_t state) {
            return state == feature.chests[0] || state == feature.chests[1] ||
                state == feature.chests[2] || state == feature.chests[3];
        }

        bool room_safe_set(Pass& pass, const RoomFeature& feature, int x, int y, int z,
            std::int32_t state) const {
            const std::int32_t here = current(pass, x, y, z);
            if (here >= 0 &&
                feature.cannot_replace.find(here) != feature.cannot_replace.end()) {
                return false;
            }
            if (!writable(pass, x, y, z)) {
                return false;
            }
            write(pass, x, y, z, state);
            return true;
        }

        // The chest faces the one solid wall beside it, or turns to the first solid
        // neighbour in the game's order when there is more than one.
        int room_reoriented_chest(const Pass& pass, const RoomFeature& feature, int x, int y,
            int z) const {
            static constexpr int kHorizontal[4] = { 2, 5, 3, 4 };
            int solid_neighbor = -1;
            for (int index = 0; index < 4; ++index) {
                const int face = kHorizontal[index];
                const int nx = x + kFaceDx[face];
                const int ny = y + kFaceDy[face];
                const int nz = z + kFaceDz[face];
                if (room_is_chest(feature, current(pass, nx, ny, nz))) {
                    return feature.chests[0];
                }
                if (room_state_solid(pass, nx, ny, nz)) {
                    if (solid_neighbor >= 0) {
                        solid_neighbor = -1;
                        break;
                    }
                    solid_neighbor = index;
                }
            }
            if (solid_neighbor >= 0) {
                return feature.chests[static_cast<std::size_t>((solid_neighbor + 2) % 4)];
            }
            const auto solid_at = [&](int horizontal) {
                const int face = kHorizontal[horizontal];
                return room_state_solid(pass, x + kFaceDx[face], y + kFaceDy[face],
                    z + kFaceDz[face]);
            };
            int lock = 0;
            if (solid_at(lock)) {
                lock = (lock + 2) % 4;
            }
            if (solid_at(lock)) {
                lock = (lock + 1) % 4;
            }
            if (solid_at(lock)) {
                lock = (lock + 2) % 4;
            }
            return feature.chests[static_cast<std::size_t>(lock)];
        }

        // A monster room: verify a solid floor and ceiling and one to five openings on the
        // outer wall, clear the interior, build the cobble and mossy walls, place up to two
        // chests against a single wall, then put the spawner at the anchor.
        void monster_room(Pass& pass, const RoomFeature& feature, RandomSource& random,
            int x, int y, int z) const {
            const DecorationView& view = *pass.view;
            const int half_x = random.next_legacy_int(2) + 2;
            const int min_x = -half_x - 1;
            const int max_x = half_x + 1;
            const int half_z = random.next_legacy_int(2) + 2;
            const int min_z = -half_z - 1;
            const int max_z = half_z + 1;
            int holes = 0;
            for (int dx = min_x; dx <= max_x; ++dx) {
                for (int dy = -1; dy <= 4; ++dy) {
                    for (int dz = min_z; dz <= max_z; ++dz) {
                        const bool solid = room_state_solid(pass, x + dx, y + dy, z + dz);
                        if ((dy == -1 || dy == 4) && !solid) {
                            return;
                        }
                        if ((dx == min_x || dx == max_x || dz == min_z || dz == max_z) &&
                            dy == 0 &&
                            is_air_state(pass, current(pass, x + dx, y, z + dz)) &&
                            is_air_state(pass, current(pass, x + dx, y + 1, z + dz))) {
                            ++holes;
                        }
                    }
                }
            }
            if (holes < 1 || holes > 5) {
                return;
            }
            for (int dx = min_x; dx <= max_x; ++dx) {
                for (int dy = 3; dy >= -1; --dy) {
                    for (int dz = min_z; dz <= max_z; ++dz) {
                        const int px = x + dx;
                        const int py = y + dy;
                        const int pz = z + dz;
                        const std::int32_t wall = current(pass, px, py, pz);
                        if (dx == min_x || dy == -1 || dz == min_z || dx == max_x ||
                            dy == 4 || dz == max_z) {
                            if (py >= view.min_y &&
                                !room_state_solid(pass, px, py - 1, pz)) {
                                if (writable(pass, px, py, pz)) {
                                    write(pass, px, py, pz, feature.cave_air);
                                }
                            }
                            else if (room_state_solid(pass, px, py, pz) &&
                                !room_is_chest(feature, wall)) {
                                if (dy == -1 && random.next_legacy_int(4) != 0) {
                                    room_safe_set(pass, feature, px, py, pz,
                                        feature.mossy_cobblestone);
                                }
                                else {
                                    room_safe_set(pass, feature, px, py, pz,
                                        feature.cobblestone);
                                }
                            }
                        }
                        else if (!room_is_chest(feature, wall) && wall != feature.spawner) {
                            room_safe_set(pass, feature, px, py, pz, feature.cave_air);
                        }
                    }
                }
            }
            for (int chest_try = 0; chest_try < 2; ++chest_try) {
                for (int attempt = 0; attempt < 3; ++attempt) {
                    const int cx = x + random.next_legacy_int(half_x * 2 + 1) - half_x;
                    const int cy = y;
                    const int cz = z + random.next_legacy_int(half_z * 2 + 1) - half_z;
                    if (!is_air_state(pass, current(pass, cx, cy, cz))) {
                        continue;
                    }
                    int walls = 0;
                    static constexpr int kHorizontal[4] = { 2, 5, 3, 4 };
                    for (int index = 0; index < 4; ++index) {
                        const int face = kHorizontal[index];
                        if (room_state_solid(pass, cx + kFaceDx[face], cy + kFaceDy[face],
                                cz + kFaceDz[face])) {
                            ++walls;
                        }
                    }
                    if (walls == 1) {
                        const int chest_state = room_reoriented_chest(pass, feature, cx, cy, cz);
                        room_safe_set(pass, feature, cx, cy, cz, chest_state);
                        break;
                    }
                }
            }
            if (room_safe_set(pass, feature, x, y, z, feature.spawner)) {
                // The game picks the spawner mob after the spawner write succeeds.
                (void)random.next_legacy_int(4);
            }
        }

        // Underwater magma: find the floor below the anchor water column, then test every
        // cell of a box around the floor. The chance roll runs for every cell; a cell is
        // filled when it is solid rock whose faces toward the water are all covered.
        void underwater_magma(Pass& pass, const MagmaFeature& feature, RandomSource& random,
            int x, int y, int z) const {
            if (current(pass, x, y, z) != pass.view->water) {
                return;
            }
            int floor_y = y;
            int step = 1;
            for (; step < feature.floor_search_range &&
                current(pass, x, floor_y, z) == pass.view->water; ++step) {
                --floor_y;
            }
            if (current(pass, x, floor_y, z) == pass.view->water) {
                return;
            }
            const auto full_solid = [&](int px, int py, int pz) {
                const std::int32_t state = current(pass, px, py, pz);
                return state >= 0 && pass.floor_tag != nullptr &&
                    pass.floor_tag->find(state) != pass.floor_tag->end();
            };
            const int reach = feature.placement_radius;
            for (int dz = -reach; dz <= reach; ++dz) {
                for (int dy = -reach; dy <= reach; ++dy) {
                    for (int dx = -reach; dx <= reach; ++dx) {
                        const int px = x + dx;
                        const int py = floor_y + dy;
                        const int pz = z + dz;
                        if (!(random.next_legacy_float() <
                            feature.probability_per_valid_position)) {
                            continue;
                        }
                        const std::int32_t here = current(pass, px, py, pz);
                        if (here < 0 || here == pass.view->water ||
                            is_air_state(pass, here)) {
                            continue;
                        }
                        if (full_solid(px, py - 1, pz) && full_solid(px - 1, py, pz) &&
                            full_solid(px + 1, py, pz) && full_solid(px, py, pz - 1) &&
                            full_solid(px, py, pz + 1)) {
                            if (writable(pass, px, py, pz)) {
                                write(pass, px, py, pz, feature.magma);
                            }
                        }
                    }
                }
            }
        }

        // A vine: an air cell grows a single vine face on the first acceptable neighbour in
        // the game's direction order, skipping the down face.
        void vine(Pass& pass, const VineFeature& feature, RandomSource& random, int x, int y,
            int z) const {
            (void)random;
            if (!is_air_state(pass, current(pass, x, y, z))) {
                return;
            }
            for (int face = 1; face < 6; ++face) {
                const std::int32_t neighbor = current(pass, x + kFaceDx[face],
                    y + kFaceDy[face], z + kFaceDz[face]);
                if (neighbor >= 0 && pass.floor_tag != nullptr &&
                    pass.floor_tag->find(neighbor) != pass.floor_tag->end()) {
                    if (writable(pass, x, y, z)) {
                        write(pass, x, y, z, feature.states[static_cast<std::size_t>(face)]);
                    }
                    return;
                }
            }
        }

        // A lake: carve the merged ellipsoid spots into the rock. The boundary ring must
        // keep its lid above the lava and its rock below the waterline, then the spots
        // become lava or cave air and the surrounding solid ring becomes stone.
        bool lake(Pass& pass, const LakeFeature& feature, RandomSource& random, int x, int y,
            int z) const {
            const DecorationView& view = *pass.view;
            if (y <= view.min_y + 4) {
                return false;
            }
            const int base_x = x - 8;
            const int base_y = y - 4;
            const int base_z = z - 8;
            bool grid[2048] = {};
            const auto cell = [&grid](int xx, int zz, int yy) -> bool& {
                return grid[(xx * 16 + zz) * 8 + yy];
            };
            const int spots = random.next_legacy_int(4) + 4;
            for (int spot = 0; spot < spots; ++spot) {
                const double xr = random.next_legacy_double() * 6.0 + 3.0;
                const double yr = random.next_legacy_double() * 4.0 + 2.0;
                const double zr = random.next_legacy_double() * 6.0 + 3.0;
                const double xp = random.next_legacy_double() * (16.0 - xr - 2.0) + 1.0 + xr / 2.0;
                const double yp = random.next_legacy_double() * (8.0 - yr - 4.0) + 2.0 + yr / 2.0;
                const double zp = random.next_legacy_double() * (16.0 - zr - 2.0) + 1.0 + zr / 2.0;
                for (int xx = 1; xx < 15; ++xx) {
                    for (int zz = 1; zz < 15; ++zz) {
                        for (int yy = 1; yy < 7; ++yy) {
                            const double xd = (xx - xp) / (xr / 2.0);
                            const double yd = (yy - yp) / (yr / 2.0);
                            const double zd = (zz - zp) / (zr / 2.0);
                            if (xd * xd + yd * yd + zd * zd < 1.0) {
                                cell(xx, zz, yy) = true;
                            }
                        }
                    }
                }
            }
            const std::int32_t fluid = feature.fluid;
            const auto edge_cell = [&cell](int xx, int zz, int yy) {
                return !cell(xx, zz, yy) &&
                    ((xx < 15 && cell(xx + 1, zz, yy)) ||
                     (xx > 0 && cell(xx - 1, zz, yy)) ||
                     (zz < 15 && cell(xx, zz + 1, yy)) ||
                     (zz > 0 && cell(xx, zz - 1, yy)) ||
                     (yy < 7 && cell(xx, zz, yy + 1)) ||
                     (yy > 0 && cell(xx, zz, yy - 1)));
            };
            const auto is_liquid = [&view](std::int32_t state) {
                return state == view.water || state == view.lava;
            };
            const auto is_solid = [&pass](std::int32_t state) {
                return state >= 0 && pass.floor_tag != nullptr &&
                    pass.floor_tag->find(state) != pass.floor_tag->end();
            };
            for (int xx = 0; xx < 16; ++xx) {
                for (int zz = 0; zz < 16; ++zz) {
                    for (int yy = 0; yy < 8; ++yy) {
                        if (!edge_cell(xx, zz, yy)) {
                            continue;
                        }
                        const int px = base_x + xx;
                        const int py = base_y + yy;
                        const int pz = base_z + zz;
                        const std::int32_t state = current(pass, px, py, pz);
                        if (yy >= 4 && is_liquid(state)) {
                            return false;
                        }
                        if (yy < 4 && !is_solid(state) && state != fluid) {
                            return false;
                        }
                        if (!feature.can_place_feature.matches(pass, px, py, pz)) {
                            return false;
                        }
                    }
                }
            }
            for (int xx = 0; xx < 16; ++xx) {
                for (int zz = 0; zz < 16; ++zz) {
                    for (int yy = 0; yy < 8; ++yy) {
                        if (!cell(xx, zz, yy)) {
                            continue;
                        }
                        const int px = base_x + xx;
                        const int py = base_y + yy;
                        const int pz = base_z + zz;
                        if (!feature.can_replace_with_air_or_fluid.matches(pass, px, py, pz)) {
                            continue;
                        }
                        if (writable(pass, px, py, pz)) {
                            write(pass, px, py, pz, yy >= 4 ? feature.cave_air : fluid);
                        }
                    }
                }
            }
            if (!feature.barrier_air) {
                for (int xx = 0; xx < 16; ++xx) {
                    for (int zz = 0; zz < 16; ++zz) {
                        for (int yy = 0; yy < 8; ++yy) {
                            if (!edge_cell(xx, zz, yy)) {
                                continue;
                            }
                            if (!(yy < 4 || random.next_legacy_int(2) != 0)) {
                                continue;
                            }
                            const int px = base_x + xx;
                            const int py = base_y + yy;
                            const int pz = base_z + zz;
                            if (!is_solid(current(pass, px, py, pz)) ||
                                !feature.can_replace_with_barrier.matches(pass, px, py, pz)) {
                                continue;
                            }
                            if (writable(pass, px, py, pz)) {
                                write(pass, px, py, pz, feature.barrier);
                            }
                        }
                    }
                }
            }
            if (feature.water_fluid && feature.ice >= 0) {
                for (int xx = 0; xx < 16; ++xx) {
                    for (int zz = 0; zz < 16; ++zz) {
                        const int px = base_x + xx;
                        const int py = base_y + 4;
                        const int pz = base_z + zz;
                        const int biome = view.biome_at ? view.biome_at(px, py, pz) : -1;
                        if (biome < 0 ||
                            freeze_warm_enough_to_rain(biome, px, py, pz, view) ||
                            current(pass, px, py, pz) != view.water ||
                            !feature.can_replace_with_air_or_fluid.matches(pass, px, py, pz)) {
                            continue;
                        }
                        if (writable(pass, px, py, pz)) {
                            write(pass, px, py, pz, feature.ice);
                        }
                    }
                }
            }
            return true;
        }

        // A forest rock: walk down until the cell below accepts the mound, then grow up to
        // three overlapping rounded clumps and drift to the next clump.
        void forest_rock(Pass& pass, const ForestFeature& feature, RandomSource& random,
            int x, int y, int z) const {
            const DecorationView& view = *pass.view;
            int cy = y;
            while (cy > view.min_y + 3 &&
                !feature.can_place_on.matches(pass, x, cy - 1, z)) {
                --cy;
            }
            if (cy <= view.min_y + 3) {
                return;
            }
            for (int clump = 0; clump < 3; ++clump) {
                const int xr = random.next_legacy_int(2);
                const int yr = random.next_legacy_int(2);
                const int zr = random.next_legacy_int(2);
                const float radius = static_cast<float>(xr + yr + zr) * 0.333F + 0.5F;
                for (int dz = -zr; dz <= zr; ++dz) {
                    for (int dy = -yr; dy <= yr; ++dy) {
                        for (int dx = -xr; dx <= xr; ++dx) {
                            if (dx * dx + dy * dy + dz * dz <=
                                static_cast<double>(radius * radius)) {
                                const int px = x + dx;
                                const int py = cy + dy;
                                const int pz = z + dz;
                                if (writable(pass, px, py, pz)) {
                                    write(pass, px, py, pz, feature.state);
                                }
                            }
                        }
                    }
                }
                x += -1 + random.next_legacy_int(2);
                cy += -random.next_legacy_int(2);
                z += -1 + random.next_legacy_int(2);
            }
        }

        // A blue ice blob: starts at water beside packed ice, stamps one blue ice block and
        // runs a short random growth where each cell touching blue ice joins it.
        void blue_ice(Pass& pass, const IceFeature& feature, RandomSource& random, int x, int y,
            int z) const {
            const DecorationView& view = *pass.view;
            if (y > view.sea_level - 1) {
                return;
            }
            if (current(pass, x, y, z) != feature.water &&
                current(pass, x, y - 1, z) != feature.water) {
                return;
            }
            bool packed_near = false;
            for (int face = 1; face < 6; ++face) {
                if (current(pass, x + kFaceDx[face], y + kFaceDy[face],
                    z + kFaceDz[face]) == feature.packed_ice) {
                    packed_near = true;
                    break;
                }
            }
            if (!packed_near) {
                return;
            }
            if (writable(pass, x, y, z)) {
                write(pass, x, y, z, feature.blue_ice);
            }
            for (int i = 0; i < 200; ++i) {
                const int y_off = random.next_legacy_int(5) - random.next_legacy_int(6);
                int xz_diff = 3;
                if (y_off < 2) {
                    xz_diff += y_off / 2;
                }
                if (xz_diff < 1) {
                    continue;
                }
                const int dx = random.next_legacy_int(xz_diff) - random.next_legacy_int(xz_diff);
                const int dz = random.next_legacy_int(xz_diff) - random.next_legacy_int(xz_diff);
                const int px = x + dx;
                const int py = y + y_off;
                const int pz = z + dz;
                const std::int32_t state = current(pass, px, py, pz);
                if (state != pass.view->air && state != feature.water &&
                    state != feature.packed_ice && state != feature.ice) {
                    continue;
                }
                for (int face = 0; face < 6; ++face) {
                    if (current(pass, px + kFaceDx[face], py + kFaceDy[face],
                        pz + kFaceDz[face]) == feature.blue_ice) {
                        if (writable(pass, px, py, pz)) {
                            write(pass, px, py, pz, feature.blue_ice);
                        }
                        break;
                    }
                }
            }
        }

        // A pointed speleothem grows from a base block that touches the anchor. The base
        // block sits above for a stalactite and below for a stalagmite; a patch of base
        // blocks spreads over the ground first, then the pointed column is written tipward.
        bool speleo_base(const PointedStates& pointed,
            const std::unordered_set<std::int32_t>& replaceable, std::int32_t state) const {
            return state >= 0 && (state == pointed.base ||
                replaceable.find(state) != replaceable.end());
        }

        bool speleo_pointed(const PointedStates& pointed, std::int32_t state) const {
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

        void grow_speleothem(Pass& pass, bool up, int x, int y, int z, int height,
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

        void speleothem(Pass& pass, const SpeleothemFeature& feature, RandomSource& random,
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

        void speleothem_selector(Pass& pass, const SelectorFeature& feature,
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

        struct ScannedColumn {
            bool has_floor = false;
            bool has_ceiling = false;
            int floor = 0;
            int ceiling = 0;
        };

        template <typename Inside, typename Edge>
        bool scan_column(Pass& pass, int x, int y, int z, int range, const Inside& inside,
            const Edge& edge, ScannedColumn& out) const {
            const std::int32_t start_state = current(pass, x, y, z);
            if (!inside(start_state)) {
                return false;
            }
            out = ScannedColumn{};
            int cursor = y;
            std::int32_t state = start_state;
            for (int i = 1; i < range; ++i) {
                if (!inside(state)) {
                    break;
                }
                ++cursor;
                state = current(pass, x, cursor, z);
            }
            if (edge(state)) {
                out.has_ceiling = true;
                out.ceiling = cursor;
            }
            cursor = y;
            state = start_state;
            for (int i = 1; i < range; ++i) {
                if (!inside(state)) {
                    break;
                }
                --cursor;
                state = current(pass, x, cursor, z);
            }
            if (edge(state)) {
                out.has_floor = true;
                out.floor = cursor;
            }
            return true;
        }

        static float mth_clamped_map_float(float value, float from_min, float from_max,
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

        static double mth_clamped_map_double(double value, double from_min,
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

        static double speleothem_height_curve(double xz_distance, double speleothem_radius,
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

        double cluster_chance(int x_radius, int z_radius, int dx, int dz,
            const SpeleothemClusterFeature& feature) const {
            const int x_edge = x_radius - std::abs(dx);
            const int z_edge = z_radius - std::abs(dz);
            const int distance = std::min(x_edge, z_edge);
            return static_cast<double>(mth_clamped_map_float(
                static_cast<float>(distance), 0.0f,
                static_cast<float>(feature.max_dist_edge), feature.chance_at_max, 1.0f));
        }

        int cluster_speleo_height(RandomSource& random, int dx, int dz, float density,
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

        int cluster_max_height(const SpeleothemClusterFeature& feature,
            const ScannedColumn& scanned, int cluster_height) const {
            if (feature.placement_mode != 0 && scanned.has_floor && scanned.has_ceiling) {
                return std::min(cluster_height, scanned.ceiling - scanned.floor - 1);
            }
            return cluster_height;
        }

        void cluster_replace_with_base(Pass& pass, const SpeleothemClusterFeature& feature,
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

        bool cluster_adjacent_water(const Pass& pass, int x, int y, int z) const {
            const std::int32_t state = current(pass, x, y, z);
            if (state < 0) {
                return false;
            }
            return state_in_tag("minecraft:base_stone_overworld", state) ||
                state == pass.view->water;
        }

        bool cluster_can_place_pool(const Pass& pass,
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

        template <typename CanPlace>
        int cluster_available_height(const Pass& pass, int x, int y, int z, bool up,
            int desired, const CanPlace& can_place) const {
            int available = 0;
            int py = y;
            while (available < desired && can_place(current(pass, x, py, z))) {
                ++available;
                py += up ? 1 : -1;
            }
            return available;
        }

        template <typename CanPlace, typename ValidEdge>
        void cluster_column(Pass& pass, const SpeleothemClusterFeature& feature,
            RandomSource& random, int pos_x, int pos_y, int pos_z, int dx, int dz,
            float wetness, double chance, int cluster_height, float density,
            const CanPlace& can_place, const ValidEdge& valid_edge) const {
            ScannedColumn scanned;
            if (!scan_column(pass, pos_x, pos_y, pos_z, feature.search_range, can_place,
                valid_edge, scanned)) {
                return;
            }
            ScannedColumn placement;
            placement.floor = scanned.floor;
            placement.has_floor = scanned.has_floor && feature.placement_mode != 2;
            placement.ceiling = scanned.ceiling;
            placement.has_ceiling = scanned.has_ceiling && feature.placement_mode != 1;
            if (!placement.has_ceiling && !placement.has_floor) {
                return;
            }
            const bool has_ceiling = placement.has_ceiling;
            const int ceiling_y = placement.ceiling;
            bool has_floor = placement.has_floor;
            int floor_y = placement.floor;
            const bool want_pool = random.next_legacy_float() < wetness;
            if (want_pool && has_floor &&
                cluster_can_place_pool(pass, feature, pos_x, floor_y, pos_z)) {
                const int base_floor_y = floor_y;
                floor_y = base_floor_y - 1;
                if (writable(pass, pos_x, base_floor_y, pos_z)) {
                    write(pass, pos_x, base_floor_y, pos_z, pass.view->water);
                }
            }
            const bool want_stalactite = random.next_legacy_double() < chance;
            int stalactite_height = 0;
            if (has_ceiling && want_stalactite &&
                current(pass, pos_x, ceiling_y, pos_z) != pass.view->lava) {
                const int thickness = feature.layer_thickness.sample(random);
                cluster_replace_with_base(pass, feature, pos_x, ceiling_y, pos_z,
                    thickness, true);
                int max_height = cluster_max_height(feature, scanned, cluster_height);
                if (feature.placement_mode == 0 && has_floor) {
                    max_height = std::min(cluster_height, ceiling_y - floor_y);
                }
                stalactite_height = cluster_speleo_height(random, dx, dz, density,
                    max_height, feature);
            }
            const bool want_stalagmite = random.next_legacy_double() < chance;
            int stalagmite_height = 0;
            if (has_floor && want_stalagmite &&
                current(pass, pos_x, floor_y, pos_z) != pass.view->lava) {
                const int thickness = feature.layer_thickness.sample(random);
                cluster_replace_with_base(pass, feature, pos_x, floor_y, pos_z,
                    thickness, false);
                if (has_ceiling) {
                    const int diff = random.next_legacy_int(
                        feature.max_height_diff + feature.max_height_diff + 1) -
                        feature.max_height_diff;
                    stalagmite_height = std::max(0, stalactite_height + diff);
                }
                else {
                    const int max_height = cluster_max_height(feature, scanned,
                        cluster_height);
                    stalagmite_height = cluster_speleo_height(random, dx, dz, density,
                        max_height, feature);
                }
            }
            int actual_stalactite = stalactite_height;
            int actual_stalagmite = stalagmite_height;
            if (has_ceiling && has_floor &&
                ceiling_y - stalactite_height <= floor_y + stalagmite_height) {
                const int lowest = std::max(ceiling_y - stalactite_height, floor_y + 1);
                const int highest = std::min(floor_y + stalagmite_height,
                    ceiling_y - 1);
                const int actual_bottom = random.next_legacy_int(
                    highest - lowest + 2) + lowest;
                const int actual_top = actual_bottom - 1;
                actual_stalactite = ceiling_y - actual_bottom;
                actual_stalagmite = actual_top - floor_y;
            }
            if (has_ceiling) {
                actual_stalactite = cluster_available_height(pass, pos_x,
                    ceiling_y - 1, pos_z, false, actual_stalactite, can_place);
            }
            if (has_floor) {
                actual_stalagmite = cluster_available_height(pass, pos_x, floor_y + 1,
                    pos_z, true, actual_stalagmite, can_place);
            }
            const bool column_has_height = has_floor && has_ceiling;
            const int column_height = column_has_height ? ceiling_y - floor_y - 1 : 0;
            const bool merge_tips = random.next_legacy_boolean() &&
                actual_stalactite > 0 && actual_stalagmite > 0 &&
                column_has_height &&
                actual_stalactite + actual_stalagmite == column_height;
            if (has_ceiling) {
                grow_speleothem(pass, false, pos_x, ceiling_y - 1, pos_z,
                    actual_stalactite, merge_tips, feature.pointed, feature.replaceable,
                    feature.transform_attached);
            }
            if (has_floor) {
                grow_speleothem(pass, true, pos_x, floor_y + 1, pos_z,
                    actual_stalagmite, merge_tips, feature.pointed, feature.replaceable,
                    feature.transform_attached);
            }
        }

        void speleothem_cluster(Pass& pass, const SpeleothemClusterFeature& feature,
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

        struct LargeSpeleothemShape {
            bool pointing_up = false;
            int root_x = 0;
            int root_y = 0;
            int root_z = 0;
            int radius = 0;
            double bluntness = 0.0;
            double scale = 0.0;
        };

        struct WindOffset {
            int origin_y = 0;
            bool active = false;
            double x = 0.0;
            double z = 0.0;
            int max_offset = 0;

            void apply(int px, int py, int pz, int& out_x, int& out_z) const {
                if (!active) {
                    out_x = px;
                    out_z = pz;
                    return;
                }
                const int dy = origin_y - py;
                const int dx = static_cast<int>(std::floor(x *
                    static_cast<double>(dy)));
                const int dz = static_cast<int>(std::floor(z *
                    static_cast<double>(dy)));
                out_x = px + std::clamp(dx, -max_offset, max_offset);
                out_z = pz + std::clamp(dz, -max_offset, max_offset);
            }
        };

        static bool large_suitable(const LargeSpeleothemShape& shape,
            const LargeSpeleothemFeature& feature) {
            return shape.radius >= feature.min_radius_for_wind &&
                shape.bluntness >= static_cast<double>(feature.min_bluntness_for_wind);
        }

        static int large_height_at(const LargeSpeleothemShape& shape,
            float check_radius) {
            return static_cast<int>(speleothem_height_curve(
                static_cast<double>(check_radius), static_cast<double>(shape.radius),
                shape.scale, shape.bluntness));
        }

        bool large_circle_embedded(const Pass& pass, int cx, int cy, int cz,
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

        bool large_move_back(Pass& pass, const LargeSpeleothemShape& shape,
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

        void large_place_blocks(Pass& pass, const LargeSpeleothemFeature& feature,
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

        void large_speleothem(Pass& pass, const LargeSpeleothemFeature& feature,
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

        void spike(Pass& pass, const SpikeFeature& feature, RandomSource& random, int x, int y,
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

        bool iceberg_state(const IcebergFeature& feature, std::int32_t state) const {
            return state == feature.packed_ice || state == feature.blue_ice ||
                state == feature.snow_block;
        }

        double iceberg_ellipse_distance(int xo, int zo, int ox, int oz, int a, int c,
            double angle) const {
            const double dx = static_cast<double>(xo - ox);
            const double dz = static_cast<double>(zo - oz);
            return std::pow((dx * std::cos(angle) - dz * std::sin(angle)) /
                static_cast<double>(a), 2.0) +
                std::pow((dx * std::sin(angle) + dz * std::cos(angle)) /
                    static_cast<double>(c), 2.0) - 1.0;
        }

        double iceberg_circle_distance(int xo, int zo, int radius,
            RandomSource& random) const {
            const float offset = 10.0f * std::clamp(random.next_legacy_float(), 0.2f, 0.8f) /
                static_cast<float>(radius);
            return static_cast<double>(offset) +
                std::pow(static_cast<double>(xo), 2.0) +
                std::pow(static_cast<double>(zo), 2.0) -
                std::pow(static_cast<double>(radius), 2.0);
        }

        int iceberg_radius_round(RandomSource& random, int y_off, int height,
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

        int iceberg_radius_ellipse(int y_off, int height, int width) const {
            const float k = 1.0f;
            const float scale = (1.0f - static_cast<float>(std::pow(
                static_cast<double>(y_off), 2.0)) /
                (static_cast<float>(height) * k)) * static_cast<float>(width);
            return static_cast<int>(std::ceil(scale / 2.0f));
        }

        int iceberg_radius_steep(RandomSource& random, int y_off, int height,
            int width) const {
            const float k = 1.0f + random.next_legacy_float() / 2.0f;
            const float scale = (1.0f - static_cast<float>(y_off) /
                (static_cast<float>(height) * k)) * static_cast<float>(width);
            return static_cast<int>(std::ceil(scale / 2.0f));
        }

        int iceberg_ellipse_c(int y_off, int height, int shape_c) const {
            int c = shape_c;
            if (y_off > 0 && height - y_off <= 3) {
                c = shape_c - (4 - (height - y_off));
            }
            return c;
        }

        void iceberg_block(Pass& pass, const IcebergFeature& feature, RandomSource& random,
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

        void iceberg_smooth(Pass& pass, const IcebergFeature& feature, int ox, int oy, int oz,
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

        void iceberg_carve(Pass& pass, const IcebergFeature& feature, int radius, int y_off,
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

        void iceberg_cutout(Pass& pass, const IcebergFeature& feature, RandomSource& random,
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

        void iceberg(Pass& pass, const IcebergFeature& feature, RandomSource& random, int x,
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

        static std::int64_t column_key(int x, int z) {
            return static_cast<std::int64_t>(
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
                static_cast<std::uint32_t>(z));
        }

        static const std::array<std::array<int, 2>, 4>& crevasse_directions() {
            static const std::array<std::array<int, 2>, 4> directions = {
                { { 0, -1 }, { 1, 0 }, { 0, 1 }, { -1, 0 } }
            };
            return directions;
        }

        const CrevasseColumn* find_crevasse_column(
            const std::unordered_map<std::int64_t, CrevasseColumn>& columns, int x, int z) const {
            const auto found = columns.find(column_key(x, z));
            return found == columns.end() ? nullptr : &found->second;
        }

        bool find_crevasse_surface(const Pass& pass, const CrevasseFeature& feature, int x,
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

        bool crevasse_has_steep_neighbor(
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

        void crevasse_remove_disconnected(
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

        void crevasse_append_branch(const CrevasseFeature& feature,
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

        bool crevasse_exposes_side_liquid(const Pass& pass, int x, int y, int z) const {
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

        void crevasse_seal_sides(const CrevasseFeature& feature,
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

        void crevasse_carve_column(const CrevasseFeature& feature,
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

        void crevasse(Pass& pass, const CrevasseFeature& feature, RandomSource& random, int x,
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

        // A delta: rolls the rim flag, the rim offsets and the two radii, then walks the box
        // around the anchor in order of Manhattan depth and x. A cell needs air above and a
        // solid neighbour on every other face; it takes the rim, and the shifted cell takes
        // the contents when its own test passes.
        void delta(Pass& pass, const DeltaFeature& feature, RandomSource& random, int x, int y,
            int z) const {
            const bool spawn_rim = random.next_legacy_double() < 0.9;
            const int rim_x = spawn_rim ? feature.rim_size.sample(random) : 0;
            const int rim_z = spawn_rim ? feature.rim_size.sample(random) : 0;
            const bool has_rim = spawn_rim && rim_x != 0 && rim_z != 0;
            const int radius_x = feature.size.sample(random);
            const int radius_z = feature.size.sample(random);
            const int limit = std::max(radius_x, radius_z);
            for (int depth = 0; depth <= limit; ++depth) {
                const int max_x = std::min(radius_x, depth);
                for (int dx = -max_x; dx <= max_x; ++dx) {
                    const int dz = depth - std::abs(dx);
                    if (dz > radius_z) {
                        continue;
                    }
                    const int sides = dz != 0 ? 2 : 1;
                    for (int mirror = 0; mirror < sides; ++mirror) {
                        const int px = x + dx;
                        const int pz = z + (mirror == 0 ? dz : -dz);
                        if (!delta_clear(pass, feature, px, y, pz)) {
                            continue;
                        }
                        if (has_rim && writable(pass, px, y, pz)) {
                            write(pass, px, y, pz, feature.rim);
                        }
                        const int ox = px + rim_x;
                        const int oz = pz + rim_z;
                        if (delta_clear(pass, feature, ox, y, oz) &&
                            writable(pass, ox, y, oz)) {
                            write(pass, ox, y, oz, feature.contents);
                        }
                    }
                }
            }
        }

        bool delta_clear(const Pass& pass, const DeltaFeature& feature, int x, int y,
            int z) const {
            const std::int32_t state = current(pass, x, y, z);
            if (state == feature.contents ||
                feature.cannot_replace.find(state) != feature.cannot_replace.end()) {
                return false;
            }
            for (int face = 0; face < 6; ++face) {
                const std::int32_t neighbour = current(pass,
                    x + kFaceDx[face], y + kFaceDy[face], z + kFaceDz[face]);
                const bool air = neighbour >= 0 && is_air_state(pass, neighbour);
                if (face == 1) {
                    if (!air) {
                        return false;
                    }
                }
                else if (air) {
                    return false;
                }
            }
            return true;
        }

        bool layer_empty(const Pass& pass, std::int32_t state) const {
            return state < 0 || is_air_state(pass, state) ||
                state == pass.view->water || state == pass.view->lava;
        }

        // The y of the given ground layer at a column for the every-layer count, or the
        // largest int when the column has no such layer left.
        int layer_ground_y(const Pass& pass, int x, int start_y, int z, int layer) const {
            const DecorationView& view = *pass.view;
            int current_y = std::clamp(start_y, view.min_y + 1, view.world_top - 1);
            std::int32_t block_above = current(pass, x, current_y, z);
            int current_layer = 0;
            for (int y = current_y; y >= view.min_y + 1; --y) {
                const std::int32_t block_below = current(pass, x, y - 1, z);
                if (!layer_empty(pass, block_below) && layer_empty(pass, block_above) &&
                    block_below != bedrock_) {
                    if (current_layer == layer) {
                        return y;
                    }
                    ++current_layer;
                }
                block_above = block_below;
            }
            return std::numeric_limits<int>::max();
        }

        bool fungus_replaceable(const Pass& pass, const HugeFungusFeature& feature, int x,
            int y, int z, bool check_predicate) const {
            const std::int32_t state = current(pass, x, y, z);
            if (state >= 0) {
                const auto tag = tags_.find("minecraft:replaceable");
                if (tag != tags_.end() && tag->second.find(state) != tag->second.end()) {
                    return true;
                }
            }
            return check_predicate && feature.replaceable.matches(pass, x, y, z);
        }

        void huge_fungus_weeping_vines(Pass& pass, const HugeFungusFeature& feature,
            RandomSource& random, int x, int y, int z) const {
            int py = y - 1;
            if (!is_air_state(pass, current(pass, x, py, z))) {
                return;
            }
            int goal = 1 + random.next_legacy_int(5);
            if (random.next_legacy_int(7) == 0) {
                goal *= 2;
            }
            for (int height = 0; height <= goal; ++height) {
                if (is_air_state(pass, current(pass, x, py, z))) {
                    if (height == goal ||
                        !is_air_state(pass, current(pass, x, py - 1, z))) {
                        const std::int32_t head =
                            feature.weeping_head[random.next_legacy_int(3)];
                        if (writable(pass, x, py, z)) {
                            write(pass, x, py, z, head);
                        }
                        break;
                    }
                    if (writable(pass, x, py, z)) {
                        write(pass, x, py, z, feature.weeping_plant);
                    }
                }
                --py;
            }
        }

        void huge_fungus_hat_block(Pass& pass, const HugeFungusFeature& feature,
            RandomSource& random, int x, int y, int z, float decor_probability,
            float hat_probability, float vines_probability) const {
            if (random.next_legacy_float() < decor_probability) {
                if (writable(pass, x, y, z)) {
                    write(pass, x, y, z, feature.decor);
                }
            }
            else if (random.next_legacy_float() < hat_probability) {
                if (writable(pass, x, y, z)) {
                    write(pass, x, y, z, feature.hat);
                }
                if (random.next_legacy_float() < vines_probability) {
                    huge_fungus_weeping_vines(pass, feature, random, x, y, z);
                }
            }
        }

        void huge_fungus_hat_drop(Pass& pass, const HugeFungusFeature& feature,
            RandomSource& random, int x, int y, int z, bool place_vines) const {
            if (current(pass, x, y - 1, z) == feature.hat) {
                if (writable(pass, x, y, z)) {
                    write(pass, x, y, z, feature.hat);
                }
            }
            else if (static_cast<double>(random.next_legacy_float()) < 0.15) {
                if (writable(pass, x, y, z)) {
                    write(pass, x, y, z, feature.hat);
                }
                if (place_vines && random.next_legacy_int(11) == 0) {
                    huge_fungus_weeping_vines(pass, feature, random, x, y, z);
                }
            }
        }

        // A huge fungus: on a valid base block below the anchor it rolls the stem height, the
        // rare doubled and thick rolls, grows the stem cells, then the layered hat with its
        // decor, hat and hanging vine rolls.
        void huge_fungus(Pass& pass, const HugeFungusFeature& feature, RandomSource& random,
            int x, int y, int z) const {
            const DecorationView& view = *pass.view;
            if (current(pass, x, y - 1, z) != feature.valid_base) {
                return;
            }
            int total_height = 4 + random.next_legacy_int(10);
            if (random.next_legacy_int(12) == 0) {
                total_height *= 2;
            }
            if (!feature.planted &&
                y + total_height + 1 >= view.world_top - view.min_y) {
                return;
            }
            const bool is_huge = !feature.planted && random.next_legacy_float() < 0.06f;
            if (writable(pass, x, y, z)) {
                write(pass, x, y, z, view.air);
            }
            const int stem_radius = is_huge ? 1 : 0;
            for (int dx = -stem_radius; dx <= stem_radius; ++dx) {
                for (int dz = -stem_radius; dz <= stem_radius; ++dz) {
                    const bool corner = is_huge && std::abs(dx) == stem_radius &&
                        std::abs(dz) == stem_radius;
                    for (int dy = 0; dy < total_height; ++dy) {
                        const int px = x + dx;
                        const int py = y + dy;
                        const int pz = z + dz;
                        if (!fungus_replaceable(pass, feature, px, py, pz, true)) {
                            continue;
                        }
                        if (feature.planted) {
                            if (writable(pass, px, py, pz)) {
                                write(pass, px, py, pz, feature.stem);
                            }
                        }
                        else if (corner) {
                            if (random.next_legacy_float() < 0.1f &&
                                writable(pass, px, py, pz)) {
                                write(pass, px, py, pz, feature.stem);
                            }
                        }
                        else if (writable(pass, px, py, pz)) {
                            write(pass, px, py, pz, feature.stem);
                        }
                    }
                }
            }
            const bool place_vines = feature.place_vines;
            const int hat_height = std::min(
                random.next_legacy_int(1 + total_height / 3) + 5, total_height);
            const int hat_start = total_height - hat_height;
            for (int dy = hat_start; dy <= total_height; ++dy) {
                int radius = dy < total_height - random.next_legacy_int(3) ? 2 : 1;
                if (hat_height > 8 && dy < hat_start + 4) {
                    radius = 3;
                }
                if (is_huge) {
                    ++radius;
                }
                for (int dx = -radius; dx <= radius; ++dx) {
                    for (int dz = -radius; dz <= radius; ++dz) {
                        const bool edge_x = dx == -radius || dx == radius;
                        const bool edge_z = dz == -radius || dz == radius;
                        const bool inside = !edge_x && !edge_z && dy != total_height;
                        const bool corner = edge_x && edge_z;
                        const bool hat_bottom = dy < hat_start + 3;
                        const int px = x + dx;
                        const int py = y + dy;
                        const int pz = z + dz;
                        if (!fungus_replaceable(pass, feature, px, py, pz, false)) {
                            continue;
                        }
                        if (hat_bottom) {
                            if (!inside) {
                                huge_fungus_hat_drop(pass, feature, random, px, py, pz,
                                    place_vines);
                            }
                        }
                        else if (inside) {
                            huge_fungus_hat_block(pass, feature, random, px, py, pz, 0.1f,
                                0.2f, place_vines ? 0.1f : 0.0f);
                        }
                        else if (corner) {
                            huge_fungus_hat_block(pass, feature, random, px, py, pz, 0.01f,
                                0.7f, place_vines ? 0.083f : 0.0f);
                        }
                        else {
                            huge_fungus_hat_block(pass, feature, random, px, py, pz, 5.0e-4f,
                                0.98f, place_vines ? 0.07f : 0.0f);
                        }
                    }
                }
            }
        }

        // A huge mushroom cell is written only into air or a block in the mushroom
        // replaceable tag, and only inside the origin's write zone.
        void mushroom_set(Pass& pass, int x, int y, int z, std::int32_t state) const {
            const std::int32_t here = current(pass, x, y, z);
            if (here < 0) {
                return;
            }
            if (!is_air_state(pass, here) &&
                !state_in_tag("minecraft:replaceable_by_mushrooms", here)) {
                return;
            }
            if (writable(pass, x, y, z)) {
                write(pass, x, y, z, state);
            }
        }

        // The canopy radius the validity check tests: the brown cap checks its full
        // radius above the fourth layer, the red cap only the trunk column.
        int mushroom_valid_radius(const MushroomFeature& feature, int yo) const {
            if (!feature.brown) {
                return 0;
            }
            return yo <= 3 ? 0 : feature.foliage_radius;
        }

        bool mushroom_valid_position(const Pass& pass, const MushroomFeature& feature,
            int x, int y, int z, int height) const {
            const DecorationView& view = *pass.view;
            if (y < view.min_y + 1 || y + height + 1 > view.world_top - 1) {
                return false;
            }
            if (!feature.can_place_on.matches(pass, x, y - 1, z)) {
                return false;
            }
            for (int dy = 0; dy <= height; ++dy) {
                const int radius = mushroom_valid_radius(feature, dy);
                for (int dx = -radius; dx <= radius; ++dx) {
                    for (int dz = -radius; dz <= radius; ++dz) {
                        const std::int32_t state = current(pass, x + dx, y + dy, z + dz);
                        if (state >= 0 && !is_air_state(pass, state) &&
                            !state_in_tag("minecraft:leaves", state)) {
                            return false;
                        }
                    }
                }
            }
            return true;
        }

        void mushroom_cap_brown(Pass& pass, const MushroomFeature& feature, int x, int y,
            int z, int height) const {
            const int radius = feature.foliage_radius;
            for (int dx = -radius; dx <= radius; ++dx) {
                for (int dz = -radius; dz <= radius; ++dz) {
                    const bool min_x = dx == -radius;
                    const bool max_x = dx == radius;
                    const bool min_z = dz == -radius;
                    const bool max_z = dz == radius;
                    const bool x_edge = min_x || max_x;
                    const bool z_edge = min_z || max_z;
                    if (x_edge && z_edge) {
                        continue;
                    }
                    const bool west = min_x || (z_edge && dx == 1 - radius);
                    const bool east = max_x || (z_edge && dx == radius - 1);
                    const bool north = min_z || (x_edge && dz == 1 - radius);
                    const bool south = max_z || (x_edge && dz == radius - 1);
                    const int mask = 1 | (west ? 2 : 0) | (east ? 4 : 0) |
                        (north ? 8 : 0) | (south ? 16 : 0);
                    mushroom_set(pass, x + dx, y + height, z + dz, feature.cap[mask]);
                }
            }
        }

        void mushroom_cap_red(Pass& pass, const MushroomFeature& feature, int x, int y,
            int z, int height) const {
            const int inner = feature.foliage_radius;
            const int center = inner - 2;
            for (int dy = height - 3; dy <= height; ++dy) {
                const int radius = dy < height ? inner : inner - 1;
                for (int dx = -radius; dx <= radius; ++dx) {
                    for (int dz = -radius; dz <= radius; ++dz) {
                        const bool min_x = dx == -radius;
                        const bool max_x = dx == radius;
                        const bool min_z = dz == -radius;
                        const bool max_z = dz == radius;
                        const bool x_edge = min_x || max_x;
                        const bool z_edge = min_z || max_z;
                        if (dy < height && x_edge == z_edge) {
                            continue;
                        }
                        const int mask = (dy >= height - 1 ? 1 : 0) |
                            (dx < -center ? 2 : 0) | (dx > center ? 4 : 0) |
                            (dz < -center ? 8 : 0) | (dz > center ? 16 : 0);
                        mushroom_set(pass, x + dx, y + dy, z + dz, feature.cap[mask]);
                    }
                }
            }
        }

        // A huge mushroom: rolls the stem height with the rare doubled roll, checks the
        // canopy space over the configured ground, then builds the cap first and the stem
        // second, the way the game writes the cells.
        void huge_mushroom(Pass& pass, const MushroomFeature& feature, RandomSource& random,
            int x, int y, int z) const {
            int height = random.next_legacy_int(3) + 4;
            if (random.next_legacy_int(12) == 0) {
                height *= 2;
            }
            if (!mushroom_valid_position(pass, feature, x, y, z, height)) {
                return;
            }
            if (feature.brown) {
                mushroom_cap_brown(pass, feature, x, y, z, height);
            }
            else {
                mushroom_cap_red(pass, feature, x, y, z, height);
            }
            for (int dy = 0; dy < height; ++dy) {
                mushroom_set(pass, x, y + dy, z, feature.stem);
            }
        }

        // The mushroom island selector: one coin flip picks between the red and the brown
        // giant, then the chosen branch runs its own placement chain from the origin.
        void huge_mushroom_selector(Pass& pass, const MushroomSelectorFeature& feature,
            RandomSource& random, int x, int y, int z) const {
            const MushroomBranch& branch =
                random.next_legacy_boolean() ? feature.when_true : feature.when_false;
            static const std::vector<std::uint8_t> no_biomes;
            place_from(pass, branch.modifiers, no_biomes, random, x, y, z,
                [&](int px, int py, int pz) {
                    huge_mushroom(pass, branch.feature, random, px, py, pz);
                });
        }

        // An overlay runs its components in order at one origin, each through its own
        // placement chain; the random source is shared across the whole overlay.
        void overlay_feature(Pass& pass, const OverlayFeature& feature, RandomSource& random,
            int x, int y, int z) const {
            static const std::vector<std::uint8_t> no_biomes;
            for (const OverlayStep& step : feature.steps) {
                place_from(pass, step.modifiers, no_biomes, random, x, y, z,
                    [&](int px, int py, int pz) {
                        if (step.kind == OverlayStep::Kind::Column) {
                            patch_column(pass, step.column, random, px, py, pz);
                        }
                        else {
                            neighbor_spread(pass, step.spread, random, px, py, pz);
                        }
                    });
            }
        }

        // A sequence runs its inline placed features in order at the same origin and stops
        // at the first one that places nothing. A scattered ore and a single block always
        // count as placed when their write fits the zone.
        void sequence_feature(Pass& pass, const SequenceFeature& feature, RandomSource& random,
            int x, int y, int z) const {
            static const std::vector<std::uint8_t> no_biomes;
            for (const SequenceStep& step : feature.steps) {
                bool placed = false;
                place_from(pass, step.modifiers, no_biomes, random, x, y, z,
                    [&](int px, int py, int pz) {
                        if (step.kind == SequenceStep::Kind::Lake) {
                            placed |= lake(pass, step.lake, random, px, py, pz);
                        }
                        else if (step.kind == SequenceStep::Kind::SimpleBlock) {
                            if (writable(pass, px, py, pz)) {
                                write(pass, px, py, pz, step.state);
                                placed = true;
                            }
                        }
                        else if (step.ore.scattered) {
                            scattered_ore(pass, step.ore, random, px, py, pz);
                            placed = true;
                        }
                        else {
                            placed |= vein(pass, step.ore, random, px, py, pz);
                        }
                    });
                if (!placed) {
                    return;
                }
            }
        }

        // A fossil: roll the quarter turn and the template index, lower the base below the
        // lowest column of its footprint, reject the site when too many corners are open,
        // then process and write the base piece and the overlay piece in order. Each
        // template placement starts with its palette draw; an integrity step rolls one float
        // per cell and a protected step hides the cell when the world there is protected.
        void fossil_feature(Pass& pass, const FossilFeature& feature, RandomSource& random,
            int x, int y, int z) const {
            const DecorationView& view = *pass.view;
            const int rotation = random.next_legacy_int(4);
            const int index = random.next_legacy_int(static_cast<int>(feature.bases.size()));
            const FossilTemplate& base = feature.bases[static_cast<std::size_t>(index)];
            const FossilTemplate& overlay = feature.overlays[static_cast<std::size_t>(index)];
            const bool swap = (rotation & 1) != 0;
            const int size_x = swap ? base.size_z : base.size_x;
            const int size_z = swap ? base.size_x : base.size_z;
            const int low_x = x - size_x / 2;
            const int low_z = z - size_z / 2;
            int lowest = y;
            for (int sx = 0; sx < size_x; ++sx) {
                for (int sz = 0; sz < size_z; ++sz) {
                    lowest = std::min(lowest,
                        floor_height(pass, low_x + sx, low_z + sz, 0) + 1);
                }
            }
            const int target_y = std::max(lowest - 15 - random.next_legacy_int(10),
                view.min_y + 10);
            int target_x = low_x;
            int target_z = low_z;
            if (rotation == 1) {
                target_x = low_x + base.size_z - 1;
            }
            else if (rotation == 2) {
                target_x = low_x + base.size_x - 1;
                target_z = low_z + base.size_z - 1;
            }
            else if (rotation == 3) {
                target_z = low_z + base.size_x - 1;
            }
            int empty = 0;
            for (int iy = 0; iy < 2; ++iy) {
                for (int iz = 0; iz < 2; ++iz) {
                    for (int ix = 0; ix < 2; ++ix) {
                        const int px = ix == 0 ? low_x : low_x + size_x - 1;
                        const int py = iy == 0 ? target_y : target_y + base.size_y - 1;
                        const int pz = iz == 0 ? low_z : low_z + size_z - 1;
                        const std::int32_t state = current(pass, px, py, pz);
                        if (state == view.water || state == view.lava ||
                            is_air_state(pass, state)) {
                            ++empty;
                        }
                    }
                }
            }
            if (empty > feature.max_empty_corners) {
                return;
            }
            const int box_x0 = (x >> 4) * 16 - 16;
            const int box_z0 = (z >> 4) * 16 - 16;
            const int box_x1 = box_x0 + 47;
            const int box_z1 = box_z0 + 47;
            const auto place = [&](const FossilTemplate& tmpl,
                const std::vector<FossilStep>& steps) {
                random.next_legacy_int(1);
                struct Write {
                    int x = 0;
                    int y = 0;
                    int z = 0;
                    std::int32_t state = 0;
                };
                std::vector<Write> writes;
                writes.reserve(tmpl.cells.size());
                for (const FossilCell& cell : tmpl.cells) {
                    int dx = cell.x;
                    int dz = cell.z;
                    if (rotation == 1) {
                        dx = -cell.z;
                        dz = cell.x;
                    }
                    else if (rotation == 2) {
                        dx = -cell.x;
                        dz = -cell.z;
                    }
                    else if (rotation == 3) {
                        dx = cell.z;
                        dz = -cell.x;
                    }
                    const int px = target_x + dx;
                    const int py = target_y + cell.y;
                    const int pz = target_z + dz;
                    if (px < box_x0 || px > box_x1 || pz < box_z0 || pz > box_z1 ||
                        py < view.min_y || py >= view.world_top) {
                        continue;
                    }
                    std::int32_t processed = cell.state;
                    std::int32_t placed =
                        cell.states[static_cast<std::size_t>(rotation & 3)];
                    bool alive = true;
                    for (const FossilStep& step : steps) {
                        if (!alive) {
                            break;
                        }
                        if (step.kind == FossilStep::Kind::Integrity) {
                            if (!(random.next_legacy_float() <= step.integrity)) {
                                alive = false;
                            }
                        }
                        else if (step.kind == FossilStep::Kind::Protected) {
                            if (step.states.find(current(pass, px, py, pz)) !=
                                step.states.end()) {
                                alive = false;
                            }
                        }
                        else if (processed == step.input) {
                            processed = step.output[0];
                            placed = step.output[static_cast<std::size_t>(rotation & 3)];
                        }
                    }
                    if (alive) {
                        writes.push_back({ px, py, pz, placed });
                    }
                }
                for (const Write& w : writes) {
                    if (writable(pass, w.x, w.y, w.z)) {
                        write(pass, w.x, w.y, w.z, w.state);
                    }
                }
            };
            place(base, feature.base_steps);
            place(overlay, feature.overlay_steps);
        }

        // The single octave noise the geode shell shape reads: the parity noise at octave
        // minus four with amplitude one, which folds into two Perlin octaves with the parity
        // value factor and the usual slightly faster second octave. The game builds this
        // noise from its legacy generator, not the xoroshiro source the terrain uses: two
        // positional seeds come from the legacy stream, each octave seeds itself from the
        // Java hash of its name, and the Perlin table draws legacy doubles and ints.
        struct GeodeNoise {
            Perlin first_;
            Perlin second_;

            static std::int32_t java_hash(std::string_view text) {
                std::uint32_t hash = 0;
                for (const char c : text) {
                    hash = hash * 31u + static_cast<std::uint8_t>(c);
                }
                return static_cast<std::int32_t>(hash);
            }

            void init(std::uint64_t world_seed) {
                LegacyRandom random(world_seed);
                const std::uint64_t first_seed = static_cast<std::uint64_t>(random.next_long());
                const std::uint64_t second_seed = static_cast<std::uint64_t>(random.next_long());
                const std::uint64_t name =
                    static_cast<std::uint64_t>(java_hash("octave_-4"));
                LegacyRandom first_random(first_seed ^ name);
                LegacyRandom second_random(second_seed ^ name);
                first_.init(first_random);
                second_.init(second_random);
            }

            float get(double x, double y, double z) const {
                static constexpr double kFrequency = 0.0625;
                static constexpr double kSecondScale = 1.0181268882175227;
                const float amplitude = static_cast<float>(
                    0.5 * 0.3333333333333333 / 0.2);
                return amplitude * first_.get(x * kFrequency, y * kFrequency,
                    z * kFrequency) +
                    amplitude * second_.get(x * kFrequency * kSecondScale,
                        y * kFrequency * kSecondScale, z * kFrequency * kSecondScale);
            }

            // The geode shell asks for the same noise over a small block cube. Within that
            // cube the lattice floor changes only a few times per axis, so the corner
            // hashes repeat while the relative position changes every block. Precompute the
            // axis terms and the corner hashes once, then evaluate the same lattice formula
            // per cell without walking the permutation table again.
            struct AxisCache {
                std::vector<int> floor;
                std::vector<float> relative;
                std::vector<float> smooth;
                std::vector<int> bucket;
                std::vector<int> bucket_floor;
            };

            static double wrap(double value) {
                constexpr double kHalf = 1.6777216e7;
                constexpr double kPeriod = 3.3554432e7;
                if (value >= -kHalf && value < kHalf) {
                    return value;
                }
                return value - std::floor(value / kPeriod + 0.5) * kPeriod;
            }

            static float smoothstep(float value) {
                return value * value * value * (value * (value * 6.0f - 15.0f) + 10.0f);
            }

            static float grad_dot(int hash, float x, float y, float z) {
                static constexpr int kGradients[16][3] = {
                    { 1, 1, 0 }, { -1, 1, 0 }, { 1, -1, 0 }, { -1, -1, 0 },
                    { 1, 0, 1 }, { -1, 0, 1 }, { 1, 0, -1 }, { -1, 0, -1 },
                    { 0, 1, 1 }, { 0, -1, 1 }, { 0, 1, -1 }, { 0, -1, -1 },
                    { 1, 1, 0 }, { 0, -1, 1 }, { -1, 1, 0 }, { 0, -1, -1 },
                };
                const int index = hash & 15;
                return static_cast<float>(kGradients[index][0]) * x +
                    static_cast<float>(kGradients[index][1]) * y +
                    static_cast<float>(kGradients[index][2]) * z;
            }

            static float lerp(float alpha, float first, float second) {
                return first + alpha * (second - first);
            }

            static float lerp3(float alpha_x, float alpha_y, float alpha_z, float x000,
                float x100, float x010, float x110, float x001, float x101, float x011,
                float x111) {
                return lerp(alpha_z,
                    lerp(alpha_y, lerp(alpha_x, x000, x100), lerp(alpha_x, x010, x110)),
                    lerp(alpha_y, lerp(alpha_x, x001, x101), lerp(alpha_x, x011, x111)));
            }

            static AxisCache prepare_axis(const std::vector<double>& inputs, double offset) {
                AxisCache axis;
                const std::size_t count = inputs.size();
                axis.floor.resize(count);
                axis.relative.resize(count);
                axis.smooth.resize(count);
                axis.bucket.resize(count);
                for (std::size_t i = 0; i < count; ++i) {
                    const double value = wrap(inputs[i]) + offset;
                    const int floor_value = static_cast<int>(std::floor(value));
                    const float relative = static_cast<float>(
                        value - static_cast<double>(floor_value));
                    axis.floor[i] = floor_value;
                    axis.relative[i] = relative;
                    axis.smooth[i] = smoothstep(relative);
                    int bucket = 0;
                    while (bucket < static_cast<int>(axis.bucket_floor.size()) &&
                        axis.bucket_floor[static_cast<std::size_t>(bucket)] != floor_value) {
                        ++bucket;
                    }
                    if (bucket == static_cast<int>(axis.bucket_floor.size())) {
                        axis.bucket_floor.push_back(floor_value);
                    }
                    axis.bucket[i] = bucket;
                }
                return axis;
            }

            static void fill_octave(const Perlin& noise, const std::vector<double>& xs,
                const std::vector<double>& ys, const std::vector<double>& zs,
                std::vector<float>& out) {
                const int nx = static_cast<int>(xs.size());
                const int ny = static_cast<int>(ys.size());
                const int nz = static_cast<int>(zs.size());
                const AxisCache x_axis = prepare_axis(xs, noise.offset_x());
                const AxisCache y_axis = prepare_axis(ys, noise.offset_y());
                const AxisCache z_axis = prepare_axis(zs, noise.offset_z());
                const auto& perms = noise.permutations();
                const auto permute = [&perms](int value) {
                    return static_cast<int>(perms[static_cast<std::size_t>(value & 0xFF)]);
                };
                const int z_buckets = static_cast<int>(z_axis.bucket_floor.size());
                std::vector<std::uint8_t> hashes(static_cast<std::size_t>(nx) *
                    static_cast<std::size_t>(ny) * static_cast<std::size_t>(z_buckets) * 8);
                for (int iy = 0; iy < ny; ++iy) {
                    const int floor_y = y_axis.floor[static_cast<std::size_t>(iy)];
                    for (int ix = 0; ix < nx; ++ix) {
                        const int floor_x = x_axis.floor[static_cast<std::size_t>(ix)];
                        const int x0 = permute(floor_x);
                        const int x1 = permute(floor_x + 1);
                        const int xy00 = permute(x0 + floor_y);
                        const int xy01 = permute(x0 + floor_y + 1);
                        const int xy10 = permute(x1 + floor_y);
                        const int xy11 = permute(x1 + floor_y + 1);
                        for (int bucket = 0; bucket < z_buckets; ++bucket) {
                            const int floor_z = z_axis.bucket_floor[static_cast<std::size_t>(bucket)];
                            std::uint8_t* h = &hashes[((static_cast<std::size_t>(iy) *
                                static_cast<std::size_t>(nx) + static_cast<std::size_t>(ix)) *
                                static_cast<std::size_t>(z_buckets) +
                                static_cast<std::size_t>(bucket)) * 8];
                            h[0] = static_cast<std::uint8_t>(permute(xy00 + floor_z));
                            h[1] = static_cast<std::uint8_t>(permute(xy10 + floor_z));
                            h[2] = static_cast<std::uint8_t>(permute(xy01 + floor_z));
                            h[3] = static_cast<std::uint8_t>(permute(xy11 + floor_z));
                            h[4] = static_cast<std::uint8_t>(permute(xy00 + floor_z + 1));
                            h[5] = static_cast<std::uint8_t>(permute(xy10 + floor_z + 1));
                            h[6] = static_cast<std::uint8_t>(permute(xy01 + floor_z + 1));
                            h[7] = static_cast<std::uint8_t>(permute(xy11 + floor_z + 1));
                        }
                    }
                }
                out.resize(static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny) *
                    static_cast<std::size_t>(nz));
                for (int iz = 0; iz < nz; ++iz) {
                    const int z_bucket = z_axis.bucket[static_cast<std::size_t>(iz)];
                    const float relative_z = z_axis.relative[static_cast<std::size_t>(iz)];
                    const float alpha_z = z_axis.smooth[static_cast<std::size_t>(iz)];
                    for (int iy = 0; iy < ny; ++iy) {
                        const float relative_y = y_axis.relative[static_cast<std::size_t>(iy)];
                        const float alpha_y = y_axis.smooth[static_cast<std::size_t>(iy)];
                        for (int ix = 0; ix < nx; ++ix) {
                            const float relative_x = x_axis.relative[static_cast<std::size_t>(ix)];
                            const float alpha_x = x_axis.smooth[static_cast<std::size_t>(ix)];
                            const std::uint8_t* h = &hashes[((static_cast<std::size_t>(iy) *
                                static_cast<std::size_t>(nx) + static_cast<std::size_t>(ix)) *
                                static_cast<std::size_t>(z_buckets) +
                                static_cast<std::size_t>(z_bucket)) * 8];
                            const float d000 = grad_dot(h[0], relative_x, relative_y,
                                relative_z);
                            const float d100 = grad_dot(h[1], relative_x - 1.0f,
                                relative_y, relative_z);
                            const float d010 = grad_dot(h[2], relative_x,
                                relative_y - 1.0f, relative_z);
                            const float d110 = grad_dot(h[3], relative_x - 1.0f,
                                relative_y - 1.0f, relative_z);
                            const float d001 = grad_dot(h[4], relative_x, relative_y,
                                relative_z - 1.0f);
                            const float d101 = grad_dot(h[5], relative_x - 1.0f,
                                relative_y, relative_z - 1.0f);
                            const float d011 = grad_dot(h[6], relative_x,
                                relative_y - 1.0f, relative_z - 1.0f);
                            const float d111 = grad_dot(h[7], relative_x - 1.0f,
                                relative_y - 1.0f, relative_z - 1.0f);
                            out[(static_cast<std::size_t>(iz) * static_cast<std::size_t>(ny) +
                                static_cast<std::size_t>(iy)) * static_cast<std::size_t>(nx) +
                                static_cast<std::size_t>(ix)] = lerp3(alpha_x, alpha_y,
                                alpha_z, d000, d100, d010, d110, d001, d101, d011, d111);
                        }
                    }
                }
            }

            void sample_box(int min_x, int min_y, int min_z, int nx, int ny, int nz,
                std::vector<float>& out) const {
                static constexpr double kFrequency = 0.0625;
                static constexpr double kSecondScale = 1.0181268882175227;
                std::vector<double> xs(static_cast<std::size_t>(nx));
                std::vector<double> ys(static_cast<std::size_t>(ny));
                std::vector<double> zs(static_cast<std::size_t>(nz));
                for (int i = 0; i < nx; ++i) {
                    xs[static_cast<std::size_t>(i)] =
                        static_cast<double>(min_x + i) * kFrequency;
                }
                for (int i = 0; i < ny; ++i) {
                    ys[static_cast<std::size_t>(i)] =
                        static_cast<double>(min_y + i) * kFrequency;
                }
                for (int i = 0; i < nz; ++i) {
                    zs[static_cast<std::size_t>(i)] =
                        static_cast<double>(min_z + i) * kFrequency;
                }
                fill_octave(first_, xs, ys, zs, out);
                const std::vector<double> scaled_x = [&xs] {
                    std::vector<double> values(xs.size());
                    for (std::size_t i = 0; i < xs.size(); ++i) {
                        values[i] = xs[i] * kSecondScale;
                    }
                    return values;
                }();
                const std::vector<double> scaled_y = [&ys] {
                    std::vector<double> values(ys.size());
                    for (std::size_t i = 0; i < ys.size(); ++i) {
                        values[i] = ys[i] * kSecondScale;
                    }
                    return values;
                }();
                const std::vector<double> scaled_z = [&zs] {
                    std::vector<double> values(zs.size());
                    for (std::size_t i = 0; i < zs.size(); ++i) {
                        values[i] = zs[i] * kSecondScale;
                    }
                    return values;
                }();
                std::vector<float> second;
                fill_octave(second_, scaled_x, scaled_y, scaled_z, second);
                const float amplitude = static_cast<float>(
                    0.5 * 0.3333333333333333 / 0.2);
                for (std::size_t i = 0; i < out.size(); ++i) {
                    out[i] = amplitude * out[i] + amplitude * second[i];
                }
            }
        };

        static int geode_distance(int x, int y, int z, int px, int py, int pz) {
            const int dx = x - px;
            const int dy = y - py;
            const int dz = z - pz;
            return dx * dx + dy * dy + dz * dz;
        }

        static double geode_inv_sqrt(int value) {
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

        // Writes one geode cell when the block there is not in the cannot-replace set. The
        // write zone of the origin still bounds it.
        void geode_set(Pass& pass, const GeodeFeature& feature, int x, int y, int z,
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

        // An amethyst geode: rolls the point count, the crack size and the crack flag, picks
        // the cluster points on the positive octant of the anchor, then walks the cube
        // around the anchor in z, y, x order and layers the shell by its summed inverse
        // distance field. The inner layer may become budding amethyst and collect crystal
        // buds, which take the first of the six neighbours that can hold one.
        void geode(Pass& pass, const GeodeFeature& feature, RandomSource& random, int x, int y,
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

        bool is_air_state(const Pass& pass, std::int32_t state) const {
            if (state == pass.view->air) {
                return true;
            }
            const auto air = tags_.find("minecraft:air");
            return air != tags_.end() && air->second.find(state) != air->second.end();
        }

        // A spring drops a fluid source into a small rock pocket. The cell above and, when
        // required, the cell below must be valid rock, and the rock and hole counts around
        // the anchor must match the data exactly.
        void spring(Pass& pass, const SpringFeature& feature, RandomSource& random,
            int x, int y, int z) const {
            (void)random;
            const auto valid = [&](int px, int py, int pz) {
                const std::int32_t state = current(pass, px, py, pz);
                return state >= 0 && feature.valid.find(state) != feature.valid.end();
            };
            if (!valid(x, y + 1, z)) {
                return;
            }
            if (feature.requires_block_below && !valid(x, y - 1, z)) {
                return;
            }
            const std::int32_t here = current(pass, x, y, z);
            if (!is_air_state(pass, here) &&
                feature.valid.find(here) == feature.valid.end()) {
                return;
            }
            static constexpr int kRing[5][3] = {
                { -1, 0, 0 }, { 1, 0, 0 }, { 0, 0, -1 }, { 0, 0, 1 }, { 0, -1, 0 } };
            int rocks = 0;
            int holes = 0;
            for (const auto& offset : kRing) {
                const std::int32_t state = current(pass, x + offset[0], y + offset[1],
                    z + offset[2]);
                if (state >= 0 && feature.valid.find(state) != feature.valid.end()) {
                    ++rocks;
                }
                if (state >= 0 && is_air_state(pass, state)) {
                    ++holes;
                }
            }
            if (rocks != feature.rock_count || holes != feature.hole_count) {
                return;
            }
            if (writable(pass, x, y, z)) {
                write(pass, x, y, z, feature.state);
            }
        }

        // A blob replaces one block kind inside a box around a target cell found by walking
        // down from the anchor. Cells are visited in the game's Manhattan-depth order and
        // the walk stops at the first cell beyond the largest radius.
        void blob(Pass& pass, const BlobFeature& feature, RandomSource& random,
            int x, int y, int z) const {
            const DecorationView& view = *pass.view;
            int cy = std::clamp(y, view.min_y + 1, view.world_top - 1);
            bool found = false;
            while (cy > view.min_y + 1) {
                if (current(pass, x, cy, z) == feature.target) {
                    found = true;
                    break;
                }
                --cy;
            }
            if (!found) {
                return;
            }
            const int reach_x = feature.radius.sample(random);
            const int reach_y = feature.radius.sample(random);
            const int reach_z = feature.radius.sample(random);
            const int max_radius = std::max(reach_x, std::max(reach_y, reach_z));
            const int max_depth = reach_x + reach_y + reach_z;
            int depth = 0;
            int max_x = 0;
            int max_y = 0;
            int cursor_x = 0;
            int cursor_y = 0;
            bool mirror = false;
            int cell_x = x;
            int cell_y = cy;
            int cell_z = z;
            while (true) {
                if (mirror) {
                    mirror = false;
                    cell_z = z - (cell_z - z);
                }
                else {
                    bool hit = false;
                    while (!hit) {
                        if (cursor_y > max_y) {
                            ++cursor_x;
                            if (cursor_x > max_x) {
                                ++depth;
                                if (depth > max_depth) {
                                    return;
                                }
                                max_x = std::min(reach_x, depth);
                                cursor_x = -max_x;
                            }
                            max_y = std::min(reach_y, depth - std::abs(cursor_x));
                            cursor_y = -max_y;
                        }
                        const int cursor_z = depth - std::abs(cursor_x) - std::abs(cursor_y);
                        if (cursor_z <= reach_z) {
                            mirror = cursor_z != 0;
                            cell_x = x + cursor_x;
                            cell_y = cy + cursor_y;
                            cell_z = z + cursor_z;
                            hit = true;
                        }
                        ++cursor_y;
                    }
                }
                if (std::abs(cell_x - x) + std::abs(cell_y - cy) +
                    std::abs(cell_z - z) > max_radius) {
                    return;
                }
                if (current(pass, cell_x, cell_y, cell_z) == feature.target &&
                    writable(pass, cell_x, cell_y, cell_z)) {
                    write(pass, cell_x, cell_y, cell_z, feature.replace);
                }
            }
        }

        // A neighbor spread stamps its block at the origin and then tries offsets in its box.
        // A cell is filled when the replace predicate holds and exactly one of its six
        // neighbours is the accepted block.
        void neighbor_spread(Pass& pass, const NeighborSpreadFeature& feature,
            RandomSource& random, int x, int y, int z) const {
            if (writable(pass, x, y, z)) {
                write(pass, x, y, z, feature.state);
            }
            const int attempts = feature.attempts.sample(random);
            for (int i = 0; i < attempts; ++i) {
                const int offset_x = feature.xz_offset.sample(random);
                const int offset_y = feature.y_offset.sample(random);
                const int offset_z = feature.xz_offset.sample(random);
                const int px = x + offset_x;
                const int py = y + offset_y;
                const int pz = z + offset_z;
                if (!feature.can_replace.matches(pass, px, py, pz)) {
                    continue;
                }
                int neighbours = 0;
                for (int face = 0; face < 6; ++face) {
                    const std::int32_t state = current(pass, px + kFaceDx[face],
                        py + kFaceDy[face], pz + kFaceDz[face]);
                    if (state >= 0 &&
                        feature.accepted.find(state) != feature.accepted.end()) {
                        ++neighbours;
                    }
                    if (neighbours > 1) {
                        break;
                    }
                }
                if (neighbours == 1 && writable(pass, px, py, pz)) {
                    write(pass, px, py, pz, feature.state);
                }
            }
        }

        // A scattered ore drops a few small replacement spots near the anchor instead of a
        // vein. Each axis offset is rounded from the difference of two floats, and the air
        // exposure roll runs only for a partial discard chance.
        void scattered_ore(Pass& pass, const OreFeature& feature, RandomSource& random,
            int x, int y, int z) const {
            const int tries = random.next_legacy_int(feature.size + 1);
            const auto axis_offset = [&](int max_distance) {
                const float first = random.next_legacy_float();
                const float second = random.next_legacy_float();
                return static_cast<int>(std::floor(
                    (first - second) * static_cast<float>(max_distance) + 0.5f));
            };
            for (int i = 0; i < tries; ++i) {
                const int distance = std::min(i, 7);
                const int dx = axis_offset(distance);
                const int dy = axis_offset(distance);
                const int dz = axis_offset(distance);
                const int px = x + dx;
                const int py = y + dy;
                const int pz = z + dz;
                const std::int32_t state = current(pass, px, py, pz);
                if (!feature.simple.empty()) {
                    const std::int32_t replacement = simple_target(feature, state);
                    if (replacement >= 0) {
                        bool skip_air_check = true;
                        if (feature.discard > 0.0f) {
                            skip_air_check = feature.discard < 1.0f &&
                                random.next_legacy_float() >= feature.discard;
                        }
                        if ((skip_air_check || !touches_air(pass, px, py, pz)) &&
                            writable(pass, px, py, pz)) {
                            write(pass, px, py, pz, replacement);
                        }
                    }
                    continue;
                }
                for (const Target& target : feature.targets) {
                    if (!target.where.matches(state, py)) {
                        continue;
                    }
                    bool skip_air_check = true;
                    if (feature.discard > 0.0f) {
                        skip_air_check = feature.discard < 1.0f &&
                            random.next_legacy_float() >= feature.discard;
                    }
                    if ((skip_air_check || !touches_air(pass, px, py, pz)) &&
                        writable(pass, px, py, pz)) {
                        write(pass, px, py, pz, target.state);
                    }
                    break;
                }
            }
        }

        // A kelp stalk: sample the layer heights, trim the layers where the water stops and
        // write the body and tip upward. The dice are rolled for the states even when the
        // column lies outside this chunk, so a later start of the feature keeps its stream.
        void kelp_column(Pass& pass, const KelpFeature& feature, RandomSource& random,
            std::int32_t x, std::int32_t y, std::int32_t z) const {
            std::vector<int> heights(feature.layers.size(), 0);
            int total = 0;
            for (std::size_t i = 0; i < feature.layers.size(); ++i) {
                heights[i] = feature.layers[i].height.sample(random);
                total += heights[i];
            }
            if (total == 0) {
                return;
            }
            std::int32_t next_y = y + 1;
            for (int i = 0; i < total; ++i) {
                if (!feature.allowed.matches(pass, x, next_y, z)) {
                    int remove = total - i;
                    for (std::size_t layer = 0; layer < heights.size() && remove > 0;
                        ++layer) {
                        const std::size_t at = feature.prioritize_tip
                            ? layer : heights.size() - 1 - layer;
                        const int take = std::min(heights[at], remove);
                        heights[at] -= take;
                        remove -= take;
                    }
                    break;
                }
                ++next_y;
            }
            std::int32_t place_y = y;
            for (std::size_t i = 0; i < feature.layers.size(); ++i) {
                const KelpLayer& layer = feature.layers[i];
                const int count = heights[i];
                for (int k = 0; k < count; ++k) {
                    std::int32_t state = layer.state;
                    if (layer.randomize) {
                        const int value = layer.values.sample(random);
                        const std::size_t index =
                            static_cast<std::size_t>(value - layer.value_min);
                        state = index < layer.variant_states.size()
                            ? layer.variant_states[index] : layer.fallback;
                    }
                    if (writable(pass, x, place_y, z) && place_y >= pass.view->min_y &&
                        place_y < pass.view->world_top) {
                        write(pass, x, place_y, z, state);
                    }
                    ++place_y;
                }
            }
        }

        bool seagrass_support(Pass& pass, int x, int y, int z) const {
            const std::int32_t below = current(pass, x, y - 1, z);
            if (below < 0 || !is_floor_state(below)) {
                return false;
            }
            const auto support_tag = tags_.find("minecraft:cannot_support_seagrass");
            if (support_tag != tags_.end() &&
                support_tag->second.find(below) != support_tag->second.end()) {
                return false;
            }
            return true;
        }

        // A sea-grass patch: roll one branch of the weighted selector, run its inner filter
        // and place the single block or both halves of the tall plant.
        void seagrass_column(Pass& pass, const SeagrassFeature& feature, RandomSource& random,
            std::int32_t x, std::int32_t y, std::int32_t z) const {
            if (feature.branches.empty() || feature.total_weight <= 0) {
                return;
            }
            int selection = random.next_legacy_int(feature.total_weight);
            const SeagrassBranch* chosen = nullptr;
            for (const SeagrassBranch& branch : feature.branches) {
                selection -= branch.weight;
                if (selection < 0) {
                    chosen = &branch;
                    break;
                }
            }
            if (chosen == nullptr || !chosen->valid) {
                return;
            }
            for (const Modifier& modifier : chosen->inner) {
                if (modifier.kind == Modifier::Kind::Filter &&
                    !modifier.filter.matches(pass, x, y, z)) {
                    return;
                }
            }
            if (!seagrass_support(pass, x, y, z) ||
                current(pass, x, y, z) != pass.view->water) {
                return;
            }
            if (chosen->tall) {
                const std::int32_t above = current(pass, x, y + 1, z);
                if (above != pass.view->air && above != pass.view->water) {
                    return;
                }
                if (writable(pass, x, y, z)) {
                    write(pass, x, y, z, chosen->lower);
                }
                if (writable(pass, x, y + 1, z)) {
                    write(pass, x, y + 1, z, chosen->upper);
                }
                return;
            }
            if (writable(pass, x, y, z)) {
                write(pass, x, y, z, chosen->lower);
            }
        }

        // The disk body: a round patch of columns, each painted from the top of the disk down
        // until the run of matching blocks ends.
        void disk(Pass& pass, const DiskFeature& feature, RandomSource& random,
            std::int32_t origin_x, std::int32_t origin_y, std::int32_t origin_z) const {
            const int span = feature.radius_max - feature.radius_min;
            const int radius = feature.radius_min +
                (span > 0 ? random.next_legacy_int(span + 1) : 0);
            const int top = origin_y + feature.half_height;
            const int bottom = origin_y - feature.half_height - 1;
            for (int x = origin_x - radius; x <= origin_x + radius; ++x) {
                const int dx = x - origin_x;
                for (int z = origin_z - radius; z <= origin_z + radius; ++z) {
                    const int dz = z - origin_z;
                    if (dx * dx + dz * dz > radius * radius) {
                        continue;
                    }
                    // The column is walked from the top of the disk down, and a gap does not
                    // stop the walk: the game paints every run of matching cells it finds.
                    for (int y = top; y > bottom; --y) {
                        if (!feature.target.matches(pass, x, y, z)) {
                            continue;
                        }
                        const std::int32_t state = disk_state(pass, feature, random, x, y, z);
                        if (state < 0 || !writable(pass, x, y, z)) {
                            continue;
                        }
                        write(pass, x, y, z, state);
                    }
                }
            }

        }

        // The first rule of the provider whose predicate holds wins; the fallback answers when
        // no rule does, and -1 stops the column.
        static std::int32_t disk_state(const Pass& pass, const DiskFeature& feature,
            RandomSource& random, int x, int y, int z) {
            (void)random;
            for (const auto& rule : feature.rules) {
                if (rule.first.matches(pass, x, y, z)) {
                    return rule.second;
                }
            }
            return feature.fallback;
        }

        static int sample_range(const IntRange& range, RandomSource& random) {
            if (!range.uniform) {
                return range.min;
            }
            return range.min + random.next_legacy_int(range.max - range.min + 1);
        }

        static bool is_air(const Pass& pass, int x, int y, int z) {
            return current(pass, x, y, z) == pass.view->air;
        }

        // A block with a sturdy face covers a cave wall; air, water and lava do not.
        static bool patch_solid(const Pass& pass, int x, int y, int z) {
            const std::int32_t state = current(pass, x, y, z);
            return state >= 0 && state != pass.view->air && state != pass.view->water &&
                state != pass.view->lava;
        }

        bool place_patch_ground(Pass& pass, const PatchBody& body, int x, int& y, int z,
            int depth) const {
            const int step = body.ceiling ? 1 : -1;
            for (int i = 0; i < depth; ++i) {
                const std::int32_t below = current(pass, x, y, z);
                if (body.ground != below) {
                    if (body.replaceable.find(below) == body.replaceable.end()) {
                        return i != 0;
                    }
                    if (writable(pass, x, y, z)) {
                        write(pass, x, y, z, body.ground);
                    }
                    y += step;
                }
            }
            return true;
        }

        // The game keeps a patch's surface positions in a HashSet and plants in that set's
        // iteration order: bucket order of the position hash, with equal buckets keeping their
        // insertion order. Reproducing it keeps the chance rolls on the same columns.
    public:
        static void java_hashset_order(std::vector<std::array<int, 3>>& cells) {
            std::size_t capacity = 16;
            while (cells.size() > capacity * 3 / 4) {
                capacity <<= 1;
            }
            std::stable_sort(cells.begin(), cells.end(),
                [capacity](const std::array<int, 3>& a, const std::array<int, 3>& b) {
                    const auto bucket = [capacity](const std::array<int, 3>& cell) {
                        std::uint32_t hash = static_cast<std::uint32_t>(cell[1]) +
                            static_cast<std::uint32_t>(cell[2]) * 31u;
                        hash = hash * 31u + static_cast<std::uint32_t>(cell[0]);
                        hash ^= hash >> 16;
                        return hash & static_cast<std::uint32_t>(capacity - 1);
                    };
                    return bucket(a) < bucket(b);
                });
        }

    private:
        static std::int32_t sample_column_height(const PatchColumnLayer& layer,
            RandomSource& random) {
            if (layer.heights.empty()) {
                return 0;
            }
            const PatchColumnLayer::HeightChoice* chosen = &layer.heights.front();
            if (layer.weighted_height) {
                int roll = random.next_legacy_int(layer.total_height_weight);
                for (const auto& choice : layer.heights) {
                    roll -= choice.weight;
                    if (roll < 0) {
                        chosen = &choice;
                        break;
                    }
                }
            }
            if (!chosen->uniform) {
                return chosen->min;
            }
            return chosen->min + random.next_legacy_int(chosen->max - chosen->min + 1);
        }

        static std::int32_t sample_column_state(const PatchColumnLayer& layer,
            RandomSource& random) {
            if (layer.choices.empty()) {
                return -1;
            }
            const PatchColumnChoice* chosen = &layer.choices.front();
            if (layer.weighted_state) {
                int roll = random.next_legacy_int(layer.total_weight);
                for (const PatchColumnChoice& choice : layer.choices) {
                    roll -= choice.weight;
                    if (roll < 0) {
                        chosen = &choice;
                        break;
                    }
                }
            }
            std::int32_t state = chosen->base;
            if (layer.randomize) {
                int value = layer.value_min;
                if (layer.value_uniform) {
                    value = layer.value_min +
                        random.next_legacy_int(layer.value_max - layer.value_min + 1);
                }
                const std::size_t at = static_cast<std::size_t>(value - layer.value_min);
                if (value >= layer.value_min && at < chosen->variants.size() &&
                    chosen->variants[at] > 0) {
                    state = chosen->variants[at];
                }
            }
            return state;
        }

        // A patch column grows the block column feature from the column origin: sample every
        // layer height, cut the layers where the allowed placement test fails, then write the
        // layers in order, drawing each cell's state even when the cell is outside the write
        // zone so the feature stream stays in step with the game.
        void patch_column(Pass& pass, const PatchColumn& column, RandomSource& random, int x,
            int y, int z) const {
            std::vector<int> heights(column.layers.size(), 0);
            int total = 0;
            for (std::size_t i = 0; i < column.layers.size(); ++i) {
                heights[i] = sample_column_height(column.layers[i], random);
                total += heights[i];
            }
            if (total == 0) {
                return;
            }
            for (int step = 0; step < total; ++step) {
                if (!column.allowed.matches(pass, x, y + column.direction * (step + 1), z)) {
                    int remove = total - step;
                    for (std::size_t layer = 0; layer < heights.size() && remove > 0;
                        ++layer) {
                        const std::size_t at = column.prioritize_tip
                            ? layer : heights.size() - 1 - layer;
                        const int take = std::min(heights[at], remove);
                        heights[at] -= take;
                        remove -= take;
                    }
                    break;
                }
            }
            int place_y = y;
            for (std::size_t i = 0; i < column.layers.size(); ++i) {
                const PatchColumnLayer& layer = column.layers[i];
                for (int k = 0; k < heights[i]; ++k) {
                    const std::int32_t state = sample_column_state(layer, random);
                    if (state >= 0 && writable(pass, x, place_y, z)) {
                        write(pass, x, place_y, z, state);
                    }
                    place_y += column.direction;
                }
            }
        }

        bool patch_plant_survives(const Pass& pass, const PatchPlant& plant, int x, int y,
            int z) const {
            const std::int32_t below = current(pass, x, y - 1, z);
            if (below < 0) {
                return false;
            }
            if (plant.support == 2 || plant.support == 3) {
                return below != pass.view->air;
            }
            const auto tag = tags_.find(plant.support == 1 ? "minecraft:supports_azalea"
                                                           : "minecraft:supports_vegetation");
            return tag != tags_.end() && tag->second.find(below) != tag->second.end();
        }

        void patch_vegetation(Pass& pass, const PatchBody& body, RandomSource& random,
            const std::vector<std::array<int, 3>>& surface) const {
            if (body.vegetation_chance <= 0.0f) {
                return;
            }
            if (!body.vegetation.column_mode && body.vegetation.choices.empty()) {
                return;
            }
            const int direction = body.ceiling ? -1 : 1;
            for (const auto& cell : surface) {
                if (!(random.next_legacy_float() < body.vegetation_chance)) {
                    continue;
                }
                if (body.vegetation.column_mode) {
                    patch_column(pass, body.vegetation.column, random, cell[0],
                        cell[1] + direction, cell[2]);
                    continue;
                }
                int roll = random.next_legacy_int(body.vegetation.total_weight);
                const PatchPlant* chosen = nullptr;
                for (const PatchPlant& plant : body.vegetation.choices) {
                    roll -= plant.weight;
                    if (roll < 0) {
                        chosen = &plant;
                        break;
                    }
                }
                if (chosen == nullptr) {
                    continue;
                }
                const int x = cell[0];
                const int z = cell[2];
                const int y = cell[1] + direction;
                if (!writable(pass, x, y, z) || !patch_plant_survives(pass, *chosen, x, y, z)) {
                    continue;
                }
                if (chosen->double_height) {
                    if (current(pass, x, y + 1, z) != pass.view->air) {
                        continue;
                    }
                    write(pass, x, y, z, chosen->state);
                    if (writable(pass, x, y + 1, z)) {
                        write(pass, x, y + 1, z, chosen->upper);
                    }
                }
                else if (chosen->support == 3) {
                    const auto sturdy = [&](int nx, int ny, int nz) {
                        if (pass.floor_tag != nullptr) {
                            return pass.floor_tag->find(current(pass, nx, ny, nz)) !=
                                pass.floor_tag->end();
                        }
                        return patch_solid(pass, nx, ny, nz);
                    };
                    int mask = 0;
                    if (sturdy(x, y, z - 1)) {
                        mask |= 1;
                    }
                    if (sturdy(x + 1, y, z)) {
                        mask |= 2;
                    }
                    if (sturdy(x, y, z + 1)) {
                        mask |= 4;
                    }
                    if (sturdy(x - 1, y, z)) {
                        mask |= 8;
                    }
                    const std::int32_t state =
                        chosen->wall_states[static_cast<std::size_t>(mask)];
                    write(pass, x, y, z, state > 0 ? state : chosen->state);
                }
                else {
                    write(pass, x, y, z, chosen->state);
                }
            }
        }

        // A vegetation patch: for every column of a round patch around the anchor, scan to the
        // nearest cave surface and paint the ground state into the replaceable blocks below it.
        // A waterlogged patch first turns the enclosed ground columns into water.
        void patch(Pass& pass, const PatchFeature& feature, RandomSource& random,
            std::int32_t ox, std::int32_t oy, std::int32_t oz) const {
            const PatchBody* selected = &feature.bodies.front();
            if (feature.random_boolean) {
                const bool first = random.next_legacy_boolean();
                selected = &feature.bodies[first ? 0 : 1];
            }
            const PatchBody& body = *selected;
            const int step = body.ceiling ? 1 : -1;
            const int x_radius = sample_range(body.radius, random) + 1;
            const int z_radius = sample_range(body.radius, random) + 1;
            std::vector<std::array<int, 3>> surface;
            for (int dx = -x_radius; dx <= x_radius; ++dx) {
                const bool x_edge = dx == -x_radius || dx == x_radius;
                for (int dz = -z_radius; dz <= z_radius; ++dz) {
                    const bool z_edge = dz == -z_radius || dz == z_radius;
                    const bool corner = x_edge && z_edge;
                    const bool edge_not_corner = (x_edge || z_edge) && !corner;
                    if (corner) {
                        continue;
                    }
                    if (edge_not_corner) {
                        if (body.extra_edge == 0.0f ||
                            !(random.next_legacy_float() <= body.extra_edge)) {
                            continue;
                        }
                    }
                    const int x = ox + dx;
                    const int z = oz + dz;
                    int y = oy;
                    for (int i = 0; i < body.vertical_range && is_air(pass, x, y, z); ++i) {
                        y += step;
                    }
                    for (int i = 0; i < body.vertical_range && !is_air(pass, x, y, z); ++i) {
                        y -= step;
                    }
                    const int ground_y = y + step;
                    if (is_air(pass, x, y, z) && patch_solid(pass, x, ground_y, z)) {
                        int depth = sample_range(body.depth, random);
                        if (body.extra_bottom > 0.0f &&
                            random.next_legacy_float() < body.extra_bottom) {
                            ++depth;
                        }
                        int cursor = ground_y;
                        if (place_patch_ground(pass, body, x, cursor, z, depth)) {
                            surface.push_back({ x, ground_y, z });
                        }
                    }
                }
            }
            if (!body.waterlogged) {
                java_hashset_order(surface);
                patch_vegetation(pass, body, random, surface);
                return;
            }
            const auto exposed = [&](int x, int y, int z) {
                return !patch_solid(pass, x, y - 1, z) || !patch_solid(pass, x, y, z - 1) ||
                    !patch_solid(pass, x + 1, y, z) || !patch_solid(pass, x, y, z + 1) ||
                    !patch_solid(pass, x - 1, y, z);
            };
            std::vector<std::array<int, 3>> flooded;
            for (const auto& pos : surface) {
                if (!exposed(pos[0], pos[1], pos[2])) {
                    flooded.push_back(pos);
                }
            }
            for (const auto& pos : flooded) {
                if (writable(pass, pos[0], pos[1], pos[2])) {
                    write(pass, pos[0], pos[1], pos[2], pass.view->water);
                }
            }
            // A waterlogged patch plants on the water cells it kept, not on the ground above
            // them, and walks that set in the game's hash order after the flood is done.
            java_hashset_order(flooded);
            for (auto& pos : flooded) {
                pos[1] -= (body.ceiling ? -1 : 1);
            }
            patch_vegetation(pass, body, random, flooded);
        }

        // The vein body: a line of growing spheres from one end to the other. Every column
        // a sphere covers contributes a vertical span, and a column writes the whole range
        // between the lowest and highest span, so spheres of one vein merge into a hull.
        bool vein(Pass& pass, const OreFeature& feature, RandomSource& random,
            std::int32_t origin_x, std::int32_t origin_y, std::int32_t origin_z) const {
            const DecorationView& view = *pass.view;
            const float direction = random.next_legacy_float() * 3.14159265358979323846f;
            const float spread = static_cast<float>(feature.size) / 8.0f;
            const int reach = static_cast<int>(std::ceil(spread));
            const int max_radius = static_cast<int>(std::ceil(
                (static_cast<float>(feature.size) / 16.0f * 2.0f + 1.0f) / 2.0f));
            const double x0 = static_cast<double>(origin_x) + std::sin(direction) * spread;
            const double x1 = static_cast<double>(origin_x) - std::sin(direction) * spread;
            const double z0 = static_cast<double>(origin_z) + std::cos(direction) * spread;
            const double z1 = static_cast<double>(origin_z) - std::cos(direction) * spread;
            const double y0 = origin_y + random.next_legacy_int(3) - 2;
            const double y1 = origin_y + random.next_legacy_int(3) - 2;
            const int x_start = origin_x - reach - max_radius;
            const int y_start = origin_y - 2 - max_radius;
            const int z_start = origin_z - reach - max_radius;
            const int size_xz = 2 * (reach + max_radius);

            bool reached = false;
            const int x_end = x_start + size_xz - 1;
            const int z_end = z_start + size_xz - 1;
            {
                bool in_ring = true;
                bool unknown = false;
                int max_floor = std::numeric_limits<int>::min();
                for (int cz = z_start >> 4; cz <= (z_end >> 4) && in_ring; ++cz) {
                    const int ring_z = cz - view.cz + 2;
                    if (ring_z < 0 || ring_z > 4) {
                        in_ring = false;
                        break;
                    }
                    for (int cx = x_start >> 4; cx <= (x_end >> 4); ++cx) {
                        const int ring_x = cx - view.cx + 2;
                        if (ring_x < 0 || ring_x > 4) {
                            in_ring = false;
                            break;
                        }
                        const int chunk_max =
                            pass.probe_chunk_max[(ring_z * 5) + ring_x];
                        if (chunk_max == Pass::kProbeUnknown) {
                            unknown = true;
                        }
                        else {
                            max_floor = std::max(max_floor, chunk_max);
                        }
                    }
                }
                if (in_ring && !unknown && y_start > max_floor) {
                    return false;
                }
            }
            const int probe_base_x = pass.probe_base_x;
            const int probe_base_z = pass.probe_base_z;
            for (int zprobe = z_start; zprobe <= z_end && !reached; ++zprobe) {
                const int pz = zprobe - probe_base_z;
                if (static_cast<unsigned>(pz) < static_cast<unsigned>(Pass::kProbeSide)) {
                    const int row = pz * Pass::kProbeSide;
                    for (int xprobe = x_start; xprobe <= x_end; ++xprobe) {
                        const int px = xprobe - probe_base_x;
                        const int floor = static_cast<unsigned>(px) <
                            static_cast<unsigned>(Pass::kProbeSide)
                            ? pass.probe_floors[static_cast<std::size_t>(row + px)]
                            : floor_height(pass, xprobe, zprobe, 0);
                        if (floor >= y_start) {
                            reached = true;
                            break;
                        }
                    }
                }
                else {
                    for (int xprobe = x_start; xprobe <= x_end; ++xprobe) {
                        if (floor_height(pass, xprobe, zprobe, 0) >= y_start) {
                            reached = true;
                            break;
                        }
                    }
                }
            }
            if (!reached) {
                return false;
            }
            int placed = 0;

            struct VeinScratch {
                std::vector<double> data;
                std::vector<int> column_min_y;
                std::vector<int> column_max_y;
            };
            static thread_local VeinScratch scratch;
            scratch.data.resize(static_cast<std::size_t>(feature.size) * 4);
            std::vector<double>& data = scratch.data;
            double largest_radius = 0.0;
            for (int i = 0; i < feature.size; ++i) {
                const float progress = static_cast<float>(i) / static_cast<float>(feature.size);
                const double xx = x0 + static_cast<double>(progress) * (x1 - x0);
                const double yy = y0 + static_cast<double>(progress) * (y1 - y0);
                const double zz = z0 + static_cast<double>(progress) * (z1 - z0);
                const double ss = random.next_legacy_double() *
                    static_cast<double>(feature.size) / 16.0;
                const double radius = ((static_cast<double>(mth_sin_exact(static_cast<double>(
                    3.1415927410125732f * progress))) + 1.0) * ss + 1.0) / 2.0;
                const std::size_t base = static_cast<std::size_t>(i) * 4;
                data[base + 0] = xx;
                data[base + 1] = yy;
                data[base + 2] = zz;
                data[base + 3] = radius;
                largest_radius = std::max(largest_radius, radius);
            }

            // Two spheres on the same line hide each other when the smaller one sits inside
            // the larger one along the vein's step distance, not along the true chord.
            const double step_dist = std::sqrt((x1 - x0) * (x1 - x0) +
                (y1 - y0) * (y1 - y0) + (z1 - z0) * (z1 - z0)) /
                static_cast<double>(feature.size);
            for (int i = 0; i < feature.size - 1; ++i) {
                if (data[static_cast<std::size_t>(i) * 4 + 3] <= 0.0) {
                    continue;
                }
                const double radius = data[static_cast<std::size_t>(i) * 4 + 3];
                for (int j = i + 1; j < feature.size; ++j) {
                    const std::size_t a = static_cast<std::size_t>(i) * 4;
                    const std::size_t b = static_cast<std::size_t>(j) * 4;
                    const double other = data[b + 3];
                    if (other <= 0.0) {
                        continue;
                    }
                    const double dist = static_cast<double>(j - i) * step_dist;
                    const double dr = radius - other;
                    if (dr * dr > dist * dist) {
                        if (dr > 0.0) {
                            data[b + 3] = -1.0;
                        }
                        else {
                            data[a + 3] = -1.0;
                            break;
                        }
                    }
                    if (dist > largest_radius) {
                        break;
                    }
                }
            }

            const int grid_max_x = x_start + size_xz - 1;
            const int grid_max_z = z_start + size_xz - 1;
            const int lowest_y = view.min_y;
            const int highest_y = view.world_top - 1;
            const std::size_t grid_size = static_cast<std::size_t>(size_xz) *
                static_cast<std::size_t>(size_xz);
            scratch.column_min_y.assign(grid_size,
                std::numeric_limits<int>::max());
            scratch.column_max_y.assign(grid_size,
                std::numeric_limits<int>::min());
            std::vector<int>& column_min_y = scratch.column_min_y;
            std::vector<int>& column_max_y = scratch.column_max_y;
            int touched_min_x = size_xz;
            int touched_max_x = -1;
            int touched_min_z = size_xz;
            int touched_max_z = -1;

            for (int i = 0; i < feature.size; ++i) {
                const std::size_t base = static_cast<std::size_t>(i) * 4;
                const double radius = data[base + 3];
                if (radius < 0.0) {
                    continue;
                }
                const double radius_sq = radius * radius;
                const double xx = data[base];
                const double yy = data[base + 1];
                const double zz = data[base + 2];
                const int x_min = std::max(static_cast<int>(std::floor(xx - radius)),
                    x_start);
                const int z_min = std::max(static_cast<int>(std::floor(zz - radius)),
                    z_start);
                const int x_max = std::clamp(static_cast<int>(std::floor(xx + radius)),
                    x_min, grid_max_x);
                const int z_max = std::clamp(static_cast<int>(std::floor(zz + radius)),
                    z_min, grid_max_z);
                touched_min_x = std::min(touched_min_x, x_min - x_start);
                touched_max_x = std::max(touched_max_x, x_max - x_start);
                touched_min_z = std::min(touched_min_z, z_min - z_start);
                touched_max_z = std::max(touched_max_z, z_max - z_start);

                for (int x = x_min; x <= x_max; ++x) {
                    const double dx = static_cast<double>(x) + 0.5 - xx;
                    const double remaining_after_x = radius_sq - dx * dx;
                    if (remaining_after_x <= 0.0) {
                        continue;
                    }
                    const int row_offset = (x - x_start) * size_xz - z_start;
                    for (int z = z_min; z <= z_max; ++z) {
                        const double dz = static_cast<double>(z) + 0.5 - zz;
                        const double remaining = remaining_after_x - dz * dz;
                        if (remaining <= 0.0) {
                            continue;
                        }
                        const double half_span = std::sqrt(remaining);
                        const int y_low = std::max(static_cast<int>(
                            std::floor(yy - 0.5 - half_span)) + 1, lowest_y);
                        const int y_high = std::min(static_cast<int>(
                            std::ceil(yy - 0.5 + half_span)) - 1, highest_y);
                        if (y_low <= y_high) {
                            const std::size_t index = static_cast<std::size_t>(
                                row_offset + z);
                            column_min_y[index] = std::min(column_min_y[index], y_low);
                            column_max_y[index] = std::max(column_max_y[index], y_high);
                        }
                    }
                }
            }

            for (int grid_x = touched_min_x; grid_x <= touched_max_x; ++grid_x) {
                const int x = x_start + grid_x;
                const std::size_t row_offset = static_cast<std::size_t>(grid_x) *
                    static_cast<std::size_t>(size_xz);
                for (int grid_z = touched_min_z; grid_z <= touched_max_z; ++grid_z) {
                    const std::size_t index = row_offset + static_cast<std::size_t>(grid_z);
                    if (column_min_y[index] == std::numeric_limits<int>::max()) {
                        continue;
                    }
                    const int z = z_start + grid_z;
                    if (std::abs((x >> 4) - (pass.origin_x >> 4)) > 1 ||
                        std::abs((z >> 4) - (pass.origin_z >> 4)) > 1) {
                        continue;
                    }
                    const int y_min = std::max(column_min_y[index], pass.view->min_y);
                    const int y_max = std::min(column_max_y[index], pass.view->world_top - 1);
                    for (int y = y_min; y <= y_max; ++y) {
                        placed += apply_cell(pass, feature, random, x, y, z) ? 1 : 0;
                    }
                }
            }
            return placed > 0;
        }

        // One cell inside the vein's box: the first target whose rule accepts the block under
        // it wins, and a target that rolls against air exposure may still drop the cell.
        // Whether a write at this position passes the game's write zone check: the
        // position has to stay inside the origin chunk or one chunk around it.
        static bool writable(const Pass& pass, int x, int y, int z) {
            if (y < pass.view->min_y || y >= pass.view->world_top) {
                return false;
            }
            const int chunk_x = x >> 4;
            const int chunk_z = z >> 4;
            return std::abs(chunk_x - (pass.origin_x >> 4)) <= 1 &&
                std::abs(chunk_z - (pass.origin_z >> 4)) <= 1;
        }

        bool apply(Pass& pass, const OreFeature& feature, RandomSource& random, int x, int y,
            int z) const {
            if (!writable(pass, x, y, z)) {
                return false;
            }
            return apply_cell(pass, feature, random, x, y, z);
        }

        bool apply_cell(Pass& pass, const OreFeature& feature, RandomSource& random, int x,
            int y, int z) const {
            const std::int32_t state = current(pass, x, y, z);
            if (!feature.simple.empty()) {
                const std::int32_t replacement = simple_target(feature, state);
                if (replacement < 0) {
                    return false;
                }
                bool skip_air_check = true;
                if (feature.discard > 0.0f) {
                    if (feature.discard >= 1.0f) {
                        skip_air_check = false;
                    }
                    else {
                        skip_air_check = random.next_legacy_float() >= feature.discard;
                    }
                }
                if (!skip_air_check && touches_air(pass, x, y, z)) {
                    return false;
                }
                write(pass, x, y, z, replacement);
                return true;
            }
            for (const Target& target : feature.targets) {
                if (!target.where.matches(state, y)) {
                    continue;
                }
                bool skip_air_check = true;
                if (feature.discard > 0.0f) {
                    if (feature.discard >= 1.0f) {
                        skip_air_check = false;
                    }
                    else {
                        skip_air_check = random.next_legacy_float() >= feature.discard;
                    }
                }
                if (!skip_air_check && touches_air(pass, x, y, z)) {
                    return false;
                }
                write(pass, x, y, z, target.state);
                return true;
            }
            return false;
        }

        // The three height arrays of an origin come only from that chunk's terrain blocks,
        // so they are the same whenever the ring holds the same chunk again. Keep a few
        // origins per thread and skip the column scans for every repeat.
        struct HeightMemo {
            struct Slot {
                std::uint64_t salt = 0;
                std::uint64_t used = 0;
                std::int32_t origin_x = 0;
                std::int32_t origin_z = 0;
                bool valid = false;
                std::array<int, 256> floor{};
                std::array<int, 256> motion{};
                std::array<int, 256> no_leaves{};
            };
            Slot slots[12]{};
            std::uint64_t tick = 0;
        };

        static HeightMemo& thread_height_memo() {
            static thread_local HeightMemo memo;
            return memo;
        }

        const HeightMemo::Slot* find_origin_heights(const DecorationView& view, int chunk_x,
            int chunk_z) const {
            if (view.terrain_ring == nullptr) {
                return nullptr;
            }
            const std::int32_t origin_x = chunk_x * 16;
            const std::int32_t origin_z = chunk_z * 16;
            const HeightMemo& memo = thread_height_memo();
            for (const HeightMemo::Slot& slot : memo.slots) {
                if (slot.valid && slot.salt == view.ring_salt &&
                    slot.origin_x == origin_x && slot.origin_z == origin_z) {
                    return &slot;
                }
            }
            return nullptr;
        }

        void ensure_heights(Pass& pass, std::int32_t origin_x, std::int32_t origin_z) const {
            if (load_heights(pass, origin_x, origin_z)) {
                return;
            }
            fill_heights(pass, origin_x, origin_z);
            store_heights(pass, origin_x, origin_z);
        }

        bool load_heights(Pass& pass, std::int32_t origin_x, std::int32_t origin_z) const {
            const DecorationView& view = *pass.view;
            if (view.terrain_ring == nullptr) {
                return false;
            }
            HeightMemo& memo = thread_height_memo();
            for (HeightMemo::Slot& slot : memo.slots) {
                if (slot.valid && slot.salt == view.ring_salt &&
                    slot.origin_x == origin_x && slot.origin_z == origin_z) {
                    slot.used = ++memo.tick;
                    pass.heights.assign(slot.floor.begin(), slot.floor.end());
                    pass.motion_heights.assign(slot.motion.begin(), slot.motion.end());
                    pass.no_leaves_heights.assign(slot.no_leaves.begin(), slot.no_leaves.end());
                    return true;
                }
            }
            return false;
        }

        void store_heights(const Pass& pass, std::int32_t origin_x, std::int32_t origin_z) const {
            const DecorationView& view = *pass.view;
            if (view.terrain_ring == nullptr) {
                return;
            }
            HeightMemo& memo = thread_height_memo();
            HeightMemo::Slot* oldest = &memo.slots[0];
            for (HeightMemo::Slot& slot : memo.slots) {
                if (slot.valid && slot.salt == view.ring_salt &&
                    slot.origin_x == origin_x && slot.origin_z == origin_z) {
                    oldest = &slot;
                    break;
                }
                if (!slot.valid) {
                    oldest = &slot;
                    break;
                }
                if (slot.salt != view.ring_salt || slot.used < oldest->used) {
                    oldest = &slot;
                }
            }
            oldest->salt = view.ring_salt;
            oldest->origin_x = origin_x;
            oldest->origin_z = origin_z;
            oldest->valid = true;
            oldest->used = ++memo.tick;
            for (int i = 0; i < 256; ++i) {
                oldest->floor[static_cast<std::size_t>(i)] = pass.heights[static_cast<std::size_t>(i)];
                oldest->motion[static_cast<std::size_t>(i)] = pass.motion_heights[static_cast<std::size_t>(i)];
                oldest->no_leaves[static_cast<std::size_t>(i)] = pass.no_leaves_heights[static_cast<std::size_t>(i)];
            }
        }

        void seed_height_cache(Pass& pass, std::int32_t origin_x, std::int32_t origin_z) const {
            const DecorationView& view = *pass.view;
            const std::size_t kinds = no_leaves_tag_.empty() ? 2u : 3u;
            for (int lz = 0; lz < 16; ++lz) {
                for (int lx = 0; lx < 16; ++lx) {
                    const std::size_t index = static_cast<std::size_t>(lz) * 16 +
                        static_cast<std::size_t>(lx);
                    const std::uint64_t key = (static_cast<std::uint64_t>(
                        static_cast<std::uint32_t>(origin_x + lx)) << 32) |
                        static_cast<std::uint32_t>(origin_z + lz);
                    const int values[3] = { pass.heights[index], pass.motion_heights[index],
                        pass.no_leaves_heights[index] };
                    for (std::size_t kind_index = 0; kind_index < kinds; ++kind_index) {
                        std::vector<std::pair<std::uint64_t, int>>& cache =
                            pass.height_cache[kind_index];
                        const std::size_t mask = cache.size() - 1;
                        std::size_t slot = height_slot(key, mask);
                        for (std::size_t probe = 0; probe <= mask; ++probe) {
                            auto& entry = cache[(slot + probe) & mask];
                            if (entry.second == 0) {
                                entry.first = key;
                                entry.second = values[kind_index] + 2;
                                break;
                            }
                            if (entry.first == key) {
                                entry.second = values[kind_index] + 2;
                                break;
                            }
                        }
                    }
                }
            }
        }

        void fill_heights(Pass& pass, std::int32_t origin_x, std::int32_t origin_z) const {
            const DecorationView& view = *pass.view;
            const bool own_chunk = (origin_x >> 4) == view.cx && (origin_z >> 4) == view.cz;
            const std::int32_t* origin_blocks = nullptr;
            if (view.terrain_ring != nullptr) {
                const int dx = (origin_x >> 4) - view.cx;
                const int dz = (origin_z >> 4) - view.cz;
                if (dx >= -1 && dx <= 1 && dz >= -1 && dz <= 1) {
                    origin_blocks = view.terrain_ring->blocks[dz + 1][dx + 1];
                }
            }
            for (int lz = 0; lz < 16; ++lz) {
                for (int lx = 0; lx < 16; ++lx) {
                    const std::int32_t x = origin_x + lx;
                    const std::int32_t z = origin_z + lz;
                    const int empty = view.min_y - 1;
                    int floor = empty;
                    int motion = empty;
                    int no_leaves = empty;
                    for (int y = view.world_top - 1; y >= view.min_y; --y) {
                        std::int32_t state = -1;
                        if (origin_blocks != nullptr) {
                            state = origin_blocks[
                                static_cast<std::size_t>(y - view.min_y) * 256 +
                                static_cast<std::size_t>(lz) * 16 + static_cast<std::size_t>(lx)];
                        }
                        else if (own_chunk) {
                            state = (*view.blocks)[
                                static_cast<std::size_t>(y - view.min_y) * 256 +
                                static_cast<std::size_t>(z & 15) * 16 +
                                static_cast<std::size_t>(x & 15)];
                        }
                        else if (view.terrain_at) {
                            state = view.terrain_at(x, y, z);
                        }
                        if (state < 0) {
                            continue;
                        }
                        const bool floor_hit = floor_tag_contains(state);
                        const bool fluid = state == view.water || state == view.lava;
                        const bool leafless = !no_leaves_tag_.empty() &&
                            no_leaves_tag_contains(state);
                        if (floor == empty && floor_hit) {
                            floor = y;
                        }
                        if (motion == empty && (floor_hit || fluid)) {
                            motion = y;
                        }
                        if (no_leaves == empty && (leafless || fluid)) {
                            no_leaves = y;
                        }
                        if (floor != empty && motion != empty && no_leaves != empty) {
                            break;
                        }
                    }
                    const std::size_t index = static_cast<std::size_t>(lz) * 16 +
                        static_cast<std::size_t>(lx);
                    pass.heights[index] = floor;
                    pass.motion_heights[index] = motion;
                    pass.no_leaves_heights[index] = no_leaves;
                }
            }
        }

        // The approximate block of a column outside the neighbour ring: the terrain there is
        // only used to keep the stream of a feature in step for positions that cannot write
        // into this chunk, so the density top and the sea level answer it.
        static std::int32_t far_state(const Pass& pass, int x, int y, int z) {
            const DecorationView& view = *pass.view;
            if (!view.column_top) {
                return -1;
            }
            const int top = view.column_top(x, z);
            if (y > top) {
                return y < view.sea_level ? view.water : view.air;
            }
            return view.solid;
        }

        static std::int32_t current(const Pass& pass, int x, int y, int z) {
            const DecorationView& view = *pass.view;
            if (y < view.min_y || y >= view.world_top) {
                return -1;
            }
            const int chunk_x = x >> 4;
            const int chunk_z = z >> 4;
            if (chunk_x == view.cx && chunk_z == view.cz) {
                // Every write of this pass lands in the chunk array as well, so the array is
                // the state of the chunk and a hash lookup on the overlay would only repeat it.
                return (*view.blocks)[
                    static_cast<std::size_t>(y - view.min_y) * 256 +
                    static_cast<std::size_t>(z & 15) * 16 + static_cast<std::size_t>(x & 15)];
            }
            if (std::abs(chunk_x - view.cx) <= 2 && std::abs(chunk_z - view.cz) <= 2) {
                std::int32_t placed = 0;
                if (pass.region->get(x, y, z, placed)) {
                    return placed;
                }
            }
            if (std::abs(chunk_x - view.cx) <= 1 && std::abs(chunk_z - view.cz) <= 1) {
                if (view.terrain_ring != nullptr) {
                    const std::int32_t* chunk = view.terrain_ring->blocks[
                        chunk_z - view.cz + 1][chunk_x - view.cx + 1];
                    if (chunk != nullptr) {
                        return chunk[static_cast<std::size_t>(y - view.min_y) * 256 +
                            static_cast<std::size_t>(z & 15) * 16 +
                            static_cast<std::size_t>(x & 15)];
                    }
                }
                if (view.terrain_at) {
                    const std::int32_t state = view.terrain_at(x, y, z);
                    if (state >= 0) {
                        return state;
                    }
                }
            }
            return far_state(pass, x, y, z);
        }

        static bool touches_air(const Pass& pass, int x, int y, int z) {
            const auto is_air_at = [&pass](int ax, int ay, int az) {
                if (ay < pass.view->min_y || ay >= pass.view->world_top) {
                    return true;
                }
                return current(pass, ax, ay, az) == pass.view->air;
            };
            return is_air_at(x + 1, y, z) || is_air_at(x - 1, y, z) ||
                is_air_at(x, y + 1, z) || is_air_at(x, y - 1, z) ||
                is_air_at(x, y, z + 1) || is_air_at(x, y, z - 1);
        }

        static void write(Pass& pass, int x, int y, int z, std::int32_t state) {
            const DecorationView& view = *pass.view;
            if ((x >> 4) == view.cx && (z >> 4) == view.cz) {
                (*view.blocks)[static_cast<std::size_t>(y - view.min_y) * 256 +
                    static_cast<std::size_t>(z & 15) * 16 +
                    static_cast<std::size_t>(x & 15)] = state;
                (*pass.overlay)[pack(x, y, z)] = state;
                return;
            }
            pass.region->set(x, y, z, state);
        }

        static std::uint64_t pack(int x, int y, int z) {
            return (static_cast<std::uint64_t>(x & 15) << 24) |
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(y + 1024) & 0x3FF) << 12) |
                static_cast<std::uint64_t>(z & 15);
        }

        // The first block of a column that is neither air nor a fluid: the height the game
        // reads when it checks whether a vein starts above the ground.
        static int ocean_floor(const DecorationView& view, int lx, int lz) {
            for (int y = view.world_top - 1; y >= view.min_y; --y) {
                const std::int32_t state = (*view.blocks)[
                    static_cast<std::size_t>(y - view.min_y) * 256 +
                    static_cast<std::size_t>(lz) * 16 + static_cast<std::size_t>(lx)];
                if (state != view.air && state != view.water && state != view.lava) {
                    return y;
                }
            }
            return view.min_y - 1;
        }

        terrain::IdResolver block_;
        std::function<std::int32_t(std::string_view)> state_;
        std::uint64_t seed_ = 0;
        Json configured_doc_;
        Json placed_doc_;
        Json processor_doc_;
        Json biome_doc_;
        Json tag_doc_;
        Json parameter_doc_;
        Json provider_doc_;
        std::unordered_map<std::string, Json> providers_;
        std::unordered_map<std::string, Json> configured_;
        std::unordered_map<std::string, Json> placed_;
        std::unordered_map<std::string, Json> biomes_;
        std::unordered_map<std::string, std::unordered_set<std::int32_t>> tags_;
        std::vector<std::string> biome_names_;
        std::unordered_map<std::string, int> biome_ids_;
        std::vector<OreFeature> features_;
        std::vector<DiskFeature> disks_;
        std::vector<PatchFeature> patches_;
        std::vector<KelpFeature> kelps_;
        std::vector<SeagrassFeature> seagrasses_;
        std::vector<MultifaceFeature> multifaces_;
        std::vector<SpringFeature> springs_;
        std::vector<BlobFeature> blobs_;
        std::vector<NeighborSpreadFeature> spreads_;
        std::vector<RoomFeature> rooms_;
        std::vector<MagmaFeature> magmas_;
        std::vector<VineFeature> vines_;
        std::vector<LakeFeature> lakes_;
        std::vector<ForestFeature> forests_;
        std::vector<IceFeature> ices_;
        std::vector<SelectorFeature> selectors_;
        std::vector<SpeleothemClusterFeature> clusters_;
        std::vector<LargeSpeleothemFeature> larges_;
        std::vector<SpikeFeature> spikes_;
        std::vector<IcebergFeature> icebergs_;
        std::vector<CrevasseFeature> crevasses_;
        std::vector<FreezeFeature> freezes_;
        std::vector<DeltaFeature> deltas_;
        std::vector<HugeFungusFeature> funguses_;
        std::vector<GeodeFeature> geodes_;
        std::vector<MushroomSelectorFeature> mushroom_selectors_;
        std::vector<OverlayFeature> overlays_;
        std::vector<SequenceFeature> sequences_;
        std::vector<FossilFeature> fossils_;
        GeodeNoise geode_noise_;
        std::vector<BiomeWeather> weather_;
        std::unordered_set<std::int32_t> floor_tag_;
        std::vector<std::uint8_t> floor_dense_;
        std::int32_t bedrock_ = -1;
        std::unordered_set<std::int32_t> no_leaves_tag_;
        std::vector<std::uint8_t> no_leaves_dense_;
        std::vector<std::vector<Entry>> steps_;
        std::vector<std::uint8_t> overworld_mask_;
        bool loaded_ = false;
    };

    // A block predicate reads one cell of the chunk (with its offset applied) and answers the
    // small tree the data describes. A cell the pass does not hold answers -1, which no block
    // list contains, so a predicate outside the chunk is false.
    inline bool OreDecoration::BlockPredicate::matches(const Pass& pass, int x, int y, int z) const {
        const int px = x + dx;
        const int py = y + dy;
        const int pz = z + dz;
        switch (kind) {
        case Kind::Block:
        case Kind::Fluid:
        case Kind::Tag: {
            const std::int32_t state = OreDecoration::current(pass, px, py, pz);
            if (!flat.empty()) {
                return flat_contains(flat, state);
            }
            return states.find(state) != states.end();
        }
        case Kind::Always:
            return true;
        case Kind::InsideWorldBounds:
            return py >= pass.view->min_y && py < pass.view->world_top &&
                px > -30000000 && px < 30000000 && pz > -30000000 && pz < 30000000;
        case Kind::Solid: {
            const std::int32_t state = OreDecoration::current(pass, px, py, pz);
            if (state < 0 || state == pass.view->air || state == pass.view->water ||
                state == pass.view->lava) {
                return false;
            }
            // A block without collision, such as glow lichen or a plant, is not solid. The
            // motion-blocking tag of the terrain stands in for collision where the pass has
            // no block shapes.
            return pass.floor_tag == nullptr || floor_state(pass, state);
        }
        case Kind::SturdyFace: {
            const std::int32_t state = OreDecoration::current(pass, px, py, pz);
            if (state < 0 || state == pass.view->air || state == pass.view->water ||
                state == pass.view->lava) {
                return false;
            }
            return pass.floor_tag != nullptr && floor_state(pass, state);
        }
        case Kind::All:
            for (const auto& child : children) {
                if (!child.matches(pass, px, py, pz)) {
                    return false;
                }
            }
            return true;
        case Kind::Any:
            for (const auto& child : children) {
                if (child.matches(pass, px, py, pz)) {
                    return true;
                }
            }
            return false;
        case Kind::Not:
            return children.empty() ? true : !children.front().matches(pass, px, py, pz);
        case Kind::Never:
            break;
        }
        return false;
    }

} // namespace terila::world::worldgen
