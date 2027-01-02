#pragma once

// The overworld generator, driven by the game's own worldgen data.
//
// The shape of the land comes from the noise router and the density functions, the surface
// material from the material rule chain and the biomes from the multi-noise parameter list;
// this file only decides how to sample them. The density field is evaluated on the 4x8 cell
// grid the game interpolates over and every block is the sign of that field, so overhangs and
// cave systems fall out of the data instead of a heightmap. A single block lookup samples the
// same cell corners, so a streamed chunk and a block read always agree.
//
// Deliberate simplifications, all of them documented where they matter: no structure blending
// or beardifier, no carvers (caves are the negative space of the density field) and no
// features beyond the tree and cactus pass here.

#include "world/block_cache.hpp"
#include "world/chunk.hpp"
#include "world/light_engine.hpp"
#include "world/simd.hpp"
#include "world/terrain_biomes.hpp"
#include "world/terrain_noise.hpp"
#include "world/worldgen/chunk_sections.hpp"
#include "version/mc_version.hpp"
#include "world/worldgen/aquifer.hpp"
#include "world/worldgen/cache_config.hpp"
#include "world/worldgen/terrain_blocks.hpp"
#include "world/worldgen/pipeline/chunk_builder.hpp"
#include "world/worldgen/terrain/column_fill.hpp"
#include "world/worldgen/carver.hpp"
#include "world/worldgen/column.hpp"
#include "world/worldgen/density_grid.hpp"
#include "world/worldgen/dimension.hpp"
#include "world/worldgen/gpu/density_device.hpp"
#include "world/worldgen/pipeline/heightmap.hpp"
#include "world/worldgen/settings.hpp"
#include "world/worldgen/surface/material.hpp"
#include "world/worldgen/structures/structures.hpp"
#include "world/worldgen/surface/ores.hpp"
#include "world/worldgen/feature/vegetation.hpp"
#include "world/worldgen/surface/vegetation.hpp"
#include "log/logger.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    // Hashes a biome name straight from a view, so the section packing's thousands of
    // lookups do not build a temporary string for every cell.
    struct BiomeNameHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view name) const noexcept {
            return std::hash<std::string_view>{}(name);
        }
        std::size_t operator()(const std::string& name) const noexcept {
            return std::hash<std::string_view>{}(name);
        }
    };

    class Generator {
    public:
        bool init(int min_y, int section_count, std::uint32_t seed,
            const terrain::IdResolver& block, const terrain::IdResolver& biome,
            const StateTextResolver& state = {},
            DimensionKind kind = DimensionKind::Overworld,
            const StateRotator& rotate = {},
            const LightTable* light_table = nullptr) {
            min_y_ = min_y;
            section_count_ = section_count;
            seed_ = seed;
            zoom_seed_ = BiomeParameters::obfuscate_seed(static_cast<std::int64_t>(seed));
            kind_ = kind;
            dimension_ = dimension_type_of(kind);
            has_skylight_ = dimension_.has_skylight;
            const CacheConfig& caches = cache_config();
            surface_height_slots_ = caches.surface_height_slots;
            raw_biome_slots_ = caches.raw_biome_slots;
            block_biome_slots_ = caches.block_biome_slots;
            carver_biome_slots_ = caches.carver_biome_slots;
            column_sets_ = caches.column_sets;
            ore_biome_quarter_ = static_cast<int>(caches.ore_biome_quarter);
            retain_margin_ = static_cast<std::int32_t>(caches.retain_margin);
            block_cache_ = std::make_shared<BlockSampleCache>(caches.block_sample_slots);
            cell_cache_ = std::make_shared<CellCache<Column>>(caches.cell_slots);
            grid_slots_ = caches.grid_slots;
            mask_slots_ = caches.mask_slots;
            terrain_slots_ = caches.terrain_slots;
            climate_slots_ = caches.climate_slots;
            depth_column_slots_ = caches.depth_column_slots;
            world_id_ = next_world_id();
            cache_salt_ = static_cast<std::uint64_t>(seed) * 0x9E3779B97F4A7C15ull + 1;

            const auto resolved_blocks = terrain::resolve_blocks(block);
            if (!resolved_blocks) {
                return false;
            }
            blocks_ = *resolved_blocks;
            if (!terrain::resolve_biomes(biome, blocks_, biomes_)) {
                return false;
            }
            // The surface rules test the biome the data names, which is the full registry and
            // not the smaller table this build folds the climate into.
            biome_registry_ = biome;
            for (std::size_t index = 0; index < biomes_.size(); ++index) {
                biome_index_[terrain::kBiomeNames[index]] = static_cast<int>(index);
            }

            // What grows on a biome comes from its own placed features, not from a table: the
            // densities, the species mix and the flower fields are read before the planter
            // copies the table.
            std::vector<StateProvider> providers;
            if (kind == DimensionKind::Overworld) {
                VegetationPlan vegetation;
                if (!vegetation.load(block)) {
                    LOG_WARN(Chunk, "terrain: the vegetation features cannot be read, the "
                        "biome table keeps its own numbers");
                }
                else {
                    vegetation.apply(biomes_);
                    providers = vegetation.providers();
                }
            }

            if (!settings_.load(seed, dimension_noise_preset(kind),
                    dimension_biome_preset(kind))) {
                LOG_WARN(Chunk, "terrain: the worldgen settings of {} are missing or broken",
                    dimension_.name);
                return false;
            }
            // A dimension is taller than its noise field (both the nether and the end are
            // 256 blocks high around a 128 block field), so the chunk height comes from the
            // dimension and the noise only decides where the ground is inside it.
            if (kind == DimensionKind::Overworld &&
                settings_.section_count() != section_count_) {
                LOG_WARN(Chunk, "terrain: {} sections expected, the settings describe {}",
                    section_count_, settings_.section_count());
            }
            sea_level_ = settings_.sea_level();
            fluid_ = block(settings_.default_fluid()).value_or(blocks_.air);
            deep_default_ = kind == DimensionKind::Nether ? blocks_.netherrack
                : (kind == DimensionKind::End ? blocks_.end_stone : blocks_.deepslate);
            world_top_ = min_y_ + section_count_ * 16;
            cache_slots_ = settings_.density().cache_slot_count();
            interp_slots_ = settings_.density().interp_slot_count();

            // The field of one chunk is a few thousand independent lattice points, so the
            // same tree can be walked on a device. The plan is built either way and the
            // backend only decides where the batch runs.
            // The plan owns the tables the device holds, so the last copy of this generator
            // gives them back instead of leaving them on the device for the rest of the run.
            gpu_plan_ = std::shared_ptr<gpu::DensityPlan>(
                new gpu::DensityPlan(gpu::build_plan(settings_.final_density())),
                [](gpu::DensityPlan* plan) {
                    gpu::DensityDevice::shared().forget(plan->id);
                    delete plan;
                });
            gpu_ready_ = gpu_plan_->usable() && gpu::use_device();
            if (gpu::use_device() && !gpu_plan_->usable()) {
                LOG_WARN(Chunk, "worldgen: the device path has no {} node, the chunk workers "
                    "keep the field", gpu_plan_->unsupported);
            }
            if (gpu_ready_ && gpu::backend() == gpu::Backend::Auto) {
                // The first generator on the process decides for all of them: the same tree
                // shape is measured once, on both sides, and the faster side keeps the work.
                gpu_ready_ = gpu::prefer_device_for(*gpu_plan_,
                    [this](double x, double y, double z) {
                        EvalContext& context = thread_context();
                        context.reset(cache_slots_);
                        return sample_density(x, y, z, context);
                    });
            }
            surface_noise_ = settings_.density().noise("minecraft:surface");
            surface_secondary_noise_ =
                settings_.density().noise("minecraft:surface_secondary");
            depth_split_ = false;
            if (const DfPtr depth_root = settings_.root("depth")) {
                depth_split_ = settings_.density().split_column_height(depth_root,
                    depth_column_, depth_height_, depth_column_first_);
            }

            if (!material_.load(settings_.material_rules_text(),
                settings_.material_conditions_text(),
                settings_.density(),
                [&block](std::string_view name) { return block(name); },
                [this](std::string_view name) -> std::optional<std::int32_t> {
                    if (biome_registry_) {
                        if (const auto id = biome_registry_(name)) {
                            return id;
                        }
                    }
                    const int index = biome_index_for(name);
                    if (index < 0) {
                        return std::nullopt;
                    }
                    return biomes_[static_cast<std::size_t>(index)].id;
                },
                settings_.material_rule_id(), min_y_, seed_)) {
                LOG_WARN(Chunk, "terrain: the material rules cannot be loaded");
                return false;
            }
            // The ore vein rules resolve their density functions while the chain loads, so the
            // slot counts have to be read again before any chunk asks for a context.
            cache_slots_ = settings_.density().cache_slot_count();
            interp_slots_ = settings_.density().interp_slot_count();

            // A caller that carries the block data hands over the light properties of every
            // state; without it the generator keeps its own short table, which is what the
            // tests and any caller without a registry still get.
            if (light_table != nullptr) {
                light_rules_ = rules_from(*light_table);
            }
            else {
                light_rules_ = terrain::light_rules_for(blocks_);
                terrain::add_placed_light_sources(light_rules_, block);
            }
            plants_.init(blocks_, biomes_, sea_level_, providers);
            // Every dimension names the carvers of a biome in its own biome list, so the
            // table is keyed by the biome's name and each dimension reads its own: the
            // nether's biomes name a nether cave, the overworld's a cave or a canyon. Ores
            // and surface structures still belong to the overworld.
            if (!settings_.load_carvers()) {
                LOG_WARN(Chunk, "terrain: the carvers of this build cannot be read");
            }
            const auto structure_biome = [this](std::string_view name) -> int {
                // The data names the full registry, not the smaller table this build folds the
                // climate into: a cave, a grove or a deep dark biome has no entry there, and
                // a structure whose biomes do not resolve would sit everywhere. The caller's
                // registry answers those names.
                if (biome_registry_) {
                    if (const auto id = biome_registry_(name)) {
                        return *id;
                    }
                }
                const int index = biome_index_for(name);
                return index < 0 ? -1 : biomes_[static_cast<std::size_t>(index)].id;
            };
            if (kind_ == DimensionKind::Overworld) {
                ores_.init(static_cast<std::uint64_t>(seed_), min_y_, world_top_ - 1, blocks_,
                    block, state);
                structures_.init(static_cast<std::uint64_t>(seed_), block, structure_biome,
                    built_structures(), state, rotate, true, DimensionKind::Overworld);
            }
            else if (kind_ == DimensionKind::Nether) {
                structures_.init(static_cast<std::uint64_t>(seed_), block, structure_biome, {},
                    state, rotate, true, DimensionKind::Nether);
            }
            ready_ = true;
            return ready_;
        }

        bool ready() const { return ready_; }
        DimensionKind kind() const { return kind_; }
        const DimensionType& dimension() const { return dimension_; }
        std::uint32_t seed() const { return seed_; }
        int min_y() const { return min_y_; }
        int section_count() const { return section_count_; }
        int sea_level() const { return sea_level_; }
        const LightRules& light_rules() const { return light_rules_; }
        const Settings& settings() const { return settings_; }

        // The height of a column is the density walk itself. The climate, the biome and the
        // surface rules the column also carries are what the block fill paints with, and none
        // of them can change this answer: a blended column already overwrites the height with
        // its own walk. So a caller that asks for heights only - the spawn search asks nine
        // hundred columns - pays one walk instead of five.
        // The density walk alone: the spawn search asks nine hundred columns for a height
        // and nothing else, so it skips the climate and the surface rules a full column
        // carries.
        int density_height(std::int32_t x, std::int32_t z) const {
            return density_top(x, z);
        }

        // Surface heights of columns outside the decoration ring: each neighbouring chunk
        // asks the same border columns again, so keep a small direct-mapped per-thread memo.
        int decoration_surface_height(std::int32_t x, std::int32_t z) const {
            struct Slot {
                std::uint64_t key = 0;
                std::uint32_t world = 0;
                int height = 0;
            };
            static thread_local std::vector<Slot> slots;
            if (slots.size() != surface_height_slots_) {
                slots.resize(surface_height_slots_);
            }
            const std::uint32_t world = static_cast<std::uint32_t>(world_id_);
            const std::uint64_t key = (static_cast<std::uint64_t>(
                static_cast<std::uint32_t>(x)) << 32) |
                static_cast<std::uint32_t>(z);
            const std::size_t mask = slots.size() - 1;
            Slot& entry = slots[static_cast<std::size_t>(
                terrain::detail::hash64(key)) & mask];
            if (entry.world == world && entry.key == key) {
                return entry.height;
            }
            entry.world = world;
            entry.key = key;
            entry.height = density_top(x, z);
            return entry.height;
        }

        int surface_height(std::int32_t x, std::int32_t z) const {
            // The structure pass asks for the ground of every piece that reaches into this
            // chunk, and the pieces repeat those coordinates for each column they cover. The
            // column cache already carries the height the fill walked, so the field is walked
            // once per column instead of once per question.
            ColumnCache& cache = thread_cache();
            return cached_column(x, z, cache).height;
        }

        int biome_at(std::int32_t x, std::int32_t z) const {
            ColumnCache& cache = thread_cache();
            return cached_column(x, z, cache).biome;
        }

        // The registry id of the column's biome, which is what a client and a plugin outside
        // this generator name it by. The table index biome_at answers is the generator's own.
        int ore_biome_id(const std::string* name) const {
            struct Slot {
                std::uint64_t world = 0;
                const std::string* name = nullptr;
                int id = -1;
            };
            static thread_local std::array<Slot, 64> slots{};
            const std::size_t index = reinterpret_cast<std::size_t>(name) & 63u;
            Slot& slot = slots[index];
            if (slot.name == name && slot.world == world_id_) {
                return slot.id;
            }
            slot.name = name;
            slot.world = world_id_;
            slot.id = ores_.biome_id(*name);
            return slot.id;
        }

        int biome_registry_id_at(std::int32_t x, std::int32_t z) const {
            const int index = biome_at(x, z);
            if (index < 0 || index >= static_cast<int>(biomes_.size())) return -1;
            return biomes_[static_cast<std::size_t>(index)].id;
        }

        // The name the game gives one 4x4x4 cell. Terrain paints a column from the biome at its
        // surface; the cell a vein sits in belongs to the cave biome there, and the game names
        // that one by the nearest entry of its climate table.
        const std::string* raw_biome_name_at_quart(std::int32_t x, int y, std::int32_t z) const {
            const ClimateSample climate = climate_sample(x, z);
            return settings_.climate().nearest(climate_point_at(x, y, z, climate));
        }

        // The raw noise biome of a quart cell, kept per thread: a block-resolution biome
        // lookup asks eight corners and the feature pass asks about hundreds of anchors in
        // one chunk, so each corner is paid once.
        const std::string* raw_biome_cached(std::int32_t qx, int qy,
            std::int32_t qz) const {
            struct Slot {
                std::uint64_t world = 0;
                std::int32_t qx = 0;
                int qy = 0;
                std::int32_t qz = 0;
                bool valid = false;
                const std::string* name = nullptr;
            };
            static thread_local std::vector<Slot> slots;
            if (slots.size() != raw_biome_slots_) {
                slots.resize(raw_biome_slots_);
            }
            const std::uint64_t key = terrain::detail::hash64(
                (static_cast<std::uint64_t>(world_id_) * 0x9E3779B97F4A7C15ull) ^
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(qx)) << 42) ^
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(qz)) << 21) ^
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(qy)));
            Slot& slot = slots[static_cast<std::size_t>(key) & (slots.size() - 1)];
            if (slot.valid && slot.world == world_id_ && slot.qx == qx && slot.qy == qy &&
                slot.qz == qz) {
                return slot.name;
            }
            slot.world = world_id_;
            slot.qx = qx;
            slot.qy = qy;
            slot.qz = qz;
            slot.valid = true;
            slot.name = raw_biome_name_at_quart(qx * 4, qy * 4, qz * 4);
            return slot.name;
        }

        const std::string* block_biome_name_at(std::int32_t x, int y,
            std::int32_t z) const {
            // A feature anchor repeats in every chunk of the ring it reaches into, so the
            // block-resolution answer is kept past the single call.
            struct Slot {
                std::uint64_t world = 0;
                std::int32_t x = 0;
                int y = 0;
                std::int32_t z = 0;
                bool valid = false;
                const std::string* name = nullptr;
            };
            static thread_local std::vector<Slot> slots;
            if (slots.size() != block_biome_slots_) {
                slots.resize(block_biome_slots_);
            }
            const std::uint64_t key = terrain::detail::hash64(
                (static_cast<std::uint64_t>(world_id_) * 0x9E3779B97F4A7C15ull) ^
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 40) ^
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(z)) << 12) ^
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(y)));
            Slot& slot = slots[static_cast<std::size_t>(key) & (slots.size() - 1)];
            if (slot.valid && slot.world == world_id_ && slot.x == x && slot.y == y &&
                slot.z == z) {
                return slot.name;
            }
            std::int32_t qx = 0;
            int qy = 0;
            std::int32_t qz = 0;
            BiomeParameters::zoom_block(zoom_seed_, x, y, z, qx, qy, qz);
            const std::string* name = raw_biome_cached(qx, qy, qz);
            slot.world = world_id_;
            slot.x = x;
            slot.y = y;
            slot.z = z;
            slot.valid = true;
            slot.name = name;
            return name;
        }

        const std::string* biome_cell_name_at(std::int32_t x, int y, std::int32_t z) const {
            if (kind_ != DimensionKind::Overworld) {
                const std::int32_t cell_x = (x >> 2) << 2;
                const std::int32_t cell_y = (y >> 2) << 2;
                const std::int32_t cell_z = (z >> 2) << 2;
                const ClimateSample climate = climate_sample(cell_x, cell_z);
                return settings_.climate().nearest(
                    climate_point_at(cell_x, cell_y, cell_z, climate));
            }
            // A stored biome cell is the zoomed answer: the cell draws a fiddle offset for
            // each corner of its quart box and takes the raw noise biome of the closest.
            const std::int32_t qx = x >> 2;
            const std::int32_t qy = y >> 2;
            const std::int32_t qz = z >> 2;
            std::int32_t dx = 0;
            std::int32_t dy = 0;
            std::int32_t dz = 0;
            BiomeParameters::zoom_corner(zoom_seed_, qx, qy, qz, dx, dy, dz);
            return raw_biome_name_at_quart((qx + dx) * 4, (qy + dy) * 4, (qz + dz) * 4);
        }

        // The biome of one block rather than of a column, which is what the decoration pass
        // asks: in the game's settings a cave has a biome of its own.
        const std::string* biome_name_at(std::int32_t x, int y, std::int32_t z) const {
            return biome_cell_name_at(x, y, z);
        }

        // The ore feature pass asks the block-resolution biome of many anchors in the ring of
        // chunks about to be decorated. The answer is a quart cell of the zoomed biome, so the
        // chunk's ring keeps one small dense table of ore biome ids and only fills a cell the
        // first time a feature asks for it.
        struct DenseOreBiomes {
            struct Corner {
                double x = 0.0;
                double y = 0.0;
                double z = 0.0;
            };
            std::uint64_t world = 0;
            int base_qx = 0;
            int base_qz = 0;
            int base_qy = 0;
            int side = 17;
            int rows = 0;
            bool valid = false;
            std::vector<std::int16_t> values;
            // Fiddle offsets of the quart corners inside the same ring, filled on first use.
            std::vector<Corner> corners;
            std::vector<std::uint8_t> corner_ready;
            // Zoom winner of every block inside a quart cell: 8 marks an entry that has not
            // been resolved yet, 0..7 is the corner bits the block zooms to.
            std::vector<std::uint8_t> winners;
        };

        static DenseOreBiomes& thread_ore_biomes() {
            static thread_local DenseOreBiomes table;
            return table;
        }

        void begin_ore_biome_ring(int cx, int cz) const {
            DenseOreBiomes& table = thread_ore_biomes();
            table.side = 2 * ore_biome_quarter_ + 1;
            const int rows = (world_top_ - min_y_) / 4 + 2;
            const std::size_t cells = static_cast<std::size_t>(table.side) *
                static_cast<std::size_t>(table.side) * static_cast<std::size_t>(rows);
            if (table.values.size() != cells) {
                table.values.resize(cells);
            }
            std::fill(table.values.begin(), table.values.end(), static_cast<std::int16_t>(-2));
            if (table.winners.size() != cells * 64) {
                table.winners.resize(cells * 64);
            }
            std::fill(table.winners.begin(), table.winners.end(), static_cast<std::uint8_t>(8));
            const int corner_side = table.side + 1;
            const std::size_t corner_cells = static_cast<std::size_t>(corner_side) *
                static_cast<std::size_t>(corner_side) * static_cast<std::size_t>(rows + 1);
            if (table.corners.size() != corner_cells) {
                table.corners.resize(corner_cells);
                table.corner_ready.resize(corner_cells);
            }
            std::fill(table.corner_ready.begin(), table.corner_ready.end(),
                static_cast<std::uint8_t>(0));
            table.world = world_id_;
            table.base_qx = cx * 4 - ore_biome_quarter_;
            table.base_qz = cz * 4 - ore_biome_quarter_;
            table.base_qy = min_y_ >> 2;
            table.rows = rows;
            table.valid = true;
        }

        // The block zoom of the biome field with the corner fiddle offsets kept per quarter
        // cell, so a feature anchor does not rebuild the same eight corners over and over.
        void zoom_block_ring(DenseOreBiomes& table, int x, int y, int z, std::int32_t& qx,
            int& qy, std::int32_t& qz) const {
            const std::int32_t ax = x - 2;
            const int ay = y - 2;
            const std::int32_t az = z - 2;
            const std::int32_t px = ax >> 2;
            const int py = ay >> 2;
            const std::int32_t pz = az >> 2;
            const int ix = px - table.base_qx;
            const int iy = py - table.base_qy;
            const int iz = pz - table.base_qz;
            if (ix < 0 || ix >= table.side || iy < 0 || iy >= table.rows || iz < 0 ||
                iz >= table.side) {
                BiomeParameters::zoom_block(zoom_seed_, x, y, z, qx, qy, qz);
                return;
            }
            const std::size_t cell = (static_cast<std::size_t>(iy) *
                static_cast<std::size_t>(table.side) + static_cast<std::size_t>(iz)) *
                static_cast<std::size_t>(table.side) + static_cast<std::size_t>(ix);
            const std::size_t sub = ((static_cast<std::size_t>(ay & 3) << 4) |
                (static_cast<std::size_t>(ax & 3) << 2) | static_cast<std::size_t>(az & 3));
            const std::size_t winner_index = cell * 64 + sub;
            std::uint8_t winner = table.winners[winner_index];
            if (winner == 8) {
                const double fx = static_cast<double>(ax & 3) / 4.0;
                const double fy = static_cast<double>(ay & 3) / 4.0;
                const double fz = static_cast<double>(az & 3) / 4.0;
                const int corner_side = table.side + 1;
                double best = std::numeric_limits<double>::infinity();
                int chosen = 0;
                for (int i = 0; i < 8; ++i) {
                    const bool even_x = (i & 4) == 0;
                    const bool even_y = (i & 2) == 0;
                    const bool even_z = (i & 1) == 0;
                    const int cx = ix + (even_x ? 0 : 1);
                    const int cy = iy + (even_y ? 0 : 1);
                    const int cz = iz + (even_z ? 0 : 1);
                    const std::size_t index = (static_cast<std::size_t>(cy) *
                        static_cast<std::size_t>(corner_side) + static_cast<std::size_t>(cz)) *
                        static_cast<std::size_t>(corner_side) + static_cast<std::size_t>(cx);
                    if (table.corner_ready[index] == 0) {
                        DenseOreBiomes::Corner& corner = table.corners[index];
                        BiomeParameters::fiddle_offsets(zoom_seed_, table.base_qx + cx,
                            table.base_qy + cy, table.base_qz + cz, corner.x, corner.y, corner.z);
                        table.corner_ready[index] = 1;
                    }
                    const DenseOreBiomes::Corner& corner = table.corners[index];
                    const double dx = (even_x ? fx : fx - 1.0) + corner.x;
                    const double dy = (even_y ? fy : fy - 1.0) + corner.y;
                    const double dz = (even_z ? fz : fz - 1.0) + corner.z;
                    const double distance = dx * dx + dy * dy + dz * dz;
                    if (distance < best) {
                        best = distance;
                        chosen = i;
                    }
                }
                winner = static_cast<std::uint8_t>(chosen);
                table.winners[winner_index] = winner;
            }
            qx = (winner & 4) == 0 ? px : px + 1;
            qy = (winner & 2) == 0 ? py : py + 1;
            qz = (winner & 1) == 0 ? pz : pz + 1;
        }

        int ore_biome_id_at(std::int32_t x, int y, std::int32_t z) const {
            const std::string* name = block_biome_name_at(x, y, z);
            return name == nullptr ? -1 : ore_biome_id(name);
        }

        int ore_biome_at(std::int32_t x, int y, std::int32_t z) const {
            std::int32_t qx = 0;
            int qy = 0;
            std::int32_t qz = 0;
            DenseOreBiomes& table = thread_ore_biomes();
            const bool ring = table.valid && table.world == world_id_;
            if (ring) {
                zoom_block_ring(table, x, y, z, qx, qy, qz);
                const int ox = qx - table.base_qx;
                const int oz = qz - table.base_qz;
                const int oy = qy - table.base_qy;
                if (ox >= 0 && ox < table.side && oz >= 0 && oz < table.side &&
                    oy >= 0 && oy < table.rows) {
                    const std::size_t index = (static_cast<std::size_t>(oy) *
                        static_cast<std::size_t>(table.side) +
                        static_cast<std::size_t>(oz)) * static_cast<std::size_t>(table.side) +
                        static_cast<std::size_t>(ox);
                    std::int16_t id = table.values[index];
                    if (id == -2) {
                        const std::string* name = raw_biome_cached(qx, qy, qz);
                        const int value = name == nullptr ? -1 : ore_biome_id(name);
                        id = value >= 0 && value < 30000
                            ? static_cast<std::int16_t>(value) : static_cast<std::int16_t>(-1);
                        table.values[index] = id;
                    }
                    return id;
                }
            }
            else {
                BiomeParameters::zoom_block(zoom_seed_, x, y, z, qx, qy, qz);
            }
            const std::string* name = raw_biome_cached(qx, qy, qz);
            return name == nullptr ? -1 : ore_biome_id(name);
        }

        // A single block, in the four kinds the world rules test.
        terrain::BlockKind kind_at(std::int32_t x, std::int32_t y, std::int32_t z) const {
            const std::int32_t state = state_at(x, y, z);
            if (state == blocks_.air) return terrain::BlockKind::Air;
            if (state == blocks_.water) return terrain::BlockKind::Water;
            if (state == blocks_.grass) return terrain::BlockKind::Soil;
            if (state == blocks_.snow) return terrain::BlockKind::Plant;
            for (const std::int32_t leaves : { blocks_.oak_leaves, blocks_.spruce_leaves,
                blocks_.birch_leaves, blocks_.jungle_leaves, blocks_.acacia_leaves }) {
                if (state == leaves) return terrain::BlockKind::Plant;
            }
            return terrain::BlockKind::Solid;
        }

        std::int32_t state_at(std::int32_t x, std::int32_t y, std::int32_t z) const {
            ColumnCache& cache = thread_cache();
            return state_at_with(x, y, z, [this, &cache](std::int32_t cx, std::int32_t cz) {
                return cached_column(cx, cz, cache);
            });
        }

        std::int32_t state_at(std::int32_t x, std::int32_t y, std::int32_t z,
            ColumnCache& cache) const {
            return state_at_with(x, y, z, [this, &cache](std::int32_t cx, std::int32_t cz) {
                return cached_column(cx, cz, cache);
            });
        }

        int sky_top(std::int32_t x, std::int32_t z) const {
            if (!has_skylight_) {
                return min_y_ - 1;
            }
            ColumnCache& cache = thread_cache();
            return sky_top_with(x, z, [this, &cache](std::int32_t cx, std::int32_t cz) {
                return cached_column(cx, cz, cache);
            });
        }

        int sky_top(std::int32_t x, std::int32_t z, ColumnCache& cache) const {
            if (const Column* hit = cache.find(x, z);
                hit != nullptr && hit->sky != Column::kNoSky) {
                return hit->sky;
            }
            const int value = sky_top_with(x, z, [this, &cache](std::int32_t cx, std::int32_t cz) {
                return cached_column(cx, cz, cache);
            });
            cache.set_sky(x, z, value);
            return value;
        }

        template<class ColumnFn>
        int sky_top_with(std::int32_t x, std::int32_t z, ColumnFn&& get_column) const {
            // A roofed dimension never sees the sky, so nothing casts a shadow into it.
            if (!has_skylight_) {
                return min_y_ - 1;
            }
            return plants_.sky_top(x, z, std::forward<ColumnFn>(get_column));
        }

        template<class ColumnFn>
        std::int32_t state_at_with(std::int32_t x, std::int32_t y, std::int32_t z,
            ColumnFn&& get_column) const {
            if (y < min_y_ || y >= world_top_) {
                return blocks_.air;
            }
            const Column col = get_column(x, z);
            std::int32_t state = block_at(x, y, z, col);
            if (state == blocks_.air) {
                state = plants_.apply(x, y, z, state, get_column);
            }
            if (state == blocks_.air) {
                state = ground_plant(x, y, z, col);
            }
            if (state == fluid_ && kind_ == DimensionKind::Overworld) {
                if (const std::int32_t placed = ores_.vein_at(x, y, z); placed != 0) {
                    state = placed;
                }
            }
            return state;
        }

        Chunk generate(std::int32_t cx, std::int32_t cz) const {
            // The margin passes below read columns just outside this chunk; while a chunk is
            // in flight those columns are worth a whole grid, and a lone block read is not.
            const GenerationScope generating(cx, cz);
            Chunk chunk;
            chunk.x = cx;
            chunk.z = cz;
            chunk.min_y = min_y_;
            chunk.section_count = section_count_;

            const int world_height = section_count_ * 16;
            const std::int32_t wx0 = cx * 16;
            const std::int32_t wz0 = cz * 16;

            // The builder keeps its storage across the chunks of this worker thread, so a
            // chunk does not allocate a fresh block array.
            static thread_local ChunkBuilder builder;
            builder.begin(wx0, wz0, min_y_, section_count_);
            std::vector<std::int32_t>& blocks = builder.blocks();
            const auto put = [](std::int32_t wx, std::int32_t y, std::int32_t wz,
                std::int32_t state) { builder.set(wx, y, wz, state); };
            const auto put_if_air = [air = blocks_.air](std::int32_t wx,
                std::int32_t y, std::int32_t wz, std::int32_t state) {
                builder.set_if_air(wx, y, wz, state, air);
            };

            ColumnCache& cache = thread_cache();
            // Columns of far away chunks are never asked again; dropping them keeps the
            // table's ways free for this chunk and its neighbours instead of letting old
            // chunks evict the halo columns the light pass is about to read.
            cache.retain_near(wx0, wz0, retain_margin_);
            const bool timed = std::getenv("TERILA_WORLDGEN_TIME") != nullptr;
            auto stamp = std::chrono::steady_clock::now();
            const auto mark = [&](const char* stage) {
                if (!timed) {
                    return;
                }
                const auto now = std::chrono::steady_clock::now();
                LOG_INFO(Chunk, "worldgen {}: {:.1f} ms ({} samples, {} tops)", stage,
                    std::chrono::duration<double, std::milli>(now - stamp).count(),
                    static_cast<unsigned long long>(probe_samples()),
                    static_cast<unsigned long long>(probe_tops()));
                probe_samples() = 0;
                probe_tops() = 0;
                stamp = now;
            };

            // Structures are chosen before the density field: their terrain adaptation is
            // part of the field, so the beardifier has to be in place before the grid is
            // sampled. Their plans are kept until the surface is filled and carved.
            thread_context().beard = nullptr;
            CollectedStructures collected;
            const auto biome_lookup = [this](std::int32_t x, std::int32_t z) {
                const int index = biome_at(x, z);
                return index >= 0 && index < static_cast<int>(biomes_.size())
                    ? biomes_[static_cast<std::size_t>(index)].id : -1;
            };
            if (!structures_.empty()) {
                collected = structures_.collect(cx, cz, sea_level_ + 1,
                    [this](std::int32_t x, std::int32_t z) { return surface_height(x, z); },
                    biome_lookup,
                    [this](std::int32_t x, int y, std::int32_t z) {
                        return state_at(x, y, z);
                    },
                    min_y_, world_top_);
                cache.clear();
                GridCache& grids = grid_cache();
                for (auto& slot : grids.slots) {
                    slot.valid = false;
                }
                thread_margin().valid = false;
            }
            thread_context().beard = collected.beard.empty() ? nullptr : &collected.beard;

            // A neighbour chunk's terrain built ahead of time is reused as this chunk's own
            // base when no structure beard changes the density field; the fill, the carvers and
            // the aquifer have already painted exactly these blocks.
            const TerrainBlocks* reused = nullptr;
            if (collected.beard.empty()) {
                reused = cached_terrain_blocks(cx, cz);
            }

            std::array<ClimateSample, 16> climate_columns{};
            for (int qz = 0; qz < 4; ++qz) {
                for (int qx = 0; qx < 4; ++qx) {
                    climate_columns[static_cast<std::size_t>(qz * 4 + qx)] =
                        climate_sample(wx0 + qx * 4, wz0 + qz * 4);
                }
            }

            int height_sum = 0;
            int height_min = world_top_;
            int height_max = min_y_;
            for (int lz = 0; lz < 16; ++lz) {
                for (int lx = 0; lx < 16; ++lx) {
                    const Column col = cached_column(wx0 + lx, wz0 + lz, cache);
                    height_sum += col.height;
                    height_min = std::min(height_min, col.height);
                    height_max = std::max(height_max, col.height);
                }
            }

            if (reused != nullptr) {
                reused->decode(blocks);
                mark("grid");
                mark("fill");
                mark("carve");
            }
            else {
                // The density field of this chunk on the grid the game interpolates over: four
                // blocks horizontally, eight vertically.
                thread_context().begin_chunk(interp_slots_, wx0, wz0, min_y_,
                    world_top_ - min_y_);
                GridCache::Slot& field = chunk_field(cx, cz);
                const DensityGrid& grid = field.grid;
                mark("grid");
                for (int lz = 0; lz < 16; ++lz) {
                    for (int lx = 0; lx < 16; ++lx) {
                        const std::int32_t wx = wx0 + lx;
                        const std::int32_t wz = wz0 + lz;
                        const Column col = cached_column(wx, wz, cache);
                        const DensityGrid::Column density_column = grid.column(wx, wz);
                        fill_column(builder, lx, lz, wx, wz, col, min_y_, world_top_,
                            sea_level_, fluid_, blocks_, density_column,
                            [&](std::int32_t x, int y, std::int32_t z, double value) {
                                return field.aquifer.substance(x, y, z, value);
                            },
                            [&](std::int32_t x, int y, std::int32_t z, const Column& column,
                                int stone_above, int stone_below, int water_height) {
                                return painted_at(x, y, z, column, stone_above, stone_below,
                                    water_height, false);
                            },
                            [this](std::int32_t, int, std::int32_t, const Column&) {
                                // Sea-floor vegetation is a decoration feature, not terrain.
                                return blocks_.air;
                            },
                            [&](const Column& column, int y) { return frozen_at(column, y); });
                    }
                }

                mark("fill");

                // Caves and canyons: grown from the eight chunk ring around this one, kept in a
                // mask, and then opened into whatever the aquifer says stands in the hole. Rock
                // that the barrier noise pushed back stays rock.
                if (!settings_.carvers().empty()) {
                    MaskSlots& masks = mask_cache();
                    MaskSlots::Slot& slot = masks.slots[masks.next];
                    masks.next = (masks.next + 1) % static_cast<int>(masks.slots.size());
                    slot.world = world_id_;
                    slot.cx = cx;
                    slot.cz = cz;
                    slot.valid = true;
                    slot.mask.begin(min_y_ + 1, world_top_ - 1 - 7);
                    carve_into(slot.mask, cx, cz);
                    if (timed) {
                        LOG_INFO(Chunk, "worldgen caves: {} blocks", slot.mask.carved_cells());
                    }
                    if (!slot.mask.empty()) {
                        for (int lz = 0; lz < 16; ++lz) {
                            for (int lx = 0; lx < 16; ++lx) {
                                const std::int32_t wx = wx0 + lx;
                                const std::int32_t wz = wz0 + lz;
                                for (int y = slot.mask.min_y(); y <= slot.mask.max_y(); ++y) {
                                    if (!slot.mask.contains(lx, y, lz)) {
                                        continue;
                                    }
                                    const Substance kind = field.aquifer.substance(wx, y, wz, 0.0);
                                    if (kind == Substance::Solid) {
                                        continue;
                                    }
                                    blocks[static_cast<std::size_t>(y - min_y_) * 256 +
                                        static_cast<std::size_t>(lz) * 16 +
                                        static_cast<std::size_t>(lx)] =
                                        kind == Substance::Water ? fluid_
                                            : (kind == Substance::Lava ? blocks_.lava : blocks_.air);
                                }
                            }
                        }
                    }
                    mark("carve");
                }
            }
            store_terrain_blocks(cx, cz, blocks);

            // Structures land on the finished surface, before the vegetation stage that fills
            // the air above it.
            if (!structures_.empty() && !collected.pieces.empty()) {
                structures_.write(collected, cx, cz,
                    [this](std::int32_t x, std::int32_t z) { return surface_height(x, z); },
                    [&put](std::int32_t x, std::int32_t y, std::int32_t z, std::int32_t state) {
                        put(x, y, z, state);
                    });
            }
            thread_context().beard = nullptr;
            if (!structures_.empty()) {
                cache.clear();
            }

            mark("structures");

            // The veins come after the carvers and before the plants, where the game runs its
            // decoration steps: a vein sees the caves around it, and a block read of this chunk
            // later answers the vein through the same overlay.
            if (kind_ == DimensionKind::Overworld) {
                // Resolve the nine terrain chunks once so every block read in the feature
                // pass indexes its chunk directly instead of searching the thread cache.
                begin_ore_biome_ring(cx, cz);
                TerrainRing ring;
                for (int dz = -1; dz <= 1; ++dz) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        ring.blocks[dz + 1][dx + 1] = terrain_blocks(cx + dx, cz + dz);
                    }
                }
                // The biome a feature anchor tests is the block-resolution zoomed biome the
                // game stores in its 26.x chunk container, not the raw quart-cell biome.
                ores_.decorate(cx, cz, blocks, sea_level_,
                    [this](std::int32_t x, int y, std::int32_t z) {
                        return ore_biome_at(x, y, z);
                    },
                    [this](std::int32_t x, int y, std::int32_t z) -> std::int32_t {
                        if (y < min_y_ || y >= world_top_) {
                            return -1;
                        }
                        const std::int32_t chunk_x = x >> 4;
                        const std::int32_t chunk_z = z >> 4;
                        const TerrainBlocks* terrain = terrain_blocks(chunk_x, chunk_z);
                        return terrain->at(static_cast<std::size_t>(y - min_y_) * 256 +
                            static_cast<std::size_t>(z & 15) * 16 +
                            static_cast<std::size_t>(x & 15));
                    },
                    [this](std::int32_t x, std::int32_t z) {
                        return decoration_surface_height(x, z);
                    },
                    false, &ring, true);
            }

            // Trees and cacti first, so a canopy that leans into a neighbouring column keeps
            // its leaves; the ground cover below only fills what is still air. Placing the
            // cover first would leave a grass tuft inside another column's canopy, which a
            // single block read of that column (it asks the tree first) would deny.
            mark("ores");

            int tree_columns = 0;
            for (std::int32_t tz = wz0 - 2; tz <= wz0 + 17; ++tz) {
                for (std::int32_t tx = wx0 - 2; tx <= wx0 + 17; ++tx) {
                    const Column plant = cached_column(tx, tz, cache);
                    const auto& biome = biomes_[static_cast<std::size_t>(plant.biome)];
                    if (plant.height <= sea_level_ || plant.height > sea_level_ + 40) {
                        continue;
                    }

                    if (plants_.has_tree(biome, tx, tz)) {
                        ++tree_columns;
                        const auto species = plants_.species_of(biome, tx, tz);
                        const int trunk = plants_.trunk_height(biome, tx, tz);
                        for (int i = 1; i <= trunk; ++i) {
                            put(tx, plant.height + i, tz, species.log);
                        }
                        for (int dy = trunk - 2; dy <= trunk + 1; ++dy) {
                            for (int dz = -2; dz <= 2; ++dz) {
                                for (int dx = -2; dx <= 2; ++dx) {
                                    const int distance = std::abs(dx) + std::abs(dz);
                                    if (distance > 3) continue;
                                    if (dx == 0 && dz == 0 && dy <= trunk) continue;
                                    if (dy == trunk + 1 && distance > 1) continue;
                                    put_if_air(tx + dx, plant.height + dy, tz + dz,
                                        species.leaves);
                                }
                            }
                        }
                        continue;
                    }

                    if (plants_.has_cactus(biome, tx, tz)) {
                        const int height = plants_.cactus_height(tx, tz);
                        for (int i = 1; i <= height; ++i) {
                            put_if_air(tx, plant.height + i, tz, blocks_.cactus);
                        }
                    }
                }
            }

            mark("trees");
            // Ground cover, one block above the surface, and only on a column no tree or cactus
            // owns. It needs no margin: unlike a canopy it never reaches a neighbour. The
            // surface comes from the same place a single block read takes it, so the two land
            // on the same cell.
            for (std::int32_t tz = wz0; tz <= wz0 + 15; ++tz) {
                for (std::int32_t tx = wx0; tx <= wx0 + 15; ++tx) {
                    const Column plant = cached_column(tx, tz, cache);
                    // A bank sits at the water line, so the surface is allowed to be exactly
                    // sea level: sugar cane grows there.
                    if (plant.height < sea_level_ || plant.height > sea_level_ + 40) {
                        continue;
                    }
                    // A tuft is one block, sugar cane up to three: ask for the whole band the
                    // plants can occupy, so a stalk is as tall in the chunk as a block read
                    // says it is.
                    for (int dy = 1; dy <= 3; ++dy) {
                        const std::int32_t ground = ground_plant(tx, plant.height + dy, tz, plant);
                        if (ground != blocks_.air) {
                            put_if_air(tx, plant.height + dy, tz, ground);
                        }
                    }
                }
            }

            if (timed) {
                const Column center = cached_column(wx0 + 8, wz0 + 8, cache);
                LOG_INFO(Chunk, "worldgen trees {} center biome {} chance {} height {} "
                    "avg {} min {} max {}", tree_columns, center.biome,
                    biomes_[static_cast<std::size_t>(center.biome)].tree_chance,
                    center.height, height_sum / 256, height_min, height_max);
            }
            mark("plants");

            if (kind_ == DimensionKind::Overworld) {
                ores_.freeze_top_layer(cx, cz, blocks, sea_level_,
                    [this](std::int32_t x, int y, std::int32_t z) {
                        return ore_biome_at(x, y, z);
                    });
            }
            mark("freeze");

            chunk.heightmaps = pipeline::pack_heightmaps(blocks.data(), min_y_, world_height,
                blocks_.air);

            mark("heightmaps");

            // The packing itself lives in its own header: this stage only hands over the
            // block array and the biome of a position.
            // The 26.4 section holds a biome for every block. Its corners are the quart
            // cells in a one cell margin around the chunk: each corner carries its raw
            // biome and three fiddle offsets, so a block only compares its eight corners
            // and picks the closest one, like the game's chunk biome resolver does.
            // 26.3 resolves the biome once per four-block cell instead, so it needs no
            // corners at all.
            const int corner_y_count = section_count_ * 4 + 2;
            struct BiomeCorner {
                int index = -1;
                double fx = 0.0;
                double fy = 0.0;
                double fz = 0.0;
            };
            std::vector<BiomeCorner> corners;
            const std::int32_t base_qx = wx0 >> 2;
            const std::int32_t base_qy = min_y_ >> 2;
            const std::int32_t base_qz = wz0 >> 2;
            if (kind_ == DimensionKind::Overworld && TERILA_MC_AT_LEAST(26, 4, 0)) {
                corners.resize(static_cast<std::size_t>(corner_y_count) * 36);
                for (int cy = 0; cy < corner_y_count; ++cy) {
                    const std::int32_t qy = base_qy - 1 + cy;
                    for (int cz = 0; cz < 6; ++cz) {
                        const std::int32_t qz = base_qz - 1 + cz;
                        for (int cx = 0; cx < 6; ++cx) {
                            const std::int32_t qx = base_qx - 1 + cx;
                            BiomeCorner& corner = corners[static_cast<std::size_t>(
                                (cy * 6 + cz) * 6 + cx)];
                            BiomeParameters::fiddle_offsets(zoom_seed_, qx, qy, qz,
                                corner.fx, corner.fy, corner.fz);
                            // qx/qy/qz are already quart coordinates; raw_biome_cached
                            // scales them to blocks itself.
                            const std::string* name = raw_biome_cached(qx, qy, qz);
                            corner.index = name == nullptr ? -1 : biome_index_for_ptr(name);
                        }
                    }
                }
            }
            const auto section_biome = [&](std::int32_t bx, std::int32_t by, std::int32_t bz) {
                const std::size_t column = static_cast<std::size_t>(
                    ((bz - wz0) / 4) * 4 + ((bx - wx0) / 4));
                const ClimateSample& climate = climate_columns[column];
                if (kind_ != DimensionKind::Overworld || !TERILA_MC_AT_LEAST(26, 4, 0)) {
                    return biomes_[static_cast<std::size_t>(biome_at(bx, by, bz,
                        climate))].id;
                }
                const std::int32_t ax = bx - 2;
                const int ay = by - 2;
                const std::int32_t az = bz - 2;
                const int px = (ax >> 2) - base_qx + 1;
                const int py = (ay >> 2) - base_qy + 1;
                const int pz = (az >> 2) - base_qz + 1;
                const double fx = static_cast<double>(ax & 3) / 4.0;
                const double fy = static_cast<double>(ay & 3) / 4.0;
                const double fz = static_cast<double>(az & 3) / 4.0;
                int best = -1;
                double best_distance = std::numeric_limits<double>::infinity();
                for (int i = 0; i < 8; ++i) {
                    const bool even_x = (i & 4) == 0;
                    const bool even_y = (i & 2) == 0;
                    const bool even_z = (i & 1) == 0;
                    const BiomeCorner& corner = corners[static_cast<std::size_t>(
                        ((py + (even_y ? 0 : 1)) * 6 + (pz + (even_z ? 0 : 1))) * 6 +
                        (px + (even_x ? 0 : 1)))];
                    const double dx = (even_x ? fx : fx - 1.0) + corner.fx;
                    const double dy = (even_y ? fy : fy - 1.0) + corner.fy;
                    const double dz = (even_z ? fz : fz - 1.0) + corner.fz;
                    const double distance = dx * dx + dy * dy + dz * dz;
                    if (distance < best_distance) {
                        best_distance = distance;
                        best = corner.index;
                    }
                }
                int index = best;
                if (index < 0) {
                    index = fallback_biome(climate.temperature, climate.humidity,
                        climate.continents);
                }
                return biomes_[static_cast<std::size_t>(std::max(0, index))].id;
            };
            write_sections(chunk, blocks, wx0, wz0, min_y_, section_count_, blocks_.air,
                blocks_.water, section_biome);

            mark("sections");

            {
                const auto sample = [&](std::int32_t wx, std::int32_t wy, std::int32_t wz) {
                    if (!BlockSampleCache::is_enabled()) {
                        return halo_state_at(wx, wy, wz, cache);
                    }
                    const std::int64_t key = block_key(wx, wy, wz);
                    if (const auto hit = block_cache_->find(key, cache_salt_)) {
                        BlockSampleCache::count_hit();
                        return *hit;
                    }
                    BlockSampleCache::count_miss();
                    const std::int32_t state = halo_state_at(wx, wy, wz, cache);
                    block_cache_->insert(key, cache_salt_, state);
                    return state;
                };
                // The engine asks for one column top per halo column, 2116 of them, so the
                // whole halo is answered from one table instead of a scan per column.
                constexpr int kSide = 16 + 2 * LightEngine::kRadius;
                const std::int32_t hx0 = wx0 - LightEngine::kRadius;
                const std::int32_t hz0 = wz0 - LightEngine::kRadius;
                // Kept on the worker thread: the halo asks for the same square every chunk.
                static thread_local std::vector<int> tops;
                plants_.sky_tops(hx0, hz0, kSide,
                    [this, &cache](std::int32_t x, std::int32_t z) {
                        return cached_column(x, z, cache);
                    },
                    tops);
                if (!has_skylight_) {
                    std::fill(tops.begin(), tops.end(), min_y_ - 1);
                }
                mark("tops");
                const auto top = [this, &cache, hx0, hz0](std::int32_t wx,
                    std::int32_t wz) {
                    const std::int32_t tx = wx - hx0;
                    const std::int32_t tz = wz - hz0;
                    if (tx < 0 || tx >= kSide || tz < 0 || tz >= kSide) {
                        return sky_top(wx, wz, cache);
                    }
                    return tops[static_cast<std::size_t>(tz) * kSide +
                        static_cast<std::size_t>(tx)];
                };
                // The generated world keeps emitters below the highest block that blocks the
                // sky, so above a column's sky source every halo cell is plain open air.
                const bool open_above = has_skylight_ && kind_ == DimensionKind::Overworld;
                // The only emitter the halo model can paint is lava above a column that lies
                // under the lava level. When no halo column goes that deep there is no halo
                // source to find, so the block light seeds only walk this chunk.
                bool halo_can_emit = kind_ != DimensionKind::Overworld;
                if (!halo_can_emit) {
                    for (int pz = 0; pz < kSide && !halo_can_emit; ++pz) {
                        for (int px = 0; px < kSide; ++px) {
                            const Column* col = cache.find(hx0 + px, hz0 + pz);
                            if (col == nullptr || col->height < kLavaLevel) {
                                halo_can_emit = true;
                                break;
                            }
                        }
                    }
                }
                LightEngine::compute(chunk, light_rules_, top, sample, open_above,
                    halo_can_emit);
            }
            mark("light");

            return chunk;
        }

        // The field at one point, evaluated on the CPU: the round-trip tests compare this with
        // what the device answers for the same point.
        double density_at_point(double x, double y, double z) const {
            EvalContext& context = thread_context();
            context.reset(cache_slots_);
            return sample_density(x, y, z, context);
        }

        // True when the density field of this generator is evaluated on a device.
        bool device_backed() const noexcept { return gpu_ready_; }
        const gpu::DensityPlan& density_plan() const noexcept {
            static const gpu::DensityPlan empty;
            return gpu_plan_ ? *gpu_plan_ : empty;
        }

    private:
        // No column top can reach this height, so it marks a top entry in the sample table.
        static constexpr int kTopMarkerY = 2047;
        // A solid run that reaches the world floor reports a depth this far from the top.
        static constexpr int kWayBelow = -1000000;
        // The nether's own fluid level: below it the rock holds lava, above it nothing.
        static constexpr int kNetherLavaLevel = 32;
        // The height under which the overworld sea is lava instead of water.
        static constexpr int kLavaLevel = -54;
        // How far below the preliminary surface the material chain still paints blocks.
        static constexpr int kSurfaceWindow = 8;
        // The stone to deepslate fade runs from y=1 to y=7; above it the deep filler is stone
        // and below it deepslate, so only the band has to ask the material chain.
        static constexpr int kDeepslateFadeTop = 8;

        struct ClimateSample {
            double temperature = 0.0;
            double humidity = 0.0;
            double continents = 0.0;
            double erosion = 0.0;
            double weirdness = 0.0;
        };

        // The chunk in flight on this thread. A block read that happens outside a generation,
        // or a structure probing a piece dozens of chunks away, walks the field for its one
        // column instead of paying for a grid it will never look at again.
        struct GenerationState {
            int depth = 0;
            std::int32_t cx = 0;
            std::int32_t cz = 0;
        };

        static GenerationState& generation_state() {
            static thread_local GenerationState state;
            return state;
        }

        // The block range the lazy margin field covers: five cells past the chunk's own
        // sixteen on every side, which holds the halo and the two block margin of the plants
        // whose canopy reaches into it.
        static bool inside_margin(std::int32_t x, std::int32_t z) {
            const GenerationState& state = generation_state();
            return state.depth > 0 &&
                x >= state.cx * 16 - 20 && x <= state.cx * 16 + 35 &&
                z >= state.cz * 16 - 20 && z <= state.cz * 16 + 35;
        }

        struct GenerationScope {
            GenerationScope(std::int32_t cx, std::int32_t cz) {
                GenerationState& state = generation_state();
                state.depth += 1;
                state.cx = cx;
                state.cz = cz;
            }
            ~GenerationScope() { generation_state().depth -= 1; }
            GenerationScope(const GenerationScope&) = delete;
            GenerationScope& operator=(const GenerationScope&) = delete;
        };

        // One evaluation scratch per thread, tagged with this generator's id so two worlds
        // generated on the same thread never read each other's cached columns.
        EvalContext& thread_context() const {
            static thread_local EvalContext context;
            context.world = world_id_;
            return context;
        }

        static std::uint64_t next_world_id() {
            static std::atomic<std::uint64_t> counter{ 0 };
            return ++counter;
        }

        // How many graph evaluations and column tops this thread walked since the last stage
        // mark. The stage log under TERILA_WORLDGEN_TIME reports both, so a stage that costs
        // more than its work does can be told apart from one that simply asks for more.
        static std::uint64_t& probe_samples() {
            static thread_local std::uint64_t count = 0;
            return count;
        }

        static std::uint64_t& probe_tops() {
            static thread_local std::uint64_t count = 0;
            return count;
        }

        double sample_density(double x, double y, double z, EvalContext& context) const {
            ++probe_samples();
            return settings_.density().sample(settings_.final_density(), x, y, z, context);
        }

        double density(std::int32_t x, std::int32_t y, std::int32_t z) const {
            return density_at(x, y, z);
        }

        // The eight corner values of one interpolation cell. A block read walks a column, so a
        // few slots keep the walk from resampling the corners of the cell it stands in. The
        // slots outlive the generator, so each one carries the world it was filled from.
        struct DensityCells {
            static constexpr int kSlots = 5;

            struct Slot {
                std::uint64_t world = 0;
                std::int32_t x = 0;
                std::int32_t y = 0;
                std::int32_t z = 0;
                bool valid = false;
                double corners[8]{};
            };

            Slot slots[kSlots]{};
            int next = 0;
        };

        static DensityCells& thread_cells() {
            static thread_local DensityCells cells;
            return cells;
        }

        // The interpolated field of a chunk, kept per thread. Only a chunk that is being
        // generated (or was just generated) has one: a lone block read samples its own cell
        // instead of paying for a whole chunk, which is what the game does as well.
        struct GridCache {
            struct Slot {
                std::uint64_t world = 0;
                int cx = 0;
                int cz = 0;
                bool valid = false;
                DensityGrid grid;
                Aquifer aquifer;
            };

            std::vector<Slot> slots;
            int next = 0;
        };

        static GridCache& thread_grids() {
            static thread_local GridCache cache;
            return cache;
        }

        GridCache& grid_cache() const {
            GridCache& cache = thread_grids();
            if (cache.slots.size() != grid_slots_) {
                cache.slots.assign(grid_slots_, GridCache::Slot{});
                cache.next = 0;
            }
            return cache;
        }

        // The field around the chunk in flight: one lazy grid over the chunk and the cells
        // on every side that its margin and light halo read. A point is sampled the first
        // time a column asks for it, and the height walk only touches the surface band, so
        // the margin no longer pays a full grid for every neighbour.
        struct MarginField {
            std::uint64_t world = 0;
            int cx = 0;
            int cz = 0;
            bool valid = false;
            DensityGrid grid;
        };

        static MarginField& thread_margin() {
            static thread_local MarginField field;
            return field;
        }

        static double margin_point(const void* self, int x, int y, int z) {
            const Generator* generator = static_cast<const Generator*>(self);
            EvalContext& context = generator->thread_context();
            return generator->sample_density(x, y, z, context);
        }

        const DensityGrid* margin_grid() const {
            const GenerationState& state = generation_state();
            MarginField& field = thread_margin();
            if (!field.valid || field.world != world_id_ || field.cx != state.cx ||
                field.cz != state.cz) {
                field.world = world_id_;
                field.cx = state.cx;
                field.cz = state.cz;
                field.valid = true;
                thread_context().reset(cache_slots_);
                field.grid.init_lazy(state.cx * 16 - 20, state.cz * 16 - 20, min_y_,
                    (world_top_ - min_y_) / 8 + 1, 15, 15, &Generator::margin_point, this);
                // The chunk's own grid is already sampled: copy its five by five columns into
                // the middle of the margin so the halo never asks the graph for them again.
                if (const DensityGrid* own = cached_grid(state.cx * 16, state.cz * 16)) {
                    if (!own->lazy() && own->y_count == field.grid.y_count) {
                        for (int iy = 0; iy < own->y_count; ++iy) {
                            for (int iz = 0; iz < 5; ++iz) {
                                for (int ix = 0; ix < 5; ++ix) {
                                    const std::size_t at = field.grid.index(5 + ix, iy, 5 + iz);
                                    field.grid.values[at] = own->value(ix, iy, iz);
                                    field.grid.computed[at] = 1;
                                }
                            }
                        }
                    }
                }
            }
            return &field.grid;
        }

        // A grid reference dies with the next build, so callers finish with one before asking
        // for another chunk.
        GridCache::Slot& chunk_field(int cx, int cz) const {
            GridCache& cache = grid_cache();
            // The density grid and aquifer of a chunk are only asked about while it is in
            // the three by three ring of the chunk in flight. Release older ones so a worker
            // holds the ring instead of a whole region of fields.
            for (auto& slot : cache.slots) {
                if (slot.valid && (slot.world != world_id_ || std::abs(slot.cx - cx) > 1 ||
                    std::abs(slot.cz - cz) > 1)) {
                    slot.valid = false;
                    slot.world = 0;
                    slot.grid = DensityGrid{};
                    slot.aquifer = Aquifer{};
                }
            }
            for (auto& slot : cache.slots) {
                if (slot.valid && slot.world == world_id_ && slot.cx == cx && slot.cz == cz) {
                    return slot;
                }
            }
            GridCache::Slot& slot = cache.slots[static_cast<std::size_t>(cache.next)];
            cache.next = (cache.next + 1) % static_cast<int>(cache.slots.size());
            slot.world = world_id_;
            slot.cx = cx;
            slot.cz = cz;
            slot.valid = true;
            build_grid(slot.grid, cx * 16, cz * 16);
            // The fluids of this chunk: the lattice is sized from the same volume the fill
            // walks, so the water a block read reports is the water the chunk holds.
            const FluidStatus bubble = kind_ == DimensionKind::Nether
                ? FluidStatus{ kNetherLavaLevel, Substance::Lava }
                : FluidStatus{ sea_level_, Substance::Water };
            const int lava_level = kind_ == DimensionKind::Nether
                ? std::numeric_limits<int>::min()
                : kLavaLevel;
            slot.aquifer.init(&settings_.density(), settings_.aquifers(), seed_, cache_slots_,
                min_y_, world_top_ - 1, bubble, lava_level);
            slot.aquifer.begin_chunk(cx * 16, cz * 16);
            // Columns of this chunk computed before its field existed carry heights from the
            // bare noise, which can sit a block away from the interpolated field the fill
            // paints from. They are dropped here and asked again.
            ColumnCache& columns = thread_cache();
            for (int dz = 0; dz < 16; ++dz) {
                for (int dx = 0; dx < 16; ++dx) {
                    columns.erase(cx * 16 + dx, cz * 16 + dz);
                }
            }
            for (int dz = 0; dz <= 4; ++dz) {
                for (int dx = 0; dx <= 4; ++dx) {
                    columns.erase_cell(cx * 16 + dx * 4, cz * 16 + dz * 4);
                }
            }
            return slot;
        }

        // The carved blocks of a chunk, kept per thread next to the field: a block read of a
        // generated chunk has to see the same air and water the file holds.
        struct MaskSlots {
            struct Slot {
                std::uint64_t world = 0;
                int cx = 0;
                int cz = 0;
                bool valid = false;
                CarvingMask mask;
            };

            std::vector<Slot> slots;
            int next = 0;
        };

        static MaskSlots& thread_masks() {
            static thread_local MaskSlots masks;
            return masks;
        }

        MaskSlots& mask_cache() const {
            MaskSlots& masks = thread_masks();
            if (masks.slots.size() != mask_slots_) {
                masks.slots.assign(mask_slots_, MaskSlots::Slot{});
                masks.next = 0;
            }
            return masks;
        }

        const CarvingMask* cached_mask(std::int32_t x, std::int32_t z) const {
            const MaskSlots& masks = mask_cache();
            for (const auto& slot : masks.slots) {
                if (slot.valid && slot.world == world_id_ && slot.cx == (x >> 4) &&
                    slot.cz == (z >> 4)) {
                    return &slot.mask;
                }
            }
            return nullptr;
        }

        // The biome a carver start chunk belongs to, at the resolution the game asks it: the
        // noise biome of the chunk's corner cell at height zero, not a column of the terrain.
        // The carver table is keyed by the biome's name, which every dimension has.
        const std::string* carver_biome_name(int cx, int cz) const {
            struct Slot {
                std::uint64_t world = 0;
                int cx = 0;
                int cz = 0;
                bool valid = false;
                const std::string* name = nullptr;
            };
            static thread_local std::vector<Slot> slots;
            if (slots.size() != carver_biome_slots_) {
                slots.resize(carver_biome_slots_);
            }
            const std::uint64_t key = (static_cast<std::uint64_t>(world_id_) << 42) ^
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 21) ^
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(cz));
            Slot& slot = slots[static_cast<std::size_t>(terrain::detail::hash64(key)) &
                (slots.size() - 1)];
            if (slot.valid && slot.world == world_id_ && slot.cx == cx && slot.cz == cz) {
                return slot.name;
            }
            const std::int32_t x = cx * 16;
            const std::int32_t z = cz * 16;
            slot.world = world_id_;
            slot.cx = cx;
            slot.cz = cz;
            slot.valid = true;
            slot.name = raw_biome_name_at_quart(x, 0, z);
            return slot.name;
        }

        void carve_into(CarvingMask& mask, int cx, int cz) const {
            const Carvers& carvers = settings_.carvers();
            const int depth = world_top_ - min_y_;
            for (int dz = -8; dz <= 8; ++dz) {
                for (int dx = -8; dx <= 8; ++dx) {
                    const int source_x = cx + dx;
                    const int source_z = cz + dz;
                    const std::string* biome = carver_biome_name(source_x, source_z);
                    const std::vector<int>& list = biome != nullptr
                        ? carvers.list_for_biome(*biome) : carvers.list_for_biome(std::string_view());
                    for (std::size_t index = 0; index < list.size(); ++index) {
                        const ConfiguredCarver& carver = carvers.at(list[index]);
                        LegacyRandom random;
                        random.set_large_feature_seed(
                            seed_ + static_cast<std::uint64_t>(index), source_x, source_z);
                        if (random.next_float() <= carver.probability) {
                            Carvers::carve(carver, mask, cx, cz, source_x, source_z,
                                min_y_, depth, random);
                        }
                    }
                }
            }
        }

        GridCache::Slot* cached_field(std::int32_t x, std::int32_t z) const {
            GridCache& cache = grid_cache();
            for (auto& slot : cache.slots) {
                if (slot.valid && slot.world == world_id_ && slot.cx == (x >> 4) &&
                    slot.cz == (z >> 4)) {
                    return &slot;
                }
            }
            return nullptr;
        }

        const DensityGrid* cached_grid(std::int32_t x, std::int32_t z) const {
            GridCache& cache = grid_cache();
            for (const auto& slot : cache.slots) {
                if (slot.valid && slot.world == world_id_ && slot.cx == (x >> 4) &&
                    slot.cz == (z >> 4)) {
                    return &slot.grid;
                }
            }
            return nullptr;
        }

        // Finished terrain blocks of nearby chunks, kept per thread so a decoration feature
        // rooted in a neighbour chunk can scan the cave it grows in. The cache also serves
        // the neighbour when its own turn to generate comes, paying the fill and carve once.
        struct TerrainCache {
            struct Slot {
                std::uint64_t world = 0;
                int cx = 0;
                int cz = 0;
                bool valid = false;
                std::uint64_t used = 0;
                TerrainBlocks blocks;
            };

            std::vector<Slot> slots;
            std::uint64_t tick = 0;

            Slot& claim(int cx, int cz) {
                Slot* free_slot = nullptr;
                Slot* oldest = nullptr;
                for (auto& candidate : slots) {
                    if (!candidate.valid) {
                        free_slot = &candidate;
                        break;
                    }
                    if (oldest == nullptr || candidate.used < oldest->used) {
                        oldest = &candidate;
                    }
                }
                Slot& slot = free_slot != nullptr ? *free_slot : *oldest;
                slot.world = 0;
                slot.cx = cx;
                slot.cz = cz;
                slot.valid = true;
                slot.used = ++tick;
                return slot;
            }
        };

        static TerrainCache& thread_terrains() {
            static thread_local TerrainCache cache;
            return cache;
        }

        TerrainCache& terrain_cache() const {
            TerrainCache& cache = thread_terrains();
            if (cache.slots.size() != terrain_slots_) {
                cache.slots.assign(terrain_slots_, TerrainCache::Slot{});
                cache.tick = 0;
            }
            return cache;
        }

        // While a neighbour chunk's terrain is built ahead of its own turn, its local density
        // grid answers the column heights so the blocks match what the chunk's own generate
        // would paint.
        static const DensityGrid*& local_grid_override() {
            static thread_local const DensityGrid* grid = nullptr;
            return grid;
        }

        const TerrainBlocks* cached_terrain_blocks(int cx, int cz) const {
            const TerrainCache& cache = terrain_cache();
            for (const auto& candidate : cache.slots) {
                if (candidate.valid && candidate.world == world_id_ && candidate.cx == cx &&
                    candidate.cz == cz) {
                    return &candidate.blocks;
                }
            }
            return nullptr;
        }

        void store_terrain_blocks(int cx, int cz,
            const std::vector<std::int32_t>& blocks) const {
            TerrainCache& cache = terrain_cache();
            TerrainCache::Slot* slot = nullptr;
            for (auto& candidate : cache.slots) {
                if (candidate.valid && candidate.world == world_id_ && candidate.cx == cx &&
                    candidate.cz == cz) {
                    slot = &candidate;
                    break;
                }
            }
            if (slot == nullptr) {
                slot = &cache.claim(cx, cz);
                slot->world = world_id_;
            }
            slot->used = ++cache.tick;
            slot->blocks.pack(blocks);
        }

        const TerrainBlocks* terrain_blocks(int cx, int cz) const {
            TerrainCache& cache = terrain_cache();
            for (auto& candidate : cache.slots) {
                if (candidate.valid && candidate.world == world_id_ && candidate.cx == cx &&
                    candidate.cz == cz) {
                    candidate.used = ++cache.tick;
                    return &candidate.blocks;
                }
            }
            TerrainCache::Slot& slot = cache.claim(cx, cz);
            std::vector<std::int32_t> built;
            build_terrain_blocks(cx, cz, built);
            slot.blocks.pack(built);
            slot.world = world_id_;
            slot.used = ++cache.tick;
            return &slot.blocks;
        }

        void build_terrain_blocks(int cx, int cz,
            std::vector<std::int32_t>& out) const {
            const std::int32_t wx0 = cx * 16;
            const std::int32_t wz0 = cz * 16;
            ChunkBuilder side;
            side.begin(wx0, wz0, min_y_, section_count_);
            thread_context().begin_chunk(interp_slots_, wx0, wz0, min_y_,
                world_top_ - min_y_);
            DensityGrid grid;
            build_grid(grid, wx0, wz0);
            struct GridOverrideGuard {
                const DensityGrid* previous = nullptr;
                ~GridOverrideGuard() { local_grid_override() = previous; }
            } override_guard{ local_grid_override() };
            local_grid_override() = &grid;
            ColumnCache& columns = thread_cache();
            for (int dz = 0; dz < 16; ++dz) {
                for (int dx = 0; dx < 16; ++dx) {
                    columns.erase(cx * 16 + dx, cz * 16 + dz);
                }
            }
            for (int dz = 0; dz <= 4; ++dz) {
                for (int dx = 0; dx <= 4; ++dx) {
                    columns.erase_cell(cx * 16 + dx * 4, cz * 16 + dz * 4);
                }
            }
            const FluidStatus bubble = kind_ == DimensionKind::Nether
                ? FluidStatus{ kNetherLavaLevel, Substance::Lava }
                : FluidStatus{ sea_level_, Substance::Water };
            const int lava_level = kind_ == DimensionKind::Nether
                ? std::numeric_limits<int>::min()
                : kLavaLevel;
            Aquifer aquifer;
            aquifer.init(&settings_.density(), settings_.aquifers(), seed_, cache_slots_,
                min_y_, world_top_ - 1, bubble, lava_level);
            aquifer.begin_chunk(wx0, wz0);
            for (int lz = 0; lz < 16; ++lz) {
                for (int lx = 0; lx < 16; ++lx) {
                    const std::int32_t wx = wx0 + lx;
                    const std::int32_t wz = wz0 + lz;
                    const Column col = cached_column(wx, wz, columns);
                    const DensityGrid::Column density_column = grid.column(wx, wz);
                    fill_column(side, lx, lz, wx, wz, col, min_y_, world_top_, sea_level_,
                        fluid_, blocks_, density_column,
                        [&](std::int32_t x, int y, std::int32_t z, double value) {
                            return aquifer.substance(x, y, z, value);
                        },
                        [&](std::int32_t x, int y, std::int32_t z, const Column& column,
                            int stone_above, int stone_below, int water_height) {
                            return painted_at(x, y, z, column, stone_above, stone_below,
                                water_height, false);
                        },
                        [this](std::int32_t, int, std::int32_t, const Column&) {
                            // Sea-floor vegetation is a decoration feature, not terrain.
                            return blocks_.air;
                        },
                        [&](const Column& column, int y) { return frozen_at(column, y); });
                }
            }
            if (!settings_.carvers().empty()) {
                CarvingMask mask;
                mask.begin(min_y_ + 1, world_top_ - 1 - 7);
                carve_into(mask, cx, cz);
                if (!mask.empty()) {
                    for (int lz = 0; lz < 16; ++lz) {
                        for (int lx = 0; lx < 16; ++lx) {
                            const std::int32_t wx = wx0 + lx;
                            const std::int32_t wz = wz0 + lz;
                            for (int y = mask.min_y(); y <= mask.max_y(); ++y) {
                                if (!mask.contains(lx, y, lz)) {
                                    continue;
                                }
                                const Substance kind = aquifer.substance(wx, y, wz, 0.0);
                                if (kind == Substance::Solid) {
                                    continue;
                                }
                                side.set_local(lx, y - min_y_, lz,
                                    kind == Substance::Water ? fluid_
                                        : (kind == Substance::Lava ? blocks_.lava : blocks_.air));
                            }
                        }
                    }
                }
            }
            out = std::move(side.blocks());
        }

        // The density of one block. A chunk that is being generated answers from its own grid,
        // the way the fill sees it; anywhere else the eight corners of this block's cell are
        // sampled and blended with the same arithmetic, so the two can never disagree.
        double density_at(std::int32_t x, std::int32_t y, std::int32_t z) const {
            if (const DensityGrid* grid = cached_grid(x, z)) {
                return grid->at(x, y, z);
            }
            // A margin read of the chunk in flight shares the lazy field of the chunk around
            // it: the surface band it walks is sampled once per lattice point.
            if (inside_margin(x, z)) {
                return margin_grid()->at(x, y, z);
            }
            const std::int32_t x0 = (x >> 2) << 2;
            const std::int32_t z0 = (z >> 2) << 2;
            const std::int32_t y0 = min_y_ + (((y - min_y_) >> 3) << 3);
            const double tx = static_cast<double>(x - x0) / 4.0;
            const double tz = static_cast<double>(z - z0) / 4.0;
            const double ty = static_cast<double>(y - y0) / 8.0;

            DensityCells& cells = thread_cells();
            DensityCells::Slot* slot = nullptr;
            for (auto& candidate : cells.slots) {
                if (candidate.valid && candidate.world == world_id_ && candidate.x == x0 &&
                    candidate.y == y0 && candidate.z == z0) {
                    slot = &candidate;
                    break;
                }
            }
            if (slot == nullptr) {
                slot = &cells.slots[cells.next];
                cells.next = (cells.next + 1) % DensityCells::kSlots;
                EvalContext& context = thread_context();
                context.reset(cache_slots_);
                slot->world = world_id_;
                slot->x = x0;
                slot->y = y0;
                slot->z = z0;
                slot->valid = true;
                slot->corners[0] = sample_density(x0, y0, z0, context);
                slot->corners[1] = sample_density(x0 + 4, y0, z0, context);
                slot->corners[2] = sample_density(x0, y0, z0 + 4, context);
                slot->corners[3] = sample_density(x0 + 4, y0, z0 + 4, context);
                slot->corners[4] = sample_density(x0, y0 + 8, z0, context);
                slot->corners[5] = sample_density(x0 + 4, y0 + 8, z0, context);
                slot->corners[6] = sample_density(x0, y0 + 8, z0 + 4, context);
                slot->corners[7] = sample_density(x0 + 4, y0 + 8, z0 + 4, context);
            }
            return blend_cell(slot->corners, tx, ty, tz);
        }

        void build_grid(DensityGrid& grid, std::int32_t wx0, std::int32_t wz0) const {
            grid.init(wx0, wz0, min_y_, (world_top_ - min_y_) / 8 + 1);
            if (thread_context().beard == nullptr && device_grid(grid, wx0, wz0)) {
                return;
            }
            EvalContext& context = thread_context();
            context.reset(cache_slots_);
            // The two horizontal cells are the outer loops: a walk up the height keeps the
            // cache nodes and the column memories of the graph on the same coordinate, where
            // the height-first order asked for a different column on every step and lost
            // them again.
            for (int iz = 0; iz < grid.cells_z; ++iz) {
                for (int ix = 0; ix < grid.cells_x; ++ix) {
                    for (int iy = 0; iy < grid.y_count; ++iy) {
                        grid.values[grid.index(ix, iy, iz)] = sample_density(
                            wx0 + ix * 4, min_y_ + iy * 8, wz0 + iz * 4, context);
                    }
                }
            }
        }

        // The same grid points, handed to the device in one batch. The order is the grid's
        // own, so the values land in the array the CPU would have filled.
        bool device_grid(DensityGrid& grid, std::int32_t wx0, std::int32_t wz0) const {
            if (!gpu_ready_ || thread_context().beard != nullptr) {
                return false;
            }
            thread_local std::vector<gpu::GridPoint> points;
            thread_local std::vector<double> values;
            points.clear();
            points.reserve(grid.values.size());
            for (int iy = 0; iy < grid.y_count; ++iy) {
                for (int iz = 0; iz < grid.cells_z; ++iz) {
                    for (int ix = 0; ix < grid.cells_x; ++ix) {
                        points.push_back(gpu::GridPoint{ static_cast<double>(wx0 + ix * 4),
                            static_cast<double>(min_y_ + iy * 8),
                            static_cast<double>(wz0 + iz * 4) });
                    }
                }
            }
            if (!gpu::DensityDevice::shared().evaluate(*gpu_plan_, points, values) ||
                values.size() != grid.values.size()) {
                return false;
            }
            grid.values = values;
            return true;
        }

        // The highest solid block of a column, from the real density field.
        // The top of a column: walk down the interpolated field from the world roof and return
        // the first block the field calls solid, exactly the walk the game makes over a
        // column's density volume. Reading the grid keeps this arithmetic only, where sampling
        // the noise per block would cost a graph evaluation for every eight blocks of height.
        int density_top(std::int32_t x, std::int32_t z) const {
            // A chunk that was generated on this thread keeps its interpolated field around, so
            // its columns are answered from it, the same values the fill painted. The margin
            // passes ask for columns of the neighbouring chunks, so those keep a grid of their
            // own while a chunk is in flight: one 625 sample walk per neighbour instead of one
            // per column. Anywhere else the field is sampled once per eight blocks of height,
            // which is a single graph evaluation per step instead of the eight corners a cell
            // would cost.
            const DensityGrid* field = cached_grid(x, z);
            if (field == nullptr) {
                field = local_grid_override();
            }
            if (field == nullptr && inside_margin(x, z)) {
                field = margin_grid();
            }
            ++probe_tops();
            EvalContext& context = thread_context();
            context.reset(cache_slots_);
            int start = world_top_ - 1;
            // The estimate only pays for itself when the walk has to sample the graph. A
            // fully built grid blends eight numbers per step, so the whole column is cheaper
            // than one evaluation of the estimate; a lazy grid has not sampled the high cells
            // at all, so the estimate must come first.
            const bool walk_samples = field == nullptr || field->lazy();
            DfPtr bounds = walk_samples ? settings_.root("preliminary_surface_level") : nullptr;
            if (!bounds && walk_samples) {
                // 26.4 renamed the cheap top-surface estimate of the router.
                bounds = settings_.root("chunk_surface_level");
            }
            if (bounds) {
                // The router carries a cheap top surface estimate: the same field without the
                // jaggedness, walked by the graph itself. Only the field just above it has to be
                // walked here, and a column that turns out solid that high still falls back to
                // the full walk. A grid answers the same walk, so both paths start here.
                const double level = settings_.density().sample(bounds, x, 0.0, z, context);
                const int ceiling = static_cast<int>(std::floor(level)) + 32;
                if (ceiling < start) {
                    start = std::max(ceiling, min_y_);
                }
            }
            const DensityGrid::Column line = field != nullptr
                ? field->column(x, z) : DensityGrid::Column{};
            const auto solid_at = [&](int y) {
                return field != nullptr ? line.at(y) > 0.0
                                        : sample_density(x, y, z, context) > 0.0;
            };
            for (int pass = 0; pass < 2; ++pass) {
                const int from = pass == 0 ? start : world_top_ - 1;
                for (int y = from; y >= min_y_; y -= 8) {
                    if (solid_at(y)) {
                        for (int cell = std::min(y + 7, world_top_ - 1); cell > y; --cell) {
                            if (solid_at(cell)) {
                                return cell;
                            }
                        }
                        return y;
                    }
                }
                if (start == world_top_ - 1) {
                    break;
                }
            }
            return min_y_;
        }

        // The game fades stone into deepslate over the eight blocks above y=0, and that band is
        // the one place the material chain has to draw: every cell above it is stone and every
        // cell below it deepslate, so the rest of the deep filler needs no rule at all.
        // The vein store belongs to the chunk reads, not to the fill: the fill runs before the
        // decoration of its own chunk and its answer must not depend on what an earlier pass
        // left behind. A caller that streams a chunk or lights its halo passes false and pays
        // no lock at all, which is the whole cost of the store per deep block.
        std::int32_t deep_filler(std::int32_t x, std::int32_t y, std::int32_t z,
            bool veins) const {
            // The nether and the end have no deepslate gradient: everything under the
            // surface is the dimension's own rock.
            if (kind_ != DimensionKind::Overworld) {
                return deep_default_;
            }
            // A decorated chunk keeps the veins the pass drew, so a block read of it answers
            // with those before this filler's own stone and deepslate.
            if (veins) {
                if (const std::int32_t vein = ores_.vein_at(x, y, z); vein != 0) {
                    return vein;
                }
            }
            return y <= 0 ? blocks_.deepslate : blocks_.stone;
        }

        std::int32_t painted_at(std::int32_t x, std::int32_t y, std::int32_t z,
            const Column& col, int stone_above, int stone_below, int water_height,
            bool veins) const {
            // Deep under the surface the chain can only answer the deepslate gradient, which
            // is the y test below; skipping the chain there keeps a chunk affordable.
            if (y + kSurfaceWindow < col.preliminary && y > min_y_ + 5 &&
                (y <= 0 || y >= kDeepslateFadeTop)) {
                if (!material_.has_ore_veins()) {
                    return deep_filler(x, y, z, veins);
                }
                MaterialContext ore_context;
                ore_context.x = x;
                ore_context.y = y;
                ore_context.z = z;
                ore_context.surface_y = col.height;
                ore_context.stone_above = 1;
                ore_context.stone_below = 1;
                ore_context.water_height = std::numeric_limits<int>::min();
                ore_context.surface_depth = col.surface_depth;
                ore_context.surface_secondary = col.surface_secondary;
                ore_context.temperature = static_cast<double>(col.temperature);
                ore_context.biome = col.biome_registry >= 0 ? col.biome_registry : biome_of(col).id;
                ore_context.steepness = 0.0;
                ore_context.eval = &thread_context();
                const std::int32_t ore_state = material_.apply(ore_context);
                if (ore_state >= 0) {
                    return ore_state;
                }
                return deep_filler(x, y, z, veins);
            }
            MaterialContext context;
            context.x = x;
            context.y = y;
            context.z = z;
            context.surface_y = col.height;
            context.stone_above = stone_above;
            context.stone_below = stone_below;
            context.water_height = water_height;
            context.surface_depth = col.surface_depth;
            context.surface_secondary = col.surface_secondary;
            context.temperature = static_cast<double>(col.temperature);
            context.biome = col.biome_registry >= 0 ? col.biome_registry : biome_of(col).id;
            context.steepness = 0.0;
            context.eval = &thread_context();
            std::int32_t state = material_.apply(context);
            if (state < 0) {
                state = blocks_.stone;
            }
            if (kind_ == DimensionKind::Overworld &&
                (state == blocks_.stone || state == blocks_.deepslate)) {
                state = ores_.replace_deep(x, y, z, state, veins);
            }
            return state;
        }

        // The light pass asks about the fifteen block halo around a chunk, where only the
        // surface layer is worth the material chain: the halo is not streamed, so its caves
        // are read as solid ground. Inside the chunk the light engine reads the finished
        // block array instead, so this never disagrees with a block the player can see.
        std::int32_t halo_state_at(std::int32_t x, std::int32_t y, std::int32_t z,
            ColumnCache& cache) const {
            if (y < min_y_ || y >= world_top_) {
                return blocks_.air;
            }
            const Column col = cached_column(x, z, cache);
            std::int32_t state = blocks_.air;
            if (y > col.height) {
                state = fluid_at(x, y, z, col);
            }
            else if (y + kSurfaceWindow >= col.preliminary) {
                state = painted_at(x, y, z, col, 1, 1, water_height_of(col), false);
            }
            else {
                state = deep_filler(x, y, z, false);
            }
            if (state == blocks_.air) {
                state = plants_.apply(x, y, z, state,
                    [this, &cache](std::int32_t cx, std::int32_t cz) {
                        return cached_column(cx, cz, cache);
                    });
            }
            if (state == blocks_.air) {
                state = ground_plant(x, y, z, col);
            }
            if (state == fluid_ && kind_ == DimensionKind::Overworld) {
                if (const std::int32_t placed = ores_.vein_at(x, y, z); placed != 0) {
                    state = placed;
                }
            }
            return state;
        }

        // The ground plant of a column, in the cell above its surface. The chunk fill and a
        // single block read both ask this, so the two cannot disagree about a tuft. The gates
        // are in the order that rejects the most first: a cell that is not the one right above
        // the surface needs no work at all, and most columns grow nothing.
        //
        // The plant has to stand on a block it can grow in, the way the game's would_survive
        // test does: a surface rule can paint stone inside a forest, and a tuft on that stone
        // would be a block nothing in the game would place.
        std::int32_t ground_plant(std::int32_t x, std::int32_t y, std::int32_t z,
            const Column& col) const {
            if (col.height < sea_level_ || col.height > sea_level_ + 40) {
                return blocks_.air;
            }
            // A tuft is one block tall, sugar cane up to three, so the band is generous and
            // each plant narrows it below.
            if (y < col.height + 1 || y > col.height + 3) {
                return blocks_.air;
            }
            const auto& biome = biomes_[static_cast<std::size_t>(col.biome)];
            if (plants_.has_tree(biome, x, z) || plants_.has_cactus(biome, x, z)) {
                return blocks_.air;
            }
            // A bank is rare and needs open water beside it, so the reed is asked first: the
            // ground cover of a wet biome is dense enough to take every column otherwise.
            const std::int32_t cane = sugar_cane_at(x, y, z, col);
            if (cane != blocks_.air) {
                return cane;
            }
            // Every ground plant stands in one cell, so the two cells above it are asked
            // before the provider of the cover is: a field sample per cell would be wasted
            // on a cell that cannot hold a plant anyway.
            if (y != col.height + 1) {
                return blocks_.air;
            }
            const std::int32_t plant = plants_.cover(biome, x, col.height, z);
            if (plant == blocks_.air) {
                return blocks_.air;
            }
            // The cell itself has to be air, and the one under it a block a plant grows in. A
            // blended column height can sit a cell above the ground, and without this the tuft
            // would hang over a pit.
            if (density_at(x, y, z) > 0.0) {
                return blocks_.air;
            }
            // A grass tuft or a flower needs soil a root can hold on to; the dead bush of a
            // desert also stands on sand, the way the game's would_survive test reads each.
            const std::int32_t ground = block_at(x, col.height, z, col);
            if (plant == blocks_.dead_bush ? !dry_plantable(ground) : !soil_plantable(ground)) {
                return blocks_.air;
            }
            return plant;
        }

        bool soil_plantable(std::int32_t state) const {
            return state == blocks_.grass || state == blocks_.dirt ||
                state == blocks_.coarse_dirt || state == blocks_.podzol ||
                state == blocks_.mycelium;
        }

        bool dry_plantable(std::int32_t state) const {
            return soil_plantable(state) || state == blocks_.sand ||
                state == blocks_.red_sand || state == blocks_.terracotta;
        }

        bool plantable(std::int32_t state) const {
            return dry_plantable(state);
        }

        // Sugar cane: a stalk one to three blocks tall on any bank next to open water, the way
        // the game grows it along rivers and shores rather than inside one biome. Like the
        // tufts it comes from the column's own hash, so a chunk and a block read agree.
        std::int32_t sugar_cane_at(std::int32_t x, std::int32_t y, std::int32_t z,
            const Column& col) const {
            if (blocks_.sugar_cane == blocks_.air) {
                return blocks_.air;
            }
            // Cheap rejections first: the hash decides most columns, before any neighbour is
            // asked about and before the ground is painted.
            if (y < col.height + 1 || y > col.height + 3) {
                return blocks_.air;
            }
            constexpr std::uint32_t kCaneSeed = 0x5ACA4Eu;
            constexpr std::uint32_t kCaneChance = 10;
            const std::uint32_t hash = terrain::detail::hash3(x, z, kCaneSeed);
            if (hash % kCaneChance != 0) {
                return blocks_.air;
            }
            // It only grows with water beside it: one of the four neighbours has to be flooded.
            ColumnCache& cache = thread_cache();
            const bool beside_water = cached_column(x + 1, z, cache).height < sea_level_ ||
                cached_column(x - 1, z, cache).height < sea_level_ ||
                cached_column(x, z + 1, cache).height < sea_level_ ||
                cached_column(x, z - 1, cache).height < sea_level_;
            if (!beside_water || density_at(x, y, z) > 0.0) {
                return blocks_.air;
            }
            if (!plantable(block_at(x, col.height, z, col))) {
                return blocks_.air;
            }
            const int height = 1 + static_cast<int>(hash % 3);
            return y <= col.height + height ? blocks_.sugar_cane : blocks_.air;
        }

        std::int32_t block_at(std::int32_t x, std::int32_t y, std::int32_t z,
            const Column& col) const {
            if (y < min_y_ || y >= world_top_) {
                return blocks_.air;
            }
            // The carvers open a block and the aquifer can push rock back over one, so the
            // field value alone is not the answer: rock, air or a fluid decides whether the
            // material rules are asked at all.
            if (matter_at(x, y, z) != Substance::Solid) {
                return fluid_at(x, y, z, col);
            }
            // Surface rules stop eight blocks below the preliminary surface, so a block deep
            // under it needs neither neighbour scan: the chain would answer stone or deepslate
            // whatever their depth is.
            const bool near_surface = y + kSurfaceWindow >= col.preliminary;
            if (!near_surface) {
                return painted_at(x, y, z, col, 1, 1, water_height_of(col), true);
            }
            int above = 0;
            while (above < kSurfaceWindow && y + above + 1 < world_top_ &&
                density(x, y + above + 1, z) > 0.0) {
                ++above;
            }
            int below = 0;
            while (below < kSurfaceWindow && y - below - 1 >= min_y_ &&
                density(x, y - below - 1, z) > 0.0) {
                ++below;
            }
            return painted_at(x, y, z, col, above + 1, below + 1, water_height_of(col), true);
        }

        // The material rules compare a block against the first water block of the column:
        // one above the sea surface when this column is flooded.
        int water_height_of(const Column& col) const {
            return col.height < sea_level_ ? sea_level_
                : std::numeric_limits<int>::min();
        }

        // What stands in a block the density leaves open. A chunk that was generated on this
        // thread answers from its own aquifer, so the water a lookup reports is the water the
        // chunk holds; anywhere else the sea level rule stands in, which only differs in a
        // cave that the aquifer would have flooded.
        // Rock, air or a fluid, the same answer the fill of that chunk reached. A chunk that
        // was generated on this thread keeps its aquifer around; anywhere else the sea rule
        // stands in, which only differs inside a cave the aquifer would have flooded.
        Substance matter_at(std::int32_t x, std::int32_t y, std::int32_t z) const {
            if (const CarvingMask* mask = cached_mask(x, z)) {
                if (mask->contains(x & 15, y, z & 15)) {
                    if (GridCache::Slot* field = cached_field(x, z)) {
                        if (field->aquifer.ready()) {
                            return field->aquifer.substance(x, y, z, 0.0);
                        }
                    }
                    return Substance::Air;
                }
            }
            const double density = density_at(x, y, z);
            if (density > 0.0) {
                return Substance::Solid;
            }
            if (GridCache::Slot* field = cached_field(x, z)) {
                if (field->aquifer.ready()) {
                    return field->aquifer.substance(x, y, z, density);
                }
            }
            if (kind_ == DimensionKind::Nether) {
                return y < kNetherLavaLevel ? Substance::Lava : Substance::Air;
            }
            if (y < kLavaLevel) {
                return Substance::Lava;
            }
            return y < sea_level_ ? Substance::Water : Substance::Air;
        }

        std::int32_t fluid_at(std::int32_t x, std::int32_t y, std::int32_t z,
            const Column& col) const {
            switch (matter_at(x, y, z)) {
            case Substance::Water:
                return (y == sea_level_ - 1 && frozen_at(col, y)) ? blocks_.ice : fluid_;
            case Substance::Lava:
                return blocks_.lava;
            case Substance::Solid:
            case Substance::Air:
                return blocks_.air;
            }
            return blocks_.air;
        }

        const terrain::Biome& biome_of(const Column& col) const {
            return biomes_[static_cast<std::size_t>(col.biome)];
        }

        // The game's snow line: a biome settles at its own temperature, and above seventeen
        // blocks over the sea it drops by height until the line is crossed. Nothing falls out
        // of a sky without precipitation, so that biome never freezes.
        bool frozen_at(const Column& col, int y) const {
            const int snow_line = sea_level_ + 17;
            float temperature = col.ground_temperature;
            if (y > snow_line) {
                temperature -= static_cast<float>(y - snow_line) * 0.05f / 40.0f;
            }
            return col.precipitation && temperature < 0.15f;
        }

        // The climate of one column costs five graph evaluations, and the ore pass names the
        // biome of thousands of blocks that share the 256 columns of the chunk. The table is
        // direct mapped and carries the world it was filled from, so two generators on one
        // thread never answer each other's columns.
        struct ClimateCache {
            struct Slot {
                std::uint64_t key = ~0ull;
                ClimateSample sample;
            };

            std::vector<Slot> slots;
        };

        static ClimateCache& thread_climates() {
            static thread_local ClimateCache cache;
            return cache;
        }

        ClimateCache& climate_cache() const {
            ClimateCache& cache = thread_climates();
            if (cache.slots.size() != climate_slots_) {
                cache.slots.assign(climate_slots_, ClimateCache::Slot{});
            }
            return cache;
        }

        ClimateSample climate_sample(std::int32_t x, std::int32_t z) const {
            const std::uint64_t key = static_cast<std::uint64_t>(world_id_) *
                    0x9E3779B97F4A7C15ull ^
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) ^
                static_cast<std::uint32_t>(z);
            ClimateCache& cache = climate_cache();
            ClimateCache::Slot& slot = cache.slots[
                static_cast<std::size_t>(terrain::detail::hash64(key)) &
                (cache.slots.size() - 1)];
            if (slot.key == key) {
                return slot.sample;
            }

            ClimateSample result;
            EvalContext& context = thread_context();
            context.reset(cache_slots_);
            const double y = static_cast<double>(sea_level_);
            const auto value = [&](const char* name) {
                const DfPtr function = settings_.root(name);
                return function ? settings_.density().sample(function, x, y, z, context) : 0.0;
            };
            result.temperature = value("temperature");
            result.humidity = value("vegetation");
            result.continents = value("continents");
            result.erosion = value("erosion");
            result.weirdness = value("ridges");
            slot.key = key;
            slot.sample = result;
            return result;
        }

        int biome_at(std::int32_t x, int y, std::int32_t z,
            const ClimateSample& climate) const {
            // The end picks its biome from the island noise and the distance to the centre,
            // which is what puts the central island, the barrens and the outer islands where
            // the game has them.
            if (kind_ == DimensionKind::End) {
                return end_biome_at(x, z);
            }
            std::array<double, 6> point{};
            int index = -1;
            if (const std::string* name = climate_name_at(x, y, z, climate, &point)) {
                index = biome_index_for(*name);
            }
            // The nether's parameter entries are single points, so a point that no box
            // contains goes to the nearest one, like the game's noise search does.
            if (index < 0 && kind_ == DimensionKind::Nether) {
                if (const std::string* nearest = settings_.climate().find_nearest(point)) {
                    index = biome_index_for(*nearest);
                }
            }
            if (index < 0) {
                index = fallback_biome(climate.temperature, climate.humidity,
                    climate.continents);
            }
            return std::max(0, index);
        }

        // The biome whose box holds the climate point of this block, before this checkout folds
        // the name into its smaller table. Only a point inside one of the table's boxes is named
        // here; the deep rock lies outside every box, because the table writes a surface biome's
        // depth as one value, so a caller that needs a name down there asks `nearest`.
        const std::string* climate_name_at(std::int32_t x, int y, std::int32_t z,
            const ClimateSample& climate,
            std::array<double, 6>* point_out = nullptr) const {
            if (kind_ == DimensionKind::End) {
                return nullptr;
            }
            const std::array<double, 6> point = climate_point_at(x, y, z, climate);
            if (point_out != nullptr) {
                *point_out = point;
            }
            return settings_.climate().find(point);
        }

        // The climate point of one block: the column's climate plus the depth the density
        // function reports at that height. The depth walk is the expensive half and every
        // coordinate pays its own, so nothing is kept here: the ore pass keeps the whole answer
        // of the 4x4x4 cell instead, and the climate of the column is the part that repeats.
        struct DepthColumns {
            struct Slot {
                std::uint64_t world = 0;
                std::int32_t x = 0;
                std::int32_t z = 0;
                bool valid = false;
                double value = 0.0;
            };

            std::vector<Slot> slots;
        };

        static DepthColumns& thread_depth_columns() {
            static thread_local DepthColumns cache;
            return cache;
        }

        DepthColumns& depth_column_cache() const {
            DepthColumns& cache = thread_depth_columns();
            if (cache.slots.size() != depth_column_slots_) {
                cache.slots.assign(depth_column_slots_, DepthColumns::Slot{});
            }
            return cache;
        }

        double depth_at(std::int32_t x, int y, std::int32_t z) const {
            if (depth_split_) {
                DepthColumns& cache = depth_column_cache();
                const std::uint64_t key = terrain::detail::hash64(
                    (static_cast<std::uint64_t>(world_id_) * 0x9E3779B97F4A7C15ull) ^
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) ^
                    static_cast<std::uint32_t>(z));
                DepthColumns::Slot& slot = cache.slots[
                    static_cast<std::size_t>(key) & (cache.slots.size() - 1)];
                if (!slot.valid || slot.world != world_id_ || slot.x != x || slot.z != z) {
                    EvalContext& context = thread_context();
                    context.reset(cache_slots_);
                    slot.value = settings_.density().sample(depth_column_, x, 0.0, z, context);
                    slot.world = world_id_;
                    slot.x = x;
                    slot.z = z;
                    slot.valid = true;
                }
                EvalContext& context = thread_context();
                const double height = settings_.density().sample(depth_height_, x,
                    static_cast<double>(y), z, context);
                return depth_column_first_ ? slot.value + height : height + slot.value;
            }
            if (const DfPtr function = settings_.root("depth")) {
                EvalContext& context = thread_context();
                context.reset(cache_slots_);
                return settings_.density().sample(function, x, static_cast<double>(y), z,
                    context);
            }
            return 0.0;
        }

        std::array<double, 6> climate_point_at(std::int32_t x, int y, std::int32_t z,
            const ClimateSample& climate) const {
            return { climate.temperature, climate.humidity, climate.continents, climate.erosion,
                depth_at(x, y, z), climate.weirdness };
        }

        // The end biome source: the central island is `the_end`, and the outer islands are
        // picked from the island noise in the bands the game uses.
        int end_biome_at(std::int32_t x, std::int32_t z) const {
            const std::int64_t dx = x;
            const std::int64_t dz = z;
            if (dx * dx + dz * dz <= 4096) {
                return static_cast<int>(terrain::kTheEnd);
            }
            double islands = 0.0;
            if (const DfPtr function = settings_.root("erosion")) {
                EvalContext& context = thread_context();
                context.reset(cache_slots_);
                islands = settings_.density().sample(function, x, 0.0, z, context);
            }
            if (islands > 0.25) {
                return static_cast<int>(terrain::kEndHighlands);
            }
            if (islands >= -0.0625) {
                return static_cast<int>(terrain::kEndMidlands);
            }
            if (islands <= -0.1875) {
                return static_cast<int>(terrain::kSmallEndIslands);
            }
            return static_cast<int>(terrain::kEndBarrens);
        }

        int surface_depth_of(std::int32_t x, std::int32_t z) const {
            if (surface_noise_ == nullptr) {
                return 3;
            }
            const double value = surface_noise_->sample(x, 0.0, z);
            return static_cast<int>(value * 2.75 + 3.0);
        }

        double surface_secondary_of(std::int32_t x, std::int32_t z) const {
            return surface_secondary_noise_ == nullptr
                ? 0.0 : surface_secondary_noise_->sample(x, 0.0, z);
        }

        // The level the surface rules treat as "ground". The game derives it from the same
        // density field by walking down a coarse grid; asking the field's own top-surface
        // function per column would cost several interpolated volumes for one integer, so the
        // walk is shared with the height lookup.
        int preliminary_surface_of(std::int32_t x, std::int32_t z) const {
            return density_top(x, z);
        }

        // The climate cell of the 4x4 grid: the surface height from the density field, the
        // biome and surface rules sampled at the surface.
        Column cell_column(std::int32_t cell_x, std::int32_t cell_z) const {
            const std::int32_t x = cell_x * 4;
            const std::int32_t z = cell_z * 4;

            Column result;
            result.height = density_top(x, z);
            const ClimateSample climate = climate_sample(x, z);
            result.temperature = static_cast<float>(climate.temperature);
            result.biome = biome_at(x, result.height + 1, z, climate);
            // The name the climate table gives this cell also carries the registry id the
            // surface rules compare, which the folded table entry does not.
            if (const std::string* named = climate_name_at(x, result.height, z, climate)) {
                if (biome_registry_) {
                    result.biome_registry = biome_registry_(*named).value_or(-1);
                }
            }
            // The sky the surface freeze reads belongs to the biome the game names this cell,
            // which is the nearest entry of the climate table rather than the box that holds
            // the point: the two disagree only on the edges of a table this build does not
            // carry in full.
            if (const std::string* biome_name = settings_.climate().nearest(
                    climate_point_at(x, result.height, z, climate))) {
                if (const auto ground = settings_.ground(*biome_name)) {
                    result.ground_temperature = ground->temperature;
                    result.precipitation = ground->precipitation;
                }
            }
            result.surface_depth = surface_depth_of(x, z);
            result.surface_secondary = surface_secondary_of(x, z);
            result.preliminary = result.height;
            return result;
        }

        // Vanilla ships around sixty overworld biomes; the table here carries the ones the
        // spawn lists and the moon phases know. A climate box that names another one falls
        // back to the closest family.
        int biome_index_for_ptr(const std::string* name) const {
            struct Slot {
                std::uint64_t world = 0;
                const std::string* name = nullptr;
                int index = -1;
            };
            static thread_local Slot slots[256];
            const std::uint64_t key = reinterpret_cast<std::uintptr_t>(name) >> 4;
            Slot& slot = slots[key & 255];
            if (slot.world == world_id_ && slot.name == name) {
                return slot.index;
            }
            const int index = biome_index_for(*name);
            slot.world = world_id_;
            slot.name = name;
            slot.index = index;
            return index;
        }

        int biome_index_for(std::string_view name) const {
            const auto exact = biome_index_.find(name);
            if (exact != biome_index_.end()) {
                return exact->second;
            }
            const auto has = [name](std::string_view part) {
                return name.find(part) != std::string_view::npos;
            };
            if (has("ocean")) {
                return has("deep") ? static_cast<int>(terrain::kDeepOcean)
                    : (has("frozen") ? static_cast<int>(terrain::kFrozenOcean) : static_cast<int>(terrain::kOcean));
            }
            if (has("beach")) {
                return has("snowy") ? static_cast<int>(terrain::kSnowyPlains) : static_cast<int>(terrain::kBeach);
            }
            if (has("shore") || has("stony")) {
                return static_cast<int>(terrain::kStonyShore);
            }
            if (has("peaks")) {
                return static_cast<int>(terrain::kStonyPeaks);
            }
            if (has("swamp") || has("mangrove")) {
                return static_cast<int>(terrain::kSwamp);
            }
            if (has("jungle")) {
                return static_cast<int>(terrain::kJungle);
            }
            if (has("badlands")) {
                return static_cast<int>(terrain::kBadlands);
            }
            if (has("desert")) {
                return static_cast<int>(terrain::kDesert);
            }
            if (has("savanna")) {
                return static_cast<int>(terrain::kSavanna);
            }
            if (has("birch")) {
                return static_cast<int>(terrain::kBirchForest);
            }
            if (has("forest")) {
                return static_cast<int>(terrain::kForest);
            }
            if (has("taiga") || has("grove")) {
                return has("snowy") ? static_cast<int>(terrain::kSnowyTaiga) : static_cast<int>(terrain::kTaiga);
            }
            if (has("snowy") || has("frozen") || has("ice")) {
                return static_cast<int>(terrain::kSnowyPlains);
            }
            if (has("meadow")) {
                return static_cast<int>(terrain::kMeadow);
            }
            if (has("hills")) {
                return static_cast<int>(terrain::kWindsweptHills);
            }
            if (has("plains")) {
                return static_cast<int>(terrain::kPlains);
            }
            return -1;
        }

        static int fallback_biome(double temperature, double humidity, double continents) {
            if (continents < -0.2) {
                return static_cast<int>(terrain::kOcean);
            }
            if (temperature < -0.45) {
                return static_cast<int>(terrain::kSnowyPlains);
            }
            if (temperature < -0.15) {
                return static_cast<int>(terrain::kTaiga);
            }
            if (temperature > 0.55) {
                return humidity < -0.2 ? static_cast<int>(terrain::kDesert) : static_cast<int>(terrain::kSavanna);
            }
            if (temperature > 0.2) {
                return humidity > 0.2 ? static_cast<int>(terrain::kJungle) : static_cast<int>(terrain::kPlains);
            }
            return humidity > 0.2 ? static_cast<int>(terrain::kForest) : static_cast<int>(terrain::kMeadow);
        }

        ColumnCache& thread_cache() const {
            struct Local {
                ColumnCache cache;
                std::uint64_t world = 0;
                std::uint32_t seed = 0;
                bool valid = false;
            };
            static thread_local Local local;
            // The three dimensions share their seed, so the seed alone cannot tell their
            // columns apart: a thread that filled a column for one of them would hand it to
            // another. The generator's own id is what separates them.
            if (local.cache.sets() != column_sets_) {
                local.cache = ColumnCache(column_sets_);
                local.valid = false;
            }
            if (!local.valid || local.world != world_id_ || local.seed != seed_) {
                local.cache.clear();
                local.world = world_id_;
                local.seed = seed_;
                local.valid = true;
            }
            return local.cache;
        }

        Column cached_column(std::int32_t cx, std::int32_t cz, ColumnCache& cache) const {
            if (const Column* found = cache.find(cx, cz)) {
                return *found;
            }
            const Column created = column(cx, cz, cache);
            cache.insert(cx, cz, created);
            return created;
        }

        Column column(std::int32_t x, std::int32_t z) const {
            const std::int32_t nx = x >> 2;
            const std::int32_t nz = z >> 2;
            const float fx = static_cast<float>(x & 3) * 0.25f;
            const float fz = static_cast<float>(z & 3) * 0.25f;

            const Column a = cell_column(nx, nz);
            if (fx == 0.0f && fz == 0.0f) {
                return a;
            }
            return blend(a, cell_column(nx + 1, nz), cell_column(nx, nz + 1),
                cell_column(nx + 1, nz + 1), fx, fz);
        }

        Column column(std::int32_t x, std::int32_t z, ColumnCache& cache) const {
            const std::int32_t nx = x >> 2;
            const std::int32_t nz = z >> 2;
            const float fx = static_cast<float>(x & 3) * 0.25f;
            const float fz = static_cast<float>(z & 3) * 0.25f;

            const Column a = cached_cell(nx, nz, cache);
            if (fx == 0.0f && fz == 0.0f) {
                return a;
            }
            Column mixed = blend(a, cached_cell(nx + 1, nz, cache),
                cached_cell(nx, nz + 1, cache), cached_cell(nx + 1, nz + 1, cache), fx, fz);
            // The blend smooths four cells into one column, which is what keeps a biome edge
            // from jumping, but the height is not something the game smooths: it walks this
            // column's own density. A blended height sits up to a cell away from the blocks
            // the chunk paints, and a plant or a surface rule that trusted it lands in the
            // wrong block.
            mixed.height = density_top(x, z);
            mixed.preliminary = mixed.height;
            return mixed;
        }

        static Column blend(const Column& a, const Column& b, const Column& c,
            const Column& d, float fx, float fz) {
            const float top = static_cast<float>(a.height) +
                (static_cast<float>(b.height) - static_cast<float>(a.height)) * fx;
            const float bottom = static_cast<float>(c.height) +
                (static_cast<float>(d.height) - static_cast<float>(c.height)) * fx;
            const float mixed = top + (bottom - top) * fz;

            Column result;
            result.height = static_cast<int>(std::lround(mixed));
            result.temperature = a.temperature + (b.temperature - a.temperature) * fx;
            result.temperature += (c.temperature + (d.temperature - c.temperature) * fx -
                result.temperature) * fz;
            const Column& nearest = fx >= 0.5f
                ? (fz >= 0.5f ? d : b)
                : (fz >= 0.5f ? c : a);
            result.biome = nearest.biome;
            result.biome_registry = nearest.biome_registry;
            result.ground_temperature = nearest.ground_temperature;
            result.precipitation = nearest.precipitation;
            result.surface_depth = nearest.surface_depth;
            result.surface_secondary = nearest.surface_secondary;
            // The level the surface rules call ground has to be the height this column actually
            // has. Taking the nearest cell's preliminary instead left a blended column whose
            // height sat more than a surface window away from it with no surface rules at all,
            // so plains and forests came out as bare stone a cell above their own surface.
            result.preliminary = result.height;
            return result;
        }

        // Cell coordinates are a quarter of the block ones, so the same 32 bit packing fits.
        static std::int64_t cell_key(std::int32_t cell_x, std::int32_t cell_z) noexcept {
            return static_cast<std::int64_t>(
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cell_x)) << 32) |
                static_cast<std::uint32_t>(cell_z));
        }

        Column cached_cell(std::int32_t cell_x, std::int32_t cell_z,
            ColumnCache& cache) const {
            if (const Column* found = cache.find_cell(cell_x, cell_z)) {
                return *found;
            }
            const std::int64_t key = cell_key(cell_x, cell_z);
            const bool shareable = cell_cache_ != nullptr && thread_context().beard == nullptr;
            if (shareable) {
                if (const auto shared = cell_cache_->find(key, cache_salt_)) {
                    cache.insert_cell(cell_x, cell_z, *shared);
                    return *shared;
                }
            }
            const Column created = cell_column(cell_x, cell_z);
            if (shareable) {
                cell_cache_->insert(key, cache_salt_, created);
            }
            cache.insert_cell(cell_x, cell_z, created);
            return created;
        }

        Settings settings_;
        std::shared_ptr<CellCache<Column>> cell_cache_;
        // The caller's biome resolver, kept for the surface rules and for the registry id of a
        // column's biome.
        terrain::IdResolver biome_registry_;
        std::uint64_t world_id_ = 0;

        MaterialRules material_;
        OreBlobs ores_;
        Structures structures_;
        Vegetation plants_;
        terrain::Blocks blocks_{};
        std::vector<terrain::Biome> biomes_;
        std::unordered_map<std::string, int, BiomeNameHash, std::equal_to<>> biome_index_;
        LightRules light_rules_{};
        const NormalNoise* surface_noise_ = nullptr;
        const NormalNoise* surface_secondary_noise_ = nullptr;

        DimensionKind kind_ = DimensionKind::Overworld;
        DimensionType dimension_{};
        bool has_skylight_ = true;
        std::int32_t fluid_ = 0;
        std::int32_t deep_default_ = 0;

        int min_y_ = -64;
        int section_count_ = 24;
        int sea_level_ = 63;
        int world_top_ = 320;
        int cache_slots_ = 0;
        int interp_slots_ = 0;
        std::size_t surface_height_slots_ = 131072;
        std::size_t raw_biome_slots_ = 8192;
        std::size_t block_biome_slots_ = 16384;
        std::size_t carver_biome_slots_ = 2048;
        std::size_t column_sets_ = 2048;
        int ore_biome_quarter_ = 8;
        std::int32_t retain_margin_ = 64;
        std::size_t grid_slots_ = 32;
        std::size_t mask_slots_ = 2;
        std::size_t terrain_slots_ = 128;
        std::size_t climate_slots_ = 4096;
        std::size_t depth_column_slots_ = 2048;
        std::shared_ptr<gpu::DensityPlan> gpu_plan_;
        DfPtr depth_column_;
        DfPtr depth_height_;
        bool depth_split_ = false;
        bool depth_column_first_ = true;
        bool gpu_ready_ = false;
        std::uint32_t seed_ = 0x51ED2C3u;
        std::int64_t zoom_seed_ = 0;
        mutable std::shared_ptr<BlockSampleCache> block_cache_ =
            std::make_shared<BlockSampleCache>();
        std::uint64_t cache_salt_ = 1;
        bool ready_ = false;
    };

} // namespace terila::world::worldgen
