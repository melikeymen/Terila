#pragma once

// Ore and stone blobs: the veins that colour the filler (granite, diorite, andesite, tuff,
// gravel, clay, dirt) and the ores inside them. The game gives a chunk a fixed number of
// blobs per feature and walks each blob out as a short chain of blocks; a block belongs to
// the first blob that covers it. The blobs of one chunk are built once and shared by every
// column that asks about it, which keeps the cost per chunk far below a hash per block.

#include "world/terrain_biomes.hpp"
#include "world/terrain_noise.hpp"
#include "world/worldgen/feature/ore_decoration.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <shared_mutex>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <unordered_map>
#include <vector>

namespace terila::world::worldgen {

    class OreBlobs {
    public:
        void init(std::uint64_t seed, int min_y, int max_y, const terrain::Blocks& blocks,
            const terrain::IdResolver& block,
            const std::function<std::int32_t(std::string_view)>& state = {}) {
            seed_ = seed;
            static std::atomic<std::uint64_t> salt_counter{ 0 };
            salt_ = ++salt_counter;
            min_y_ = min_y;
            max_y_ = max_y;
            blocks_ = blocks;
            air_ = blocks.air;
            water_ = blocks.water;
            lava_ = blocks.lava;
            placements_.clear();
            decoration_.load(seed, block, state);
            std::unique_lock lock(store_->mutex);
            for (Layer& layer : store_->layers) {
                layer.owner = nullptr;
                layer.blocks.clear();
            }
            store_->stamp = 0;
        }

        int biome_id(const std::string& name) const { return decoration_.biome_id(name); }

        // Runs the chunk's ore features after the carvers and before the plants, the point in
        // the game where the decoration steps run. What the pass writes is the answer a later
        // block read of this chunk gives: the veins the game itself would have drawn.
        void decorate(std::int32_t cx, std::int32_t cz, std::vector<std::int32_t>& blocks,
            int sea_level,
            const std::function<int(std::int32_t, int, std::int32_t)>& biome_at,
            const std::function<std::int32_t(std::int32_t, int, std::int32_t)>& terrain_at = {},
            const std::function<int(std::int32_t, std::int32_t)>& column_top = {},
            bool include_freeze = true,
            const TerrainRing* terrain_ring = nullptr,
            bool overworld_only = false) const {
            if (!decoration_.loaded()) {
                return;
            }
            DecorationView view;
            view.cx = cx;
            view.cz = cz;
            view.min_y = min_y_;
            view.world_top = max_y_ + 1;
            view.sea_level = sea_level;
            view.blocks = &blocks;
            view.air = air_;
            view.water = water_;
            view.lava = lava_;
            view.biome_at = biome_at;
            view.terrain_at = terrain_at;
            view.terrain_ring = terrain_ring;
            view.ring_salt = salt_;
            view.overworld_only = overworld_only;
            view.solid = blocks_.stone;
            view.column_top = column_top;

            OreDecoration::Overlay overlay;
            decoration_.decorate(view, overlay, include_freeze);
            if (overlay.empty()) {
                return;
            }
            // The layer this chunk takes over holds the veins of an older chunk, and giving
            // them back means walking and freeing thousands of nodes. That happens outside
            // the lock, so a block read of another chunk does not wait for it.
            OreDecoration::Overlay dropped;
            {
                std::unique_lock lock(store_->mutex);
                Layer* victim = &store_->layers[0];
                for (Layer& layer : store_->layers) {
                    if (layer.owner == store_.get() && layer.cx == cx && layer.cz == cz) {
                        victim = &layer;
                        break;
                    }
                    if (layer.owner != store_.get() || layer.stamp < victim->stamp) {
                        victim = &layer;
                    }
                }
                victim->owner = store_.get();
                victim->cx = cx;
                victim->cz = cz;
                victim->stamp = ++store_->stamp;
                dropped = std::move(victim->blocks);
                victim->blocks = std::move(overlay);
                store_->filled = true;
            }
        }

