#include "commands/registry.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace terila::commands {

    namespace {

        OpAdmin& admin() {
            static OpAdmin hook;
            return hook;
        }

        constexpr std::string_view kUnavailable = "Operators are not available in this build";

        Result run_op(Exec& exec) {
            Origin& origin = exec.origin;
            if (origin.game == nullptr || !admin().identity_of || !admin().grant) {
                origin.say(kUnavailable);
                return Result{ 0, false };
            }

            const auto* selector = exec.args.get<Selector>("targets");
            if (selector == nullptr) {
                return Result{ 0, false };
            }
            std::string error;
            const std::vector<Target> targets = targets_of(*selector, origin, error);
            if (targets.empty()) {
                origin.say(error.empty() ? "No player matched" : error);
                return Result{ 0, false };
            }

            // A line without the level argument grants the default: the level an op gets
            // unless the owner wrote a different one.
            Capability level = Capability::Operator;
            if (const auto* given = exec.args.get<std::int64_t>("level")) {
                level = static_cast<Capability>(*given);
            }

            std::int32_t oped = 0;
            for (const auto& target : targets) {
                std::string uuid;
                std::string name;
                // A player the store cannot name is skipped, not guessed at: an entry
                // under an uuid no login resolves would grant nobody.
                if (!admin().identity_of(target.entity, uuid, name) ||
                    !admin().grant(uuid, name, level)) {
                    origin.say("Could not op " + target.name);
                    continue;
                }
                ++oped;
                origin.say("Opped " + target.name + " at level " +
                    std::to_string(static_cast<int>(level)));
            }
            return Result{ oped, oped > 0 };
        }

        Result run_deop(Exec& exec) {
            Origin& origin = exec.origin;
            if (origin.game == nullptr || !admin().identity_of || !admin().revoke ||
                !admin().list) {
                origin.say(kUnavailable);
                return Result{ 0, false };
            }

            const auto* selector = exec.args.get<Selector>("targets");
            if (selector == nullptr) {
                return Result{ 0, false };
            }
            std::string error;
            const std::vector<Target> targets = targets_of(*selector, origin, error);
            if (targets.empty()) {
                origin.say(error.empty() ? "No player matched" : error);
                return Result{ 0, false };
            }

            // Every target is resolved to the store's own spelling of the player before
            // anything is written: the guard below reads the list as it is now, and a
            // player the store cannot name drops out of it.
            std::vector<std::pair<std::string, std::string>> resolved;
            for (const auto& target : targets) {
                std::string uuid;
                std::string name;
                if (!admin().identity_of(target.entity, uuid, name)) {
                    origin.say("Could not deop " + target.name);
                    continue;
                }
                resolved.emplace_back(std::move(uuid), std::move(name));
            }
            if (resolved.empty()) {
                return Result{ 0, false };
            }

            // The last-owner guard: a list with no Owner left has nobody who can run the
            // commands only an Owner may run, so the deop that would empty it is refused
            // whole rather than written target by target.
            const std::vector<OpEntry> store = admin().list();
            std::size_t owners = 0;
            std::size_t taken = 0;
            for (const auto& entry : store) {
                if (entry.level != Capability::Owner) {
                    continue;
                }
                ++owners;
                for (const auto& pair : resolved) {
                    taken += pair.first == entry.uuid ? 1 : 0;
                }
            }
            if (owners > 0 && taken == owners) {
                origin.say("Refusing to deop the last owner; the server would have no"
                    " operator left");
                return Result{ 0, false };
            }

            std::int32_t deopped = 0;
            for (const auto& [uuid, name] : resolved) {
                if (!admin().revoke(uuid)) {
                    origin.say(name + " is not an operator");
                    continue;
                }
                ++deopped;
                origin.say("Deopped " + name);
            }
            return Result{ deopped, deopped > 0 };
        }

        Result run_ops(Exec& exec) {
            Origin& origin = exec.origin;
            if (!admin().list) {
                origin.say(kUnavailable);
                return Result{ 0, false };
            }

            const std::vector<OpEntry> entries = admin().list();
            // An empty store is a server that has op'd nobody, which is a normal way to
            // run one, so it answers rather than failing.
            if (entries.empty()) {
                origin.say("No players are op");
                return Result{ 0, true };
            }
            for (const auto& entry : entries) {
                origin.say(entry.name + " (" + entry.uuid.substr(0, 8) + ") level " +
                    std::to_string(static_cast<int>(entry.level)));
            }
            return Result{ static_cast<std::int32_t>(entries.size()), true };
        }

    } // namespace

    void set_op_admin(OpAdmin admin_hook) {
        admin() = std::move(admin_hook);
    }

    void install_op_admin(Registry& registry) {
        // Writing the store is the Owner's: an op is a grant, and the command that hands
        // one out runs above the level it hands out. Listing is the Operator's, the way
        // the status lines are.
        Node& op = registry.root().literal("op", Capability::Owner);
        Node& targets = op.argument("targets", Parser::players());
        // The node carries an executor and a child at once: a line ends at the targets
        // when no level is written, and at the level argument when one is.
        targets.executes(run_op);
        targets.argument("level", Parser::integer(0, true, 3)).executes(run_op);

        Node& deop = registry.root().literal("deop", Capability::Owner);
        deop.argument("targets", Parser::players()).executes(run_deop);

        registry.root().literal("ops", Capability::Operator).executes(run_ops);
    }

} // namespace terila::commands
