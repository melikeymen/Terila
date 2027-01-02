#include "commands/registry.hpp"
#include "entity/experience.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <limits>
#include <string>
#include <vector>

namespace terila::commands {

    namespace {

        enum class Change { Add, Set, Query };
        enum class Unit { Points, Levels };

        const char* unit_noun(Unit unit, std::int64_t count) {
            if (unit == Unit::Levels) {
                return count == 1 ? "level" : "levels";
            }
            return count == 1 ? "point" : "points";
        }

        std::int32_t clamp_to_points(std::int64_t value) {
            constexpr std::int64_t kMax = std::numeric_limits<std::int32_t>::max();
            return static_cast<std::int32_t>(std::clamp<std::int64_t>(value, 0, kMax));
        }

        // The players the line named, with the error to report when a selector found none.
        bool collect_targets(Exec& exec, std::vector<Target>& out) {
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

        Result report_experience(Exec& exec, const std::vector<Target>& players, Unit unit) {
            Origin& origin = exec.origin;
            std::int64_t total = 0;
            std::string names;
            for (const auto& player : players) {
                total += unit == Unit::Levels
                    ? origin.game->experience_level(player.entity)
                    : origin.game->experience_points(player.entity);
                if (!names.empty()) {
                    names += ", ";
                }
                names += player.name;
            }

            if (players.size() == 1) {
                origin.say(std::format("{} has {} experience {}", players.front().name, total,
                    unit_noun(unit, total)));
            }
            else {
                origin.say(std::format("{} have a combined total of {} experience {}", names,
                    total, unit_noun(unit, total)));
            }

            constexpr std::int64_t kMax = std::numeric_limits<std::int32_t>::max();
            return Result{ static_cast<std::int32_t>(std::min(total, kMax)), true };
        }

        Result run_xp(Exec& exec, Change change, Unit unit) {
            Origin& origin = exec.origin;
            if (origin.game == nullptr) {
                return Result{ 0, false };
            }

            std::vector<Target> players;
            if (!collect_targets(exec, players)) {
                return Result{ 0, false };
            }

            if (change == Change::Query) {
                return report_experience(exec, players, unit);
            }

            const auto* amount = exec.args.get<std::int64_t>("amount");
            if (amount == nullptr) {
                return Result{ 0, false };
            }

            std::int32_t new_points = 0;
            std::int32_t new_level = 0;
            std::int32_t touched = 0;
            for (const auto& player : players) {
                const std::int32_t points = origin.game->experience_points(player.entity);
                const std::int32_t level = origin.game->experience_level(player.entity);

                std::int32_t target_points = points;
                std::int32_t target_level = level;
                if (unit == Unit::Points) {
                    target_points = clamp_to_points(change == Change::Add
                        ? static_cast<std::int64_t>(points) + *amount
                        : *amount);
                    target_level = terila::entity::level_for_experience(target_points);
                }
                else {
                    const std::int64_t wanted = change == Change::Add
                        ? static_cast<std::int64_t>(level) + *amount
                        : *amount;
                    target_level = static_cast<std::int32_t>(std::clamp<std::int64_t>(wanted, 0,
                        terila::entity::kMaxExperienceLevel));
                    target_points =
                        clamp_to_points(terila::entity::experience_for_level(target_level));
                }

                if (!origin.game->set_experience(player.entity, target_points, target_level)) {
                    continue;
                }
                new_points = target_points;
                new_level = target_level;
                ++touched;
            }

            if (touched == 0) {
                origin.say("No player was found");
                return Result{ 0, false };
            }

            if (players.size() == 1) {
                if (change == Change::Add) {
                    origin.say(std::format("Gave {} {} experience {}", players.front().name,
                        *amount, unit_noun(unit, *amount)));
                }
                else if (unit == Unit::Levels) {
                    origin.say(std::format("Set {}'s experience level to {}",
                        players.front().name, new_level));
                }
                else {
                    origin.say(std::format("Set {}'s experience points to {}",
                        players.front().name, new_points));
                }
            }
            else if (change == Change::Add) {
                origin.say(std::format("Gave {} experience {} to {} players", *amount,
                    unit_noun(unit, *amount), touched));
            }
            else if (unit == Unit::Levels) {
                origin.say(std::format("Set experience level of {} players to {}", touched,
                    new_level));
            }
            else {
                origin.say(std::format("Set experience points of {} players to {}", touched,
                    new_points));
            }

            return Result{ touched, true };
        }

        Result add_points(Exec& exec) { return run_xp(exec, Change::Add, Unit::Points); }
        Result add_levels(Exec& exec) { return run_xp(exec, Change::Add, Unit::Levels); }
        Result set_points(Exec& exec) { return run_xp(exec, Change::Set, Unit::Points); }
        Result set_levels(Exec& exec) { return run_xp(exec, Change::Set, Unit::Levels); }
        Result query_points(Exec& exec) { return run_xp(exec, Change::Query, Unit::Points); }
        Result query_levels(Exec& exec) { return run_xp(exec, Change::Query, Unit::Levels); }

        // The amount is the widest integer a command carries, because a level can be taken
        // away as readily as given.
        Node& amount_argument(Node& targets) {
            return targets.argument("amount", Parser::integer(-2147483648));
        }

    } // namespace

    void install_experience(Registry& registry) {
        Node& xp = registry.root().literal("xp", Capability::Operator);

        Node& add = xp.literal("add");
        Node& add_amount = amount_argument(add.argument("targets", Parser::players()));
        add_amount.executes(add_points);
        add_amount.literal("points").executes(add_points);
        add_amount.literal("levels").executes(add_levels);

        Node& set = xp.literal("set");
        Node& set_amount = amount_argument(set.argument("targets", Parser::players()));
        set_amount.executes(set_points);
        set_amount.literal("points").executes(set_points);
        set_amount.literal("levels").executes(set_levels);

        Node& query = xp.literal("query");
        Node& query_targets = query.argument("targets", Parser::players());
        query_targets.literal("points").executes(query_points);
        query_targets.literal("levels").executes(query_levels);
    }

} // namespace terila::commands
