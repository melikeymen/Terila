#include "plugin/plugin_report.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "plugin/host_state.hpp"

namespace terila::plugin {

    using namespace internal;

    namespace {

        std::string joined(const std::vector<std::string>& values) {
            std::string text;
            text.reserve(values.size() * 24);
            for (const std::string& value : values) {
                if (!text.empty()) text += ", ";
                text += value;
            }
            return text.empty() ? std::string("nothing") : text;
        }

    } // namespace

    std::string headline(const Plugin& plugin) {
        const std::string head = plugin.manifest.id + " " + plugin.manifest.version;
        if (plugin.enabled) {
            return head + ": enabled with " +
                std::to_string(plugin.effective.size()) + " capabilities";
        }
        return head + ": " + plugin.status;
    }

    std::vector<std::string> describe_plugin(const Plugin& plugin) {
        std::vector<std::string> lines;
        lines.push_back(headline(plugin));
        lines.push_back("directory: " + plugin.directory.string());
        if (!plugin.manifest.name.empty()) {
            lines.push_back("name: " + plugin.manifest.name + " (module " +
                plugin.manifest.module + ")");
        }

        // Three lists, not one: what the plugin asked for is its own claim, what the grant
        // allowed is the operator's decision, and the effective set is what actually runs.
        if (!plugin.requested.empty()) {
            lines.push_back("requested: " + joined(plugin.requested));
        }
        // A package with no grant has nothing to show but its request: printing an empty
        // granted set next to it would read as a decision nobody made.
        if (!plugin.granted.empty()) {
            lines.push_back("granted: " + joined(plugin.granted));
            lines.push_back("effective: " + joined(plugin.effective) + " (" +
                std::to_string(plugin.effective.size()) + " of " +
                std::to_string(plugin.requested.size()) + " requested)");
            lines.push_back("limits: " + std::to_string(plugin.fuel_per_call) +
                " fuel per call, " + std::to_string(plugin.events_per_second) +
                " events per second");
        }

        // Only what is live is listed as live: a disabled package holding nothing reads as
        // exactly that, rather than as zeros that look like a failure.
        if (plugin.enabled) {
            std::vector<std::string> commands;
            for (const auto& entry : registered_commands()) {
                if (entry.first != plugin.manifest.id) continue;
                commands.push_back("/" + entry.second);
            }
            if (!commands.empty()) {
                lines.push_back("commands: " + joined(commands));
            }
            const auto timers = plugin_timers().find(plugin.manifest.id);
            const std::string& id = plugin.manifest.id;
            const auto windows = std::count_if(open_guis().begin(), open_guis().end(),
                [&id](const auto& entry) { return entry.second.plugin == id; });
            lines.push_back("live: " +
                std::to_string(timers == plugin_timers().end() ? 0 : timers->second.size()) +
                " timer(s), " + std::to_string(windows) + " window(s)");
        }

        const auto store = storage_stores().find(plugin.manifest.id);
        if (store != storage_stores().end()) {
            lines.push_back("store: " + std::to_string(store->second.entries.size()) +
                " key(s) at " + store->second.path.string());
        }
        return lines;
    }

} // namespace terila::plugin
