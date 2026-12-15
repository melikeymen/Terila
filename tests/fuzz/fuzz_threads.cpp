// libFuzzer target for every thread the server runs: the chunk pool, the world generator on
// several threads at once, the region writer and store, the logger and the spawn scan. Run
// it under TSan: the other targets are single-threaded and can never see a data race.
#include "tests/fuzz/fuzz_support.hpp"
#include "tests/fuzz/thread_probe.hpp"

#include <cstddef>
#include <cstdint>

TERILA_FUZZ_INITIALIZE()

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    terila::test::probe_threads(data, size);
    return 0;
}
