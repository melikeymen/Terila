#pragma once

// Writing a planned structure into one chunk. The ground is raised to a piece's floor where
// the terrain falls away under it, and then the piece's own cells are written. A jigsaw
// structure and a structure placed from one whole template go through the same writer, so
// the two paths cannot drift apart.

#include "world/worldgen/structures/placement.hpp"
#include "world/worldgen/structures/site.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace terila::world::worldgen {

    // How far above a sealed piece the rock is put back. It is the reach of the game's own
    // bury kernel, so a cave that breaks into an encapsulated piece is closed the same way
    // the game closes it.
    inline constexpr std::int32_t kEncapsulateReach = 6;

    // The footprint of a piece after its turn, for either kind of piece.
    template<class Piece>
    inline std::int32_t span_x(const Piece& piece) {
        const StructureTemplate& tmpl = template_of(piece);
        return rotated_size_x(piece.rotation, tmpl.size_x, tmpl.size_z);
    }

    template<class Piece>
    inline std::int32_t span_z(const Piece& piece) {
        const StructureTemplate& tmpl = template_of(piece);
        return rotated_size_z(piece.rotation, tmpl.size_x, tmpl.size_z);
    }

    // Whether any piece of a plan writes into this chunk at all. The assembly of a large
    // structure is not repeated for a chunk it does not touch.
    template<class Piece>
    inline bool plan_reaches_chunk(const std::vector<Piece>& pieces, std::int32_t chunk_x,
        std::int32_t chunk_z) {
        for (const Piece& piece : pieces) {
            if (template_of(piece).empty()) {
                continue;
            }
            const std::int32_t low_x = piece.origin_x;
            const std::int32_t high_x = piece.origin_x + span_x(piece) - 1;
            const std::int32_t low_z = piece.origin_z;
            const std::int32_t high_z = piece.origin_z + span_z(piece) - 1;
            if ((low_x >> 4) <= chunk_x && (high_x >> 4) >= chunk_x &&
                (low_z >> 4) <= chunk_z && (high_z >> 4) >= chunk_z) {
                return true;
            }
        }
        return false;
    }

    // Writes every piece of a plan that lands in this chunk and returns how many cells it
    // wrote. A terrain-matching piece drops onto the height under its own footprint; a rigid
    // one keeps the height it was planned at. `rotate` turns each state with its piece.
    template<class Piece, class Surface, class Write>
    int write_plan(const std::vector<Piece>& pieces, TerrainAdaptation adaptation,
        std::int32_t chunk_x, std::int32_t chunk_z, Surface&& surface, std::int32_t filler,
        const StateRotator& rotate, Write&& write) {
        const auto base_of = [&surface](const Piece& piece) {
            if (!piece.terrain_matching) {
                return piece.origin_y;
            }
            return surface(piece.origin_x + span_x(piece) / 2,
                piece.origin_z + span_z(piece) / 2);
        };

        // The beards first: every column a piece covers is raised to its floor, so a house
        // on a slope stands on filled ground instead of hanging over it. Filling before the
        // blocks are written keeps one piece's beard from covering another's floor.
        if (adaptation != TerrainAdaptation::None) {
            for (const Piece& piece : pieces) {
                const StructureTemplate& tmpl = template_of(piece);
                if (tmpl.empty()) {
                    continue;
                }
                const std::int32_t base_y = base_of(piece);
                const std::int32_t top_y = base_y + tmpl.size_y - 1;
                // The footprint is narrowed to this chunk first: a piece that spans a whole
                // village otherwise walks every column it owns once per chunk it reaches.
                const std::int32_t first_z = std::max<std::int32_t>(0,
                    (chunk_z << 4) - piece.origin_z);
                const std::int32_t last_z = std::min<std::int32_t>(span_z(piece) - 1,
                    (chunk_z << 4) + 15 - piece.origin_z);
                const std::int32_t first_x = std::max<std::int32_t>(0,
                    (chunk_x << 4) - piece.origin_x);
                const std::int32_t last_x = std::min<std::int32_t>(span_x(piece) - 1,
                    (chunk_x << 4) + 15 - piece.origin_x);
                for (std::int32_t dz = first_z; dz <= last_z; ++dz) {
                    const std::int32_t wz = piece.origin_z + dz;
                    for (std::int32_t dx = first_x; dx <= last_x; ++dx) {
                        const std::int32_t wx = piece.origin_x + dx;
                        const std::int32_t ground = surface(wx, wz);
                        if (adaptation == TerrainAdaptation::Encapsulate) {
                            // A sealed piece gets the rock above its own roof back, never
                            // past the terrain that already stands there.
                            const std::int32_t cap = std::min(top_y + kEncapsulateReach, ground);
                            for (std::int32_t wy = top_y + 1; wy <= cap; ++wy) {
                                write(wx, wy, wz, filler);
                            }
                            continue;
                        }
                        if (base_y - 1 > ground + kMaxBeard) {
                            continue;
                        }
                        for (std::int32_t wy = ground + 1; wy < base_y; ++wy) {
                            write(wx, wy, wz, filler);
                        }
                    }
                }
            }
        }

        int placed = 0;
        for (const Piece& piece : pieces) {
            const StructureTemplate& tmpl = template_of(piece);
            if (tmpl.empty()) {
                continue;
            }
            // A piece whose turned footprint misses this chunk writes nothing here, so its
            // cells are never rotated and tested one by one.
            const std::int32_t low_x = piece.origin_x;
            const std::int32_t high_x = piece.origin_x + span_x(piece) - 1;
            const std::int32_t low_z = piece.origin_z;
            const std::int32_t high_z = piece.origin_z + span_z(piece) - 1;
            if ((low_x >> 4) > chunk_x || (high_x >> 4) < chunk_x ||
                (low_z >> 4) > chunk_z || (high_z >> 4) < chunk_z) {
                continue;
            }
            const std::int32_t base_y = base_of(piece);
            for (const TemplateCell& cell : tmpl.cells) {
                if (cell.state == kStructureVoid) {
                    continue;
                }
                std::int32_t local_x = cell.x;
                std::int32_t local_z = cell.z;
                rotate_cell(piece.rotation, tmpl.size_x, tmpl.size_z, local_x, local_z);
                const std::int32_t wx = piece.origin_x + local_x;
                const std::int32_t wy = base_y + cell.y;
                const std::int32_t wz = piece.origin_z + local_z;
                if ((wx >> 4) != chunk_x || (wz >> 4) != chunk_z) {
                    continue;
                }
                write(wx, wy, wz, rotate ? rotate(cell.state, piece.rotation) : cell.state);
                ++placed;
            }
        }
        return placed;
    }

} // namespace terila::world::worldgen
