#pragma once

// The plugin host: it decides what is a plugin and what each one may do, and (when the build
// has a WebAssembly runtime) it turns the surviving packages into callable instances.
//
// The gate is the important half and it never depends on the runtime:
//
//   1. a pack is a plugin only when it has BOTH plugin.json and permissions.json
//   2. plugin.json must be schema 1, api_version 1, a valid id, and the folder must be
//      named after that id
//   3. permissions.json must name the same id and only capabilities this build has
//   4. the grant lives in the host's own directory; without one the plugin is disabled
//   5. what the plugin holds is requested INTERSECT granted, never the request
//
// A refusal is reported, never silently dropped, so an operator can see why a package did
// not start.

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "permissions/op_store.hpp"
#include "plugin/manifest.hpp"
#include "plugin/plugin_state.hpp"
#include "plugin/services.hpp"

namespace terila::plugin {

    // A plugin that keeps trapping is a broken plugin: the event is dropped, and after this
    // many traps the instance is released and the run continues without it.
    inline constexpr std::int32_t kMaxTraps = 32;

    struct Plugin {
        std::filesystem::path directory;
        Manifest manifest;
        std::vector<std::string> requested;
        std::vector<std::string> granted;
        std::vector<std::string> effective;

        // The budgets the grant set, or the defaults when it said nothing.
        std::int32_t fuel_per_call = kDefaultFuelPerCall;
        std::int32_t events_per_second = kDefaultEventsPerSecond;

        // The package passed every gate. A plugin can be accepted and still not enabled,
        // which is what a missing grant or a build without a runtime looks like.
        bool accepted = false;
        bool enabled = false;
        std::string status;  // "enabled" or one printable line saying why it is not
    };

    class PluginHost {
    public:
        static PluginHost& instance();

        // Scans `packs` for packages, reads `grants` (one file per plugin id) and loads what
        // survived. A missing directory is not an error: plugins are optional. `data` is where
        // a plugin's own store lives, one directory per id; empty means `plugins-data` next to
        // the packs, so a caller that only knows the two usual directories needs no third.
        void load_all(const std::filesystem::path& packs, const std::filesystem::path& grants,
            const std::filesystem::path& data = {});
        void unload_all();

        // Reads one package again from disk: its instance is released, its store is written
        // and read back, and the folder goes through the same gate it did at startup. A grant
        // an operator changed, or a module that was rebuilt, takes effect without restarting
        // the server. False when no package with that id was loaded.
        bool reload(std::string_view id);

        // Releases every instance and scans the pack directory again, for a change that moved
        // several packages at once. False when nothing was ever loaded to know where to look.
        bool reload_all();

        // Stops one plugin now, without touching its files: the package stays in the list with
        // the reason, so an operator can see why nothing answers and start it again with a
        // reload. The stop is written down, so the next start of the server reads the package
        // and leaves it stopped instead of starting something that misbehaved. False when no
        // package with that id was loaded.
        bool stop(std::string_view id);

        // One printable line per package, in load order: what was found and what the gate
        // decided about it. This is what an operator reads instead of the server's log.
        std::vector<std::string> report() const;

        // Everything the host knows about one package, one printable line at a time: the gate's
        // answer, where it was read from, what it asked for and what the grant allowed, its
        // budgets and what it holds right now. An operator writing a grant reads the request
        // and the effective set from here instead of guessing capability names. Empty when no
        // package has that id.
        std::vector<std::string> describe(std::string_view id) const;

        // The server's one way out to the players: target 0 is everyone, a positive id is one
        // player, and the sink answers false when no such player is online. An empty function
        // means nothing is listening, and chat.send answers "unavailable".
        void set_chat_sink(std::function<bool(std::int32_t, std::string_view)> sink);

        // The server's view of who is online, for player.read. A missing source makes
        // the two player functions answer "unavailable" instead of failing a call.
        void set_player_source(PlayerSource source);

        // The server's one way to draw a window for a player, for gui.open. A missing sink
        // makes every gui function answer "unavailable" instead of showing an empty frame.
        void set_gui_sinks(GuiOpen open, GuiSet set, GuiClose close);

        // A click the client reported on a window a plugin opened. The window belongs to one
        // player, so the same window number under another entity is somebody else's window.
        void dispatch_gui_click(std::int32_t entity, std::int32_t window, std::int32_t slot,
            std::int32_t button);

        // The server's one way to remove a player, for player.kick. A missing sink makes the
        // host function answer "unavailable" instead of closing anyone's connection.
        void set_player_kick(PlayerKick sink);

        // The server's one way to move a player, for player.teleport. A missing sink makes the
        // host function answer "unavailable" instead of moving anyone.
        void set_player_teleport(PlayerTeleport sink);

        // The server's view of a block or a biome, for world.read. A missing source makes both
        // world functions answer "unavailable" instead of inventing air.
        void set_world_source(WorldSource source);

