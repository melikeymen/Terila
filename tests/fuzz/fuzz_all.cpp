// One libFuzzer binary over every parser: the whole input reaches each of them in turn, so a
// corpus saved for one decoder still finds it here and a single run watches all four.
#include "nbt/nbt_codec.hpp"
#include "tests/fuzz/chunk_probe.hpp"
#include "tests/fuzz/fuzz_support.hpp"
#include "tests/fuzz/plugin_probe.hpp"
#include "tests/fuzz/protocol_probe.hpp"
#include "tests/fuzz/trf_probe.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

TERILA_FUZZ_INITIALIZE()

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr) return 0;
    const auto bytes = std::span<const std::uint8_t>(data, size);

    terila::test::probe_protocol(data, size);
    terila::test::probe_chunk(data, size);
    terila::test::probe_trf_decoders(data, size);
    terila::test::probe_plugin(data, size);

    // The byte reader runs in both layouts, like the nbt-only target does.
    for (auto layout : { terila::nbt::Layout::Unnamed, terila::nbt::Layout::Named }) {
        terila::nbt::NbtReader reader(bytes, layout);
        (void)reader.root();
    }
    return 0;
}
