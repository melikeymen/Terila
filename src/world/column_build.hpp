#pragma once

// Re-encoding an edited column means generating it, writing the edits on top, relighting it
// and encoding it. None of that depends on a player, only on the seed and the edits, so it
// can run anywhere as long as the edits travel as values: a worker may not read the overlay
// the io thread is still writing.

#include "world/block_world.hpp"
#include "world/chunk.hpp"
#include "world/dimension_kind.hpp"

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace terila::world {

    class WorldGenerator;

    // The edits the nine columns around one coordinate hold, plus the version the centre
    // column was at when they were taken. A neighbour matters because the light engine
    // samples fifteen blocks past the border.
    struct ColumnEdits {
        std::vector<std::pair<BlockPos, std::int32_t>> cells;
        std::uint64_t version = 0;

        bool empty() const noexcept { return cells.empty(); }
    };

    ColumnEdits collect_edits(const BlockWorld& overlay, std::int32_t cx, std::int32_t cz,
        DimensionKind kind);

    // Answers the neighbouring columns a relight samples. The caller decides whether a
    // cached column may be used or the generator has to run again.
    using NeighbourChunks = std::function<const Chunk&(std::int32_t, std::int32_t)>;

    void relight_column(Chunk& chunk, WorldGenerator& generator, DimensionKind kind,
        std::int32_t air_state, const BlockWorld& overlay, const NeighbourChunks& chunk_for);

    // Generates the column, puts the snapshot on top of it and relights it: the whole build,
    // with nothing of the connection involved.
    Chunk build_edited_column(DimensionKind kind, WorldGenerator& generator, std::int32_t cx,
        std::int32_t cz, const ColumnEdits& edits, std::int32_t air_state);

} // namespace terila::world
