#pragma once

#include "world/chunk.hpp"
#include "world/light_config.hpp"
#include "world/simd.hpp"

#include <algorithm>
#include <cstdint>
#include <array>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terila::world {

    enum class LightLayer : std::uint8_t { Sky, Block };

    // The nibble a client would read out of a chunk's light arrays, for a block position of
    // the world (the chunk it belongs to is the caller's to find). The payloads are written
    // in section order and only for sections that carry light, so the array of a section is
    // found by counting the lit sections below it.
    inline int light_level_at(const LightData& light, int min_y, int section_count,
        std::int32_t x, std::int32_t y, std::int32_t z, LightLayer layer) {
        const int local_y = y - min_y;
        const int height = section_count * 16;
        if (local_y < 0 || local_y >= height) {
            return 0;
        }
        const int local_x = x & 15;
        const int local_z = z & 15;
        const auto& mask = layer == LightLayer::Sky ? light.sky_y_mask
                                                    : light.block_y_mask;
        const auto& updates = layer == LightLayer::Sky ? light.sky_updates
                                                       : light.block_updates;
        const auto lit = [&mask](int bit) {
            const auto word = static_cast<std::size_t>(bit / 64);
            return word < mask.size() && ((mask[word] >> (bit % 64)) & 1LL) != 0;
        };
        const int section = local_y / 16;
        if (!lit(section + 1)) {
            return 0;
        }
        std::size_t index = 0;
        for (int below = 1; below <= section; ++below) {
            if (lit(below)) ++index;
        }
        if (index >= updates.size()) {
            return 0;
        }
        const auto& array = updates[index];
        const int cell = ((local_y % 16) * 16 + local_z) * 16 + local_x;
        const auto byte = static_cast<std::size_t>(cell / 2);
        if (byte >= array.size()) {
            return 0;
        }
        return (cell & 1) == 0 ? (array[byte] & 0x0F) : (array[byte] >> 4);
    }

    inline int light_level_at(const Chunk& chunk, std::int32_t x, std::int32_t y,
        std::int32_t z, LightLayer layer) {
        return light_level_at(chunk.light, chunk.min_y, chunk.section_count, x, y, z, layer);
    }

    // The numbers the game reads from a block state for lighting: how much light it emits,
    // how much it removes (BlockBehaviour.getLightDampening, floored at one) and whether
    // sunlight passes straight down through it.
    struct LightBlock {
        std::uint8_t emission = 0;
        std::uint8_t opacity = 15;
        bool sky_down = false;
    };

    // Block states of this build mapped to their light properties. Anything not
    // registered counts as a solid block: no emission, fully opaque.
    class LightRules {
    public:
        LightRules() {
            const std::size_t slots = light_cache_config().rule_memo_slots;
            memo_keys_.assign(slots, 0);
            memo_values_.assign(slots, LightBlock{});
            memo_valid_.assign(slots, false);
        }

        void set(std::int32_t state, LightBlock block) {
            blocks_.insert_or_assign(state, block);
            if (block.emission > 0) {
                emits_ = true;
            }
            clear_memo();
        }

        LightBlock of(std::int32_t state) const {
            // Direct-mapped memo: the flood fill asks for the same hot states (air, stone,
            // glass, water...) thousands of times per chunk, and an unordered_map probe per
            // cell is the loop's biggest constant cost.
            std::uint32_t mixed = static_cast<std::uint32_t>(state) * 0x9E3779B1u;
            mixed ^= mixed >> 16;
            const std::size_t slot = static_cast<std::size_t>(mixed) &
                (memo_valid_.size() - 1);
            if (memo_keys_[slot] == state && memo_valid_[slot]) {
                return memo_values_[slot];
            }
            const auto it = blocks_.find(state);
            const LightBlock block = it == blocks_.end() ? LightBlock{} : it->second;
            memo_keys_[slot] = state;
            memo_values_[slot] = block;
            memo_valid_[slot] = true;
            return block;
        }

        // Terrain without a single light source skips the block light pass entirely.
        bool has_emitters() const { return emits_; }

        void clear_memo() const {
            std::fill(memo_valid_.begin(), memo_valid_.end(), false);
        }

    private:
        std::unordered_map<std::int32_t, LightBlock> blocks_;
        bool emits_ = false;
        // Mutable so const of() can fill it; entries are derived data, never authoritative.
        mutable std::vector<std::int32_t> memo_keys_;
        mutable std::vector<LightBlock> memo_values_;
        mutable std::vector<bool> memo_valid_;
    };

    // Light properties of every block state of this build, keyed by state id. The generator
    // asks the caller for this table instead of guessing: emission and dampening are read
    // from the game's own block data, so a window, a slab or a tuft of grass lets light
    // through the way it does in the game.
    using LightTable = std::unordered_map<std::int32_t, LightBlock>;

    inline LightRules rules_from(const LightTable& table) {
        LightRules rules;
        for (const auto& [state, block] : table) {
            rules.set(state, block);
        }
        return rules;
    }

    // Sky top of a column in a world that already carries player edits. The generator knows
    // the top of the untouched terrain; a block dug out of it lets the sky further down and a
    // block placed on top of what is left takes the sky away again, so the generated top is
    // only the starting point. A block floating above a gap is left to the sideways flood:
    // walking the whole column on every edit would cost more than the lighting itself.
    template<class GeneratedTopFn, class StateFn, class SkyDownFn>
    inline int edited_sky_top(int min_y, int world_top, std::int32_t x, std::int32_t z,
        GeneratedTopFn&& generated_top, StateFn&& state, SkyDownFn&& sky_down) {
        int top = std::clamp(generated_top(x, z), min_y - 1, world_top);
        while (top >= min_y && sky_down(state(x, top, z))) {
            --top;
        }
        while (top < world_top && !sky_down(state(x, top + 1, z))) {
            ++top;
        }

        return top;
    }

    // Sky and block light of one chunk, the way the game computes it.
    //
    // Sunlight is not flooded down from the top: every column has one "sky source" height,
    // the lowest cell that still sees the open sky, and every cell at or above it is simply
    // full daylight. Only the cells where a column is shorter than its neighbour can send
    // light sideways, so only those are queued, and the flood then fills the shade under
    // trees, the dark of caves and the borders of the chunk. That keeps the work per chunk
    // proportional to what actually has to be darkened instead of its whole height.
    //
    // The halo: light of a neighbouring chunk can spill over the border, so the engine reads
    // a 15 block border around the chunk as well.
    class LightEngine {
    public:
        static constexpr int kRadius = 15;
        static constexpr int kMaxLevel = 15;
        // The working grid has one solid cell on every side of the halo, so a neighbour of a
        // cell in the band is a plain index offset and never needs a bounds test.
        static constexpr int kPad = kRadius + 1;
        static constexpr int kWidth = 16 + 2 * kRadius + 2;
        static constexpr int kPlane = kWidth * kWidth;

        // A tiny direct-mapped memo of state -> packed light properties: a chunk uses only a
        // handful of states, and every lookup otherwise walks the rules map.
        struct PropMemo {
            std::vector<std::int32_t> states;
            std::vector<std::uint16_t> packed;
            std::vector<std::uint8_t> filled;
        };

        // `sky_top(x, z)` is the y of the highest block of that column that keeps the sky
        // out (leaves, water, stone); `sample(x, y, z)` answers the block state of any
        // position, inside the chunk or in its halo.
        template<class SkyTopFn, class Sampler>
        static void compute(Chunk& chunk, const LightRules& rules, SkyTopFn&& sky_top,
            Sampler&& sample, bool above_sky_is_open = false, bool halo_seeds = true) {
            const int height = chunk.section_count * 16;
            if (height <= 0 || chunk.sections.empty()) {
                return;
            }
            const int world_top = chunk.min_y + height - 1;
            const int side = 16 + 2 * kRadius;

            Scratch& work = scratch();

            // Sky source of every column of the chunk plus its halo. Every cell of it is
            // written below, so a reused buffer needs no clearing.
            std::vector<int>& source = work.source;
            source.resize(static_cast<std::size_t>(side) * side);
            const auto source_at = [&](int x, int z) -> int& {
                return source[static_cast<std::size_t>(z + kRadius) * side +
                    static_cast<std::size_t>(x + kRadius)];
            };

            int max_source = chunk.min_y;
            int min_source = world_top + 1;
            for (int z = -kRadius; z < 16 + kRadius; ++z) {
                for (int x = -kRadius; x < 16 + kRadius; ++x) {
                    const int top = std::clamp(
                        sky_top(chunk.x * 16 + x, chunk.z * 16 + z), chunk.min_y - 1,
                        world_top);
                    const int first_sky = top + 1;
                    source_at(x, z) = first_sky;
                    max_source = std::max(max_source, first_sky);
                    min_source = std::min(min_source, first_sky);
                }
            }

            // Block light of a generated chunk comes from what the terrain itself holds -
            // lava above all - so the pass has to run where a source is. The palette of a
            // section says whether it holds one, and light loses a level per block, so a
            // cell more than a full level of light away from every emitter section is dark
            // and outside the band.
            int emitter_low = 0;
            int emitter_high = 0;
            const bool sources =
                rules.has_emitters() && emitter_span(chunk, rules, emitter_low, emitter_high);
            // Everything above the highest source is plain daylight, everything below the
            // lowest one by more than the reach of light is dark: the band is all the engine
            // has to look at. A chunk with a source adds the cells its light can reach, which
            // is fifteen blocks past the outermost emitter section and no more.
            const int sky_top_band = std::clamp(max_source, chunk.min_y, world_top);
            const int sky_bottom_band =
                std::clamp(min_source - kRadius - 2, chunk.min_y, world_top);
            const int top_band = sources
                ? std::clamp(std::max(sky_top_band, emitter_high + kMaxLevel),
                    chunk.min_y, world_top)
                : sky_top_band;
            const int bottom_band = sources
                ? std::clamp(std::min(sky_bottom_band, emitter_low - kMaxLevel),
                    chunk.min_y, world_top)
                : sky_bottom_band;
            if (bottom_band > top_band) {
                return;
            }

            const int band_rows = top_band - bottom_band + 1;
            const std::size_t cells = static_cast<std::size_t>(kPlane) *
                static_cast<std::size_t>(band_rows + 2);

            std::vector<std::uint8_t>& sky = work.sky;
            std::vector<std::uint8_t>& block = work.block;
            // 0 means "not looked up yet"; the packed value stores opacity, emission and
            // the sky flag together.
            std::vector<std::uint16_t>& props = work.props;
            sky.assign(cells, 0);
            block.assign(cells, 0);
            props.assign(cells, 0);

            const auto index_of = [&](int x, int y, int z) -> std::size_t {
                return static_cast<std::size_t>((y - bottom_band + 1) * kPlane +
                    (z + kPad) * kWidth + (x + kPad));
            };

            constexpr std::uint16_t kSolid = static_cast<std::uint16_t>(1 | (15 << 4));
            constexpr std::uint16_t kOpenSky = static_cast<std::uint16_t>(1);

            // The border is solid and never changes, so the flood fill can step from any
            // band cell to its six neighbours without a bounds check.
            std::fill(props.begin(), props.begin() + kPlane, kSolid);
            std::fill(props.end() - kPlane, props.end(), kSolid);
            for (int py = 1; py + 1 < band_rows + 2; ++py) {
                std::uint16_t* plane = props.data() + static_cast<std::size_t>(py) * kPlane;
                std::fill(plane, plane + kWidth, kSolid);
                std::fill(plane + kPlane - kWidth, plane + kPlane, kSolid);
                for (int pz = 1; pz + 1 < kWidth; ++pz) {
                    plane[pz * kWidth] = kSolid;
                    plane[pz * kWidth + kWidth - 1] = kSolid;
                }
            }

            // The same handful of block states covers almost every cell of a chunk, and a
            // rules lookup is a map probe; this memo turns the flood fill's lookups into an
            // array index. The buffers stay in the scratch and only the filled marks reset.
            PropMemo& memo = work.memo;
            const std::size_t memo_slots = light_cache_config().property_memo_slots;
            if (memo.states.size() != memo_slots) {
                memo.states.assign(memo_slots, 0);
                memo.packed.assign(memo_slots, 0);
                memo.filled.assign(memo_slots, 0);
            }
            else {
                std::fill(memo.filled.begin(), memo.filled.end(), 0);
            }

            const auto pack = [&](std::int32_t state) -> std::uint16_t {
                std::uint32_t mixed = static_cast<std::uint32_t>(state) * 0x9E3779B1u;
                mixed ^= mixed >> 16;
                const std::size_t slot = static_cast<std::size_t>(mixed) &
                    (memo.filled.size() - 1);
                if (memo.filled[slot] && memo.states[slot] == state) {
                    return memo.packed[slot];
                }
                const LightBlock info = rules.of(state);
                const auto packed = static_cast<std::uint16_t>(1 | (info.opacity << 4) |
                    (info.emission << 8));
                memo.filled[slot] = true;
                memo.states[slot] = state;
                memo.packed[slot] = packed;
                return packed;
            };

            const auto props_at = [&](int x, int y, int z) -> std::uint16_t {
                std::uint16_t& slot = props[index_of(x, y, z)];
                if (slot != 0) {
                    return slot;
                }

                const std::int32_t state = (x >= 0 && x < 16 && z >= 0 && z < 16)
                    ? state_in_chunk(chunk, x, y, z)
                    : sample(chunk.x * 16 + x, y, chunk.z * 16 + z);
                slot = pack(state);
                return slot;
            };

            const auto opacity_of = [](std::uint16_t packed) {
                return static_cast<int>((packed >> 4) & 0x0F);
            };
            const auto emission_of = [](std::uint16_t packed) {
                return static_cast<int>((packed >> 8) & 0x0F);
            };
            // How much a level drops when it enters a cell, which is the game's getOpacity:
            // at least one, so even air costs a level once the light leaves its column. The
            // sun does not decay on the way down because whole columns are full daylight, not
            // because air is free.
            const auto cost = [&](std::uint16_t packed) {
                return std::max(1, opacity_of(packed));
            };

            // A float fill visits every cell it lights once, so the queue is read forward and
            // never popped: a deque frees a block of cells on every pop_front, which costs
            // more than the lighting work the cells stand for. A cell is one padded index,
            // so the six neighbours are fixed offsets.
            std::vector<int>& queue = work.queue;
            queue.clear();
            std::size_t queue_head = 0;

            const auto coords_of = [&](int cell, int& x, int& y, int& z) {
                const int py = cell / kPlane;
                const int rest = cell - py * kPlane;
                const int pz = rest / kWidth;
                const int px = rest - pz * kWidth;
                x = px - kPad;
                y = bottom_band + py - 1;
                z = pz - kPad;
            };

            const auto props_cell = [&](int cell) -> std::uint16_t {
                if (props[cell] != 0) {
                    return props[cell];
                }
                int x = 0;
                int y = 0;
                int z = 0;
                coords_of(cell, x, y, z);
                const std::int32_t state = (x >= 0 && x < 16 && z >= 0 && z < 16)
                    ? state_in_chunk(chunk, x, y, z)
                    : sample(chunk.x * 16 + x, y, chunk.z * 16 + z);
                const auto packed = pack(state);
                props[static_cast<std::size_t>(cell)] = packed;
                return packed;
            };

            const auto spread = [&](std::vector<std::uint8_t>& levels) {
                static constexpr int step[6] = { 1, -1, kWidth, -kWidth, kPlane, -kPlane };

                while (queue_head < queue.size()) {
                    const int cell = queue[queue_head++];
                    const int level = levels[static_cast<std::size_t>(cell)];
                    if (level <= 1) {
                        continue;
                    }

                    for (int i = 0; i < 6; ++i) {
                        const int next_cell = cell + step[i];
                        const int next = level - cost(props_cell(next_cell));
                        if (next <= 0) {
                            continue;
                        }
                        const auto target = static_cast<std::size_t>(next_cell);
                        if (levels[target] >= next) {
                            continue;
                        }
                        levels[target] = static_cast<std::uint8_t>(next);
                        queue.push_back(next_cell);
                    }
                }

                // The next pass fills its own queue: the sky pass and the block light pass
                // each drain one.
                queue.clear();
                queue_head = 0;
            };

            // Sunlight: every cell of a column at or above its source is full daylight. The
            // cells that have a shorter neighbour are the only ones that can light anything
            // else, so only they enter the queue. A chunk without emitters also knows the
            // cost of every cell above its ground here, so the flood never asks a sampler
            // about open air.
            for (int z = -kRadius; z < 16 + kRadius; ++z) {
                for (int x = -kRadius; x < 16 + kRadius; ++x) {
                    const int first_sky = source_at(x, z);
                    if (first_sky > top_band) {
                        continue;
                    }
                    // The halo edge has no neighbour of its own; the border column stands
                    // in for it, exactly like the game repeats the edge of its data.
                    const auto neighbour_at = [&](int nx, int nz) {
                        return source_at(std::clamp(nx, -kRadius, 16 + kRadius - 1),
                            std::clamp(nz, -kRadius, 16 + kRadius - 1));
                    };
                    const int neighbour = std::max(
                        std::max(neighbour_at(x - 1, z), neighbour_at(x + 1, z)),
                        std::max(neighbour_at(x, z - 1), neighbour_at(x, z + 1)));

                    for (int y = top_band; y >= std::max(first_sky, bottom_band); --y) {
                        const auto index = index_of(x, y, z);
                        sky[index] = kMaxLevel;
                        if (!sources || above_sky_is_open) {
                            props[index] = kOpenSky;
                        }
                        if (y == first_sky || y < neighbour) {
                            queue.push_back(static_cast<int>(index));
                        }
                    }
                }
            }
            spread(sky);

            // Block light: every emitter starts at its own level, then floods outwards.
            if (sources) {
                for (int y = bottom_band; y <= top_band; ++y) {
                    for (int z = -kRadius; z < 16 + kRadius; ++z) {
                        if (!halo_seeds && (z < 0 || z >= 16)) {
                            continue;
                        }
                        for (int x = -kRadius; x < 16 + kRadius; ++x) {
                            if (!halo_seeds && (x < 0 || x >= 16)) {
                                continue;
                            }
                            const int emission = emission_of(props_at(x, y, z));
                            if (emission == 0) {
                                continue;
                            }
                            const auto index = index_of(x, y, z);
                            if (block[index] >= emission) {
                                continue;
                            }
                            block[index] = static_cast<std::uint8_t>(emission);
                            queue.push_back(static_cast<int>(index));
                        }
                    }
                }
                spread(block);
            }

            write_light(chunk, sky, block, bottom_band, top_band, sources);
        }

    private:
        // The buffers of one compute, kept per thread. A column of the overworld asks for
        // three megabytes of them - two level arrays and the packed properties of every cell
        // of the band - and a fresh allocation pays for the pages it touches on the way, so a
        // worker that lights chunk after chunk would fault them in again and again.
        struct Scratch {
            std::vector<int> source;
            std::vector<std::uint8_t> sky;
            std::vector<std::uint8_t> block;
            std::vector<std::uint16_t> props;
            std::vector<int> queue;
            PropMemo memo;
        };

        static Scratch& scratch() {
            static thread_local Scratch buffers;
            return buffers;
        }

        // A chunk's palette names every block state it holds, so which sections can light
        // anything is a handful of palette reads instead of a walk over its 98k blocks. The
        // span of the sections that hold one is written back, because the places a source
        // can reach are the only ones the block light pass has to visit.
        static bool emitter_span(const Chunk& chunk, const LightRules& rules, int& low,
            int& high) {
            bool found = false;
            low = chunk.min_y + chunk.section_count * 16;
            high = chunk.min_y - 1;
            for (std::size_t index = 0; index < chunk.sections.size(); ++index) {
                const ChunkSection& section = chunk.sections[index];
                // A section written with direct states does not name what it holds, so it
                // counts as a source section and the cells around it stay in the band.
                bool emitter = section.block_palette.empty() && !section.block_states.empty();
                for (const std::int32_t state : section.block_palette) {
                    if (emitter || rules.of(state).emission > 0) {
                        emitter = true;
                        break;
                    }
                }
                if (!emitter) {
                    continue;
                }
                found = true;
                const int base_y = chunk.min_y + static_cast<int>(index) * 16;
                low = std::min(low, base_y);
                high = std::max(high, base_y + 15);
            }
            return found;
        }

        static std::int32_t state_in_section(const ChunkSection& section, int index) {
            if (section.block_bits == 0) {
                return section.block_palette.empty() ? 0 : section.block_palette[0];
            }
            if (index < 0 || index >= static_cast<int>(section.block_states.size())) {
                return 0;
            }
            if (section.block_bits >= 9) {
                return section.block_states[static_cast<std::size_t>(index)];
            }
            const auto palette_index = section.block_states[static_cast<std::size_t>(index)];
            if (palette_index < 0 ||
                palette_index >= static_cast<std::int32_t>(section.block_palette.size())) {
                return 0;
            }
            return section.block_palette[static_cast<std::size_t>(palette_index)];
        }

        static std::int32_t state_in_chunk(const Chunk& chunk, int x, int y, int z) {
            const int local_y = y - chunk.min_y;
            if (local_y < 0 || x < 0 || x > 15 || z < 0 || z > 15) {
                return 0;
            }
            const auto section = static_cast<std::size_t>(local_y / 16);
            if (section >= chunk.sections.size()) {
                return 0;
            }
            return state_in_section(chunk.sections[section], ((local_y % 16) * 16 + z) * 16 + x);
        }

        // Packs the chunk into the section arrays the packet carries: one nibble array per
        // section that has light, the empty mask for the rest. Everything above the band is
        // open sky, everything below it is dark.
        static void write_light(Chunk& chunk, const std::vector<std::uint8_t>& sky,
            const std::vector<std::uint8_t>& block, int bottom_band, int top_band,
            bool has_block_light) {
            chunk.light = LightData{};
            const std::size_t mask_words =
                1 + (static_cast<std::size_t>(chunk.section_count) + 1) / 64;
            chunk.light.sky_y_mask.assign(mask_words, 0);
            chunk.light.block_y_mask.assign(mask_words, 0);
            chunk.light.empty_sky_y_mask.assign(mask_words, 0);
            chunk.light.empty_block_y_mask.assign(mask_words, 0);
            chunk.light.sky_updates.reserve(static_cast<std::size_t>(chunk.section_count));
            if (has_block_light) {
                chunk.light.block_updates.reserve(static_cast<std::size_t>(chunk.section_count));
            }

            const auto set_bit = [](std::vector<std::int64_t>& mask, int bit) {
                mask[static_cast<std::size_t>(bit / 64)] |= (1LL << (bit % 64));
            };
            const auto row_of = [&](const std::vector<std::uint8_t>& levels, int world_y,
                int z) {
                return levels.data() +
                    static_cast<std::size_t>((world_y - bottom_band + 1) * kPlane +
                        (z + kPad) * kWidth + kPad);
            };
            const auto row_has_light = [](const std::uint8_t* row) {
                std::uint64_t packed = 0;
                std::memcpy(&packed, row, 8);
                return packed != 0;
            };

            for (int sy = 0; sy < chunk.section_count; ++sy) {
                const int base_y = chunk.min_y + sy * 16;

                if (base_y > top_band) {
                    // Everything above the band is open sky.
                    chunk.light.sky_updates.emplace_back(2048, static_cast<std::uint8_t>(0xFF));
                    set_bit(chunk.light.sky_y_mask, sy + 1);
                    set_bit(chunk.light.empty_block_y_mask, sy + 1);
                    continue;
                }
                if (base_y + 15 < bottom_band) {
                    // Everything below the band is dark.
                    set_bit(chunk.light.empty_sky_y_mask, sy + 1);
                    set_bit(chunk.light.empty_block_y_mask, sy + 1);
                    continue;
                }

                // Both layers share one walk over the rows of the section.
                chunk.light.sky_updates.emplace_back(2048, static_cast<std::uint8_t>(0));
                auto& sky_array = chunk.light.sky_updates.back();
                bool sky_any = false;
                std::vector<std::uint8_t>* block_array = nullptr;
                bool block_any = false;
                if (has_block_light) {
                    chunk.light.block_updates.emplace_back(2048, static_cast<std::uint8_t>(0));
                    block_array = &chunk.light.block_updates.back();
                }
                for (int y = 0; y < 16; ++y) {
                    const int world_y = base_y + y;
                    for (int z = 0; z < 16; ++z) {
                        const std::size_t row_index = static_cast<std::size_t>(y * 16 + z) * 8;
                        auto* sky_row = sky_array.data() + row_index;
                        if (world_y > top_band) {
                            std::fill_n(sky_row, 8, static_cast<std::uint8_t>(0xFF));
                            sky_any = true;
                            continue;
                        }
                        if (world_y < bottom_band) {
                            continue;
                        }
                        simd::pack_nibbles(row_of(sky, world_y, z), 16, sky_row);
                        if (row_has_light(sky_row)) {
                            sky_any = true;
                        }
                        if (block_array != nullptr) {
                            auto* block_row = block_array->data() + row_index;
                            simd::pack_nibbles(row_of(block, world_y, z), 16, block_row);
                            if (row_has_light(block_row)) {
                                block_any = true;
                            }
                        }
                    }
                }

                // Bit i of the masks addresses section i-1: bit 0 is the section below the
                // world, which is what the client expects.
                if (sky_any) {
                    set_bit(chunk.light.sky_y_mask, sy + 1);
                }
                else {
                    chunk.light.sky_updates.pop_back();
                    set_bit(chunk.light.empty_sky_y_mask, sy + 1);
                }
                if (!has_block_light) {
                    set_bit(chunk.light.empty_block_y_mask, sy + 1);
                }
                else if (block_any) {
                    set_bit(chunk.light.block_y_mask, sy + 1);
                }
                else {
                    chunk.light.block_updates.pop_back();
                    set_bit(chunk.light.empty_block_y_mask, sy + 1);
                }
            }
        }
    };

} // namespace terila::world
