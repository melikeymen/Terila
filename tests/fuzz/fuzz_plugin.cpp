// libFuzzer target for the plugin manifest/request/grant JSON gate.
#include "tests/fuzz/fuzz_support.hpp"
#include "tests/fuzz/plugin_probe.hpp"

#include <cstddef>
#include <cstdint>

TERILA_FUZZ_INITIALIZE()

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    terila::test::probe_plugin(data, size);
    return 0;
}
