#pragma once

// The server's half of the plugin boundary. It decides where the packs and the grants live,
// hands the host what the server can answer for it, and releases the instances on shutdown.
// Everything the rest of the server does with plugins goes through this one object, so an
// event source or another host function is added in one place instead of in main().

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace terila::network {
    class PlayerHub;
}

namespace terila::world {
    class BlockWorld;
}

namespace terila::permissions {
    class OpStore;
}

namespace terila::server {

    class PluginRuntime {
    public:
        // Packs and grants sit next to the executable, like the world and the config files, so
        // a build started from any working directory reads the same ones.
        void load(const std::filesystem::path& install_root);

        // The operator store the host reads when a plugin command asks for a permission
        // level, forwarded to the host the same way the other setters are. The store must
        // outlive the plugins.
        void set_op_store(permissions::OpStore* store);

        // The hub has to outlive the plugins: unload() runs before it is destroyed, and the
        // callbacks installed here are only valid while it is alive.
        void attach(terila::network::PlayerHub& hub, terila::world::BlockWorld& world);

        // One game tick, called from the server's own loop, so a plugin timer is measured in the
        // same ticks a player's world moves in.
        void tick();

        void unload();

        // What /plugins shows: one line per package, in load order.
        std::vector<std::string> report() const;

        // What /plugins info shows for one package: its gate answer, its requested, granted
        // and effective capabilities, its budgets and what it holds now. Empty when no package
        // has that id.
        std::vector<std::string> describe(std::string_view id) const;

        // Reads one package again from disk, or every package when the id is empty. False
        // when the id names nothing that loaded.
        bool reload(std::string_view id);

        // Stops one plugin until it is read again. False when the id names nothing that
        // loaded.
        bool stop(std::string_view id);
    };

} // namespace terila::server
