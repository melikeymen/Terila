#include "commands/registry.hpp"
#include "item/enchanting.hpp"

#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <vector>

namespace terila::commands {

    namespace {

        std::string describe_level(std::int64_t level, const item::data::EnchantmentSpec& spec) {
            // The game writes the level after the name unless it is the only one there is.
            if (level == 1 && spec.max_level == 1) {
                return std::string(spec.id);
            }
            return std::format("{} {}", spec.id, level);
        }

        Result run_enchant(Exec& exec) {
            Origin& origin = exec.origin;
            if (origin.game == nullptr) {
                return Result{ 0, false };
            }

            const auto* name = exec.args.get<std::string>("enchantment");
            if (name == nullptr) {
                return Result{ 0, false };
            }
            const item::data::EnchantmentSpec* spec = item::find_enchantment(*name);
            if (spec == nullptr) {
                origin.say("Unknown enchantment: " + *name);
                return Result{ 0, false };
            }

            std::int64_t level = 1;
            if (const auto* given = exec.args.get<std::int64_t>("level")) {
                level = *given;
            }
            if (level > spec->max_level) {
                origin.say(std::format(
                    "{} is higher than the maximum level of {} supported by that enchantment",
                    level, spec->max_level));
                return Result{ 0, false };
            }

            const auto* selector = exec.args.get<Selector>("targets");
            if (selector == nullptr) {
                return Result{ 0, false };
            }
            std::string error;
            const std::vector<Target> targets = targets_of(*selector, origin, error);
            if (targets.empty()) {
                origin.say(error.empty() ? "No player was found" : error);
                return Result{ 0, false };
            }

            std::int32_t touched = 0;
            for (const auto& target : targets) {
                const auto held = origin.game->main_hand(target.entity);
                if (!held.has_value()) {
                    if (targets.size() == 1) {
                        origin.say(std::format("{} is not holding any item", target.name));
                        return Result{ 0, false };
                    }
                    continue;
                }

                // One message covers both refusals the game reports the same way: an item
                // the enchantment does not go on, and an enchantment that clashes with one
                // already on the item.
                const item::Components current = held->components != nullptr
                    ? *held->components
                    : item::Components{};
                const bool supported = item::can_enchant(held->id, *name);
                const bool settled = supported && item::compatible_with(current, *name);
                if (!settled) {
                    if (targets.size() == 1) {
                        origin.say(std::format("{} cannot support that enchantment", held->id));
                        return Result{ 0, false };
                    }
                    continue;
                }

                item::Components updated = current;
                if (!item::apply(updated, *name, static_cast<std::int32_t>(level))) {
                    continue;
                }
                const item::ComponentsPtr patch = updated.empty()
                    ? item::ComponentsPtr{}
                    : std::make_shared<const item::Components>(std::move(updated));
                if (origin.game->set_main_hand(target.entity, held->id, patch)) {
                    ++touched;
                }
            }

            if (touched == 0) {
                origin.say("Nothing changed. Targets either have no item in their hands or the"
                    " enchantment could not be applied");
                return Result{ 0, false };
            }

            const std::string spell = describe_level(level, *spec);
            if (touched == 1) {
                const std::string& who = targets.size() == 1 ? targets.front().name : "one";
                origin.say(std::format("Applied enchantment {} to {}'s item", spell, who));
            }
            else {
                origin.say(std::format("Applied enchantment {} to {} entities", spell, touched));
            }
            return Result{ touched, true };
        }

    } // namespace

    // /enchant <targets> <enchantment> [level]: the level defaults to one, and a level of
    // zero takes an enchantment off again.
    void install_enchant(Registry& registry) {
        Node& enchant = registry.root().literal("enchant", Capability::Operator);
        Node& targets = enchant.argument("targets", Parser::players());
        Node& spell = targets.argument("enchantment", Parser::resource_location());
        spell.executes(run_enchant);
        spell.argument("level", Parser::integer(0)).executes(run_enchant);
    }

} // namespace terila::commands
