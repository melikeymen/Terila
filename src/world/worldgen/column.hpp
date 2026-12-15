#pragma once

// One column of the heightmap and the cache that keeps it around.
//
// A column is what the surface, the light pass and the material rules ask about: where the
// land is, which biome paints it and the values a rule may test. Building one walks the
// density field, so it is the unit both the shared cell cache and the per-thread column
// table store.

#include "world/terrain_noise.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>

namespace terila::world::worldgen {

    struct Column {
        int height = 0;
        // The entry of this build's biome table, which drives the plants and the ores.
        int biome = 0;
        // The id the game data gives the biome the climate names. The surface rules compare
        // biomes by this id, so a warm ocean must not read as the ocean entry of the table.
        std::int32_t biome_registry = -1;
        float temperature = 0.0f;
        // The biome's own climate: the temperature its surface settles at and whether its sky
        // drops anything at all. The snow line and the ice lid are read from these two.
        float ground_temperature = 1.0f;
        bool precipitation = false;
        int surface_depth = 3;
        double surface_secondary = 0.0;
        int preliminary = 0;
        // Memoised sky top: the light pass asks every cell of the halo for it.
        int sky = kNoSky;
        static constexpr int kNoSky = -1000000;
    };

    // Columns are looked up hundreds of times per chunk (the light pass asks for the sky
    // above every cell of the halo), so the cache is a small fixed table instead of a hash
    // map: one probe, no allocation. Four ways per bucket keep the halo of a chunk plus the
    // columns next to it from evicting each other on the hash collision of two neighbours.
    class ColumnCache {
        static constexpr std::size_t kWays = 8;
        static constexpr std::size_t kSets = 2048;
        static constexpr std::size_t kSlots = kWays * kSets;

    public:
        ColumnCache() { clear(); }

        // Clears in place: building a temporary cache to assign would put a megabyte
        // sized object on the worker thread's stack.
        void clear() {
            for (auto& row : keys_) {
                row.fill(kEmpty);
            }
            for (auto& row : cell_keys_) {
                row.fill(kEmpty);
            }
            next_.fill(0);
            cell_next_.fill(0);
        }

        const Column* find(std::int32_t x, std::int32_t z) const {
            const std::uint64_t want = key(x, z);
            const std::size_t set = slot_of(want);
            for (std::size_t way = 0; way < kWays; ++way) {
                if (keys_[set][way] == want) {
                    return &columns_[set][way];
                }
            }
            return nullptr;
        }

        void insert(std::int32_t x, std::int32_t z, const Column& column) {
            const std::uint64_t want = key(x, z);
            const std::size_t set = slot_of(want);
            for (std::size_t way = 0; way < kWays; ++way) {
                if (keys_[set][way] == want) {
                    columns_[set][way] = column;
                    return;
                }
            }
            std::size_t way = choose(set, next_);
            keys_[set][way] = want;
            columns_[set][way] = column;
        }

        const Column* find_cell(std::int32_t cell_x, std::int32_t cell_z) const {
            const std::uint64_t want = key(cell_x, cell_z);
            const std::size_t set = slot_of(want);
            for (std::size_t way = 0; way < kWays; ++way) {
                if (cell_keys_[set][way] == want) {
                    return &cells_[set][way];
                }
            }
            return nullptr;
        }

        void set_sky(std::int32_t x, std::int32_t z, int value) {
            const std::uint64_t want = key(x, z);
            const std::size_t set = slot_of(want);
            for (std::size_t way = 0; way < kWays; ++way) {
                if (keys_[set][way] == want) {
                    columns_[set][way].sky = value;
                    return;
                }
            }
        }

        void insert_cell(std::int32_t cell_x, std::int32_t cell_z, const Column& column) {
            const std::uint64_t want = key(cell_x, cell_z);
            const std::size_t set = slot_of(want);
            for (std::size_t way = 0; way < kWays; ++way) {
                if (cell_keys_[set][way] == want) {
                    cells_[set][way] = column;
                    return;
                }
            }
            std::size_t way = choose_cell(set);
            cell_keys_[set][way] = want;
            cells_[set][way] = column;
        }

        // Drops the entries of far chunks. A streaming client keeps a few chunks around,
        // so their columns stay cached; chunks the worker will not ask for again cannot
        // push live halo columns out of a full bucket.
        void retain_near(std::int32_t center_x, std::int32_t center_z, std::int32_t margin) {
            const auto keep = [&](std::uint64_t entry) {
                if (entry == kEmpty) {
                    return true;
                }
                const auto x = static_cast<std::int32_t>(static_cast<std::uint32_t>(entry >> 32));
                const auto z = static_cast<std::int32_t>(static_cast<std::uint32_t>(entry));
                return std::abs(x - center_x) <= margin &&
                    std::abs(z - center_z) <= margin;
            };
            for (std::size_t set = 0; set < kSets; ++set) {
                for (std::size_t way = 0; way < kWays; ++way) {
                    if (!keep(keys_[set][way])) {
                        keys_[set][way] = kEmpty;
                    }
                    if (!keep(cell_keys_[set][way])) {
                        cell_keys_[set][way] = kEmpty;
                    }
                }
            }
        }

        // A height asked before the chunk's field existed came from the bare noise and can sit
        // a block away from what was painted, so the entry has to go once the field arrives.
        void erase(std::int32_t x, std::int32_t z) {
            const std::uint64_t want = key(x, z);
            const std::size_t set = slot_of(want);
            for (std::size_t way = 0; way < kWays; ++way) {
                if (keys_[set][way] == want) {
                    keys_[set][way] = kEmpty;
                    return;
                }
            }
        }

        void erase_cell(std::int32_t cell_x, std::int32_t cell_z) {
            const std::uint64_t want = key(cell_x, cell_z);
            const std::size_t set = slot_of(want);
            for (std::size_t way = 0; way < kWays; ++way) {
                if (cell_keys_[set][way] == want) {
                    cell_keys_[set][way] = kEmpty;
                    return;
                }
            }
        }

    private:
        static constexpr std::uint64_t kEmpty = ~0ull;

        static std::uint64_t key(std::int32_t x, std::int32_t z) {
            return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
                static_cast<std::uint32_t>(z);
        }

        static std::size_t slot_of(std::uint64_t key) {
            return static_cast<std::size_t>(terrain::detail::hash64(key)) &
                (kSets - 1);
        }

        template<std::size_t Ways>
        static std::size_t choose_for(std::array<std::uint64_t, Ways>& keys,
            std::array<std::uint8_t, kSets>& next, std::size_t set) {
            for (std::size_t way = 0; way < Ways; ++way) {
                if (keys[way] == kEmpty) {
                    return way;
                }
            }
            const std::size_t way = next[set];
            next[set] = static_cast<std::uint8_t>((way + 1) % Ways);
            return way;
        }

        std::size_t choose(std::size_t set, std::array<std::uint8_t, kSets>& next) {
            return choose_for<kWays>(keys_[set], next, set);
        }

        std::size_t choose_cell(std::size_t set) {
            return choose_for<kWays>(cell_keys_[set], cell_next_, set);
        }

        std::array<std::array<std::uint64_t, kWays>, kSets> keys_{};
        std::array<std::array<Column, kWays>, kSets> columns_{};
        std::array<std::array<std::uint64_t, kWays>, kSets> cell_keys_{};
        std::array<std::array<Column, kWays>, kSets> cells_{};
        std::array<std::uint8_t, kSets> next_{};
        std::array<std::uint8_t, kSets> cell_next_{};
    };

} // namespace terila::world::worldgen