        // Runs the freeze layer after the trees and plants of the chunk, when the final
        // heightmap of the column is known. The new states join the chunk's decoration layer
        // so a later block read of the chunk answers them as well.
        void freeze_top_layer(std::int32_t cx, std::int32_t cz,
            std::vector<std::int32_t>& blocks, int sea_level,
            const std::function<int(std::int32_t, int, std::int32_t)>& biome_at) const {
            if (!decoration_.loaded()) {
                return;
            }
            DecorationView view;
            view.cx = cx;
            view.cz = cz;
            view.min_y = min_y_;
            view.world_top = max_y_ + 1;
            view.sea_level = sea_level;
            view.blocks = &blocks;
            view.air = air_;
            view.water = water_;
            view.lava = lava_;
            view.biome_at = biome_at;
            view.solid = blocks_.stone;

            OreDecoration::Overlay overlay;
            decoration_.freeze_top_layer(view, overlay);
            if (overlay.empty()) {
                return;
            }
            std::unique_lock lock(store_->mutex);
            Layer* target = nullptr;
            for (Layer& layer : store_->layers) {
                if (layer.owner == store_.get() && layer.cx == cx && layer.cz == cz) {
                    target = &layer;
                    break;
                }
            }
            if (target == nullptr) {
                target = &store_->layers[0];
                for (Layer& layer : store_->layers) {
                    if (layer.owner != store_.get() || layer.stamp < target->stamp) {
                        target = &layer;
                    }
                }
                target->owner = store_.get();
                target->cx = cx;
                target->cz = cz;
                target->stamp = ++store_->stamp;
                target->blocks.clear();
            }
            for (const auto& [key, state] : overlay) {
                (*target).blocks[key] = state;
            }
            store_->filled = true;
        }

        // The block a decoration feature wrote into a chunk that this pass already finished,
        // or 0 when the chunk keeps what the terrain painted.
        std::int32_t vein_at(std::int32_t x, std::int32_t y, std::int32_t z) const {
            if (!store_->filled) {
                return 0;
            }
            const std::int32_t cx = x >> 4;
            const std::int32_t cz = z >> 4;
            std::shared_lock lock(store_->mutex);
            for (const Layer& layer : store_->layers) {
                if (layer.owner != store_.get() || layer.cx != cx || layer.cz != cz) {
                    continue;
                }
                const std::uint64_t key = pack(x & 15, y, z & 15);
                const auto found = layer.blocks.find(key);
                return found == layer.blocks.end() ? 0 : found->second;
            }
            return 0;
        }

        // The state a stone block becomes, or 0 when no blob covers it.
        std::int32_t blob_at(std::int32_t x, std::int32_t y, std::int32_t z) const {
            if (placements_.empty()) {
                return 0;
            }
            const std::int32_t cx = x >> 4;
            const std::int32_t cz = z >> 4;
            const Layer& layer = layer_for(cx, cz);
            if (layer.blocks.empty()) {
                return 0;
            }
            const std::uint64_t key = pack(x & 15, y, z & 15);
            const auto found = layer.blocks.find(key);
            return found == layer.blocks.end() ? 0 : found->second;
        }

        // Deep filler of a column: a decorated vein first, then a stone blob. A caller that
        // fills a chunk passes veins as false: its own decoration runs after the fill, so the
        // store holds nothing for it and the locked lookup is wasted.
        std::int32_t replace_deep(std::int32_t x, std::int32_t y, std::int32_t z,
            std::int32_t deep, bool veins) const {
            if (deep != blocks_.stone && deep != blocks_.deepslate) {
                return deep;
            }
            if (veins) {
                if (const std::int32_t vein = vein_at(x, y, z); vein != 0) {
                    return vein;
                }
            }
            if (const std::int32_t blob = blob_at(x, y, z); blob != 0) {
                return blob;
            }
            return deep;
        }

    private:
        // One placed ore feature: `count` blobs per chunk, one in `rarity`, of `size` blocks.
        struct Placement {
            std::int32_t state = 0;
            int size = 0;
            int count = 0;
            int rarity = 1;
            int min_y = 0;
            int max_y = 0;
        };

        struct Layer {
            const void* owner = nullptr;
            std::int32_t cx = 0;
            std::int32_t cz = 0;
            std::uint64_t stamp = 0;
            std::unordered_map<std::uint64_t, std::int32_t> blocks;
        };

        void add(std::int32_t state, int size, int count, int rarity, int min_y, int max_y) {
            if (state == 0) {
                return;
            }
            placements_.push_back({ state, size, count, rarity, min_y, max_y });
        }

