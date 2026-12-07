#include "world/column_build.hpp"

#include "world/light_engine.hpp"
#include "world/world_generator.hpp"

#include <cstddef>
#include <unordered_map>

namespace terila::world {

    ColumnEdits collect_edits(const BlockWorld& overlay, std::int32_t cx, std::int32_t cz,
        DimensionKind kind) {
        ColumnEdits edits;
        edits.version = overlay.version(cx, cz, kind);
        edits.cells = overlay.cells_around(cx, cz, kind);
        return edits;
    }

    // The engine reads fifteen blocks past the border, so the neighbouring columns are
    // sampled through `chunk_for` with the snapshot on top of their generated cells.
    void relight_column(Chunk& chunk, WorldGenerator& generator, DimensionKind kind,
        std::int32_t air_state, const BlockWorld& overlay, const NeighbourChunks& chunk_for) {
        const auto& rules = generator.light_rules();
        const int min_y = generator.min_y();
        const int world_top = min_y + generator.section_count() * 16 - 1;

        const auto state_at_edited = [&](std::int32_t x, std::int32_t y,
            std::int32_t z) -> std::int32_t {
            const auto& c = chunk_for(x >> 4, z >> 4);
            const int local_y = y - c.min_y;
            if (local_y < 0 || local_y >= c.section_count * 16) {
                return air_state;
            }
            const auto section = static_cast<std::size_t>(local_y / 16);
            const auto index = ((local_y % 16) * 16 + (z & 15)) * 16 + (x & 15);
            const std::int32_t generated = section_state(c.sections[section], index);
            // A cell the snapshot does not name was never edited, so the generated state is
            // the state the column has there.
            return overlay.get(BlockPos{ x, y, z }, generated, kind);
        };

        const auto sky_top = [&](std::int32_t x, std::int32_t z) {
            const auto generated_top = [&](std::int32_t gx, std::int32_t gz) {
                const auto& c = chunk_for(gx >> 4, gz >> 4);
                for (int y = world_top; y >= c.min_y; --y) {
                    const int local_y = y - c.min_y;
                    const auto& sec = c.sections[static_cast<std::size_t>(local_y / 16)];
                    const auto index = ((local_y % 16) * 16 + (gz & 15)) * 16 + (gx & 15);
                    if (!rules.of(section_state(sec, index)).sky_down) {
                        return y;
                    }
                }
                return c.min_y - 1;
            };

            return edited_sky_top(min_y, world_top, x, z, generated_top, state_at_edited,
                [&rules](std::int32_t state) { return rules.of(state).sky_down; });
        };

        LightEngine::compute(chunk, rules, sky_top, state_at_edited);
    }

    Chunk build_edited_column(DimensionKind kind, WorldGenerator& generator, std::int32_t cx,
        std::int32_t cz, const ColumnEdits& edits, std::int32_t air_state) {
        Chunk chunk = generator.generate(cx, cz);

        // The snapshot goes into an overlay of its own, so the apply and the light pass read
        // it exactly the way they read the one the session keeps.
        BlockWorld overlay;
        for (const auto& [pos, state] : edits.cells) {
            overlay.set(pos, state, kind);
        }
        overlay.apply(chunk, air_state, kind);

        // No shared cache here: a worker owns its neighbours, and the generator is the only
        // thing it may call for them.
        std::unordered_map<std::uint64_t, Chunk> neighbours;
        const auto chunk_for = [&](std::int32_t gx, std::int32_t gz) -> const Chunk& {
            if (gx == cx && gz == cz) {
                return chunk;
            }
            const auto key = BlockWorld::chunk_key(gx, gz);
            const auto found = neighbours.find(key);
            if (found != neighbours.end()) {
                return found->second;
            }
            return neighbours.emplace(key, generator.generate(gx, gz)).first->second;
        };

        relight_column(chunk, generator, kind, air_state, overlay, chunk_for);
        return chunk;
    }

} // namespace terila::world
