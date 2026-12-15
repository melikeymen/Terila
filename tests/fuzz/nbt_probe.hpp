#pragma once

// The NBT surface: the binary codec in both layouts and the SNBT text parser. One input
// reaches both, the way a component patch arrives as binary NBT and is written back out as
// text for the command line.

#include "nbt/nbt_codec.hpp"
#include "tests/fuzz/text_probe.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace terila::test {

    inline void probe_nbt(const std::uint8_t* data, std::size_t size) {
        if (data == nullptr) {
            return;
        }
        const auto bytes = std::span<const std::uint8_t>(data, size);
        for (auto layout : { terila::nbt::Layout::Unnamed, terila::nbt::Layout::Named }) {
            terila::nbt::NbtReader reader(bytes, layout);
            (void)reader.root();
        }
        probe_text(data, size);
    }

} // namespace terila::test
