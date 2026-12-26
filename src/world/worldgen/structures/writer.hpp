#pragma once

// Writing a planned structure into one chunk. The terrain that meets the structure is
// shaped before the chunk is filled, through the beardifier in the density field, so this
// writer only places the blocks of the pieces. A terrain-matching piece drops column by
// column onto the world surface the way the game's gravity processor lays it down; a rigid
// piece keeps the height its connection gave it.

#include "world/worldgen/structures/placement.hpp"
#include "world/worldgen/structures/site.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace terila::world::worldgen {

    inline bool piece_touches_chunk(const PieceView& piece, std::int32_t chunk_x,
        std::int32_t chunk_z) {
        if (piece.tmpl == nullptr || template_of(piece).empty()) {
            return false;
        }
        const BeardBox box = piece_box(piece);
        return (box.min_x >> 4) <= chunk_x && (box.max_x >> 4) >= chunk_x &&
            (box.min_z >> 4) <= chunk_z && (box.max_z >> 4) >= chunk_z;
    }

    inline bool plan_reaches_chunk(const std::vector<PieceView>& pieces,
        std::int32_t chunk_x, std::int32_t chunk_z) {
        for (const PieceView& piece : pieces) {
            if (piece_touches_chunk(piece, chunk_x, chunk_z)) {
                return true;
            }
        }
        return false;
    }

    template<class Piece, class Surface, class Write>
    int write_plan(const std::vector<Piece>& pieces, TerrainAdaptation /*adaptation*/,
        std::int32_t chunk_x, std::int32_t chunk_z, Surface&& surface, std::int32_t /*filler*/,
        const StateRotator& rotate, Write&& write) {
        int placed = 0;
        for (const Piece& piece : pieces) {
            const StructureTemplate& tmpl = template_of(piece);
            if (tmpl.empty()) {
                continue;
            }
            const BeardBox box = piece_box(piece);
            if ((box.min_x >> 4) > chunk_x || (box.max_x >> 4) < chunk_x ||
                (box.min_z >> 4) > chunk_z || (box.max_z >> 4) < chunk_z) {
                continue;
            }
            for (const TemplateCell& cell : tmpl.cells) {
                if (cell.state == kStructureVoid) {
                    continue;
                }
                if (cell.state == 0 && piece.ignore_air) {
                    continue;
                }
                int local_x = 0, local_y = 0, local_z = 0;
                transform_position(piece.mirror, piece.rotation, piece.pivot_x, piece.pivot_z,
                    cell.x, cell.y, cell.z, local_x, local_y, local_z);
                const std::int32_t wx = piece.origin_x + local_x;
                const std::int32_t wz = piece.origin_z + local_z;
                if ((wx >> 4) != chunk_x || (wz >> 4) != chunk_z) {
                    continue;
                }
                const std::int32_t wy = piece.terrain_matching
                    ? surface(wx, wz) + cell.y
                    : piece.origin_y + local_y;
                write(wx, wy, wz,
                    rotate ? rotate(cell.state, piece.mirror, piece.rotation) : cell.state);
                ++placed;
            }
        }
        return placed;
    }

} // namespace terila::world::worldgen
