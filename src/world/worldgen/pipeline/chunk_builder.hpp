#pragma once

// The write surface of one chunk while it is being built: the flat block array and the
// bounds each writer checks against. The storage is kept on the worker thread between
// chunks, so a chunk pays no allocation; the fill stage writes every cell of the array
// before any later stage touches it, so there is no clearing pass either.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace terila::world::worldgen {

    class ChunkBuilder {
    public:
        // Prepares the builder for a chunk. The array is resized but not filled: the fill
        // stage owns every cell of it.
        void begin(std::int32_t wx0, std::int32_t wz0, int min_y, int section_count) {
            wx0_ = wx0;
            wz0_ = wz0;
            min_y_ = min_y;
            world_top_ = min_y + section_count * 16;
            blocks_.resize(static_cast<std::size_t>(section_count) * 4096);
        }

        std::int32_t min_y() const noexcept { return min_y_; }
        std::int32_t world_top() const noexcept { return world_top_; }

        // Writes a block in world coordinates; a position outside the chunk is dropped.
        void set(std::int32_t wx, std::int32_t y, std::int32_t wz, std::int32_t state) {
            if (y < min_y_ || y >= world_top_) {
                return;
            }
            const std::int32_t lx = wx - wx0_;
            const std::int32_t lz = wz - wz0_;
            if (lx < 0 || lx > 15 || lz < 0 || lz > 15) {
                return;
            }
            blocks_[static_cast<std::size_t>(y - min_y_) * 256 +
                static_cast<std::size_t>(lz) * 16 + static_cast<std::size_t>(lx)] = state;
        }

        // Writes a block only where the chunk still holds air.
        void set_if_air(std::int32_t wx, std::int32_t y, std::int32_t wz,
            std::int32_t state, std::int32_t air) {
            if (y < min_y_ || y >= world_top_) {
                return;
            }
            const std::int32_t lx = wx - wx0_;
            const std::int32_t lz = wz - wz0_;
            if (lx < 0 || lx > 15 || lz < 0 || lz > 15) {
                return;
            }
            std::int32_t& target = blocks_[static_cast<std::size_t>(y - min_y_) * 256 +
                static_cast<std::size_t>(lz) * 16 + static_cast<std::size_t>(lx)];
            if (target == air) {
                target = state;
            }
        }

        // Writes one cell by local coordinates, used by the column fill which already walks
        // the chunk's own column.
        void set_local(int lx, int ly, int lz, std::int32_t state) {
            blocks_[static_cast<std::size_t>(ly) * 256 +
                static_cast<std::size_t>(lz) * 16 + static_cast<std::size_t>(lx)] = state;
        }

        std::int32_t* data() noexcept { return blocks_.data(); }
        const std::int32_t* data() const noexcept { return blocks_.data(); }
        std::vector<std::int32_t>& blocks() noexcept { return blocks_; }
        const std::vector<std::int32_t>& blocks() const noexcept { return blocks_; }

    private:
        std::int32_t wx0_ = 0;
        std::int32_t wz0_ = 0;
        std::int32_t min_y_ = 0;
        std::int32_t world_top_ = 0;
        std::vector<std::int32_t> blocks_;
    };

} // namespace terila::world::worldgen
