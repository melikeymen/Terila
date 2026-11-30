#pragma once

// Where structures go. A set places at most one structure per spacing x spacing cell of
// chunks, keeps it at least `separation / 2` chunks away from the cell edge, and picks the
// chunk from the world seed and the set's salt, so the same seed always builds the same
// sites.

#include "world/terrain_noise.hpp"

#include <algorithm>
#include <cstdint>

namespace terila::world::worldgen {

    // `minecraft:random_spread` from structure_sets.json.
    struct StructureSpread {
        std::uint64_t salt = 0;
        int spacing = 34;
        int separation = 8;
    };

    struct StructureSite {
        bool valid = false;
        std::int32_t chunk_x = 0;
        std::int32_t chunk_z = 0;
    };

    // A number from the world seed and one point of the grid. A site draws with it for where
    // it sits, which height it starts at and which shape it is built of, so the same seed
    // always builds the same structure in the same place.
    inline std::uint64_t site_seed(std::uint64_t seed, std::int32_t grid_x,
        std::int32_t grid_z, std::uint64_t salt) {
        return terrain::detail::hash64(
            seed ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(grid_x)) << 32) ^
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(grid_z)) ^ salt);
    }

    // The chunk a cell of the spread grid starts its structure in.
    inline StructureSite spread_site(std::uint64_t seed, const StructureSpread& spread,
        std::int32_t grid_x, std::int32_t grid_z) {
        StructureSite site;
        if (spread.spacing <= 0) {
            return site;
        }
        const int inset = std::max(0, spread.separation) / 2;
        const int span = std::max(1, spread.spacing - std::max(0, spread.separation));
        const std::uint64_t mixed =
            site_seed(seed, grid_x, grid_z, spread.salt * 0x9E3779B97F4A7C15ull);
        site.valid = true;
        site.chunk_x = grid_x * spread.spacing + inset +
            static_cast<std::int32_t>(mixed % static_cast<std::uint64_t>(span));
        site.chunk_z = grid_z * spread.spacing + inset +
            static_cast<std::int32_t>((mixed >> 32) % static_cast<std::uint64_t>(span));
        return site;
    }

    // Which cell of the spread grid a chunk belongs to, for the caller that asks "does a
    // structure near this chunk cover it?".
    inline std::int32_t spread_cell(std::int32_t chunk, int spacing) {
        if (spacing <= 0) {
            return 0;
        }
        std::int32_t cell = chunk / spacing;
        if (chunk < 0 && chunk % spacing != 0) {
            cell -= 1;
        }
        return cell;
    }

    // A quarter turn clockwise moves a cell of a size_x by size_z template.
    inline void rotate_cell(int quarter_turns, std::int32_t size_x, std::int32_t size_z,
        std::int32_t& x, std::int32_t& z) {
        switch (quarter_turns & 3) {
            case 1: {
                const std::int32_t turned = size_z - 1 - z;
                z = x;
                x = turned;
                break;
            }
            case 2:
                x = size_x - 1 - x;
                z = size_z - 1 - z;
                break;
            case 3: {
                const std::int32_t turned = z;
                z = size_x - 1 - x;
                x = turned;
                break;
            }
            default:
                break;
        }
    }

    inline std::int32_t rotated_size_x(int quarter_turns, std::int32_t size_x,
        std::int32_t size_z) {
        return (quarter_turns & 1) != 0 ? size_z : size_x;
    }

    inline std::int32_t rotated_size_z(int quarter_turns, std::int32_t size_x,
        std::int32_t size_z) {
        return (quarter_turns & 1) != 0 ? size_x : size_z;
    }

    // How far below a structure the ground may be before the gap under it is left alone: a
    // structure on a cliff edge would otherwise stand on a column taller than a house.
    inline constexpr std::int32_t kMaxBeard = 24;

} // namespace terila::world::worldgen
