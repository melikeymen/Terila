#pragma once

// Piston move resolution: collects the run of blocks in front of a piston, follows the
// slime and honey attachments on its sides, and checks that the whole group fits.

#include "world/block_world.hpp"
#include "world/redstone/state_index.hpp"
#include "world/redstone/types.hpp"

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace terila::world {

    inline constexpr int kPistonMoveLimit = 12;

    // The cells that leave as one piece, and the block each of them carries.
    struct PistonMove {
        std::vector<BlockPos> cells;
        std::vector<std::int32_t> blocks;

        bool holds(const BlockPos& pos) const {
            for (const auto& cell : cells) {
                if (cell.x == pos.x && cell.y == pos.y && cell.z == pos.z) {
                    return true;
                }
            }
            return false;
        }
    };

    class PistonResolver {
    public:
        using StateAt = std::function<std::int32_t(const BlockPos&)>;

        PistonResolver(const StateIndex& index, std::int32_t air_state, std::int32_t min_y,
            std::int32_t max_y, StateAt state_at)
            : index_(index), air_state_(air_state), min_y_(min_y), max_y_(max_y),
              state_at_(std::move(state_at)) {}

        // A push collects the run in front of the body and leaves it in `move`.
        bool resolve_push(const BlockPos& body, int dir, PistonMove& move) const {
            move.cells.clear();
            move.blocks.clear();
            if (!collect_run(move, neighbour(body, dir), dir, false)) {
                return false;
            }
            return group_fits(move, dir);
        }

        // A pull collects the block in front of the head and everything it drags along.
        // The caller moves the group back, away from the head.
        bool resolve_pull(const BlockPos& head_cell, int dir, PistonMove& move) const {
            move.cells.clear();
            move.blocks.clear();
            const BlockPos front = neighbour(head_cell, dir);
            if (!inside(front)) {
                return false;
            }
            if (!collect_run(move, front, dir, true)) {
                return false;
            }
            return group_fits(move, opposite_direction(dir));
        }

    private:
        static BlockPos neighbour(const BlockPos& pos, int dir) noexcept {
            return BlockPos{ pos.x + kDirDx[dir], pos.y + kDirDy[dir], pos.z + kDirDz[dir] };
        }

        bool inside(const BlockPos& pos) const noexcept {
            return pos.y >= min_y_ && pos.y <= max_y_;
        }

        bool is_replaceable(std::int32_t state) const {
            return state == air_state_ || index_.has_flag(state, kFlagReplaceable);
        }

        // Collects a run that starts at a cell and goes on along dir. Every sticky block on
        // the run calls back for the runs that hold on to its sides, which is how one slime
        // block takes a whole machine with it. A chain walks back from the head while each
        // block before it is sticky.
        bool collect_run(PistonMove& move, const BlockPos& start, int dir, bool chain) const {
            BlockPos cursor = start;
            std::int32_t previous = air_state_;
            bool first = true;
            while (inside(cursor)) {
                const std::int32_t state = state_at_(cursor);
                if (!first && chain && (!index_.sticky_block(previous) ||
                        !index_.sticks(previous, state))) {
                    break;
                }
                if (is_replaceable(state) || move.holds(cursor)) {
                    break;
                }
                if (index_.blocked_push(state)) {
                    return false;
                }
                if (static_cast<int>(move.cells.size()) >= kPistonMoveLimit) {
                    return false;
                }
                move.cells.push_back(cursor);
                move.blocks.push_back(state);
                if (index_.sticky_block(state)) {
                    for (int side = 0; side < 6; ++side) {
                        if (axis_of(side) == axis_of(dir)) {
                            continue;
                        }
                        const BlockPos next = neighbour(cursor, side);
                        if (!inside(next) || move.holds(next)) {
                            continue;
                        }
                        const std::int32_t held = state_at_(next);
                        if (is_replaceable(held) || !index_.sticks(state, held)) {
                            continue;
                        }
                        if (!collect_run(move, next, side, false)) {
                            return false;
                        }
                    }
                }
                previous = state;
                first = false;
                cursor = neighbour(cursor, dir);
            }
            return true;
        }

        // Every cell of the group must be able to take the next cell's place. The cells the
        // group leaves behind are free for it to move into.
        bool group_fits(const PistonMove& move, int dir) const {
            for (const auto& cell : move.cells) {
                const BlockPos next = neighbour(cell, dir);
                if (!inside(next)) {
                    return false;
                }
                if (move.holds(next) || is_replaceable(state_at_(next))) {
                    continue;
                }
                return false;
            }
            return true;
        }

        const StateIndex& index_;
        std::int32_t air_state_ = 0;
        std::int32_t min_y_ = -64;
        std::int32_t max_y_ = 319;
        StateAt state_at_;
    };

} // namespace terila::world
