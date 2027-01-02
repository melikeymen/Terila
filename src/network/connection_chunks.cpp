#include "network/connection.hpp"

#include "protocol/play.hpp"
#include "protocol/player_state.hpp"
#include "world/chunk_encoder.hpp"
#include "world/column_build.hpp"
#include "world/trf/persist_writer.hpp"
#include "world/chunk_decoder.hpp"
#include "world/simd.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace terila::network {

    namespace {

        // A column ends on several paths: a cache hit, a stored copy, an edited one that had
        // to be relit. The report is flushed when the call returns, so every path accounts
        // for the work it did before it stopped instead of only the ones that reach the end.
        class ColumnReport {
        public:
            explicit ColumnReport(terila::world::ColumnStages& target) : target_(target) {}
            ColumnReport(const ColumnReport&) = delete;
            ColumnReport& operator=(const ColumnReport&) = delete;
            ~ColumnReport() { target_.add(stages); }

            terila::world::ColumnStages stages{};

        private:
            terila::world::ColumnStages& target_;
        };

        // A column that alone costs more than this is the one that held the batch behind
        // it, which a batch total cannot show.
        constexpr auto kSlowColumnBudget = std::chrono::milliseconds(2);

        std::chrono::microseconds since(std::chrono::steady_clock::time_point started) {
            return std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started);
        }

        // The area a player is sent: the square of the view distance with the corners taken
        // off, which is the shape the game itself tests. One chunk of slack on each axis is
        // part of the test, so a column that sits a chunk off the diagonal still arrives.
        bool in_view_distance(std::int32_t dx, std::int32_t dz, int view_distance) {
            const std::int32_t radius = static_cast<std::int32_t>(std::max(1, view_distance));
            const std::int32_t ax = std::max(0, std::abs(dx) - 1);
            const std::int32_t az = std::max(0, std::abs(dz) - 1);
            return ax * ax + az * az < radius * radius;
        }

    } // namespace

    std::uint64_t Connection::chunk_key(std::int32_t cx, std::int32_t cz) noexcept {
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32) |
            static_cast<std::uint32_t>(cz);
    }

    void Connection::init_terrain() {
        if (terrain_ready_) {
            return;
        }

        // The overlay needs the air id even when another connection already prepared the
        // shared generator.
        air_state_ = block_state("minecraft:air").value_or(0);

        // Every dimension owns its generator: the nether's height, sea level and fluid are
        // not the overworld's, and a player who steps back out must find the overworld he
        // left instead of a copy rebuilt over the nether's settings.
        terila::world::WorldGenerator& generator =
            terila::world::WorldContext::shared().generator(dimension_);
        terrain_ = &generator;
        if (generator.ready()) {
            sea_level_ = generator.sea_level();
            terrain_ready_ = true;
            return;
        }

        // The generator outlives every connection and its chunk workers keep calling these
        // while other players stream, so they hold the registry itself. Capturing the
        // connection would leave the generator reading a destroyed object the moment the
        // player who happened to initialise the dimension logs out.
        const terila::data::RegistryData* registry = &data_;
        const auto resolve_block = [registry](std::string_view name)
            -> std::optional<std::int32_t> {
            const auto found = registry->block_state_ids.find(name);
            if (found == registry->block_state_ids.end()) {
                return std::nullopt;
            }
            return found->second;
        };
        const auto resolve_biome = [registry](std::string_view name)
            -> std::optional<std::int32_t> {
            const auto found = registry->biome_ids.find(name);
            if (found == registry->biome_ids.end()) {
                return std::nullopt;
            }
            return found->second;
        };
        const auto resolve_state_text = [registry](std::string_view text) {
            return world::worldgen::template_state_id(text, registry->block_states,
                registry->block_state_ids);
        };
        const auto rotate_state = world::worldgen::template_rotator(data_);

        // Every state carries the light the game gives it, so a generator this path builds
        // (the nether and the end are built on the first trip into them) does not fall back
        // to the short table and lose the light of a window or a torch.
        terila::world::LightTable light_table;
        light_table.reserve(registry->block_light.size());
        for (const auto& [state, info] : registry->block_light) {
            light_table.emplace(state, terila::world::LightBlock{
                info.emission, info.dampening, info.sky_down });
        }

        // A flat world is a shape the overworld generator builds; the nether and the end
        // always come from their own noise settings, whatever level-type says.
        const auto world = dimension_ == terila::world::DimensionKind::Overworld
            ? world_type_ : terila::world::WorldType::Terrain;
        const auto dimension_type = terila::world::worldgen::dimension_type_of(dimension_);

        if (!generator.init(world, dimension_type.min_y, dimension_type.height / 16,
                world_seed_, resolve_block, resolve_biome, resolve_state_text, dimension_,
                rotate_state, &light_table)) {
            LOG_CRITICAL(Chunk, "cannot initialise the {} world generator — no player can join "
                "until the block and biome registries are fixed",
                terila::world::worldgen::dimension_name(dimension_));
            return;
        }
        sea_level_ = generator.sea_level();
        terrain_ready_ = true;

        LOG_INFO(Chunk, "{} ({}) ready: {} sections from y={}, sea level {}, seed {}",
            terila::world::worldgen::dimension_name(dimension_),
            terila::world::world_type_name(generator.type()), generator.section_count(),
            generator.min_y(), generator.sea_level(), generator.seed());
    }

    // The overlay only holds blocks that differ from the generated terrain, so a stored
    // chunk has to be compared against generation. Generating the chunk once and
    // comparing the two section arrays is what makes that cheap: state_at resolves a
    // whole column (plus its tree neighbourhood) for every single block, roughly 700x
    // more work than one generate() call for the same chunk.
    void Connection::apply_loaded_chunk(const terila::world::Chunk& chunk,
        const terila::world::Chunk& generated) {
        const int sections = std::min(static_cast<int>(chunk.sections.size()),
            static_cast<int>(generated.sections.size()));

        for (int sy = 0; sy < sections; ++sy) {
            const auto& sec = chunk.sections[static_cast<std::size_t>(sy)];
            const auto& base = generated.sections[static_cast<std::size_t>(sy)];
            // A section the store holds exactly as generated needs no per-block comparison:
            // the same bits and the same palette mean the same state at every index.
            if (sec.block_bits == base.block_bits && sec.block_palette == base.block_palette) {
                if (sec.block_bits == 0) {
                    continue;
                }
                if (sec.block_states.size() >= 4096 && base.block_states.size() >= 4096 &&
                    world::simd::first_difference(sec.block_states.data(),
                        base.block_states.data(), 4096) == 4096) {
                    continue;
                }
            }
            const std::int32_t section_y = chunk.min_y + sy * 16;
            for (int i = 0; i < 4096; ++i) {
                const std::int32_t state = terila::world::section_state(sec, i);
                if (state == terila::world::section_state(base, i)) {
                    continue;
                }
                const std::int32_t y = section_y + (i / 256);
                const std::int32_t z = chunk.z * 16 + ((i / 16) % 16);
                const std::int32_t x = chunk.x * 16 + (i % 16);
                world_.set(terila::world::BlockPos{ x, y, z }, state, dimension_);
            }
        }
    }

    // A chunk is served from the region file when TRF holds one. Otherwise the flat
    // generator produces it and the encoded payload is persisted, so the world
    // outlives the process instead of being regenerated on every join.
    //
    // Edits made in this session win over the region file: the overlay is the truth while
    // the server runs, so re-streaming a chunk can never resurrect an older disk copy and
    // drop blocks the player has placed since.
    std::vector<std::uint8_t> Connection::chunk_at(std::int32_t cx, std::int32_t cz) {
        return chunk_at(cx, cz, std::nullopt);
    }

    // `prepared` is a column the worker pool built for this very coordinate: generated, or
    // read back from the region. Only the paths that need a generated chunk consume it, so a
    // cache hit never pays for work it would throw away.
    std::vector<std::uint8_t> Connection::chunk_at(std::int32_t cx, std::int32_t cz,
        std::optional<terila::world::PreparedChunk> prepared) {
        init_terrain();

        // Where this column's time goes, added to the batch report on every return path.
        ColumnReport report{ chunk_stages_ };
        auto& stages = report.stages;

        const auto take = [&]() {
            if (prepared) {
                auto taken = std::move(*prepared);
                prepared.reset();
                return taken;
            }
            terila::world::PreparedChunk fresh;
            const auto generate_started = std::chrono::steady_clock::now();
            fresh.chunk = terrain_->generate(cx, cz);
            stages.generate += since(generate_started);
            return fresh;
        };

        auto& cache = terila::world::WorldContext::shared().chunks(dimension_);

        // A stored column that is not the generator's pristine answer — it carries edits
        // or light the current rules did not compute — is decoded, diffed against the
        // generated baseline so the overlay learns its edits, and relit when the save
        // predates the light rules. Both the io thread's own store read and a worker that
        // already fetched the bytes run this same path.
        auto serve_stored = [&](const std::vector<std::byte>& bytes, bool edited,
            bool light_full) -> std::optional<std::vector<std::uint8_t>> {
            const auto decode_started = std::chrono::steady_clock::now();
            auto decoded = terila::world::decode::decode(
                reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(),
                terrain_->section_count());
            stages.decode += since(decode_started);
            if (!decoded) {
                return std::nullopt;
            }
            // The baseline is the generated chunk the overlay is diffed against; a worker
            // that carried the stored bytes generated it already, so take() only pays for
            // one when the io thread read the region itself.
            auto taken = take();
            auto generated = std::move(taken.chunk);
            const auto overlay_started = std::chrono::steady_clock::now();
            apply_loaded_chunk(*decoded, generated);
            stages.overlay += since(overlay_started);

            // A save made before the light rules knew about placed light sources carries
            // light from the old rules, so a lamp in it streams back dark. Lighting the
            // column again once rewrites it with the flag set: the cost is one relight per
            // edited column, not one per visit.
            if (!light_full && edited) {
                const auto relight_started = std::chrono::steady_clock::now();
                relight_chunk(*decoded);
                stages.relight += since(relight_started);
                const auto encode_started = std::chrono::steady_clock::now();
                auto out = terila::world::encode::encode(*decoded);
                stages.encode += since(encode_started);
                cache.put(std::move(generated), out);
                queue_persist(cx, cz, out, true, dimension_);
                LOG_DEBUG(Chunk,
                    "chunk ({}, {}) relit from a save older than the light rules", cx, cz);
                return out;
            }

            // The stored slot was written after an edit, so its light already matches its
            // blocks; it streams back verbatim either way.
            auto out = std::vector<std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(bytes.data()),
                reinterpret_cast<const std::uint8_t*>(bytes.data()) + bytes.size());
            cache.put(std::move(generated), out);
            return out;
        };

        // A save still waiting its turn is the newest copy of this column. Loading the
        // region instead would hand back the version from before the last edit, and those
        // old blocks would then be recorded as edits of their own.
        // Newest first: a column can be queued more than once (a streamed pristine copy, then
        // an edit), and the last entry is the one this player's client already holds.
        for (auto it = pending_saves_.rbegin(); it != pending_saves_.rend(); ++it) {
            if (it->x == cx && it->z == cz && it->dimension == dimension_ && it->bytes) {
                return *it->bytes;
            }
        }

        // The cache and the store already hold payloads with their light computed: every
        // path that edits a column relights it before saving, and an edit drops the cached
        // copy. Serving them first is what keeps a chunk load from re-running the light
        // engine (and regenerating its eight neighbours) for a column that was already lit.
        if (const auto* cached = cache.find(cx, cz); cached != nullptr) {
            return cached->copy_encoded();
        }

        // The worker read this column's stored bytes already, so there is nothing left to
        // look up here and no payload to copy onto the io thread.
        if (prepared && prepared->source == terila::world::ColumnSource::Stored) {
            LOG_TRACE(Chunk, "chunk ({}, {}) streamed from the region", cx, cz);
            return std::move(prepared->encoded);
        }

        // The worker already read an edited or not fully lit column: the same decode,
        // diff and relight a store hit takes, minus the region read itself. A decode that
        // fails leaves the generated baseline in `prepared` for the fallthrough below.
        if (prepared && !prepared->stored.empty()) {
            if (auto out = serve_stored(prepared->stored, prepared->stored_edited,
                    prepared->stored_light_full)) {
                LOG_TRACE(Chunk, "chunk ({}, {}) served from the region", cx, cz);
                return std::move(*out);
            }
            LOG_WARN(Chunk, "trf decode ({}, {}) failed, regenerating", cx, cz);
        }

        // A worker that asked the region and found nothing usable leaves the load here only
        // for the paths that never had a job.
        const bool store_checked = prepared && prepared->store_checked;
        if (store_ != nullptr && !store_checked) {
            std::vector<std::byte> stored;
            const auto store_started = std::chrono::steady_clock::now();
            const auto loaded = store_->load_chunk(cx, cz, stored);
            stages.store += since(store_started);
            if (!loaded) {
                // A missing or damaged chunk is local; an I/O error means the whole region
                // is unreachable, which is persistence gone rather than one chunk.
                if (loaded.error().code == terila::world::trf::TrfErrorCode::Io) {
                    LOG_CRITICAL(Chunk, "trf load ({}, {}) hit an I/O error: {} ({})", cx, cz,
                        terila::world::trf::to_string(loaded.error().code),
                        loaded.error().detail);
                }
                else if (loaded.error().code != terila::world::trf::TrfErrorCode::NotFound) {
                    LOG_WARN(Chunk, "trf load ({}, {}) failed: {} ({})", cx, cz,
                        terila::world::trf::to_string(loaded.error().code),
                        loaded.error().detail);
                }
            }
            else if (loaded->present) {
                // A column saved before any edit is exactly what the generator produces, so its
                // bytes go out as they are. Regenerating the baseline only to find no
                // difference is what made a revisit cost as much as the first visit.
                const bool pristine = !loaded->edited && loaded->light_full &&
                    !world_.chunk_modified(cx, cz, dimension_);
                // A save from before the wire layout was tagged can still hold a section
                // container the client cannot walk, so it is decoded once to prove its
                // layout; a stale payload is generated again instead of streamed.
                const bool usable = pristine && (loaded->wire_current ||
                    terila::world::decode::validates_wire(
                        reinterpret_cast<const std::uint8_t*>(stored.data()),
                        stored.size(), terrain_->section_count()));
                if (usable) {
                    LOG_TRACE(Chunk, "chunk ({}, {}) streamed from the region", cx, cz);
                    return std::vector<std::uint8_t>(
                        reinterpret_cast<const std::uint8_t*>(stored.data()),
                        reinterpret_cast<const std::uint8_t*>(stored.data()) + stored.size());
                }
                if (pristine) {
                    LOG_DEBUG(Chunk, "chunk ({}, {}) in an older wire layout, regenerating",
                        cx, cz);
                }
                else {
                    if (auto out = serve_stored(stored, loaded->edited,
                            loaded->light_full)) {
                        return std::move(*out);
                    }
                    LOG_WARN(Chunk, "trf decode ({}, {}) failed, regenerating", cx, cz);
                }
            }
        }

        auto taken = take();
        auto chunk = std::move(taken.chunk);

        // No stored copy exists, so this column may carry edits that were never written:
        // applying and relighting here is what keeps them visible. A plain column is
        // deterministic, so it is cached rather than written back on every visit.
        if (world_.chunk_modified(cx, cz, dimension_)) {
            const auto overlay_started = std::chrono::steady_clock::now();
            world_.apply(chunk, air_state_, dimension_);
            stages.overlay += since(overlay_started);
            const auto relight_started = std::chrono::steady_clock::now();
            relight_chunk(chunk);
            stages.relight += since(relight_started);
            const auto encode_started = std::chrono::steady_clock::now();
            auto out = terila::world::encode::encode(chunk);
            stages.encode += since(encode_started);
            cache.put(std::move(chunk), out);
            queue_persist(cx, cz, out, true, dimension_);
            return out;
        }

        std::vector<std::uint8_t> out;
        if (taken.encoded.empty()) {
            const auto encode_started = std::chrono::steady_clock::now();
            out = terila::world::encode::encode(chunk);
            stages.encode += since(encode_started);
        }
        else {
            // The worker encoded this column on its way out of the generator.
            out = std::move(taken.encoded);
        }
        // A pristine column never changes, so writing it once is what turns the next join
        // into a region read instead of another generation.
        queue_persist(cx, cz, out, false, dimension_);
        // The cache takes its own copy: the payload returned here is the one being sent.
        cache.put(std::move(chunk), out);
        return out;
    }

    // Only what this connection already holds is answered here. The region is a worker's
    // question now: asking it on the io thread put a file read in front of every other
    // player's packets, which is exactly what the pool exists to avoid.
    bool Connection::chunk_in_memory(std::int32_t cx, std::int32_t cz) {
        for (const auto& save : pending_saves_) {
            if (save.x == cx && save.z == cz && save.dimension == dimension_) {
                return true;
            }
        }
        return terila::world::WorldContext::shared().chunks(dimension_).find(cx, cz) != nullptr;
    }

    // A freshly generated chunk is deterministic, so it is safe to write it back after
    // it has been streamed: the tick drains this queue instead of the send path.
    void Connection::queue_persist(std::int32_t cx, std::int32_t cz,
        const std::vector<std::uint8_t>& encoded, bool edited,
        terila::world::DimensionKind kind) {
        // A build can finish after the player stepped into another dimension, so the store is
        // taken from the column's own dimension instead of the current one.
        auto* store = stores_[static_cast<std::size_t>(terila::world::dimension_index(kind))];
        if (store == nullptr || encoded.empty()) {
            return;
        }
        // A save queue that cannot keep up with exploration would hold the whole world in
        // memory; the newest copy of a column is the one worth writing. A pristine column
        // gives way first — the generator answers it again — then a copy the writer already
        // owns, whose bytes are safe on its queue. Only edits the writer has not seen yet
        // are precious, and when the queue is nothing but those an unedited newcomer is the
        // one that goes instead of an edit that is still waiting.
        while (pending_saves_.size() >= network_config().max_pending_saves) {
            const auto victim = std::find_if(pending_saves_.begin(), pending_saves_.end(),
                [](const PendingSave& save) { return !save.edited || save.handed_off; });
            if (victim == pending_saves_.end()) {
                if (!edited) {
                    return;
                }
                break;
            }
            pending_saves_.erase(victim);
        }
        pending_saves_.push_back(PendingSave{ cx, cz,
            std::make_shared<const std::vector<std::uint8_t>>(encoded), edited, kind, false,
            0 });
    }

    // Handing a column to the writer is the whole io thread cost of a save now: the record
    // append, its CRC, the compression and the stream flush run on the writer's thread.
    std::size_t Connection::flush_pending_saves(std::size_t budget) {
        auto& writer = terila::world::trf::PersistWriter::shared();
        std::size_t handed = 0;
        for (auto& save : pending_saves_) {
            if (save.handed_off || save.bytes == nullptr) {
                continue;
            }
            if (handed >= budget) {
                break;
            }
            auto* store = stores_[static_cast<std::size_t>(
                terila::world::dimension_index(save.dimension))];
            save.sequence = writer.enqueue(store, save.x, save.z,
                terila::world::trf::chunk_flags(save.edited, true, true), save.bytes,
                save.edited);
            save.handed_off = true;
            ++handed;
        }

        // A column leaves this queue when its write landed, or when the writer dropped it
        // because nobody had edited it; either way it is no longer the newest copy here.
        while (!pending_saves_.empty()) {
            const auto& front = pending_saves_.front();
            if (!front.handed_off || writer.pending(front.sequence)) {
                break;
            }
            pending_saves_.pop_front();
        }
        return handed;
    }

    // What is left of the io thread's share of a save is the hand-over, so the tick reports
    // that: how many columns went to the writer, what it cost, what building an edited column
    // cost, and how deep the writer's queue still is.
    void Connection::tick_persist(std::size_t budget) {
        const auto edit_time = std::exchange(edit_build_time_, std::chrono::microseconds{});
        if (pending_saves_.empty() && edit_time.count() == 0) {
            return;
        }

        auto& writer = terila::world::trf::PersistWriter::shared();
        const auto handoff_started = std::chrono::steady_clock::now();
        const auto handed = flush_pending_saves(budget);
        const auto handoff_time = since(handoff_started);

        LOG_DEBUG(Chunk, "persist: {} columns handed to the writer, {} us handing off, {} us "
            "building edited columns, {} here, {} writing, {} dropped", handed,
            handoff_time.count(), edit_time.count(), pending_saves_.size(), writer.depth(),
            writer.dropped());
    }

    // The generator lit the world before any block was touched. Encoding an edited chunk as
    // it is therefore carries the old light: a block that was dug out keeps the darkness it
    // had while it was solid, which reads as a black hole in the terrain. Re-running the
    // light engine over the overlay puts the sun back into every hole and shadow under every
    // block the player placed.
    void Connection::relight_chunk(terila::world::Chunk& chunk) {
        // The engine reads 15 blocks past the border, so the neighbouring columns are
        // generated once and sampled with the overlay on top of them. The session's cache
        // usually holds them already.
        std::unordered_map<std::uint64_t, terila::world::Chunk> neighbours;
        const auto chunk_for = [&](std::int32_t cx, std::int32_t cz) -> const terila::world::Chunk& {
            if (cx == chunk.x && cz == chunk.z) {
                return chunk;
            }
            const auto key = terila::world::BlockWorld::chunk_key(cx, cz);
            const auto found = neighbours.find(key);
            if (found != neighbours.end()) {
                return found->second;
            }
            if (const auto* cached =
                terila::world::WorldContext::shared().chunks(dimension_).find(cx, cz)) {
                return neighbours.emplace(key, cached->copy_chunk()).first->second;
            }
            return neighbours.emplace(key, terrain_->generate(cx, cz)).first->second;
        };

        terila::world::relight_column(chunk, *terrain_, dimension_, air_state_, world_,
            chunk_for);
        LOG_TRACE(Chunk, "relit chunk ({}, {}) with {} edits", chunk.x, chunk.z,
            world_.modified_count(chunk.x, chunk.z, dimension_));
    }

    // An edit only exists in BlockWorld until the affected chunk is re-encoded and
    // written back, so every block change queues its chunk immediately.
    void Connection::persist_block_change(const terila::world::BlockPos& target) {
        persist_chunk_edits_soon(chunk_coordinate(target.x), chunk_coordinate(target.z));
    }

    // The same save, addressed by column: the block simulation moves several cells of one
    // column in a tick, and re-encoding it once per cascade is what keeps that affordable.
    void Connection::persist_chunk_edits(std::int32_t cx, std::int32_t cz) {
        // The column changed, so the shared copy no longer matches what this player holds.
        terila::world::WorldContext::shared().chunks(dimension_).erase(cx, cz);
        if (store_ == nullptr) {
            return;
        }

        init_terrain();
        const auto build_started = std::chrono::steady_clock::now();
        auto chunk = terrain_->generate(cx, cz);
        world_.apply(chunk, air_state_, dimension_);
        relight_chunk(chunk);
        auto encoded = terila::world::encode::encode(chunk);
        edit_build_time_ += since(build_started);
        LOG_DEBUG(Chunk, "queued chunk ({}, {}) with {} edits total", cx, cz,
            world_.modified_count(cx, cz, dimension_));
        // Queued instead of written here: a region write inside the click handler stalls
        // every other player on the io thread.
        queue_persist(cx, cz, encoded, true, dimension_);
    }

    // A block change is the hot path, and rebuilding its column generates that column,
    // relights it and encodes it. None of that has to be done before the packet handler
    // returns, so it runs on a worker and the payload joins the save queue when it ends.
    void Connection::persist_chunk_edits_soon(std::int32_t cx, std::int32_t cz) {
        // The column changed, so the shared copy no longer matches what this player holds.
        terila::world::WorldContext::shared().chunks(dimension_).erase(cx, cz);
        if (store_ == nullptr) {
            return;
        }
        init_terrain();
        // A build that is already running notices the newer overlay through its version and
        // starts again, so a second job for the same column would only duplicate the work.
        if (edit_builds_.find(chunk_key(cx, cz)) != edit_builds_.end()) {
            return;
        }
        start_edit_build(cx, cz, dimension_);
    }

    // The worker gets a copy of the nine columns' edits: reading the session's overlay from
    // there would race the io thread that keeps writing it.
    void Connection::start_edit_build(std::int32_t cx, std::int32_t cz,
        terila::world::DimensionKind kind) {
        auto& generator = terila::world::WorldContext::shared().generator(kind);
        if (!generator.ready()) {
            LOG_WARN(Chunk, "no {} generator to rebuild chunk ({}, {}) in",
                terila::world::worldgen::dimension_name(kind), cx, cz);
            return;
        }

        auto edits = terila::world::collect_edits(world_, cx, cz, kind);
        const auto version = edits.version;
        const auto edit_count = edits.cells.size();
        const auto key = chunk_key(cx, cz);
        auto& jobs = terila::world::ChunkJobs::shared();
        edit_builds_[key] = EditBuild{
            jobs.prepare_edited(kind, &generator, cx, cz, std::move(edits), air_state_,
                edit_completion(key),
                [alive = chunk_work_alive_] {
                    return !alive->load(std::memory_order_relaxed);
                }),
            version, kind };
        LOG_DEBUG(Chunk, "building chunk ({}, {}) with {} edits on a worker", cx, cz, edit_count);
    }

    void Connection::finish_edit_build(std::uint64_t key) {
        const auto found = edit_builds_.find(key);
        if (found == edit_builds_.end()) {
            return;
        }
        auto build = std::move(found->second);
        edit_builds_.erase(found);

        const auto cx = static_cast<std::int32_t>(key >> 32);
        const auto cz = static_cast<std::int32_t>(key & 0xFFFFFFFFu);
        auto prepared = build.result.get();
        // An edit landed while the worker was running, so its answer describes an older
        // overlay: it is dropped and the column is built again from what the overlay holds.
        if (world_.version(cx, cz, build.dimension) != build.version) {
            start_edit_build(cx, cz, build.dimension);
            return;
        }
        if (!prepared.encoded.empty()) {
            queue_persist(cx, cz, prepared.encoded, true, build.dimension);
        }
    }

    // A finished build resumes on the io thread, where the save queue lives.
    std::function<void()> Connection::edit_completion(std::uint64_t key) {
        auto executor = socket_.get_executor();
        const std::weak_ptr<Connection> weak = weak_from_this();
        return [executor = std::move(executor), weak, key]() mutable {
            asio::post(executor, [weak, key] {
                if (const auto self = weak.lock()) {
                    self->finish_edit_build(key);
                }
            });
        };
    }

    // Writes what this player's dimension holds: first the columns the overlay edited, then
    // whatever is still queued. A column whose entry the queue dropped is still edited in
    // memory, so the overlay walk is what makes the save complete.
    bool Connection::save_world() {
        if (store_ == nullptr) {
            return false;
        }
        for (const auto& [cx, cz] : world_.modified_columns(dimension_)) {
            persist_chunk_edits(cx, cz);
        }
        flush_pending_saves(pending_saves_.size());
        // /save-all promises the bytes are on disk when it returns, so it waits for the
        // writer instead of only for the queue in front of it.
        terila::world::trf::PersistWriter::shared().drain();
        return true;
    }

    bool Connection::flush_stores() {
        bool ok = true;
        for (auto* store : stores_) {
            if (store == nullptr) {
                continue;
            }
            if (auto flushed = store->flush(); !flushed) {
                LOG_WARN(Chunk, "flushing region metadata failed: {}", flushed.error().detail);
                ok = false;
            }
        }
        return ok;
    }

    void Connection::queue_chunk_area(std::int32_t center_cx, std::int32_t center_cz,
        std::int32_t dir_x, std::int32_t dir_z) {
        // Rings go outwards, so the ground under the player arrives first. Inside one ring the
        // half the player is moving into goes first: the corner of a ring can wait, the column
        // he is about to fly over cannot.
        std::vector<ChunkPos> ring_cells;
        ring_cells.reserve(static_cast<std::size_t>(view_distance_ + 2) *
            static_cast<std::size_t>(view_distance_ + 2) * 4);
        for (int ring = 0; ring <= view_distance_ + 1; ++ring) {
            ring_cells.clear();
            for (int dz = -ring; dz <= ring; ++dz) {
                for (int dx = -ring; dx <= ring; ++dx) {
                    if (ring > 0 && std::max(std::abs(dx), std::abs(dz)) != ring) continue;
                    if (!in_view_distance(dx, dz, view_distance_)) continue;
                    ring_cells.push_back(ChunkPos{ center_cx + dx, center_cz + dz });
                }
            }
            if (dir_x != 0 || dir_z != 0) {
                // The dot product with the direction of travel: a chunk ahead scores high, one
                // behind low, and the sides stay in the order the ring walked them.
                std::stable_sort(ring_cells.begin(), ring_cells.end(),
                    [dir_x, dir_z, center_cx, center_cz](const ChunkPos& a, const ChunkPos& b) {
                        const auto ahead = [&](const ChunkPos& pos) {
                            return (pos.x - center_cx) * dir_x + (pos.z - center_cz) * dir_z;
                        };
                        return ahead(a) > ahead(b);
                    });
            }
            for (const ChunkPos& pos : ring_cells) {
                if (!sent_chunks_.insert(chunk_key(pos.x, pos.z)).second) continue;
                pending_chunks_.push_back(pos);
            }
        }

        LOG_DEBUG(Chunk, "chunks queued around ({}, {}): {} waiting", center_cx, center_cz,
            pending_chunks_.size());
        pump_chunks();
    }

    // Chunks left behind are forgotten so they are streamed again on the way back. A chunk
    // still waiting for a worker is taken out of the queue in the same walk: the queue is how
    // far the stream has got, not a list of everything the player once stood near.
    void Connection::forget_far_chunks(std::int32_t center_cx, std::int32_t center_cz) {
        for (auto it = sent_chunks_.begin(); it != sent_chunks_.end();) {
            const auto cx = static_cast<std::int32_t>(*it >> 32);
            const auto cz = static_cast<std::int32_t>(*it & 0xFFFFFFFFu);
            if (!in_view_distance(cx - center_cx, cz - center_cz, view_distance_)) {
                it = sent_chunks_.erase(it);
            }
            else {
                ++it;
            }
        }
        pending_chunks_.erase(std::remove_if(pending_chunks_.begin(), pending_chunks_.end(),
            [center_cx, center_cz, view = view_distance_](const ChunkPos& pos) {
                return !in_view_distance(pos.x - center_cx, pos.z - center_cz, view);
            }), pending_chunks_.end());
    }

    // Streaming a chunk area is a coroutine. The batch it is in the middle of is its own
    // local state, so when the socket falls behind the stream pauses instead of tearing a
    // half sent batch down, and the next tick picks up exactly where it stopped.
    terila::async::Task<void> Connection::stream_chunks() {
        // The workers generate on the shared generator, so it has to exist before the first
        // batch is handed out: init() is idempotent and this is the only caller that runs it
        // off the chunk path.
        init_terrain();

        // A dimension change bumps the epoch: the batch below was generated for the world
        // the player has already left, so it is dropped instead of streamed over the new one.
        const std::uint32_t epoch = chunk_epoch_;
        const NetworkConfig& network = network_config();

        while (!pending_chunks_.empty()) {
            if (epoch != chunk_epoch_) {
                co_return;
            }
            if (write_queue_.size() >= network.max_write_queue) {
                co_await terila::async::Yield{};
                continue;
            }

            // Generation and encoding are the expensive half of streaming and both are pure,
            // so a whole batch is handed to the workers at once. The frames below are still
            // produced in queue order, which keeps the ring order the client sees, and a
            // chunk that is not ready yet yields instead of stalling the io thread that
            // every other player's packets arrive on.
            std::vector<ChunkPos> batch;
            batch.reserve(network.chunks_per_batch);
            while (!pending_chunks_.empty() &&
                batch.size() < network.chunks_per_batch) {
                batch.push_back(pending_chunks_.front());
                pending_chunks_.pop_front();
            }

            chunk_stages_.reset();
            int slow_columns = 0;

            auto& jobs = terila::world::ChunkJobs::shared();
            const auto wake = chunk_completion();
            // A column this connection already holds needs no worker at all. Everything
            // else is handed over, the columns the region can answer included, so the io
            // thread builds frames instead of waiting on the disk.
            std::vector<std::future<terila::world::PreparedChunk>> prepared(batch.size());
            for (std::size_t i = 0; i < batch.size(); ++i) {
                if (chunk_in_memory(batch[i].x, batch[i].z)) {
                    continue;
                }
                prepared[i] = jobs.prepare_column(dimension_, store_, batch[i].x, batch[i].z,
                    world_.chunk_modified(batch[i].x, batch[i].z, dimension_), wake,
                    [alive = chunk_work_alive_] {
                        return !alive->load(std::memory_order_relaxed);
                    });
            }
            int resident = 0;
            for (const auto& job : prepared) {
                if (!job.valid()) {
                    ++resident;
                }
            }

            std::vector<std::uint8_t> out;
            if (!terila::protocol::write_chunk_batch_start(out)) {
                co_return;
            }
            send(std::move(out));

            // Several chunk packets share one write: each one is already framed, so they
            // can sit in the same buffer and cost a single syscall instead of one per
            // chunk.
            std::vector<std::uint8_t> group;
            int count = 0;
            // The chunk_at half of the batch is the io thread's own work — the overlay and
            // the light engine, plus any store read no worker made — so its total is what
            // the batch costs before the socket sees it.
            std::chrono::microseconds chunk_at_time{ 0 };
            int stored = 0;
            for (std::size_t i = 0; i < batch.size(); ++i) {
                std::vector<std::uint8_t> payload;
                if (prepared[i].valid()) {
                    while (prepared[i].wait_for(std::chrono::seconds(0)) !=
                        std::future_status::ready) {
                        co_await terila::async::Yield{};
                    }
                    if (epoch != chunk_epoch_) {
                        co_return;
                    }
                    // Only the call itself is measured: the wait above belongs to the
                    // worker's work, not to the io thread's batch.
                    auto column = prepared[i].get();
                    if (column.source == terila::world::ColumnSource::Stored) {
                        ++stored;
                    }
                    const auto chunk_started = std::chrono::steady_clock::now();
                    payload = chunk_at(batch[i].x, batch[i].z, std::move(column));
                    const auto column_time = since(chunk_started);
                    chunk_at_time += column_time;
                    if (column_time > kSlowColumnBudget) {
                        ++slow_columns;
                    }
                }
                else {
                    const auto chunk_started = std::chrono::steady_clock::now();
                    payload = chunk_at(batch[i].x, batch[i].z);
                    const auto column_time = since(chunk_started);
                    chunk_at_time += column_time;
                    if (column_time > kSlowColumnBudget) {
                        ++slow_columns;
                    }
                }
                if (payload.empty()) {
                    // A frame with no chunk body is not decodable on the client; leaving the
                    // column out is a hole it can refill, a truncated packet is a disconnect.
                    LOG_ERROR(Chunk, "chunk ({}, {}) encoded to no bytes, not sent",
                        batch[i].x, batch[i].z);
                    continue;
                }
                if (!terila::protocol::write_chunk_data(group, payload)) {
                    co_return;
                }
                ++count;

                if (group.size() >= network_config().chunk_group_bytes ||
                    write_queue_.size() >= network_config().max_write_queue) {
                    send(std::move(group));
                    group.clear();
                }

                // A busy socket is the moment to hand the frame back and let the write
                // completion drive the rest.
                if (write_queue_.size() >= network_config().max_write_queue) {
                    co_await terila::async::Yield{};
                }
            }
            if (!group.empty()) {
                send(std::move(group));
            }

            std::vector<std::uint8_t> finished;
            if (!terila::protocol::write_chunk_batch_finished(finished, count)) {
                co_return;
            }
            send(std::move(finished));

            LOG_DEBUG(Chunk, "chunk batch sent: {} chunks ({} from the region, {} already "
                "held), {} waiting, {} us in chunk_at (store {}, decode {}, generate {}, "
                "overlay {}, relight {}, encode {}), {} columns over 2 ms", count, stored,
                resident, pending_chunks_.size(), chunk_at_time.count(),
                chunk_stages_.store.count(), chunk_stages_.decode.count(),
                chunk_stages_.generate.count(), chunk_stages_.overlay.count(),
                chunk_stages_.relight.count(), chunk_stages_.encode.count(), slow_columns);
            co_await terila::async::Yield{};
        }
    }

    // A worker that finishes posts this back to the connection's executor: the stream is
    // resumed immediately instead of waiting for the next tick or the next write completion
    // to poll the future it is parked on.
    std::function<void()> Connection::chunk_completion() {
        auto executor = socket_.get_executor();
        const std::weak_ptr<Connection> weak = weak_from_this();
        return [executor = std::move(executor), weak]() mutable {
            asio::post(executor, [weak] {
                if (const auto self = weak.lock()) {
                    self->pump_chunks();
                }
            });
        };
    }

    void Connection::report_chunk_stream_failure() {
        try {
            chunk_stream_.rethrow_if_failed();
        }
        catch (const std::exception& error) {
            LOG_ERROR(Chunk, "chunk stream stopped: {}", error.what());
        }
        catch (...) {
            LOG_ERROR(Chunk, "chunk stream stopped with an unknown failure");
        }
    }

    void Connection::pump_chunks() {
        // A running stream owns its batch: the chunks it already took out of the queue are
        // not visible in pending_chunks_, so resuming it must not depend on the queue. This
        // is what used to leave the last batch of a view distance half sent, with the
        // client showing an endless "Loading terrain".
        if (!chunk_stream_.finished()) {
            chunk_stream_.resume();
            if (chunk_stream_.finished()) {
                report_chunk_stream_failure();
            }
            return;
        }
        // Nothing queued: do not build a coroutine frame only to have it return at once,
        // because this runs after every completed write.
        if (pending_chunks_.empty()) {
            return;
        }
        chunk_stream_.restart(stream_chunks());
        chunk_stream_.resume();
    }

    void Connection::update_player_chunk(double x, double z) {
        if (!std::isfinite(x) || !std::isfinite(z)) {
            LOG_WARN(Network, "non-finite chunk position ({}, {}) ignored", x, z);
            return;
        }
        const auto cx = chunk_coordinate(x);
        const auto cz = chunk_coordinate(z);
        if (cx == center_cx_ && cz == center_cz_) {
            return;
        }

        // The step the player just took is the direction the stream should lead him into.
        const std::int32_t dir_x = std::clamp(cx - center_cx_, -1, 1);
        const std::int32_t dir_z = std::clamp(cz - center_cz_, -1, 1);
        center_cx_ = cx;
        center_cz_ = cz;
        LOG_TRACE(Network, "chunk center moved to ({}, {})", cx, cz);

        std::vector<std::uint8_t> out;  
        if (terila::protocol::write_set_center_chunk(out, cx, cz)) {
            send(out);
        }

        forget_far_chunks(cx, cz);
        queue_chunk_area(cx, cz, dir_x, dir_z);
    }

    // Stepping into another dimension replaces the whole world the client holds. The move
    // reopens the region files of that dimension, drops every column the old one streamed and
    // starts the view distance again from the new generator; an unfinished batch of the old
    // world is left to the epoch guard in stream_chunks.
    bool Connection::enter_dimension(terila::world::DimensionKind kind, double x, double y,
        double z, float yaw, float pitch) {
        using terila::world::dimension_index;

        if (state_ != State::Play || closed_ || kind == dimension_ ||
            !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            return false;
        }
        x = clamp_world_coord(x);
        z = clamp_world_coord(z);

        const auto previous = dimension_;
        dimension_ = kind;
        store_ = stores_[static_cast<std::size_t>(dimension_index(kind))];
        terrain_ = &terila::world::WorldContext::shared().generator(kind);
        // The new dimension resolves its own ids and sea level; the old world's are not
        // valid here.
        terrain_ready_ = false;
        init_terrain();

        if (terrain_ == nullptr || !terrain_->ready()) {
            // Nothing to stand on: the player stays where he is rather than dropping into an
            // empty world.
            dimension_ = previous;
            store_ = stores_[static_cast<std::size_t>(dimension_index(previous))];
            terrain_ = &terila::world::WorldContext::shared().generator(previous);
            terrain_ready_ = false;
            init_terrain();
            return false;
        }

        ++chunk_epoch_;
        pending_chunks_.clear();
        sent_chunks_.clear();
        known_entities_.clear();
        known_drops_.clear();
        abort_breaking();

        player_x_ = x;
        player_y_ = y;
        player_z_ = z;
        yaw_ = yaw;
        pitch_ = pitch;

        std::vector<std::uint8_t> out;
        const auto name = terila::world::worldgen::dimension_name(kind);
        if (!terila::protocol::write_respawn(out, name, static_cast<std::int64_t>(world_seed_),
                static_cast<std::uint8_t>(gamemode_), sea_level_,
                terila::world::worldgen::dimension_type_id(kind))) {
            return false;
        }
        send(out);

        // Every respawn has to be followed by "start waiting for chunks". Without it the
        // client keeps its "Loading terrain" screen up until its own thirty second timeout,
        // even though the new world is already streaming.
        out.clear();
        if (terila::protocol::write_game_event(out, 13, 0.0f)) {
            send(out);
        }
        send_health();

        out.clear();
        if (terila::protocol::write_player_position(out, next_teleport_id_++, x, y, z,
                0.0, 0.0, 0.0, yaw, pitch)) {
            send(out);
        }

        if (hub_) {
            hub_->move(entity_id_, PlayerHub::Position{ x, y, z, yaw, pitch, kind });
        }

        // The client threw its world away with the respawn packet, so every column is
        // streamed again even though the centre may not have moved in chunk coordinates.
        center_cx_ = chunk_coordinate(x);
        center_cz_ = chunk_coordinate(z);
        out.clear();
        if (terila::protocol::write_set_center_chunk(out, center_cx_, center_cz_)) {
            send(out);
        }
        queue_chunk_area(center_cx_, center_cz_);

        LOG_INFO(Network, "{} entered {} at ({:.1f}, {:.1f}, {:.1f})", username_, name, x, y, z);
        return true;
    }

} // namespace terila::network
