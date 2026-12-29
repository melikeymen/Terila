#include "world/trf/persist_writer.hpp"

#include "log/logger.hpp"
#include "world/trf/trf_store.hpp"

#include <algorithm>
#include <span>
#include <utility>

namespace terila::world::trf {

    PersistWriter& PersistWriter::shared() {
        static PersistWriter writer;
        return writer;
    }

    PersistWriter::PersistWriter() : worker_([this] { work(); }) {}

    PersistWriter::~PersistWriter() {
        stop();
    }

    std::uint64_t PersistWriter::enqueue(ChunkStore* store, std::int32_t cx, std::int32_t cz,
        std::uint8_t flags, std::shared_ptr<const std::vector<std::uint8_t>> bytes,
        bool edited) {
        std::unique_lock lock(mutex_);
        // Exploration is the only thing that outruns the disk, and a column nobody edited is
        // worth less than the one a player changed: the oldest untouched copy gives way, and
        // an edited one is waited for instead of dropped.
        while (queue_.size() >= kMaxQueued) {
            const auto loose = std::find_if(queue_.begin(), queue_.end(), [this](const Entry& entry) {
                // The entry being written leaves the queue by pop_front, so it must stay
                // where it is even while the queue is over its limit.
                return !entry.edited && entry.sequence != in_flight_;
            });
            if (loose == queue_.end()) {
                done_.wait(lock, [this] { return queue_.size() < kMaxQueued || stopping_; });
                continue;
            }
            queue_.erase(loose);
            ++dropped_;
        }

        const auto sequence = next_sequence_++;
        queue_.push_back(Entry{ store, cx, cz, flags, edited, sequence, std::move(bytes) });
        lock.unlock();
        wake_.notify_one();
        return sequence;
    }

    std::uint64_t PersistWriter::completed() const noexcept {
        return completed_.load(std::memory_order_acquire);
    }

    bool PersistWriter::pending(std::uint64_t sequence) const {
        // Anything at or below the completed or the failed high-water mark is no longer
        // pending: it either reached the disk or the write failed and was acknowledged.
        if (sequence <= completed_.load(std::memory_order_acquire) ||
            sequence <= failed_.load(std::memory_order_acquire)) {
            return false;
        }
        std::lock_guard lock(mutex_);
        return std::any_of(queue_.begin(), queue_.end(),
            [sequence](const Entry& entry) { return entry.sequence == sequence; });
    }

    std::size_t PersistWriter::depth() const noexcept {
        std::lock_guard lock(mutex_);
        return queue_.size();
    }

    std::size_t PersistWriter::dropped() const noexcept {
        std::lock_guard lock(mutex_);
        return dropped_;
    }

    std::size_t PersistWriter::failed_count() const noexcept {
        std::lock_guard lock(mutex_);
        return failed_count_;
    }

    void PersistWriter::drain() {
        std::unique_lock lock(mutex_);
        const auto target = next_sequence_ - 1;
        if (target == 0) {
            return;
        }
        // Wait until every queued entry is either on disk or acknowledged as failed. A
        // permanently failed write must not block shutdown forever.
        done_.wait(lock, [this, target] {
            const auto acknowledged = std::max(
                completed_.load(std::memory_order_acquire),
                failed_.load(std::memory_order_acquire));
            return acknowledged >= target || stopping_;
        });
    }

    void PersistWriter::stop() {
        {
            std::lock_guard lock(mutex_);
            if (!worker_.joinable()) {
                return;
            }
            stopping_ = true;
        }
        wake_.notify_all();
        done_.notify_all();
        worker_.join();
    }

    // The finished entry leaves the queue only after its bytes are on disk, so a column that
    // is still queued keeps answering as the newest copy of itself.
    void PersistWriter::work() {
        while (true) {
            Entry entry;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (queue_.empty()) {
                    if (stopping_) {
                        return;
                    }
                    continue;
                }
                entry = queue_.front();
                in_flight_ = entry.sequence;
            }

            const bool saved = write(entry);

            {
                std::lock_guard lock(mutex_);
                // The front is the entry just written unless an enqueue dropped it, which the
                // in-flight guard above prevents; the scan stays as the fallback path.
                if (!queue_.empty() && queue_.front().sequence == entry.sequence) {
                    queue_.pop_front();
                }
                else {
                    const auto written = std::find_if(queue_.begin(), queue_.end(),
                        [&entry](const Entry& queued) { return queued.sequence == entry.sequence; });
                    if (written != queue_.end()) {
                        queue_.erase(written);
                    }
                }
                in_flight_ = 0;
                if (saved) {
                    if (entry.sequence > completed_.load(std::memory_order_relaxed)) {
                        completed_.store(entry.sequence, std::memory_order_release);
                    }
                }
                else {
                    if (entry.sequence > failed_.load(std::memory_order_relaxed)) {
                        failed_.store(entry.sequence, std::memory_order_release);
                    }
                    ++failed_count_;
                }
            }
            done_.notify_all();
        }
    }

    bool PersistWriter::write(const Entry& entry) {
        if (entry.store == nullptr || entry.bytes == nullptr || entry.bytes->empty()) {
            return false;
        }
        const auto payload = std::span<const std::byte>(
            reinterpret_cast<const std::byte*>(entry.bytes->data()), entry.bytes->size());
        if (auto saved = entry.store->save_chunk(entry.cx, entry.cz, payload, entry.flags);
            !saved) {
            LOG_CRITICAL(Chunk, "trf save ({}, {}) failed: {} ({}) — edited chunks now live only "
                "in memory, a restart loses them", entry.cx, entry.cz,
                trf::to_string(saved.error().code), saved.error().detail);
            return false;
        }
        return true;
    }

} // namespace terila::world::trf
