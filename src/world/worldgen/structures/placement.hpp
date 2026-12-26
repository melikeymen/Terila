#pragma once

// Where structures go. A set places at most one structure per spacing x spacing cell of
// chunks, keeps it at least `separation` chunks inside the cell edge, and picks the chunk
// from the world seed and the set's salt through Java's legacy random, so the same seed
// always builds the same sites and the sites agree with the game.

#include "world/worldgen/java_random.hpp"
#include "world/terrain_noise.hpp"

#include <algorithm>
#include <cstdint>
#include <string>

namespace terila::world::worldgen {

    enum class SpreadType { Linear, Triangular };

    enum class FrequencyMethod { Default, LegacyType1, LegacyType2, LegacyType3 };

    // `minecraft:random_spread` from structure_sets.json.
    struct StructureSpread {
        std::uint64_t salt = 0;
        int spacing = 34;
        int separation = 8;
        SpreadType spread_type = SpreadType::Linear;
        float frequency = 1.0f;
        FrequencyMethod frequency_method = FrequencyMethod::Default;
        std::int32_t locate_x = 0;
        std::int32_t locate_z = 0;
        // The set this placement belongs to, so an exclusion zone can ask it.
        std::string set_id;
        bool has_exclusion = false;
        std::string exclusion_set;
        int exclusion_range = 0;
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

    inline int floor_div(int value, int divisor) {
        int quotient = value / divisor;
        if ((value % divisor != 0) && ((value < 0) != (divisor < 0))) {
            --quotient;
        }
        return quotient;
    }

    // The chunk a cell of the spread grid starts its structure in.
    inline StructureSite spread_site(std::uint64_t seed, const StructureSpread& spread,
        std::int32_t grid_x, std::int32_t grid_z) {
        StructureSite site;
        if (spread.spacing <= 0) {
            return site;
        }
        const int limit = spread.spacing - spread.separation;
        if (limit <= 0) {
            return site;
        }
        LegacyRandom random;
        random.set_large_feature_with_salt(static_cast<std::int64_t>(seed), grid_x, grid_z,
            static_cast<int>(spread.salt));
        int spread_x = 0;
        int spread_z = 0;
        if (spread.spread_type == SpreadType::Triangular) {
            spread_x = (random.next_int(limit) + random.next_int(limit)) / 2;
            spread_z = (random.next_int(limit) + random.next_int(limit)) / 2;
        }
        else {
            spread_x = random.next_int(limit);
            spread_z = random.next_int(limit);
        }
        site.valid = true;
        site.chunk_x = grid_x * spread.spacing + spread_x;
        site.chunk_z = grid_z * spread.spacing + spread_z;
        return site;
    }

    // The per-chunk frequency roll of a placement. A set with frequency one always places;
    // the legacy methods keep the old reducers so old seeds keep their sites.
    inline bool spread_frequency_allows(const StructureSpread& spread, std::uint64_t seed,
        std::int32_t chunk_x, std::int32_t chunk_z) {
        if (spread.frequency >= 1.0f) {
            return true;
        }
        LegacyRandom random;
        switch (spread.frequency_method) {
            case FrequencyMethod::LegacyType1: {
                const int cx = chunk_x >> 4;
                const int cz = chunk_z >> 4;
                random.set_seed(static_cast<std::uint64_t>(
                    static_cast<std::int64_t>(cx ^ (cz << 4)) ^
                    static_cast<std::int64_t>(seed)));
                random.next_int();
                const int bound = static_cast<int>(1.0f / spread.frequency);
                return bound > 0 && random.next_int(bound) == 0;
            }
            case FrequencyMethod::LegacyType2: {
                random.set_large_feature_with_salt(static_cast<std::int64_t>(seed), chunk_x,
                    chunk_z, 10387320);
                return random.next_float() < spread.frequency;
            }
            case FrequencyMethod::LegacyType3: {
                random.set_large_feature_seed(seed, chunk_x, chunk_z);
                return random.next_double() < static_cast<double>(spread.frequency);
            }
            default:
                random.set_large_feature_with_salt(static_cast<std::int64_t>(seed),
                    static_cast<int>(spread.salt), chunk_x, chunk_z);
                return random.next_float() < spread.frequency;
        }
    }

    // Which cell of the spread grid a chunk belongs to, for the caller that asks "does a
    // structure near this chunk cover it?".
    inline std::int32_t spread_cell(std::int32_t chunk, int spacing) {
        if (spacing <= 0) {
            return 0;
        }
        return floor_div(chunk, spacing);
    }

    // Directions as the game orders them: down, up, north, south, west, east.
    inline constexpr int kDirDown = 0;
    inline constexpr int kDirUp = 1;
    inline constexpr int kDirNorth = 2;
    inline constexpr int kDirSouth = 3;
    inline constexpr int kDirWest = 4;
    inline constexpr int kDirEast = 5;

    inline int direction_opposite(int direction) {
        switch (direction) {
            case kDirDown: return kDirUp;
            case kDirUp: return kDirDown;
            case kDirNorth: return kDirSouth;
            case kDirSouth: return kDirNorth;
            case kDirWest: return kDirEast;
            case kDirEast: return kDirWest;
            default: return direction;
        }
    }

    inline void direction_step(int direction, int& dx, int& dy, int& dz) {
        dx = direction == kDirEast ? 1 : (direction == kDirWest ? -1 : 0);
        dy = direction == kDirUp ? 1 : (direction == kDirDown ? -1 : 0);
        dz = direction == kDirSouth ? 1 : (direction == kDirNorth ? -1 : 0);
    }

    inline int direction_rotate_cw(int direction) {
        switch (direction) {
            case kDirNorth: return kDirEast;
            case kDirEast: return kDirSouth;
            case kDirSouth: return kDirWest;
            case kDirWest: return kDirNorth;
            default: return direction;
        }
    }

    inline int rotate_direction(int direction, int quarter_turns) {
        int turned = direction;
        for (int index = 0; index < (quarter_turns & 3); ++index) {
            turned = direction_rotate_cw(turned);
        }
        return turned;
    }

    // The game turns a template around its rotation pivot with mirroring applied first.
    // Rotation one is a clockwise quarter turn.
    inline void transform_position(int mirror, int rotation, int pivot_x, int pivot_z,
        int x, int y, int z, int& out_x, int& out_y, int& out_z) {
        if (mirror == 1) {
            z = -z;
        }
        else if (mirror == 2) {
            x = -x;
        }
        out_y = y;
        switch (rotation & 3) {
            case 1:
                out_x = pivot_x + pivot_z - z;
                out_z = pivot_z - pivot_x + x;
                break;
            case 2:
                out_x = pivot_x + pivot_x - x;
                out_z = pivot_z + pivot_z - z;
                break;
            case 3:
                out_x = pivot_x - pivot_z + z;
                out_z = pivot_x + pivot_z - x;
                break;
            default:
                out_x = x;
                out_z = z;
                break;
        }
    }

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
