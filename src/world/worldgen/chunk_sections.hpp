#pragma once

// Packing a finished column into the sections the client reads: one per sixteen blocks of
// height, each carrying its own block and biome palettes. The fill stage hands over a flat
// block array, so this file only decides how to store what is already there.

#include "world/chunk.hpp"
#include "world/simd.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace terila::world::worldgen {

    // `biome_at` answers the biome id of one block position. The client stores biomes at a
    // quarter of the block resolution, so a section samples a four by four grid of them.
    template<class BiomeAt>
    void write_sections(Chunk& chunk, const std::vector<std::int32_t>& blocks, std::int32_t wx0,
        std::int32_t wz0, int min_y, int section_count, std::int32_t air, std::int32_t water,
        BiomeAt&& biome_at) {
        chunk.sections.resize(static_cast<std::size_t>(section_count));
        for (int sy = 0; sy < section_count; ++sy) {
            ChunkSection& section = chunk.sections[static_cast<std::size_t>(sy)];
            std::vector<std::int32_t> palette;
            const std::int32_t* source = blocks.data() + static_cast<std::size_t>(sy) * 4096;

            // The palette keeps the order the states first appear in, so the packed indices
            // and the client's lookup address the same list. A run of one state is skipped
            // whole, so this pass costs one comparison per run instead of one per block.
            std::int32_t last_state = -1;
            int cell = 0;
            while (cell < 4096) {
                const std::int32_t state = source[cell];
                if (state == last_state) {
                    ++cell;
                    continue;
                }
                last_state = state;
                bool known = false;
                for (std::size_t k = 0; k < palette.size(); ++k) {
                    if (palette[k] == state) {
                        known = true;
                        break;
                    }
                }
                if (!known) {
                    palette.push_back(state);
                }
                cell += simd::run_length(source + cell, 4096 - cell, state);
            }

            const int non_air = 4096 - simd::count_equal(source, 4096, air);
            const int fluids = simd::count_equal(source, 4096, water);
            // The indices are written into the section itself: a chunk that reuses its section
            // array keeps the buffer, and a section of one state needs no index array at all.
            if (palette.size() > 1) {
                section.block_states.assign(4096, 0);
                simd::map_palette(source, 4096, palette.data(),
                    static_cast<int>(palette.size()), section.block_states.data());
            }

            section.block_count = static_cast<std::uint16_t>(non_air);
            section.fluid_count = static_cast<std::uint16_t>(fluids);
            if (palette.size() == 1) {
                section.block_bits = 0;
                section.block_palette = { palette[0] };
            }
            else if (palette.size() > 256) {
                // Past 256 distinct states the client switches to the global palette: the
                // wire carries raw state ids at the registry width, so the palette is
                // dropped and every index is resolved through it once, here.
                section.block_bits = 9;
                section.block_palette.clear();
                // The index of a cell is read before its own slot is overwritten, so the
                // palette resolution can run over the array in place.
                for (int i = 0; i < 4096; ++i) {
                    section.block_states[static_cast<std::size_t>(i)] =
                        palette[static_cast<std::size_t>(
                            section.block_states[static_cast<std::size_t>(i)])];
                }
            }
            else {
                int bits = 4;
                while (bits < 8 && (1u << bits) < palette.size()) {
                    ++bits;
                }
                section.block_bits = static_cast<std::uint8_t>(bits);
                section.block_palette = std::move(palette);
            }

            // 26.4 stores biomes at full block resolution: the section container is
            // 16x16x16 like the block states, so each of the 64 climate samples on the
            // 4x4x4 grid below stands for the 4x4x4 block cells it covers.
            std::vector<std::int32_t> biome_palette;
            std::vector<std::int32_t> biome_sample_index(64, 0);
            for (int cy = 0; cy < 4; ++cy) {
                for (int cz = 0; cz < 4; ++cz) {
                    for (int cxx = 0; cxx < 4; ++cxx) {
                        const std::int32_t biome_id = biome_at(wx0 + cxx * 4 + 2,
                            min_y + sy * 16 + cy * 4 + 2, wz0 + cz * 4 + 2);
                        std::int32_t index = -1;
                        for (std::size_t k = 0; k < biome_palette.size(); ++k) {
                            if (biome_palette[k] == biome_id) {
                                index = static_cast<std::int32_t>(k);
                                break;
                            }
                        }
                        if (index < 0) {
                            index = static_cast<std::int32_t>(biome_palette.size());
                            biome_palette.push_back(biome_id);
                        }
                        biome_sample_index[static_cast<std::size_t>((cy * 4 + cz) * 4 + cxx)] = index;
                    }
                }
            }
            if (biome_palette.size() == 1) {
                section.biome_bits = 0;
                section.biome_palette = { biome_palette[0] };
            }
            else {
                // One biome fills the whole section, so the four thousand index cells are only
                // written when the section really carries more than one of them.
                section.biome_states.assign(4096, 0);
                for (int by = 0; by < 16; ++by) {
                    for (int bz = 0; bz < 16; ++bz) {
                        for (int bx = 0; bx < 16; ++bx) {
                            section.biome_states[static_cast<std::size_t>((by * 16 + bz) * 16 + bx)] =
                                biome_sample_index[static_cast<std::size_t>(
                                    (((by >> 2) * 4 + (bz >> 2)) * 4) + (bx >> 2))];
                        }
                    }
                }
                int bits = 1;
                while (bits < 8 && (1u << bits) < biome_palette.size()) {
                    ++bits;
                }
                section.biome_bits = static_cast<std::uint8_t>(bits);
                section.biome_palette = std::move(biome_palette);
            }
        }
    }

} // namespace terila::world::worldgen
