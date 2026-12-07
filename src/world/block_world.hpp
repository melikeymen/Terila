#pragma once

#include "world/chunk.hpp"
#include "world/dimension_kind.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terila::world {

    struct BlockPos {
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::int32_t z = 0;
    };

    inline std::int32_t section_state(const ChunkSection& sec, int index) {
        if (sec.block_bits == 0) {
            return sec.block_palette.empty() ? 0 : sec.block_palette[0];
        }
        if (index < 0 || index >= static_cast<int>(sec.block_states.size())) {
            return 0;
        }
        if (sec.block_bits >= 9) {
            return sec.block_states[static_cast<std::size_t>(index)];
        }
        const auto palette_index = sec.block_states[static_cast<std::size_t>(index)];
        if (palette_index < 0 || palette_index >= static_cast<std::int32_t>(sec.block_palette.size())) {
            return 0;
        }
        return sec.block_palette[static_cast<std::size_t>(palette_index)];
    }

    // Writers also have to grow the palette (and eventually go direct) when a
    // brand new block state shows up in an otherwise uniform section.
    inline void section_set(ChunkSection& sec, int index, std::int32_t state, std::int32_t air_state) {
        const std::int32_t old = section_state(sec, index);
        if (old == state) {
            return;
        }

        if (sec.block_bits == 0) {
            const std::int32_t base = sec.block_palette.empty() ? air_state : sec.block_palette[0];
            sec.block_bits = 4;
            sec.block_palette = { base, state };
            sec.block_states.assign(4096, 0);
            sec.block_states[static_cast<std::size_t>(index)] = 1;
        }
        else if (sec.block_bits >= 9) {
            sec.block_states[static_cast<std::size_t>(index)] = state;
        }
        else {
            const auto it = std::find(sec.block_palette.begin(), sec.block_palette.end(), state);
            if (it != sec.block_palette.end()) {
                sec.block_states[static_cast<std::size_t>(index)] =
                    static_cast<std::int32_t>(it - sec.block_palette.begin());
            }
            else {
                sec.block_palette.push_back(state);
                while (sec.block_bits < 9 &&
                       (1u << sec.block_bits) < sec.block_palette.size()) {
                    ++sec.block_bits;
                }

                if (sec.block_bits >= 9) {
                    // Too many states for an indirect palette: switch to direct values.
                    std::vector<std::int32_t> raw(sec.block_states.size(), 0);
                    for (std::size_t i = 0; i < sec.block_states.size(); ++i) {
                        const auto palette_index = sec.block_states[i];
                        if (palette_index >= 0 &&
                            palette_index < static_cast<std::int32_t>(sec.block_palette.size())) {
                            raw[i] = sec.block_palette[static_cast<std::size_t>(palette_index)];
                        }
                    }
                    raw[static_cast<std::size_t>(index)] = state;
                    sec.block_palette.clear();
                    sec.block_states = std::move(raw);
                }
                else {
                    sec.block_states[static_cast<std::size_t>(index)] =
                        static_cast<std::int32_t>(sec.block_palette.size() - 1);
                }
            }
        }

        if (old == air_state && state != air_state) {
            ++sec.block_count;
        }
        else if (old != air_state && state == air_state && sec.block_count > 0) {
            --sec.block_count;
        }
    }

    // Sparse overlay on top of the generated world. Only edited blocks are stored; untouched
    // chunks keep streaming straight from the generator. Every coordinate is read inside
    // one dimension: the nether and the overworld share their x/z, so a single table would
    // put a nether edit on top of the overworld column with the same coordinate.
    class BlockWorld {
    public:
        static std::uint64_t chunk_key(std::int32_t cx, std::int32_t cz) {
            return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32) |
                static_cast<std::uint32_t>(cz);
        }

        // One edited cell. The fluids and redstone re-read the same cells many times a
        // tick, so the per-chunk store is a hash map: a flowing river can hold thousands of
        // edits in a single chunk, and a vector scan made every read linear in that count.
        struct PosKey {
            std::int32_t x = 0;
            std::int32_t y = 0;
            std::int32_t z = 0;
            bool operator==(const PosKey&) const = default;
        };

        struct PosKeyHash {
            std::size_t operator()(const PosKey& pos) const noexcept {
                std::uint64_t h = static_cast<std::uint32_t>(pos.x);
                h = h * 0x9E3779B97F4A7C15ull + static_cast<std::uint32_t>(pos.y);
                h = h * 0x9E3779B97F4A7C15ull + static_cast<std::uint32_t>(pos.z);
                h ^= h >> 29;
                h *= 0xBF58476D1CE4E5B9ull;
                h ^= h >> 32;
                return static_cast<std::size_t>(h);
            }
        };

        static PosKey pos_key(const BlockPos& pos) {
            return PosKey{ pos.x, pos.y, pos.z };
        }

        bool set(const BlockPos& pos, std::int32_t state,
            DimensionKind kind = DimensionKind::Overworld) {
            const auto key = chunk_key(pos.x >> 4, pos.z >> 4);
            auto& column = cells(kind)[key];
            const auto found = column.find(pos_key(pos));
            if (found != column.end() && found->second == state) {
                // Writing the value a cell already holds changes nothing, so it must not look
                // like a new edit to a build that is already running.
                return true;
            }
            column[pos_key(pos)] = state;
            ++revisions(kind)[key];
            return true;
        }

        // Bumped whenever a column's edits change, which is how a build that started from a
        // snapshot can tell that its answer already describes an older overlay.
        std::uint64_t version(std::int32_t cx, std::int32_t cz,
            DimensionKind kind = DimensionKind::Overworld) const {
            const auto& table = revisions(kind);
            const auto it = table.find(chunk_key(cx, cz));
            return it == table.end() ? 0 : it->second;
        }

        // Every edit the nine columns around a coordinate hold, as plain values. A worker
        // may not read the table the io thread writes, so the cells travel as a copy.
        std::vector<std::pair<BlockPos, std::int32_t>> cells_around(std::int32_t cx,
            std::int32_t cz, DimensionKind kind = DimensionKind::Overworld) const {
            std::vector<std::pair<BlockPos, std::int32_t>> out;
            const auto& table = cells(kind);
            for (std::int32_t dz = -1; dz <= 1; ++dz) {
                for (std::int32_t dx = -1; dx <= 1; ++dx) {
                    const auto it = table.find(chunk_key(cx + dx, cz + dz));
                    if (it == table.end()) {
                        continue;
                    }
                    out.reserve(out.size() + it->second.size());
                    for (const auto& [cell, state] : it->second) {
                        out.emplace_back(BlockPos{ cell.x, cell.y, cell.z }, state);
                    }
                }
            }
            return out;
        }

        std::int32_t get(const BlockPos& pos, std::int32_t fallback,
            DimensionKind kind = DimensionKind::Overworld) const {
            const auto& table = cells(kind);
            const auto it = table.find(chunk_key(pos.x >> 4, pos.z >> 4));
            if (it == table.end()) {
                return fallback;
            }
            const auto cell = it->second.find(pos_key(pos));
            return cell == it->second.end() ? fallback : cell->second;
        }

        bool chunk_modified(std::int32_t cx, std::int32_t cz,
            DimensionKind kind = DimensionKind::Overworld) const {
            const auto& table = cells(kind);
            const auto it = table.find(chunk_key(cx, cz));
            return it != table.end() && !it->second.empty();
        }

        std::size_t modified_count(std::int32_t cx, std::int32_t cz,
            DimensionKind kind = DimensionKind::Overworld) const {
            const auto& table = cells(kind);
            const auto it = table.find(chunk_key(cx, cz));
            return it == table.end() ? 0 : it->second.size();
        }

        // Every column this dimension's overlay holds an edit for. A save walks it, because
        // the save queue gives up its oldest entries when exploration outruns it and a
        // dropped column still has its blocks here in memory.
        std::vector<std::pair<std::int32_t, std::int32_t>> modified_columns(
            DimensionKind kind = DimensionKind::Overworld) const {
            std::vector<std::pair<std::int32_t, std::int32_t>> out;
            const auto& table = cells(kind);
            out.reserve(table.size());
            for (const auto& [key, entries] : table) {
                if (entries.empty()) {
                    continue;
                }
                out.emplace_back(static_cast<std::int32_t>(key >> 32),
                    static_cast<std::int32_t>(key & 0xFFFFFFFFu));
            }
            return out;
        }

        void apply(Chunk& chunk, std::int32_t air_state,
            DimensionKind kind = DimensionKind::Overworld) const {
            const auto& table = cells(kind);
            const auto it = table.find(chunk_key(chunk.x, chunk.z));
            if (it == table.end()) {
                return;
            }

            for (const auto& [cell, state] : it->second) {
                const std::int32_t local_y = cell.y - chunk.min_y;
                if (local_y < 0 || local_y >= chunk.section_count * 16) {
                    continue;
                }

                const auto section_index = static_cast<std::size_t>(local_y / 16);
                if (section_index >= chunk.sections.size()) {
                    continue;
                }

                const int y = local_y % 16;
                const int z = cell.z & 15;
                const int x = cell.x & 15;
                const int index = (y * 16 + z) * 16 + x;
                section_set(chunk.sections[section_index], index, state, air_state);
            }
        }

        void load_from_chunk(const Chunk& chunk, std::int32_t air_state,
            std::int32_t(*base_state_fn)(std::int32_t),
            DimensionKind kind = DimensionKind::Overworld) {
            auto& entries = cells(kind)[chunk_key(chunk.x, chunk.z)];
            entries.clear();
            ++revisions(kind)[chunk_key(chunk.x, chunk.z)];
            for (int sy = 0; sy < chunk.section_count; ++sy) {
                const auto& sec = chunk.sections[sy];
                for (int i = 0; i < 4096; ++i) {
                    const std::int32_t state = section_state(sec, i);
                    const std::int32_t y = chunk.min_y + sy * 16 + (i / 256);
                    const std::int32_t z = chunk.z * 16 + ((i / 16) % 16);
                    const std::int32_t x = chunk.x * 16 + (i % 16);
                    if (state != base_state_fn(y)) {
                        entries[PosKey{ x, y, z }] = state;
                    }
                }
            }
        }

    private:
        using ChunkCells = std::unordered_map<PosKey, std::int32_t, PosKeyHash>;
        using Table = std::unordered_map<std::uint64_t, ChunkCells>;
        using Revisions = std::unordered_map<std::uint64_t, std::uint64_t>;

        Table& cells(DimensionKind kind) {
            return chunks_[static_cast<std::size_t>(dimension_index(kind))];
        }

        const Table& cells(DimensionKind kind) const {
            return chunks_[static_cast<std::size_t>(dimension_index(kind))];
        }

        Revisions& revisions(DimensionKind kind) {
            return revisions_[static_cast<std::size_t>(dimension_index(kind))];
        }

        const Revisions& revisions(DimensionKind kind) const {
            return revisions_[static_cast<std::size_t>(dimension_index(kind))];
        }

        std::array<Table, kDimensionCount> chunks_;
        std::array<Revisions, kDimensionCount> revisions_;
    };

}
