#include "commands/registry.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace terila::commands {

    namespace {

        using terila::world::advancements::Advancement;
        using terila::world::advancements::Tree;

        // What the named advancement stands for: itself, the chain it grew out of,
        // everything that grew out of it, or both ends of that line. Everything is the whole
        // pack at once.
        enum class Mode { Everything, Only, From, Until, Through };

        // The line names a criterion or it does not; an empty name means the whole
        // advancement, every criterion it carries.
        std::string_view named_criterion(const Exec& exec) {
            const auto* criterion = exec.args.get<std::string>("criterion");
            return criterion == nullptr ? std::string_view{} : std::string_view(*criterion);
        }

        std::vector<std::string> chosen_ids(const Tree* tree, const std::string& named,
            Mode mode) {
            std::vector<std::string> chosen;
            if (tree == nullptr) {
                chosen.push_back(named);
                return chosen;
            }

            const Advancement* target = tree->find(named);
            if (target == nullptr) {
                chosen.push_back(named);
                return chosen;
            }

            const bool parents = mode == Mode::Until || mode == Mode::Through;
            const bool children = mode == Mode::From || mode == Mode::Through;
            for (const auto* picked : tree->line_of(*target, parents, children)) {
                chosen.push_back(picked->id);
            }
            return chosen;
        }

        Result run_change(Exec& exec, bool grant, Mode mode) {
            Origin& origin = exec.origin;
            if (origin.game == nullptr) {
                return Result{ 0, false };
            }

            const Tree* tree = origin.game->advancement_tree();
            std::vector<std::string> chosen;
            if (mode == Mode::Everything) {
                if (tree == nullptr) {
                    origin.say("This server holds no advancements");
                    return Result{ 0, false };
                }
                for (const auto& advancement : tree->all()) {
                    chosen.push_back(advancement.id);
                }
            }
            else {
                const auto* named = exec.args.get<std::string>("advancement");
                if (named == nullptr) {
                    return Result{ 0, false };
                }
                if (!origin.game->advancement_known(*named)) {
                    origin.say("Unknown advancement: " + *named);
                    return Result{ 0, false };
                }
                chosen = chosen_ids(tree, *named, mode);
            }

            const auto criterion = named_criterion(exec);
            if (!criterion.empty() && tree != nullptr) {
                const Advancement* named = tree->find(chosen.front());
                bool carried = false;
                if (named != nullptr) {
                    for (const auto& step : named->criteria) {
                        if (step.name == criterion) {
                            carried = true;
                            break;
                        }
                    }
                }
                if (named != nullptr && !carried) {
                    origin.say("Unknown criterion: " + std::string(criterion) + " in " +
                        chosen.front());
                    return Result{ 0, false };
                }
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

            const std::string described = criterion.empty()
                ? chosen.front()
                : chosen.front() + " (" + std::string(criterion) + ")";

            std::int32_t changed = 0;
            for (const auto& target : targets) {
                std::int32_t moved = 0;
                for (const auto& id : chosen) {
                    if (origin.game->set_advancement(target.entity, id, criterion, grant)) {
                        ++moved;
                    }
                }
                if (moved == 0) {
                    // Vanilla says the same thing for an already-finished criterion and for
                    // one that was never there: nothing moved.
                    origin.say("Nothing changed for " + target.name);
                    continue;
                }
                ++changed;
                if (chosen.size() == 1) {
                    origin.say(grant ? "Granted " + described + " to " + target.name
                                     : "Revoked " + described + " from " + target.name);
                }
                else {
                    const std::string what = std::to_string(moved) + " advancements";
                    origin.say(grant ? "Granted " + what + " to " + target.name
                                     : "Revoked " + what + " from " + target.name);
                }
            }
            return Result{ changed, changed > 0 };
        }

        // Neither name is one the client can guess: the ids come from the pack and the
        // criteria from the advancement it named, so both lists are asked of the server.
        void offer_names(Node& argument) {
            argument.suggests("minecraft:ask_server");
        }

    } // namespace

    void install_advancement(Registry& registry) {
        Node& advancement = registry.root().literal("advancement", Capability::Operator);

        // The five openings vanilla has, in the order it declares them: everything, then the
        // one advancement, then the two chains it belongs to and both of them at once.
        const std::pair<const char*, bool> actions[] = {
            { "grant", true },
            { "revoke", false },
        };
        const std::pair<const char*, Mode> chains[] = {
            { "from", Mode::From },
            { "until", Mode::Until },
            { "through", Mode::Through },
        };

        for (const auto& [name, grant] : actions) {
            Node& action = advancement.literal(name);
            Node& targets = action.argument("targets", Parser::players());

            targets.literal("everything").executes(
                [grant](Exec& exec) { return run_change(exec, grant, Mode::Everything); });

            Node& only = targets.literal("only");
            Node& id = only.argument("advancement", Parser::resource_location());
            offer_names(id);
            id.executes([grant](Exec& exec) { return run_change(exec, grant, Mode::Only); });
            // A criterion narrows the change to one step of the advancement.
            Node& criterion = id.argument("criterion", Parser::text(0));
            offer_names(criterion);
            criterion.executes(
                [grant](Exec& exec) { return run_change(exec, grant, Mode::Only); });

            for (const auto& [literal, mode] : chains) {
                Node& chain = targets.literal(literal);
                Node& named = chain.argument("advancement", Parser::resource_location());
                offer_names(named);
                named.executes(
                    [grant, mode](Exec& exec) { return run_change(exec, grant, mode); });
            }
        }
    }

} // namespace terila::commands
