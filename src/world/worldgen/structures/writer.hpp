#pragma once

// Writing a planned structure into one chunk. The ground is raised to a piece's floor where
// the terrain falls away under it, and then the piece's own cells are written. A jigsaw
// structure and a structure placed from one whole template go through the same writer, so
// the two paths cannot drift apart.

#include "world/worldgen/structures/jigsaw.hpp"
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

    // Whether any piece of a plan writes into this chunk at all. The assembly of a large
    // structure is not repeated for a chunk it does not touch.
    inline bool plan_reaches_chunk(const std::vector<PieceView>& pieces, std::int32_t chunk_x,
        std::int32_t chunk_z) {
        for (const PieceView& piece : pieces) {
            if (piece.empty()) {
                continue;
            }
            const std::int32_t low_x = piece.origin_x;
            const std::int32_t high_x = piece.origin_x + view_size_x(piece) - 1;
            const std::int32_t low_z = piece.origin_z;
            const std::int32_t high_z = piece.origin_z + view_size_z(piece) - 1;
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
    template<class Surface, class Write>
    int write_plan(const std::vector<PieceView>& pieces, TerrainAdaptation adaptation,
        std::int32_t chunk_x, std::int32_t chunk_z, Surface&& surface, std::int32_t filler,
        const StateRotator& rotate, Write&& write) {
        const auto base_of = [&surface](const PieceView& piece) {
            if (!piece.terrain_matching) {
                return piece.origin_y;
            }
            return surface(piece.origin_x + view_size_x(piece) / 2,
                piece.origin_z + view_size_z(piece) / 2);
        };

        // The beards first: every column a piece covers is raised to its floor, so a house
        // on a slope stands on filled ground instead of hanging over it. Filling before the
        // blocks are written keeps one piece's beard from covering another's floor.
        if (adaptation != TerrainAdaptation::None) {
            for (const PieceView& piece : pieces) {
                if (piece.empty()) {
                    continue;
                }
                const std::int32_t base_y = base_of(piece);
                const std::int32_t top_y = base_y + piece.tmpl->size_y - 1;
                for (std::int32_t dz = 0; dz < view_size_z(piece); ++dz) {
                    const std::int32_t wz = piece.origin_z + dz;
                    if ((wz >> 4) != chunk_z) {
                        continue;
                    }
                    for (std::int32_t dx = 0; dx < view_size_x(piece); ++dx) {
                        const std::int32_t wx = piece.origin_x + dx;
                        if ((wx >> 4) != chunk_x) {
                            continue;
                        }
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
        for (const PieceView& piece : pieces) {
            if (piece.empty()) {
                continue;
            }
            const std::int32_t base_y = base_of(piece);
            for (const TemplateCell& cell : piece.tmpl->cells) {
                if (cell.state == kStructureVoid) {
                    continue;
                }
                std::int32_t local_x = cell.x;
                std::int32_t local_z = cell.z;
                rotate_cell(piece.rotation, piece.tmpl->size_x, piece.tmpl->size_z, local_x,
                    local_z);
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

    // The jigsaw entry point: a beard that meets the ground, which is what every assembled
    // structure wrote before the terrain adaptation was read from the data.
    template<class Surface, class Write>
    int write_jigsaw_pieces(const std::vector<PlacedPiece>& pieces, std::int32_t chunk_x,
        std::int32_t chunk_z, Surface&& surface, std::int32_t filler,
        const StateRotator& rotate, Write&& write) {
        return write_plan(piece_views_of(pieces), TerrainAdaptation::BeardThin, chunk_x,
            chunk_z, surface, filler, rotate, write);
    }

} // namespace terila::world::worldgen
