#pragma once

// Feeds one input to every pure parser the plugin gate runs: the same bytes are
// tried as plugin.json, permissions.json and a grants document, so a malformed
// document stresses all three validators in a single pass.

#include "data/json_dom.hpp"
#include "plugin/manifest.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace terila::test {

    inline void probe_plugin(const std::uint8_t* data, std::size_t size) {
        if (size == 0 || size > (8u << 20)) {
            return;
        }
        const std::string_view text{ reinterpret_cast<const char*>(data), size };

        // A stack document is enough: every value the parsers produce is consumed
        // before this function returns, unlike parse_shared which would pin the
        // buffer for the life of the process — a leak a fuzzer would find instantly.
        data::json::Document document;
        std::string error;
        if (!document.load_text(text, error)) {
            return;
        }
        const data::json::Value root{ document.root(), true };

        (void)plugin::parse_manifest(root);
        (void)plugin::parse_request(root);
        (void)plugin::parse_grant(root);
    }

} // namespace terila::test