        static std::uint64_t pack(int lx, std::int32_t y, int lz) {
            return (static_cast<std::uint64_t>(lx) << 24) |
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(y + 1024) & 0x3FF) << 12) |
                static_cast<std::uint64_t>(lz);
        }

        static std::array<Layer, 8>& layers() {
            static thread_local std::array<Layer, 8> table{};
            return table;
        }

        const Layer& layer_for(std::int32_t cx, std::int32_t cz) const {
            static thread_local std::uint64_t clock = 0;
            std::array<Layer, 8>& table = layers();
            Layer* victim = &table[0];
            for (Layer& layer : table) {
                if (layer.owner == this && layer.cx == cx && layer.cz == cz) {
                    layer.stamp = ++clock;
                    return layer;
                }
                if (layer.owner != this || layer.stamp < victim->stamp) {
                    victim = &layer;
                }
            }
            victim->owner = this;
            victim->cx = cx;
            victim->cz = cz;
            victim->stamp = ++clock;
            victim->blocks.clear();
            build(*victim);
            return *victim;
        }

        void build(Layer& layer) const {
            const std::uint32_t cx = static_cast<std::uint32_t>(layer.cx);
            const std::uint32_t cz = static_cast<std::uint32_t>(layer.cz);
            for (std::size_t index = 0; index < placements_.size(); ++index) {
                const Placement& placement = placements_[index];
                for (int blob = 0; blob < placement.count; ++blob) {
                    const std::uint64_t salt = static_cast<std::uint64_t>(index) * 0x9E3779B97F4A7C15ull ^
                        (static_cast<std::uint64_t>(cx) << 32) ^ static_cast<std::uint64_t>(cz) ^
                        (static_cast<std::uint64_t>(blob) << 8);
                    std::uint64_t hash = terrain::detail::hash64(salt * 0x2545F4914F6CDD1Dull + seed_);
                    if (placement.rarity > 1 && hash % static_cast<std::uint64_t>(placement.rarity) != 0) {
                        continue;
                    }

                    const int span = std::max(1, placement.max_y - placement.min_y + 1);
                    double x = static_cast<double>(layer.cx * 16 + static_cast<int>((hash >> 4) % 16)) + 0.5;
                    double z = static_cast<double>(layer.cz * 16 + static_cast<int>((hash >> 9) % 16)) + 0.5;
                    double y = static_cast<double>(placement.min_y + static_cast<int>((hash >> 14) % static_cast<std::uint64_t>(span))) + 0.5;

                    // The blob is a short random walk: the game draws a direction and a size,
                    // then thickens the walked line by one block in every direction.
                    const int steps = std::max(4, placement.size / 6);
                    for (int step = 0; step < steps; ++step) {
                        hash = terrain::detail::hash64(hash + 0x9E3779B97F4A7C15ull);
                        const int px = static_cast<int>(std::floor(x));
                        const int py = static_cast<int>(std::floor(y));
                        const int pz = static_cast<int>(std::floor(z));
                        for (int dy = -1; dy <= 1; ++dy) {
                            for (int dz = -1; dz <= 1; ++dz) {
                                for (int dx = -1; dx <= 1; ++dx) {
                                    if (dx * dx + dy * dy + dz * dz > 2) {
                                        continue;
                                    }
                                    const int bx = px + dx;
                                    const int by = py + dy;
                                    const int bz = pz + dz;
                                    if (by < min_y_ || by > max_y_) {
                                        continue;
                                    }
                                    // Vanilla clips a feature to its chunk.
                                    const std::int32_t bx_chunk = bx >> 4;
                                    const std::int32_t bz_chunk = bz >> 4;
                                    if (bx_chunk != layer.cx || bz_chunk != layer.cz) {
                                        continue;
                                    }
                                    layer.blocks.emplace(
                                        pack(bx & 15, by, bz & 15), placement.state);
                                }
                            }
                        }
                        x += (static_cast<double>((hash >> 8) & 0xFF) / 255.0 - 0.5) * 2.0;
                        y += (static_cast<double>((hash >> 16) & 0xFF) / 255.0 - 0.5) * 1.2;
                        z += (static_cast<double>((hash >> 24) & 0xFF) / 255.0 - 0.5) * 2.0;
                    }
                }
            }
        }

        // Overlays of the last few decorated chunks, oldest evicted first. Decorating a chunk
        // needs the chunk's own rock, so an overlay is built once, where the chunk is built; a
        // read of a chunk the table no longer holds answers nothing. Copies of the generator
        // share the table, which keeps a copied worker answering its siblings' chunks.
        struct Store {
            mutable std::shared_mutex mutex;
            std::array<Layer, 8> layers{};
            std::uint64_t stamp = 0;
            std::atomic<bool> filled{ false };
        };

        OreDecoration decoration_;
        std::shared_ptr<Store> store_ = std::make_shared<Store>();
        std::uint64_t salt_ = 0;
        std::int32_t air_ = 0;
        std::int32_t water_ = 0;
        std::int32_t lava_ = 0;
        terrain::Blocks blocks_{};
        std::uint64_t seed_ = 0;
        int min_y_ = -64;
        int max_y_ = 320;
        std::vector<Placement> placements_;
    };

} // namespace terila::world::worldgen
