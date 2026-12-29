#include "commands/registry.hpp"
#include "world/status_effect.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

namespace terila::commands {

    namespace {

        // The players named by the selector, with the error the source should hear when
        // nobody matched. The selector parser only reaches players, which is the set this
        // build keeps effects for.
        bool select_targets(Exec& exec, std::vector<Target>& out) {
            const auto* selector = exec.args.get<Selector>("targets");
            if (selector == nullptr) {
                return false;
            }
            std::string error;
            out = targets_of(*selector, exec.origin, error);
            if (out.empty()) {
                exec.origin.say(error.empty() ? "No player was found" : error);
                return false;
            }
            return true;
        }

        const std::int32_t* resolve_effect(Exec& exec, std::string& key) {
            const auto* name = exec.args.get<std::string>("effect");
            if (name == nullptr) {
                return nullptr;
            }
            const auto& ids = exec.registry.data().mob_effect_ids;
            const auto found = ids.find(*name);
            if (found == ids.end()) {
                exec.origin.say("Unknown effect: " + *name);
                return nullptr;
            }
            key = found->first;
            return &found->second;
        }

        Result run_give(Exec& exec, bool infinite) {
            Origin& origin = exec.origin;
            if (origin.game == nullptr) {
                return Result{ 0, false };
            }
            std::vector<Target> targets;
            if (!select_targets(exec, targets)) {
                return Result{ 0, false };
            }
            std::string effect_name;
            const std::int32_t* effect_id = resolve_effect(exec, effect_name);
            if (effect_id == nullptr) {
                return Result{ 0, false };
            }

            const bool instant = terila::world::is_instant_effect(effect_name);
            std::int32_t duration_ticks = 0;
            if (infinite) {
                duration_ticks = terila::world::kInfiniteEffectTicks;
            }
            else if (const auto* seconds = exec.args.get<std::int64_t>("seconds")) {
                // An instant effect takes the number as ticks, the rest as seconds of
                // twenty ticks, which matches the game's own command.
                duration_ticks = instant ? static_cast<std::int32_t>(*seconds)
                                         : static_cast<std::int32_t>(*seconds * 20);
            }
            else {
                duration_ticks = instant ? 1 : 600;
            }

            std::int32_t amplifier = 0;
            if (const auto* given = exec.args.get<std::int64_t>("amplifier")) {
                amplifier = static_cast<std::int32_t>(std::clamp<std::int64_t>(*given, 0, 255));
            }
            bool show_particles = true;
            if (const auto* hide = exec.args.get<bool>("hideParticles")) {
                show_particles = !*hide;
            }

            std::int32_t touched = 0;
            std::string applied_to;
            for (const auto& target : targets) {
                if (origin.game->apply_effect(target.entity, *effect_id, duration_ticks,
                        amplifier, show_particles)) {
                    ++touched;
                    applied_to = target.name;
                }
            }

            if (touched == 0) {
                origin.say("Nothing changed. Targets refused the effect or already had a"
                    " stronger one");
                return Result{ 0, false };
            }

            if (infinite) {
                if (touched == 1) {
                    origin.say(std::format("Gave {} to {} forever", effect_name, applied_to));
                }
                else {
                    origin.say(std::format("Gave {} to {} players forever", effect_name,
                        touched));
                }
                return Result{ touched, true };
            }

            const std::int32_t seconds = duration_ticks / 20;
            if (touched == 1) {
                origin.say(std::format("Gave {} to {} for {} seconds", effect_name, applied_to,
                    seconds));
            }
            else {
                origin.say(std::format("Gave {} to {} players for {} seconds", effect_name,
                    touched, seconds));
            }
            return Result{ touched, true };
        }

        Result run_clear_all(Exec& exec) {
            Origin& origin = exec.origin;
            if (origin.game == nullptr) {
                return Result{ 0, false };
            }

            std::vector<Target> targets;
            if (exec.args.get<Selector>("targets") != nullptr) {
                if (!select_targets(exec, targets)) {
                    return Result{ 0, false };
                }
            }
            else {
                if (origin.console || origin.entity <= 0) {
                    origin.say("No player was found");
                    return Result{ 0, false };
                }
                targets.push_back(Target{ origin.entity, origin.name, origin.x, origin.y,
                    origin.z, origin.yaw, origin.pitch });
            }

            std::int32_t touched = 0;
            std::string cleared;
            for (const auto& target : targets) {
                if (origin.game->remove_effects(target.entity, -1)) {
                    ++touched;
                    cleared = target.name;
                }
            }
            if (touched == 0) {
                origin.say("Nothing changed. Targets had no effects to clear");
                return Result{ 0, false };
            }
            if (touched == 1) {
                origin.say(std::format("Removed all effects from {}", cleared));
            }
            else {
                origin.say(std::format("Removed all effects from {} players", touched));
            }
            return Result{ touched, true };
        }

        Result run_clear_one(Exec& exec) {
            Origin& origin = exec.origin;
            if (origin.game == nullptr) {
                return Result{ 0, false };
            }
            std::vector<Target> targets;
            if (!select_targets(exec, targets)) {
                return Result{ 0, false };
            }
            std::string effect_name;
            const std::int32_t* effect_id = resolve_effect(exec, effect_name);
            if (effect_id == nullptr) {
                return Result{ 0, false };
            }

            std::int32_t touched = 0;
            std::string cleared;
            for (const auto& target : targets) {
                if (origin.game->remove_effects(target.entity, *effect_id)) {
                    ++touched;
                    cleared = target.name;
                }
            }
            if (touched == 0) {
                origin.say("Nothing changed. Targets had no such effect");
                return Result{ 0, false };
            }
            if (touched == 1) {
                origin.say(std::format("Removed {} from {}", effect_name, cleared));
            }
            else {
                origin.say(std::format("Removed {} from {} players", effect_name, touched));
            }
            return Result{ touched, true };
        }

        Result give_finite(Exec& exec) { return run_give(exec, false); }
        Result give_infinite(Exec& exec) { return run_give(exec, true); }


    } // namespace

    // /effect give <targets> <effect> [seconds|infinite] [amplifier] [hideParticles] and
    // /effect clear [targets] [effect]. The duration defaults to thirty seconds, one tick
    // for an instant effect and forever for the word "infinite".
    void install_effect(Registry& registry) {
        Node& effect = registry.root().literal("effect", Capability::Operator);

        Node& clear = effect.literal("clear");
        clear.executes(run_clear_all);
        Node& clear_targets = clear.argument("targets", Parser::players());
        clear_targets.executes(run_clear_all);
        Node& clear_spell = clear_targets.argument("effect", Parser::resource_location());
        clear_spell.suggests("minecraft:ask_server").executes(run_clear_one);

        Node& give = effect.literal("give");
        Node& targets = give.argument("targets", Parser::players());
        Node& spell = targets.argument("effect", Parser::resource_location());
        spell.suggests("minecraft:ask_server");
        spell.executes(give_finite);

        Node& seconds = spell.argument("seconds", Parser::integer(1, true, 1000000));
        seconds.executes(give_finite);
        Node& amplifier = seconds.argument("amplifier", Parser::integer(0, true, 255));
        amplifier.executes(give_finite);
        amplifier.argument("hideParticles", Parser::boolean()).executes(give_finite);

        Node& infinite = spell.literal("infinite");
        infinite.executes(give_infinite);
        Node& infinite_amplifier = infinite.argument("amplifier", Parser::integer(0, true, 255));
        infinite_amplifier.executes(give_infinite);
        infinite_amplifier.argument("hideParticles", Parser::boolean()).executes(give_infinite);
    }

} // namespace terila::commands