        // The server's one way to put a block into the world, for world.write. A missing sink
        // makes the write answer "unavailable" instead of pretending it was applied.
        void set_world_write(WorldWrite sink);

        // The server's view of player inventories, for items.read and items.write.
        void set_item_access(ItemAccess access);

        // The operator store the host consults when a plugin command asks for a permission
        // level. Null — the default — means no store is wired and every plugin command is
        // refused: the check fails closed. The store must outlive the plugins.
        void set_op_store(permissions::OpStore* store);

        const std::vector<Plugin>& plugins() const noexcept { return plugins_; }

        // The command names the enabled plugins registered, in load order and without
        // duplicates. A connection puts them in the tree it sends so the client offers them;
        // nothing here parses or runs a line.
        std::vector<std::string> commands() const;
        // Instances the host currently holds: one store per enabled plugin, none for a plugin
        // that was refused or unloaded.
        std::size_t live_stores() const noexcept;
        bool has_runtime() const noexcept { return library_ != nullptr; }
        const std::string& runtime_name() const noexcept { return runtime_; }

        // Hands one chat line, slash included, to the plugins that hold chat.receive, in load
        // order, and stops at the first one that answers taken. False means none took it, so
        // the line is still the server's own command. The sender's uuid and name travel with
        // the line: a plugin command registered with a permission level is checked against
        // the operator store before it runs.
        bool dispatch_chat(std::int32_t sender, const std::array<std::uint8_t, 16>& sender_uuid,
            std::string_view sender_name, std::string_view text);

        // True when the sender's store level covers the level the command was registered
        // with. A sender the hub does not know (a zero uuid), or a build with no store
        // wired at all, is refused at every level: the check fails closed.
        bool sender_permits(std::int32_t required_level,
            const std::array<std::uint8_t, 16>& sender_uuid) const;

        // Hands one client packet to the plugins that asked for that id, before the server
        // acts on it. The payload is copied into each plugin's event window, so a plugin
        // never holds a pointer into the connection. True means a plugin that holds
        // packet.cancel named this id and asked for the packet to be dropped.
        bool dispatch_packet(std::int32_t id, const std::uint8_t* data, std::size_t size);

        // One game tick: moves every timer's countdown and calls the terila_tick export of a
        // plugin whose timer came due. Timers belong to the plugin that started them and leave
        // with it, so a released plugin is never called again.
        void tick();

        // Tells every plugin that holds player.events that a player joined or left. The id is
        // the entity id the players service reports, so a listener can read the record of a
        // player who just arrived; on a leave the record is already gone.
        void dispatch_player_event(std::int32_t entity, bool joined);

        // Offers a block break or placement to the plugins that hold block.events. The handler
        // gets the player's entity id, the cell and the state that would be removed or placed;
        // a non-zero answer cancels the edit before the server applies it.
        bool dispatch_block_event(std::int32_t entity, std::int32_t x, std::int32_t y,
            std::int32_t z, std::int32_t state, bool placed);

        // Calls an exported i32(i32, i32) function on an enabled plugin. Lifecycle hooks and
        // future host calls share this one path.
        bool call(std::string_view id, std::string_view function, std::int32_t first,
            std::int32_t second, std::int32_t& result, std::string& error);

    private:
        PluginHost() = default;
        PluginHost(const PluginHost&) = delete;
        PluginHost& operator=(const PluginHost&) = delete;

        void load_one(const std::filesystem::path& directory,
            const std::filesystem::path& grants);

        // Hands a typed line to the plugin that registered its first word, with the arguments
        // alone, and answers whether that plugin took it. A word nobody registered is not this
        // path's business and stays a chat line. The sender's uuid is checked against the
        // level the word was registered with before the plugin is called at all.
        bool run_command(std::int32_t sender, const std::array<std::uint8_t, 16>& sender_uuid,
            std::string_view sender_name, std::string_view line);

        // Releases a plugin's instance and records why, so a trap run cannot keep calling it.
        void disable(std::string_view id, std::int32_t traps);

        // Everything one plugin owns: its store, the window it drew, the commands it
        // registered, the packets it watched, its timers and its file. The package stays in
        // the list; only what the instance held goes away.
        void release(std::string_view id);


        std::vector<Plugin> plugins_;
        // Where the last scan looked, so a reload reads the same directories a start did.
        std::filesystem::path packs_;
        std::filesystem::path grants_;
        std::filesystem::path data_;
        // The operator's stops, read from the file beside the pack directory: the list and the
        // file that holds it are one module of their own.
        internal::StopList stopped_;
        void* library_ = nullptr;
        void* engine_ = nullptr;
        std::string runtime_;
        // The world's operator list, when the server wired one; null means every plugin
        // command is refused, because a level nobody can resolve is a level nobody reaches.
        permissions::OpStore* op_store_ = nullptr;
    };

} // namespace terila::plugin
