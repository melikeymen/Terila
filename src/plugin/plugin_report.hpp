#pragma once

// The printable side of the plugin host. It reads one loaded package and the host's live state
// and writes sentences; it never loads, gates or calls anything, so the wording of an
// operator's answer can change without touching how a package is admitted.

#include <string>
#include <vector>

#include "plugin/plugin_host.hpp"

namespace terila::plugin {

    // The one line the list and the detail view open with, so the same package never reads two
    // different ways.
    std::string headline(const Plugin& plugin);

    // One package in full: the gate's answer, where it was read from, the requested, granted
    // and effective capabilities, its budgets, and what it holds right now.
    std::vector<std::string> describe_plugin(const Plugin& plugin);

} // namespace terila::plugin
