#pragma once

// A region write is a record append, its CRC, an optional compression and a stream flush, and
// it happens for every column a player explores or edits. Doing that on the io thread put the
// work in front of everybody else's packets. One writer thread keeps the order the io thread
// produced, so the newest copy of a column is always the one that lands last.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace terila::world::trf {

    class ChunkStore;

    class PersistWriter {
    public:
        static PersistWriter& shared();

        // Queued and written on the writer thread; the caller keeps the sequence number so it
        // can tell when the payload reached the disk.
        std::uint64_t enqueue(ChunkStore* store, std::int32_t cx, std::int32_t cz,
            std::uint8_t flags, std::shared_ptr<const std::vector<std::uint8_t>> bytes,
            bool edited);

        // The highest sequence number whose write finished. The queue is FIFO, so everything
        // below it is on disk.
        std::uint64_t completed() const noexcept;

        // True while the payload is still queued or being written. A column the writer dropped
        // answers false, which is how the io thread forgets it without claiming it was saved.
        bool pending(std::uint64_t sequence) const;

        // Waits until everything queued before the call is written: /save-all, a logout and
        // the server's own shutdown promise the bytes are already there when they return.
        void drain();

        // Drains and ends the thread. The stores are closed afterwards, so nothing may be left
        // pointing at them.
        void stop();

        std::size_t depth() const noexcept;
        std::size_t dropped() const noexcept;

        PersistWriter(const PersistWriter&) = delete;
        PersistWriter& operator=(const PersistWriter&) = delete;

    private:
        struct Entry {
            ChunkStore* store = nullptr;
            std::int32_t cx = 0;
            std::int32_t cz = 0;
            std::uint8_t flags = 0;
            bool edited = false;
            std::uint64_t sequence = 0;
            std::shared_ptr<const std::vector<std::uint8_t>> bytes;
        };

        PersistWriter();
        ~PersistWriter();

        void work();
        // Returns true when the payload reached the region file, false when the write failed.
        // A failure is logged but the entry is still acknowledged so drain() never blocks on
        // a permanently failed write; callers can check failed_count() to detect data loss.
        bool write(const Entry& entry);

        // A queue of whole chunk payloads: past this many the oldest untouched column gives
        // way, because a column that was never edited is the generator's answer again.
        static constexpr std::size_t kMaxQueued = 512;

        mutable std::mutex mutex_;
        std::condition_variable wake_;
        std::condition_variable done_;
        std::deque<Entry> queue_;
        std::uint64_t next_sequence_ = 1;
        // The sequence the writer thread took off the front and is writing right now, so the
        // drop rule can leave it alone and the writer can pop_front instead of scanning.
        std::uint64_t in_flight_ = 0;
        // Read without the lock on the io thread's per-tick pending() check, so the common
        // case costs one atomic load instead of taking the queue lock every tick.
        mutable std::atomic<std::uint64_t> completed_{ 0 };
        // High-water mark of sequences whose write failed. Sequences are processed FIFO, so
        // a high-water mark is sufficient: anything at or below it is no longer pending.
        mutable std::atomic<std::uint64_t> failed_{ 0 };
        // Number of failed writes, for callers that need to know data was lost.
        std::size_t failed_count_ = 0;
        std::size_t dropped_ = 0;
        bool stopping_ = false;
        std::thread worker_;

        // Number of entries whose write failed since the writer started.
        std::size_t failed_count() const noexcept;
    };

} // namespace terila::world::trf
