#include "world/chunk_jobs.hpp"

#include "log/logger.hpp"
#include "world/chunk_decoder.hpp"
#include "world/chunk_encoder.hpp"
#include "world/trf/trf_store.hpp"
#include "world/villages.hpp"
#include "world/world_context.hpp"
#include "world/worldgen/dimension.hpp"

#include <algorithm>
#include <utility>

namespace terila::world {

    namespace {

        // Used when the runtime config does not name a worker count: one core stays with the
        // io thread, and two workers keep a batch from being serialised.
        unsigned default_worker_count() {
            const unsigned hardware = std::thread::hardware_concurrency();
            return std::clamp(hardware == 0 ? 2u : hardware - 1, 2u, 8u);
        }

        // Written once by set_thread_limit before the pool is constructed; a config that
        // leaves it at zero keeps the count derived from the machine.
        unsigned thread_limit = 0;

    } // namespace

    void ChunkJobs::set_thread_limit(unsigned threads) noexcept {
        thread_limit = std::clamp(threads, 1u, 64u);
    }

    ChunkJobs& ChunkJobs::shared() {
        static ChunkJobs jobs;
        return jobs;
    }

    ChunkJobs::ChunkJobs() {
        const unsigned count = thread_limit != 0 ? thread_limit : default_worker_count();
        workers_.reserve(count);
        for (unsigned i = 0; i < count; ++i) {
            workers_.emplace_back([this] { work(); });
        }
    }

