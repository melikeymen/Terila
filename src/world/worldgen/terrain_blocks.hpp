#pragma once

// A compact copy of one chunk's finished terrain blocks. The decoration pass reads the
// same neighbour chunks many times, so the blocks stay on the worker thread, but a raw
// int32 array costs 384 KiB per chunk. Storing a palette and one, two or four bytes per
// block cuts that by about four times while still answering any index.

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace terila::world::worldgen {

    class TerrainBlocks {
    public:
        void pack(const std::vector<std::int32_t>& blocks) {
            palette_.clear();
            bytes_.clear();
            count_ = blocks.size();
            std::unordered_map<std::int32_t, std::uint32_t> lookup;
            lookup.reserve(256);
            for (const std::int32_t state : blocks) {
                const auto inserted = lookup.emplace(state, static_cast<std::uint32_t>(palette_.size()));
                if (inserted.second) {
                    palette_.push_back(state);
                }
            }
            width_ = palette_.size() <= 256 ? 1 : palette_.size() <= 65536 ? 2 : 4;
            bytes_.resize(blocks.size() * width_);
            for (std::size_t i = 0; i < blocks.size(); ++i) {
                const std::uint32_t index = lookup[blocks[i]];
                if (width_ == 1) {
                    bytes_[i] = static_cast<std::uint8_t>(index);
                }
                else if (width_ == 2) {
                    bytes_[i * 2] = static_cast<std::uint8_t>(index & 0xFFu);
                    bytes_[i * 2 + 1] = static_cast<std::uint8_t>((index >> 8) & 0xFFu);
                }
                else {
                    bytes_[i * 4] = static_cast<std::uint8_t>(index & 0xFFu);
                    bytes_[i * 4 + 1] = static_cast<std::uint8_t>((index >> 8) & 0xFFu);
                    bytes_[i * 4 + 2] = static_cast<std::uint8_t>((index >> 16) & 0xFFu);
                    bytes_[i * 4 + 3] = static_cast<std::uint8_t>((index >> 24) & 0xFFu);
                }
            }
        }

        void decode(std::vector<std::int32_t>& out) const {
            out.resize(count_);
            for (std::size_t i = 0; i < count_; ++i) {
                out[i] = at(i);
            }
        }

        std::int32_t at(std::size_t index) const {
            if (width_ == 1) {
                return palette_[bytes_[index]];
            }
            if (width_ == 2) {
                const std::uint32_t low = bytes_[index * 2];
                const std::uint32_t high = bytes_[index * 2 + 1];
                return palette_[low | (high << 8)];
            }
            const std::uint32_t value = static_cast<std::uint32_t>(bytes_[index * 4]) |
                (static_cast<std::uint32_t>(bytes_[index * 4 + 1]) << 8) |
                (static_cast<std::uint32_t>(bytes_[index * 4 + 2]) << 16) |
                (static_cast<std::uint32_t>(bytes_[index * 4 + 3]) << 24);
            return palette_[value];
        }

        std::size_t size() const noexcept { return count_; }
        bool empty() const noexcept { return count_ == 0; }

    private:
        std::vector<std::int32_t> palette_;
        std::vector<std::uint8_t> bytes_;
        std::size_t count_ = 0;
        int width_ = 1;
    };

} // namespace terila::world::worldgen
