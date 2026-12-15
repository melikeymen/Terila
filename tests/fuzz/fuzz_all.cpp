// One libFuzzer binary over every byte parser: the whole input reaches each of them in turn,
// so a corpus saved for one decoder still finds it here and a single run watches them all.
// The thread target (fuzz_threads) stays separate: it is the TSan run.
#include "tests/fuzz/chunk_probe.hpp"
#include "tests/fuzz/fuzz_support.hpp"
#include "tests/fuzz/nbt_probe.hpp"
#include "tests/fuzz/plugin_probe.hpp"
#include "tests/fuzz/protocol_probe.hpp"
#include "tests/fuzz/trf_probe.hpp"

#include <cstddef>
#include <cstdint>

TERILA_FUZZ_INITIALIZE()

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr) return 0;

    terila::test::probe_protocol(data, size);
    terila::test::probe_chunk(data, size);
    terila::test::probe_trf_decoders(data, size);
    terila::test::probe_plugin(data, size);
    terila::test::probe_nbt(data, size);
    return 0;
}
