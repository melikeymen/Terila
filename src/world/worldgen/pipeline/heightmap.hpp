#pragma once

#include "world/chunk.hpp"
#include "world/simd.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace terila::world::worldgen::pipeline {

    // The heightmaps the client keeps, packed from one scan of the chunk's block array: nine
    // bits per column, the first y above the surface, counted from the world floor. The rows
    // are walked top down and a column leaves the scan once it has its first block, so the
    // open sky above the terrain costs one vector step per row.
    inline std::vector<Heightmap> pack_heightmaps(const std::int32_t* blocks, int min_y,
        int world_height, std::int32_t air) {
        const int world_top = min_y + world_height;

        std::array<int, 256> top_blocks{};
        top_blocks.fill(min_y);
        for (int lz = 0; lz < 16; ++lz) {
            std::uint32_t settled = 0;
            for (int y = world_top - 1; y >= min_y && settled != 0xFFFFu; --y) {
                const std::int32_t* row = blocks +
                    static_cast<std::size_t>(y - min_y) * 256 +
                    static_cast<std::size_t>(lz) * 16;
                const std::uint32_t fresh = simd::non_equal_mask(row, 16, air) & ~settled;
                if (fresh == 0) {
                    continue;
                }
                settled |= fresh;
                for (int lx = 0; lx < 16; ++lx) {
                    if ((fresh & (1u << lx)) != 0) {
                        top_blocks[static_cast<std::size_t>(lz * 16 + lx)] = y + 1;
                    }
                }
            }
        }

        std::vector<std::int64_t> height_longs(36, 0);
        for (int column_index = 0; column_index < 256; ++column_index) {
            const std::uint64_t value = static_cast<std::uint64_t>(
                top_blocks[static_cast<std::size_t>(column_index)] - min_y) & 0x1FF;
            const int bit = column_index * 9;
            const int long_index = bit / 64;
            const int offset = bit % 64;
            height_longs[static_cast<std::size_t>(long_index)] |=
                static_cast<std::int64_t>(value << offset);
            if (offset > 55) {
                height_longs[static_cast<std::size_t>(long_index) + 1] |=
                    static_cast<std::int64_t>(value >> (64 - offset));
            }
        }

        // The client keeps five heightmap types and the chunk carries the three the packed
        // column answers for: the world surface, the motion blocking map and the same map
        // without leaves.
        std::vector<Heightmap> heightmaps;
        heightmaps.reserve(3);
        for (const int type : { 1, 4, 5 }) {
            Heightmap heightmap;
            heightmap.type_id = type;
            heightmap.longs = height_longs;
            heightmaps.push_back(std::move(heightmap));
        }
        return heightmaps;
    }

} // namespace terila::world::worldgen::pipeline
