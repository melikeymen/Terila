#pragma once

#include "world/trf/trf_crc32c.hpp"
#include "world/trf/trf_format.hpp"
#include "world/trf/trf_header.hpp"
#include "world/trf/trf_lz4.hpp"
#include "world/trf/trf_slot.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace terila::test {

    namespace trf = terila::world::trf;

    namespace trf_detail {

        // A reader checks its checksum before it reads anything else, so raw bytes stop at the
        // first field and the rest of the structure is never walked. The harness stamps the
        // checksum (and the few constants a file states about itself) and leaves everything a
        // reader then has to validate to the input.
        inline void stamp_slot_crc(std::array<std::byte, trf::slot_size>& bytes) {
            trf::store_u32(bytes.data() + trf::slot_crc_offset,
                trf::crc32c(std::span<const std::byte>(bytes).first(trf::slot_crc_coverage)));
        }

        inline void stamp_header(std::array<std::byte, trf::header_size>& bytes) {
            std::memcpy(bytes.data(), trf::magic_bytes.data(), trf::magic_bytes.size());
            trf::store_u16(bytes.data() + 0x008, trf::format_major);
            trf::store_u32(bytes.data() + 0x00C, static_cast<std::uint32_t>(trf::header_size));
            trf::store_u32(bytes.data() + 0x020,
                static_cast<std::uint32_t>(trf::index_capacity));
            trf::store_u32(bytes.data() + 0x024,
                static_cast<std::uint32_t>(trf::index_entry_size));
            trf::store_u16(bytes.data() + 0x060, trf::protocol_version);
            trf::store_u32(bytes.data() + trf::header_crc_offset,
                trf::crc32c(std::span<const std::byte>(bytes).first(trf::header_crc_coverage)));
        }

        inline void stamp_footer(std::array<std::byte, trf::footer_size>& bytes) {
            std::memcpy(bytes.data(), trf::footer_magic_bytes.data(),
                trf::footer_magic_bytes.size());
            trf::store_u16(bytes.data() + 0x008, trf::format_major);
            trf::store_u32(bytes.data() + trf::footer_crc_offset,
                trf::crc32c(std::span<const std::byte>(bytes).first(trf::footer_crc_coverage)));
        }

        template <std::size_t N>
        std::array<std::byte, N> fill_from(std::span<const std::byte> input) {
            std::array<std::byte, N> bytes{};
            std::memcpy(bytes.data(), input.data(), std::min(input.size(), N));
            return bytes;
        }

    } // namespace trf_detail

    inline void probe_trf_decoders(const std::uint8_t* data, std::size_t size) {
        if (data == nullptr) {
            return;
        }
        const auto* bytes = reinterpret_cast<const std::byte*>(data);
        const auto input = std::span<const std::byte>(bytes, size);

        // The unstamped pass keeps the magic and the version gates fuzzable.
        if (size >= trf::header_size) {
            (void)trf::Header::decode(
                std::span<const std::byte, trf::header_size>(bytes, trf::header_size));
        }
        if (size >= trf::footer_size) {
            (void)trf::Footer::decode(
                std::span<const std::byte, trf::footer_size>(bytes, trf::footer_size));
        }

        // One slot: the checksum is stamped so decode lands on the field rules, and validate
        // then walks the codec, alignment and bounds ladder.
        auto slot_bytes = trf_detail::fill_from<trf::slot_size>(input);
        trf_detail::stamp_slot_crc(slot_bytes);
        if (const auto slot = trf::Slot::decode(slot_bytes)) {
            const std::uint32_t chunk_id = trf::chunk_id(slot->lx, slot->lz);
            // A file that ends right after the record, so the range check can pass and the
            // rules before it decide; and a file whose size comes from the input instead.
            const std::uint64_t exact_end = trf::data_start +
                static_cast<std::uint64_t>(slot->record_offset) + slot->stored_size +
                trf::footer_size;
            (void)slot->validate(exact_end, chunk_id);
            (void)slot->validate(exact_end, trf::no_chunk_id);
            if (size >= sizeof(std::uint64_t)) {
                std::uint64_t file_size = 0;
                std::memcpy(&file_size, bytes, sizeof(file_size));
                (void)slot->validate(file_size, chunk_id);
            }
        }

        // An index entry carries two slots; the reader keeps the newer generation.
        auto entry = trf_detail::fill_from<trf::index_entry_size>(input);
        auto first = trf_detail::fill_from<trf::slot_size>(input);
        auto second = trf_detail::fill_from<trf::slot_size>(
            input.size() > trf::slot_size ? input.subspan(std::min(input.size(), trf::slot_size))
                                          : std::span<const std::byte>());
        trf_detail::stamp_slot_crc(first);
        trf_detail::stamp_slot_crc(second);
        std::memcpy(entry.data(), first.data(), trf::slot_size);
        std::memcpy(entry.data() + trf::slot_size, second.data(), trf::slot_size);
        const auto winner = trf::read_index_entry(entry);
        (void)trf::next_slot_generation(trf::Slot::decode(first), trf::Slot::decode(second));
        (void)winner;

        // A header whose invariants are already true: every remaining field is the input's.
        auto header_bytes = trf_detail::fill_from<trf::header_size>(input);
        trf_detail::stamp_header(header_bytes);
        (void)trf::Header::decode(header_bytes);

        auto footer_bytes = trf_detail::fill_from<trf::footer_size>(input);
        trf_detail::stamp_footer(footer_bytes);
        (void)trf::Footer::decode(footer_bytes);

        // The block codec: a raw size from the input, so the decoder has a real bound to
        // write against instead of failing on the first token.
        if (size >= 2) {
            std::uint16_t raw = 0;
            std::memcpy(&raw, bytes, sizeof(raw));
            const std::size_t raw_size = 1 + (raw % 8192u);
            std::vector<std::byte> output(raw_size);
            (void)trf::lz4_decompress(input, output, trf::no_chunk_id);
        }
    }

} // namespace terila::test
