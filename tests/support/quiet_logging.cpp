// A suite checks behaviour, not the console. Warnings a case provokes on purpose (a player
// file from another build, a biome name that does not resolve) would otherwise land in the
// middle of the gtest output and bury the failure that matters. The filter is installed once,
// before the first case runs, and reaches every scope.

#include <gtest/gtest.h>

#include "log/logger.hpp"

namespace {

    class QuietLogging : public ::testing::Environment {
    public:
        void SetUp() override {
            ::terila::log::set_level(::terila::log::Level::Off);
        }
    };

    // AddGlobalTestEnvironment keeps the pointer and runs SetUp ahead of the first test.
    ::testing::Environment* const quiet_logging =
        ::testing::AddGlobalTestEnvironment(new QuietLogging);

} // namespace
