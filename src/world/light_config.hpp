#pragma once

// Runtime sizes for the light engine memos. The config file fills these once at startup,
// before any chunk is lit, so every worker thread reads the same values.

#include <cstddef>

namespace terila::world {

    struct LightCacheConfig {
        // Direct-mapped memo of state to light properties, in slots. Rounded to a power of
        // two when the config is read, because the memo indexes with a mask.
        std::size_t rule_memo_slots = 4096;
        // Direct-mapped memo of state to packed light properties inside one compute pass.
        std::size_t property_memo_slots = 128;
    };

    inline LightCacheConfig& light_cache_config() noexcept {
        static LightCacheConfig config;
        return config;
    }

} // namespace terila::world
