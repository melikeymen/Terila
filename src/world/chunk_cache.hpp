#pragma once

// The generated terrain of a column does not depend on who walks into it, but every
// connection used to run the generator and the encoder for the same chunk on its own.
// This holds the last few hundred columns once, so a second viewer costs a copy instead of
// a generation. With LZ4 enabled an entry keeps only its packed payload and light data, so
// the same byte budget holds far more columns.

#include "world/chunk.hpp"
#include "world/light_engine.hpp"
#include "world/trf/trf_lz4.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <list>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terila::world {

    enum class ChunkCacheCompression {
        None,
        Lz4,
    };

    namespace chunk_cache_detail {

        inline void put_u8(std::vector<std::uint8_t>& out, std::uint8_t value) {
            out.push_back(value);
        }

        inline void put_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
            out.push_back(static_cast<std::uint8_t>(value & 0xFF));
            out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
        }

        inline void put_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
            for (int shift = 0; shift < 32; shift += 8) {
                out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
            }
        }

        inline void put_bytes(std::vector<std::uint8_t>& out, const void* data,
            std::size_t size) {
            if (size == 0) {
                return;
            }
            const auto* bytes = static_cast<const std::uint8_t*>(data);
            out.insert(out.end(), bytes, bytes + size);
        }

        template<class T>
        void put_vector(std::vector<std::uint8_t>& out, const std::vector<T>& values) {
            put_u32(out, static_cast<std::uint32_t>(values.size()));
            put_bytes(out, values.data(), values.size() * sizeof(T));
        }

        struct Reader {
            const std::uint8_t* data = nullptr;
            std::size_t size = 0;
            std::size_t pos = 0;

            std::size_t remaining() const noexcept { return size - pos; }

            bool read_u8(std::uint8_t& out) {
                if (remaining() < 1) return false;
                out = data[pos++];
                return true;
            }

            bool read_u16(std::uint16_t& out) {
                if (remaining() < 2) return false;
                out = static_cast<std::uint16_t>(data[pos] |
                    (static_cast<std::uint16_t>(data[pos + 1]) << 8));
                pos += 2;
                return true;
            }

            bool read_u32(std::uint32_t& out) {
                if (remaining() < 4) return false;
                out = static_cast<std::uint32_t>(data[pos]) |
                    (static_cast<std::uint32_t>(data[pos + 1]) << 8) |
                    (static_cast<std::uint32_t>(data[pos + 2]) << 16) |
                    (static_cast<std::uint32_t>(data[pos + 3]) << 24);
                pos += 4;
                return true;
            }

            template<class T>
            bool read_vector(std::vector<T>& out) {
                std::uint32_t count = 0;
                if (!read_u32(count)) return false;
                if (count > remaining() / sizeof(T)) return false;
                out.resize(count);
                if (count != 0) {
                    std::memcpy(out.data(), data + pos, static_cast<std::size_t>(count) * sizeof(T));
                    pos += static_cast<std::size_t>(count) * sizeof(T);
                }
                return true;
            }
        };

        inline std::vector<std::uint8_t> serialize_chunk(const Chunk& chunk) {
            std::vector<std::uint8_t> out;
            out.reserve(64 + chunk.sections.size() * 1024);
            put_u32(out, static_cast<std::uint32_t>(chunk.x));
            put_u32(out, static_cast<std::uint32_t>(chunk.z));
            put_u32(out, static_cast<std::uint32_t>(chunk.min_y));
            put_u32(out, static_cast<std::uint32_t>(chunk.section_count));

            put_u32(out, static_cast<std::uint32_t>(chunk.heightmaps.size()));
            for (const Heightmap& heightmap : chunk.heightmaps) {
                put_u32(out, static_cast<std::uint32_t>(heightmap.type_id));
                put_vector(out, heightmap.longs);
            }

            put_u32(out, static_cast<std::uint32_t>(chunk.sections.size()));
            for (const ChunkSection& section : chunk.sections) {
                put_u16(out, section.block_count);
                put_u16(out, section.fluid_count);
                put_u8(out, section.block_bits);
                put_vector(out, section.block_palette);
                put_vector(out, section.block_states);
                put_u8(out, section.biome_bits);
                put_vector(out, section.biome_palette);
                put_vector(out, section.biome_states);
            }
            return out;
        }

        inline std::optional<Chunk> deserialize_chunk(std::span<const std::uint8_t> bytes) {
            Reader reader{ bytes.data(), bytes.size(), 0 };
            std::uint32_t x = 0;
            std::uint32_t z = 0;
            std::uint32_t min_y = 0;
            std::uint32_t section_count = 0;
            if (!reader.read_u32(x) || !reader.read_u32(z) || !reader.read_u32(min_y) ||
                !reader.read_u32(section_count)) {
                return std::nullopt;
            }

            Chunk chunk;
            chunk.x = static_cast<std::int32_t>(x);
            chunk.z = static_cast<std::int32_t>(z);
            chunk.min_y = static_cast<std::int32_t>(min_y);
            chunk.section_count = static_cast<std::int32_t>(section_count);

            std::uint32_t heightmap_count = 0;
            if (!reader.read_u32(heightmap_count) || heightmap_count > reader.remaining()) {
                return std::nullopt;
            }
            chunk.heightmaps.reserve(heightmap_count);
            for (std::uint32_t i = 0; i < heightmap_count; ++i) {
                std::uint32_t type_id = 0;
                Heightmap heightmap;
                if (!reader.read_u32(type_id) || !reader.read_vector(heightmap.longs)) {
                    return std::nullopt;
                }
                heightmap.type_id = static_cast<std::int32_t>(type_id);
                chunk.heightmaps.push_back(std::move(heightmap));
            }

            std::uint32_t sections = 0;
            if (!reader.read_u32(sections) || sections > reader.remaining()) {
                return std::nullopt;
            }
            chunk.sections.reserve(sections);
            for (std::uint32_t i = 0; i < sections; ++i) {
                ChunkSection section;
                if (!reader.read_u16(section.block_count) ||
                    !reader.read_u16(section.fluid_count) ||
                    !reader.read_u8(section.block_bits) ||
                    !reader.read_vector(section.block_palette) ||
                    !reader.read_vector(section.block_states) ||
                    !reader.read_u8(section.biome_bits) ||
                    !reader.read_vector(section.biome_palette) ||
                    !reader.read_vector(section.biome_states)) {
                    return std::nullopt;
                }
                chunk.sections.push_back(std::move(section));
            }
            return chunk;
        }

        struct PackedPayload {
            std::vector<std::uint8_t> bytes;
            std::uint32_t raw_size = 0;
            bool compressed = false;

            std::size_t storage() const noexcept { return bytes.capacity(); }
        };

        inline PackedPayload pack_payload(std::span<const std::uint8_t> raw) {
            PackedPayload packed;
            packed.raw_size = static_cast<std::uint32_t>(raw.size());
            if (raw.size() >= trf::lz4_min_input) {
                const auto input = std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(raw.data()), raw.size());
                const auto compressed = trf::lz4_compress(input);
                if (!compressed.empty()) {
                    packed.bytes.resize(compressed.size());
                    std::memcpy(packed.bytes.data(), compressed.data(), compressed.size());
                    packed.compressed = true;
                    return packed;
                }
            }
            packed.bytes.assign(raw.begin(), raw.end());
            return packed;
        }

        inline bool unpack_payload(const PackedPayload& packed,
            std::vector<std::uint8_t>& out) {
            if (!packed.compressed) {
                out = packed.bytes;
                return true;
            }
            out.resize(packed.raw_size);
            const auto input = std::span<const std::byte>(
                reinterpret_cast<const std::byte*>(packed.bytes.data()), packed.bytes.size());
            const auto output = std::span<std::byte>(
                reinterpret_cast<std::byte*>(out.data()), out.size());
            return trf::lz4_decompress(input, output).has_value();
        }

        template<class T>
        std::size_t vector_storage(const std::vector<T>& values) noexcept {
            return values.capacity() * sizeof(T);
        }

        inline std::size_t light_storage(const LightData& light) noexcept {
            std::size_t total = sizeof(LightData) + vector_storage(light.sky_y_mask) +
                vector_storage(light.block_y_mask) + vector_storage(light.empty_sky_y_mask) +
                vector_storage(light.empty_block_y_mask);
            total += vector_storage(light.sky_updates);
            for (const auto& update : light.sky_updates) total += update.capacity();
            total += vector_storage(light.block_updates);
            for (const auto& update : light.block_updates) total += update.capacity();
            return total;
        }

        inline std::size_t chunk_storage(const Chunk& chunk) noexcept {
            std::size_t total = sizeof(Chunk) + vector_storage(chunk.heightmaps) +
                vector_storage(chunk.sections);
            for (const Heightmap& heightmap : chunk.heightmaps) {
                total += vector_storage(heightmap.longs);
            }
            for (const ChunkSection& section : chunk.sections) {
                total += vector_storage(section.block_palette) +
                    vector_storage(section.block_states) +
                    vector_storage(section.biome_palette) +
                    vector_storage(section.biome_states);
            }
            total += light_storage(chunk.light);
            return total;
        }

    } // namespace chunk_cache_detail

    class ChunkCache {
    public:
        struct Entry {
            bool compressed = false;
            Chunk chunk;                       // uncompressed mode only
            std::vector<std::uint8_t> encoded; // uncompressed mode only
            chunk_cache_detail::PackedPayload packed_chunk;
            chunk_cache_detail::PackedPayload packed_encoded;
            LightData light;                   // retained for light queries in compressed mode
            int min_y = 0;
            int section_count = 0;
            std::size_t bytes = 0;

            std::vector<std::uint8_t> copy_encoded() const {
                if (!compressed) {
                    return encoded;
                }
                std::vector<std::uint8_t> out;
                chunk_cache_detail::unpack_payload(packed_encoded, out);
                return out;
            }

            Chunk copy_chunk() const {
                if (!compressed) {
                    return chunk;
                }
                std::vector<std::uint8_t> raw;
                if (!chunk_cache_detail::unpack_payload(packed_chunk, raw)) {
                    return Chunk{};
                }
                auto decoded = chunk_cache_detail::deserialize_chunk(raw);
                if (!decoded) {
                    return Chunk{};
                }
                decoded->light = light;
                return *decoded;
            }

            int light_level(std::int32_t x, std::int32_t y, std::int32_t z,
                LightLayer layer) const {
                if (!compressed) {
                    return light_level_at(chunk, x, y, z, layer);
                }
                return light_level_at(light, min_y, section_count, x, y, z, layer);
            }
        };

        explicit ChunkCache(std::size_t capacity = 96) : capacity_(capacity) {}

        void set_compression(ChunkCacheCompression compression) noexcept {
            compression_ = compression;
        }

        ChunkCacheCompression compression() const noexcept { return compression_; }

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
            Entry fresh = make_entry(std::move(chunk), std::move(encoded));
            if (const auto existing = index_.find(key); existing != index_.end()) {
                // Subtract before adding: the new entry may be smaller than the old one.
                bytes_used_ -= existing->second->second.bytes;
                existing->second->second = std::move(fresh);
                bytes_used_ += existing->second->second.bytes;
                order_.splice(order_.begin(), order_, existing->second);
                evict_over_budget();
                return;
            }

            bytes_used_ += fresh.bytes;
            order_.emplace_front(key, std::move(fresh));
            index_[key] = order_.begin();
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
        Entry make_entry(Chunk chunk, std::vector<std::uint8_t> encoded) const {
            Entry entry;
            if (compression_ == ChunkCacheCompression::Lz4) {
                entry.compressed = true;
                entry.min_y = chunk.min_y;
                entry.section_count = chunk.section_count;
                const auto raw = chunk_cache_detail::serialize_chunk(chunk);
                entry.packed_chunk = chunk_cache_detail::pack_payload(raw);
                entry.packed_encoded = chunk_cache_detail::pack_payload(encoded);
                entry.light = std::move(chunk.light);
                entry.bytes = sizeof(Entry) + entry.packed_chunk.storage() +
                    entry.packed_encoded.storage() +
                    chunk_cache_detail::light_storage(entry.light);
                return entry;
            }
            entry.chunk = std::move(chunk);
            entry.encoded = std::move(encoded);
            entry.bytes = sizeof(Entry) + chunk_cache_detail::chunk_storage(entry.chunk) +
                entry.encoded.capacity();
            return entry;
        }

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
        ChunkCacheCompression compression_ = ChunkCacheCompression::None;
        std::list<std::pair<std::uint64_t, Entry>> order_;
        std::unordered_map<std::uint64_t, decltype(order_)::iterator> index_;
    };

} // namespace terila::world
