#include "commands/registry.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace terila::commands {

    namespace {

        PluginAdmin& admin() {
            static PluginAdmin hook;
            return hook;
        }

        constexpr std::string_view kUnavailable = "Plugins are not available in this build";

        Result run_list(Exec& exec) {
            Origin& origin = exec.origin;
            if (!admin().report) {
                origin.say(kUnavailable);
                return Result{ 0, false };
            }

            const std::vector<std::string> lines = admin().report();
            // An empty list is a server with no packages, which is a normal way to run one,
            // so it answers rather than failing.
            if (lines.empty()) {
                origin.say("No plugins are installed");
                return Result{ 1, true };
            }
            for (const std::string& line : lines) {
                origin.say(line);
            }
            return Result{ static_cast<std::int32_t>(lines.size()), true };
        }

        Result run_reload_all(Exec& exec) {
            Origin& origin = exec.origin;
            if (!admin().reload) {
                origin.say(kUnavailable);
                return Result{ 0, false };
            }
            if (!admin().reload(std::string_view{})) {
                origin.say("The plugins could not be read again");
                return Result{ 0, false };
            }
            origin.say("Read every plugin again from disk");
            return Result{ 1, true };
        }

        Result run_info(Exec& exec) {
            Origin& origin = exec.origin;
            const auto* id = exec.args.get<std::string>("id");
            if (id == nullptr || !admin().describe) {
                origin.say(kUnavailable);
                return Result{ 0, false };
            }

            const std::vector<std::string> lines = admin().describe(*id);
            if (lines.empty()) {
                origin.say("No plugin with that id is loaded");
                return Result{ 0, false };
            }
            for (const std::string& line : lines) {
                origin.say(line);
            }
            return Result{ static_cast<std::int32_t>(lines.size()), true };
        }

        Result run_stop(Exec& exec) {
            Origin& origin = exec.origin;
            const auto* id = exec.args.get<std::string>("id");
            if (id == nullptr || !admin().stop) {
                origin.say(kUnavailable);
                return Result{ 0, false };
            }
            if (!admin().stop(*id)) {
                origin.say("No plugin with that id is loaded");
                return Result{ 0, false };
            }
            // The package keeps its files and its line in the list, and the answer is written
            // down, so a reload by id is all it takes to have it back.
            origin.say("Stopped " + *id + "; it stays stopped until it is reloaded");
            return Result{ 1, true };
        }

        Result run_reload_one(Exec& exec) {
            Origin& origin = exec.origin;
            const auto* id = exec.args.get<std::string>("id");
            if (id == nullptr || !admin().reload) {
                origin.say(kUnavailable);
                return Result{ 0, false };
            }
            // The empty id is what the host reads as "every package", so a literal empty
            // argument is the same request as the bare command.
            if (id->empty()) {
                return run_reload_all(exec);
            }
            if (!admin().reload(*id)) {
                origin.say("No plugin with that id is loaded");
                return Result{ 0, false };
            }
            origin.say("Read " + *id + " again from disk");
            return Result{ 1, true };
        }

    } // namespace

    void set_plugin_admin(PluginAdmin admin_hook) {
        admin() = std::move(admin_hook);
    }

    void install_plugins(Registry& registry) {
        // Reading the list and re-reading a package are both the operator's: a package runs
        // inside the server, and what it may do is the grant an operator wrote.
        Node& plugins = registry.root().literal("plugins", Capability::Owner);
        plugins.executes(run_list);

        Node& reload = plugins.literal("reload", Capability::Owner);
        reload.executes(run_reload_all);
        reload.argument("id", Parser::text()).executes(run_reload_one);

        Node& disable = plugins.literal("disable", Capability::Owner);
        disable.argument("id", Parser::text()).executes(run_stop);

        Node& info = plugins.literal("info", Capability::Owner);
        info.argument("id", Parser::text()).executes(run_info);
    }

} // namespace terila::commands
