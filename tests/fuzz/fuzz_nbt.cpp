// libFuzzer target for the NBT surface: the binary codec in both layouts and the SNBT text
// parser, which are the two ways a component patch reaches the server.
#include "tests/fuzz/fuzz_support.hpp"
#include "tests/fuzz/nbt_probe.hpp"

#include <cstddef>
#include <cstdint>

TERILA_FUZZ_INITIALIZE()

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    terila::test::probe_nbt(data, size);
    return 0;
}