    ChunkJobs::~ChunkJobs() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        for (auto& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

    namespace {

        // The region is the newest copy only for a column this session never edited, so it
        // is asked before the generator runs. A column the overlay holds edits for is never
        // answered from disk: those edits are newer than the stored bytes.
        PreparedChunk build_column(DimensionKind kind, trf::ChunkStore* store,
            std::int32_t cx, std::int32_t cz, bool column_modified) {
            PreparedChunk prepared;
            prepared.store_checked = store != nullptr && !column_modified;
            if (prepared.store_checked) {
                std::vector<std::byte> stored;
                const auto loaded = store->load_chunk(cx, cz, stored);
                if (!loaded) {
                    // A missing or damaged chunk is local; an I/O error means the whole
                    // region is unreachable, which is persistence gone rather than one
                    // chunk.
                    if (loaded.error().code == trf::TrfErrorCode::Io) {
                        LOG_CRITICAL(Chunk, "trf load ({}, {}) hit an I/O error: {} ({})", cx,
                            cz, trf::to_string(loaded.error().code), loaded.error().detail);
                    }
                    else if (loaded.error().code != trf::TrfErrorCode::NotFound) {
                        LOG_WARN(Chunk, "trf load ({}, {}) failed: {} ({})", cx, cz,
                            trf::to_string(loaded.error().code), loaded.error().detail);
                    }
                }
                else if (loaded->present && !loaded->tombstone && !loaded->edited &&
                    loaded->light_full) {
                    // A save from before the wire layout was tagged is decoded once: a
                    // payload in another layout cannot go to the client, so the column is
                    // generated again in the current layout instead.
                    const int sections = terila::world::worldgen::dimension_type_of(kind)
                        .height / 16;
                    const bool usable = loaded->wire_current ||
                        decode::validates_wire(
                            reinterpret_cast<const std::uint8_t*>(stored.data()),
                            stored.size(), sections);
                    if (usable) {
                        // A column saved before any edit is exactly what the generator
                        // produces, so its bytes go out as they are instead of being decoded,
                        // diffed and encoded again.
                        prepared.source = ColumnSource::Stored;
                        prepared.encoded.assign(
                            reinterpret_cast<const std::uint8_t*>(stored.data()),
                            reinterpret_cast<const std::uint8_t*>(stored.data()) + stored.size());
                        return prepared;
                    }
                    LOG_DEBUG(Chunk, "stored column ({}, {}) uses an older wire layout, "
                        "regenerating", cx, cz);
                }
                else if (loaded->present && !loaded->tombstone &&
                    (loaded->edited || !loaded->light_full)) {
                    // The stored column carries edits or light the current rules did not
                    // compute, so it is not the generator's answer: the caller decodes it,
                    // diffs it against the generated baseline and relights what needs it.
                    // Hand over the bytes this worker already read instead of generating a
                    // pristine column that would overwrite them, plus the baseline the diff
                    // needs so the io thread does not generate either.
                    prepared.stored = std::move(stored);
                    prepared.stored_edited = loaded->edited;
                    prepared.stored_light_full = loaded->light_full;
                    prepared.chunk = WorldContext::shared().generator(kind).generate(cx, cz);
                    if (kind == DimensionKind::Overworld) {
                        VillageBook::shared().note_chunk(prepared.chunk);
                    }
                    return prepared;
                }
            }

            prepared.chunk = WorldContext::shared().generator(kind).generate(cx, cz);
            if (kind == DimensionKind::Overworld) {
                // The freshly built column is the only moment its blocks are guaranteed
                // pristine, so village points of interest are read off here once; a
                // column served from the region was already counted when it generated.
                VillageBook::shared().note_chunk(prepared.chunk);
            }
            prepared.encoded = encode::encode(prepared.chunk);
            return prepared;
        }

    } // namespace

    std::future<PreparedChunk> ChunkJobs::prepare(DimensionKind kind, std::int32_t cx,
        std::int32_t cz, std::function<void()> on_done, std::function<bool()> cancelled) {
        return prepare_column(kind, nullptr, cx, cz, false, std::move(on_done),
            std::move(cancelled));
    }

    std::future<PreparedChunk> ChunkJobs::prepare_column(DimensionKind kind,
        trf::ChunkStore* store, std::int32_t cx, std::int32_t cz, bool column_modified,
        std::function<void()> on_done, std::function<bool()> cancelled) {
        // The shared generator is read-only after its init(), the noise caches are
        // per-thread and a region locks the files it owns, so several columns are built side
        // by side safely.
        std::packaged_task<PreparedChunk()> task(
            [kind, store, cx, cz, column_modified, done = std::move(on_done),
                cancel = std::move(cancelled)]() mutable {
                try {
                    if (cancel && cancel()) {
                        // The stream that asked for this column is gone; the caller drops the
                        // result, so the work is skipped instead of spent. A task still wakes
                        // its stream, which keeps the one-call-per-task rule intact.
                        if (done) {
                            done();
                        }
                        return PreparedChunk{};
                    }
                    auto prepared = build_column(kind, store, cx, cz, column_modified);
                    if (done) {
                        done();
                    }
                    return prepared;
                }
                catch (...) {
                    // A column that failed must still wake its stream: a future nobody is
                    // woken for leaves the player waiting on a batch that never finishes.
                    if (done) {
                        done();
                    }
                    throw;
                }
            });

        auto done = task.get_future();
        {
            std::lock_guard lock(mutex_);
            queue_.push_back(std::move(task));
        }
        wake_.notify_one();
        return done;
    }

    std::future<PreparedChunk> ChunkJobs::prepare_edited(DimensionKind kind,
        WorldGenerator* generator, std::int32_t cx, std::int32_t cz, ColumnEdits edits,
        std::int32_t air_state, std::function<void()> on_done,
        std::function<bool()> cancelled) {
        std::packaged_task<PreparedChunk()> task(
            [kind, generator, cx, cz, edits = std::move(edits), air_state,
                done = std::move(on_done), cancel = std::move(cancelled)]() mutable {
                try {
                    if (cancel && cancel()) {
                        if (done) {
                            done();
                        }
                        return PreparedChunk{};
                    }
                    PreparedChunk prepared;
                    prepared.chunk = build_edited_column(kind, *generator, cx, cz, edits,
                        air_state);
                    prepared.encoded = encode::encode(prepared.chunk);
                    prepared.source = ColumnSource::Edited;
                    if (done) {
                        done();
                    }
                    return prepared;
                }
                catch (...) {
                    // A build that failed must still wake its owner: a future nobody is
                    // woken for leaves the column unwritten without a word.
                    if (done) {
                        done();
                    }
                    throw;
                }
            });

        auto done = task.get_future();
        {
            std::lock_guard lock(mutex_);
            queue_.push_back(std::move(task));
        }
        wake_.notify_one();
        return done;
    }

    void ChunkJobs::work() {
        while (true) {
            std::packaged_task<PreparedChunk()> task;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (queue_.empty()) {
                    if (stopping_) {
                        return;
                    }
                    continue;
                }
                task = std::move(queue_.front());
                queue_.pop_front();
            }
            task();
        }
    }

} // namespace terila::world
