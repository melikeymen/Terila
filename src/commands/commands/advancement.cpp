#include "commands/registry.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace terila::commands {

    namespace {

        // The line names a criterion or it does not; an empty name means the whole
        // advancement, every criterion it carries.
        std::string_view named_criterion(const Exec& exec) {
            const auto* criterion = exec.args.get<std::string>("criterion");
            return criterion == nullptr ? std::string_view{} : std::string_view(*criterion);
        }

        Result run_change(Exec& exec, bool grant) {
            Origin& origin = exec.origin;
            if (origin.game == nullptr) {
                return Result{ 0, false };
            }

            const auto* advancement = exec.args.get<std::string>("advancement");
            if (advancement == nullptr) {
                return Result{ 0, false };
            }
            if (!origin.game->advancement_known(*advancement)) {
                origin.say("Unknown advancement: " + *advancement);
                return Result{ 0, false };
            }

            std::vector<Target> targets;
            if (const auto* selector = exec.args.get<Selector>("targets"); selector != nullptr) {
                std::string error;
                targets = targets_of(*selector, origin, error);
                if (targets.empty()) {
                    origin.say(error.empty() ? "No player was found" : error);
                    return Result{ 0, false };
                }
            }
            else {
                if (origin.console) {
                    origin.say("A player is required to change an advancement of");
                    return Result{ 0, false };
                }
                targets.push_back(Target{ origin.entity, origin.name, origin.x, origin.y,
                    origin.z });
            }

            const auto criterion = named_criterion(exec);
            const std::string described = criterion.empty()
                ? *advancement
                : *advancement + " (" + std::string(criterion) + ")";

            std::int32_t changed = 0;
            for (const auto& target : targets) {
                if (!origin.game->set_advancement(target.entity, *advancement, criterion,
                        grant)) {
                    // Vanilla says the same thing for an already-finished criterion and for
                    // one that was never there: nothing moved.
                    origin.say("Nothing changed for " + target.name);
                    continue;
                }
                ++changed;
                origin.say(grant ? "Granted " + described + " to " + target.name
                                 : "Revoked " + described + " from " + target.name);
            }
            return Result{ changed, changed > 0 };
        }

        Result run_grant(Exec& exec) { return run_change(exec, true); }
        Result run_revoke(Exec& exec) { return run_change(exec, false); }

    } // namespace

    void install_advancement(Registry& registry) {
        Node& advancement = registry.root().literal("advancement", Capability::Helper);

        const std::pair<const char*, Result (*)(Exec&)> actions[] = {
            { "grant", run_grant },
            { "revoke", run_revoke },
        };
        for (const auto& [name, run] : actions) {
            Node& action = advancement.literal(name);
            Node& targets = action.argument("targets", Parser::players());
            // Neither name is one the client can guess: the ids come from the pack and the
            // criteria from the advancement it named, so both lists are asked of the server.
            Node& id = targets.argument("advancement", Parser::resource_location());
            id.suggests("minecraft:ask_server").executes(run);
            // A criterion narrows the change to one step of the advancement.
            id.argument("criterion", Parser::text(0))
                .suggests("minecraft:ask_server")
                .executes(run);
        }
    }

} // namespace terila::commands
