#pragma once

// The generated terrain of a column does not depend on who walks into it, but every
// connection used to run the generator and the encoder for the same chunk on its own.
// This holds the last few hundred columns once, so a second viewer costs a copy instead of
// a generation.

#include "world/chunk.hpp"

#include <cstddef>
#include <cstdint>
#include <list>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terila::world {

    class ChunkCache {
    public:
        struct Entry {
            Chunk chunk;                       // the pristine generated chunk
            std::vector<std::uint8_t> encoded; // its wire payload, ready to send
            std::size_t bytes = 0;             // sizeof(Chunk) + encoded.size(), tracked for the byte budget
        };

        explicit ChunkCache(std::size_t capacity = 96) : capacity_(capacity) {}

        // Most recently used first; a hit also promotes the entry.
        const Entry* find(std::int32_t cx, std::int32_t cz) {
            const auto key = key_of(cx, cz);
            const auto it = index_.find(key);
            if (it == index_.end()) {
                return nullptr;
            }
            order_.splice(order_.begin(), order_, it->second);
            return &it->second->second;
        }

        void put(Chunk chunk, std::vector<std::uint8_t> encoded) {
            const auto key = key_of(chunk.x, chunk.z);
            const std::size_t entry_bytes = sizeof(Chunk) + encoded.size();
            if (const auto existing = index_.find(key); existing != index_.end()) {
                // Adjust the running byte total for the replaced payload. Subtract before
                // adding: entry_bytes - old_bytes would underflow size_t when the new
                // payload is smaller.
                bytes_used_ = bytes_used_ - existing->second->second.bytes + entry_bytes;
                existing->second->second.chunk = std::move(chunk);
                existing->second->second.encoded = std::move(encoded);
                existing->second->second.bytes = entry_bytes;
                order_.splice(order_.begin(), order_, existing->second);
                evict_over_budget();
                return;
            }

            order_.emplace_front(key, Entry{ std::move(chunk), std::move(encoded), entry_bytes });
            index_[key] = order_.begin();
            bytes_used_ += entry_bytes;
            evict_over_budget();
        }

        // A block changed in this column, so the cached copy is stale for its owner.
        void erase(std::int32_t cx, std::int32_t cz) {
            const auto key = key_of(cx, cz);
            const auto it = index_.find(key);
            if (it == index_.end()) {
                return;
            }
            bytes_used_ -= it->second->second.bytes;
            order_.erase(it->second);
            index_.erase(it);
        }

        // The runtime config sizes the cache from the memory budget; shrinking drops the
        // least recently used columns first.
        void set_capacity(std::size_t capacity) {
            capacity_ = capacity == 0 ? 1 : capacity;
            evict_over_budget();
        }

        // Hard ceiling on the total bytes the cache may hold, on top of the entry count.
        // When set, the oldest columns are dropped until the running total fits.
        void set_max_bytes(std::size_t max_bytes) {
            max_bytes_ = max_bytes;
            evict_over_budget();
        }

        std::size_t size() const noexcept { return order_.size(); }
        std::size_t capacity() const noexcept { return capacity_; }
        std::size_t bytes_used() const noexcept { return bytes_used_; }
        std::size_t max_bytes() const noexcept { return max_bytes_; }

    private:
        // Evicts least-recently-used entries while over either the count or byte budget.
        void evict_over_budget() {
            while ((order_.size() > capacity_ || (max_bytes_ != 0 && bytes_used_ > max_bytes_))
                && !order_.empty()) {
                bytes_used_ -= order_.back().second.bytes;
                index_.erase(order_.back().first);
                order_.pop_back();
            }
        }

        static std::uint64_t key_of(std::int32_t cx, std::int32_t cz) noexcept {
            return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32) |
                static_cast<std::uint32_t>(cz);
        }

        std::size_t capacity_ = 96;
        std::size_t max_bytes_ = 0; // 0 = unlimited (count budget only)
        std::size_t bytes_used_ = 0;
        std::list<std::pair<std::uint64_t, Entry>> order_;
        std::unordered_map<std::uint64_t, decltype(order_)::iterator> index_;
    };

} // namespace terila::world
