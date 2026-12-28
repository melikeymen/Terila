#pragma once

// Piston move resolution: collects the run of blocks in front of a piston, follows the
// slime and honey attachments on its sides, breaks popped blocks in the way and checks
// that the whole group fits.

#include "world/block_world.hpp"
#include "world/redstone/state_index.hpp"
#include "world/redstone/types.hpp"

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace terila::world {

    inline constexpr int kPistonMoveLimit = 12;

    // The cells that leave as one piece, the block each of them carries, and the fragile
    // cells the piston breaks instead of moving.
    struct PistonMove {
        std::vector<BlockPos> cells;
        std::vector<std::int32_t> blocks;
        std::vector<BlockPos> destroyed;

        bool holds(const BlockPos& pos) const {
            for (const auto& cell : cells) {
                if (cell.x == pos.x && cell.y == pos.y && cell.z == pos.z) {
                    return true;
                }
            }
            return false;
        }

        bool destroys(const BlockPos& pos) const {
            for (const auto& cell : destroyed) {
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
            move.destroyed.clear();
            const BlockPos start = neighbour(body, dir);
            if (!inside(start)) {
                return false;
            }
            if (!collect_line(move, start, dir, false, false)) {
                return false;
            }
            return group_fits(move, dir);
        }

        // A pull collects the block in front of the head and everything it drags along.
        // The caller moves the group back, away from the head.
        bool resolve_pull(const BlockPos& head_cell, int dir, PistonMove& move) const {
            move.cells.clear();
            move.blocks.clear();
            move.destroyed.clear();
            const BlockPos front = neighbour(head_cell, dir);
            if (!inside(front)) {
                return false;
            }
            if (!collect_line(move, front, dir, true, false)) {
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

        // Collects a line of blocks that starts at a cell and goes on along dir. The caller
        // asks in pull mode to walk back along a sticky chain, or in branch mode for the
        // side runs a slime or honey block holds. A fragile cell on the line breaks; one at
        // the start of a side run is simply left alone, like the game does.
        bool collect_line(PistonMove& move, const BlockPos& start, int dir, bool pull,
            bool branch) const {
            BlockPos cursor = start;
            std::int32_t previous = air_state_;
            bool first = true;
            while (inside(cursor)) {
                const std::int32_t state = state_at_(cursor);
                if (pull && !first && (!index_.sticky_block(previous) ||
                        !index_.sticks(previous, state))) {
                    break;
                }
                if (is_replaceable(state)) {
                    break;
                }
                if (index_.has_flag(state, kFlagPopped)) {
                    if (first && pull) {
                        return false;
                    }
                    if (first && branch) {
                        return true;
                    }
                    if (pull) {
                        break;
                    }
                    move.destroyed.push_back(cursor);
                    return true;
                }
                if (index_.blocked_push(state)) {
                    if (first && branch) {
                        return true;
                    }
                    return false;
                }
                if (move.holds(cursor)) {
                    break;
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
                        if (!collect_line(move, next, side, false, true)) {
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
        // group leaves behind and the fragile cells it breaks are free to move into.
        bool group_fits(const PistonMove& move, int dir) const {
            for (const auto& cell : move.cells) {
                const BlockPos next = neighbour(cell, dir);
                if (!inside(next)) {
                    return false;
                }
                if (move.holds(next) || move.destroys(next) ||
                    is_replaceable(state_at_(next))) {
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
