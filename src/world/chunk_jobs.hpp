#pragma once

// Streaming one view distance is over a thousand chunks and a single generate() call costs
// several milliseconds, so generating them one after another on the io thread is what makes
// a player stare at "Loading terrain" for ten seconds. A chunk is a pure function of the
// seed and its coordinate, so a batch can be produced on a small pool while the frames are
// still being built here.

#include "world/chunk.hpp"
#include "world/column_build.hpp"
#include "world/dimension_kind.hpp"
#include "world/world_generator.hpp"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

namespace terila::world {

    namespace trf {
        class ChunkStore;
    }

    // Where a prepared column came from: generated from the seed, or read out of the region
    // file because a previous run already wrote it.
    enum class ColumnSource {
        Generated,
        Stored,
        Edited,
    };

    // The payload a column streams, plus the generated copy when the caller still needs it.
    // Both answers are produced on a worker, so the io thread only does the per-player
    // bookkeeping.
    struct PreparedChunk {
        Chunk chunk;
        std::vector<std::uint8_t> encoded;
        ColumnSource source = ColumnSource::Generated;
        // True when the worker already asked the region about this column, which tells the
        // caller not to put that read back on the io thread.
        bool store_checked = false;
        // A column the region holds with edits or incomplete light cannot be streamed as
        // stored bytes: the caller still has to decode it, diff it against the generated
        // baseline in `chunk` and maybe relight. The worker carries the bytes it already
        // read plus the flags that decide which of those steps run, so the io thread does
        // not read the region a second time.
        std::vector<std::byte> stored;
        bool stored_edited = false;
        bool stored_light_full = false;
    };

    class ChunkJobs {
    public:
        static ChunkJobs& shared();

        // The worker count the pool starts with. Set once during startup, before the first
        // chunk is prepared; a pool that already exists keeps the threads it has.
        static void set_thread_limit(unsigned threads) noexcept;

        std::size_t threads() const noexcept { return workers_.size(); }

        // Generated and encoded off the calling thread; the result is ready in roughly the
        // cost of one chunk divided by the number of workers. `on_done` runs on the worker
        // the moment the task finishes, which is what lets a waiting stream wake up instead
        // of polling its future once a tick.
        // `cancelled` is asked once, on the worker, before the column is generated: a player
        // who logs out leaves a whole view distance queued, and generating it would only
        // hold up the next player's chunks.
        std::future<PreparedChunk> prepare(DimensionKind kind, std::int32_t cx, std::int32_t cz,
            std::function<void()> on_done = {}, std::function<bool()> cancelled = {});

        // The same work, except a column the region already holds comes back as its stored
        // bytes instead of a regeneration. `column_modified` is read on the io thread before
        // the job is handed out: a column the overlay edited must not be answered from disk,
        // because the stored copy is older than those edits.
        std::future<PreparedChunk> prepare_column(DimensionKind kind, trf::ChunkStore* store,
            std::int32_t cx, std::int32_t cz, bool column_modified,
            std::function<void()> on_done = {}, std::function<bool()> cancelled = {});

        // The whole build of an edited column: generate, apply the snapshot, relight, encode.
        // The edits travel by value because the worker may not read the overlay.
        std::future<PreparedChunk> prepare_edited(DimensionKind kind, WorldGenerator* generator,
            std::int32_t cx, std::int32_t cz, ColumnEdits edits, std::int32_t air_state,
            std::function<void()> on_done = {}, std::function<bool()> cancelled = {});

        ChunkJobs(const ChunkJobs&) = delete;
        ChunkJobs& operator=(const ChunkJobs&) = delete;

    private:
        ChunkJobs();
        ~ChunkJobs();

        void work();

        std::mutex mutex_;
        std::condition_variable wake_;
        std::deque<std::packaged_task<PreparedChunk()>> queue_;
        std::vector<std::thread> workers_;
        bool stopping_ = false;
    };

} // namespace terila::world
