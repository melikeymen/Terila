#pragma once

#include "commands/node.hpp"
#include "commands/origin.hpp"
#include "data/registry_data.hpp"
#include "item/components.hpp"
#include "protocol/command_tree.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace terila::commands {

    // The grammar of every command this server runs, and the source of the tree the client
    // receives. One registry serves parsing, execution and the wire, so a command cannot
    // exist in one place and be missing from another.
    class Registry {
    public:
        Registry(const data::RegistryData& data, const item::ComponentIds& components);

        // Registers the built-in commands. Called once, before any line is parsed.
        void install_all();

        // Parses and runs one line, without the leading slash. Nested commands share the
        // scope, so /execute cannot deepen or widen without bound.
        Result run(Origin& origin, std::string_view line, RunScope& scope);

        std::vector<protocol::CommandNode> wire_tree() const;

        // The top-level names, sorted, and the executable forms under one of them, written
        // the way /help writes them ("give <item> <count>").
        std::vector<std::string> command_names() const;
        std::vector<std::string> usage_lines(std::string_view command, std::size_t limit) const;

        Node& root() { return root_; }
        const data::RegistryData& data() const { return data_; }
        const item::ComponentIds& components() const { return components_; }

        // One block state as the grammar can test it: the block it belongs to and the
        // variant behind the id. The views point into the registry data.
        struct StateLookup {
            std::string_view block;
            const data::BlockStateInfo* variant = nullptr;
        };
        std::optional<StateLookup> state_lookup(std::int32_t id) const;

        // The parsers that need registry data carry it with them.
        Parser item_parser() const;
        Parser block_state_parser() const;
        std::int32_t parser_id(std::string_view wire, std::int32_t fallback) const;

    private:
        const data::RegistryData& data_;
        const item::ComponentIds& components_;
        Node root_;
        // State id to the block that owns it, built once from the loaded block table.
        std::unordered_map<std::int32_t, StateLookup> state_index_;
    };

    // Installed by command_*.cpp, one per command family.
    void install_give(Registry& registry);
    void install_enchant(Registry& registry);
    void install_effect(Registry& registry);
    void install_time(Registry& registry);
    void install_execute(Registry& registry);
    void install_gamemode(Registry& registry);
    void install_teleport(Registry& registry);
    void install_summon(Registry& registry);
    void install_message(Registry& registry);
    void install_kill(Registry& registry);
    void install_query(Registry& registry);
    void install_say(Registry& registry);
    void install_edit(Registry& registry);
    void install_world_state(Registry& registry);
    void install_damage(Registry& registry);
    void install_clone(Registry& registry);
    void install_spawn(Registry& registry);
    void install_clear(Registry& registry);
    void install_server_control(Registry& registry);
    void install_plugins(Registry& registry);
    void install_op_admin(Registry& registry);

    // What the plugin host can tell an operator and what it can re-read. The commands module
    // never includes the host: the server installs these once, before the first registry is
    // built, and a build without plugins leaves them empty and answers "unavailable".
    struct PluginAdmin {
        // One printable line per package, in load order.
        std::function<std::vector<std::string>()> report;
        // Reads one package again, or every package when the id is empty.
        std::function<bool(std::string_view)> reload;
        // Stops one package without touching its files. A reload starts it again.
        std::function<bool(std::string_view)> stop;
        // One package in detail: the gate's answer, its capabilities and its budgets. Empty
        // when the id names nothing that loaded.
        std::function<std::vector<std::string>(std::string_view)> describe;
    };
    void set_plugin_admin(PluginAdmin admin);

    // One line of the operator store as the permission commands show it.
    struct OpEntry {
        std::string uuid;   // dashed, lowercase hex
        std::string name;
        Capability level = Capability::Everyone;
    };

    // What the permission commands can tell the store and the players. The commands
    // module never includes the permission store: the server installs these once, and a
    // build without a store leaves them empty and answers "unavailable".
    struct OpAdmin {
        // The uuid and name of one joined player, for the commands that write the
        // store. False when no player with that entity id is online.
        std::function<bool(std::int32_t entity, std::string& uuid, std::string& name)> identity_of;
        // Writes the store. False when the store refused the write.
        std::function<bool(std::string_view uuid, std::string_view name, Capability level)> grant;
        std::function<bool(std::string_view uuid)> revoke;
        // Every entry, in file order.
        std::function<std::vector<OpEntry>()> list;
    };
    void set_op_admin(OpAdmin admin);
    void install_weather(Registry& registry);
    void install_experience(Registry& registry);
    void install_advancement(Registry& registry);

    // Resolves a selector against the players the origin can see, with the error the command
    // should report when nothing matched.
    std::vector<Target> targets_of(const Selector& selector, const Origin& origin,
        std::string& error);

    // Resolves an unresolved position against a base point. A relative coordinate adds to
    // the base, a local one is measured along the base's facing.
    void resolve_position(const Position& position, double base_x, double base_y,
        double base_z, float yaw, float pitch, double& x, double& y, double& z);

    // The root names of every built-in command: a plugin may not register one of these
    // because the word already belongs to the server's own grammar. The list follows the
    // install_* registrations in src/commands/commands/*.cpp; a new built-in command must be
    // added here as well as to its own install_* function.
    inline std::vector<std::string> builtin_command_names() {
        static const std::vector<std::string> names = {
            "advancement", "clear", "clone", "damage", "defaultgamemode", "difficulty",
            "effect", "enchant", "execute", "experience", "fill", "gamemode", "give",
            "help", "kill", "list", "me", "msg", "op", "ops", "plugins", "say",
            "seed", "setblock", "setidletimeout", "setworldspawn", "spawnpoint",
            "stop", "summon", "teleport", "tell", "tp", "version", "weather", "w", "xp"
        };
        return names;
    }

    // True when a name is already owned by a built-in command and a plugin may not register it.
    inline bool is_builtin_command(std::string_view name) {
        return std::find(builtin_command_names().begin(), builtin_command_names().end(),
            std::string(name)) != builtin_command_names().end();
    }

} // namespace terila::commands
