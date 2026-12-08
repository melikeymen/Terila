#pragma once

// The operator's own answer about a package, kept beside the pack directory: the ids that were
// stopped and have to stay stopped after a restart. It is a file module, not host state, so the
// list can be read, changed and written without a runtime, a package or a host instance being
// involved.

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace terila::plugin {
    namespace internal {

        struct StopList {
            std::filesystem::path path;
            std::vector<std::string> ids;

            bool holds(std::string_view id) const;

            // Reads the file. A missing file is the ordinary case and leaves the list empty; a
            // file that cannot be read is reported and treated as empty rather than stopping a
            // start of the server.
            void read();

            // Writes beside the real file and moves it over, so a server that stops between
            // the two keeps the list it had instead of a half-written one.
            void write() const;

            // Both write when they change something, and stay quiet when they do not.
            void add(std::string_view id);
            void remove(std::string_view id);
        };

    } // namespace internal
} // namespace terila::plugin
