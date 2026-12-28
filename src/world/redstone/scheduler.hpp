#pragma once

// The due-tick queue: a ring of fifty-four buckets keyed by due tick so one tick only
// looks at the jobs whose turn has come, with a side map for jobs scheduled further ahead.

#include "world/block_world.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace terila::world {

    struct RedstoneJob {
        std::uint64_t key = 0;
        BlockPos pos{};
        std::int64_t due = 0;
    };

    class RedstoneScheduler {
    public:
        static constexpr std::size_t kBucketCount = 64;
        static constexpr std::size_t kBucketMask = kBucketCount - 1;

        // Queues a cell once. A cell that is already waiting keeps its first due tick, so
        // repeated neighbour updates in one tick collapse into one evaluation.
        bool schedule(std::uint64_t key, const BlockPos& pos, std::int64_t now,
            bool ticking, int delay = 0) {
            if (!queued_.insert(key).second) {
                return false;
            }
            const std::int64_t due = now + (delay < 0 ? 0 : delay);
            // A no-delay job queued between ticks belongs to the next tick's bucket, not
            // the bucket of the tick that has already run.
            std::int64_t slot = due;
            if (due <= now && !ticking) {
                slot = now + 1;
            }
            if (slot - now >= static_cast<std::int64_t>(kBucketCount)) {
                far_jobs_[due].push_back(RedstoneJob{ key, pos, due });
            }
            else {
                buckets_[static_cast<std::size_t>(slot) & kBucketMask].push_back(
                    RedstoneJob{ key, pos, due });
            }
            ++pending_count_;
            return true;
        }

        // A job scheduled further ahead than the ring holds waits in a side map until its
        // tick has a bucket of its own.
        void drain_far(std::int64_t now) {
            if (far_jobs_.empty()) {
                return;
            }
            for (auto it = far_jobs_.begin(); it != far_jobs_.end();) {
                if (it->first <= now) {
                    auto& bucket = buckets_[static_cast<std::size_t>(it->first) & kBucketMask];
                    for (const auto& job : it->second) {
                        bucket.push_back(job);
                    }
                    it = far_jobs_.erase(it);
                }
                else {
                    ++it;
                }
            }
        }

        // Runs every job whose turn has come in the current tick's bucket. Returns false
        // when the bucket has no due job left.
        template <typename Evaluate>
        bool run_due(std::int64_t now, Evaluate&& evaluate) {
            auto& bucket = buckets_[static_cast<std::size_t>(now) & kBucketMask];
            if (bucket.empty()) {
                return false;
            }
            batch_.clear();
            keep_.clear();
            for (const auto& job : bucket) {
                if (job.due <= now) {
                    batch_.push_back(job);
                }
                else {
                    keep_.push_back(job);
                }
            }
            if (batch_.empty()) {
                return false;
            }
            bucket.swap(keep_);
            pending_count_ -= batch_.size();
            for (const auto& job : batch_) {
                queued_.erase(job.key);
            }
            for (const auto& job : batch_) {
                evaluate(job.pos);
            }
            return true;
        }

        std::size_t pending() const noexcept { return pending_count_; }

        void clear() {
            for (auto& bucket : buckets_) {
                bucket.clear();
            }
            far_jobs_.clear();
            queued_.clear();
            batch_.clear();
            keep_.clear();
            pending_count_ = 0;
        }

    private:
        std::array<std::vector<RedstoneJob>, kBucketCount> buckets_;
        std::unordered_map<std::int64_t, std::vector<RedstoneJob>> far_jobs_;
        std::unordered_set<std::uint64_t> queued_;
        std::vector<RedstoneJob> batch_;
        std::vector<RedstoneJob> keep_;
        std::size_t pending_count_ = 0;
    };

} // namespace terila::world
