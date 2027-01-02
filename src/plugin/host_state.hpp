#pragma once

// The state the host keeps outside any one plugin: the sinks the server installs, the windows
// plugins drew, the command names they registered, the packet ids they watch or may drop, their
// timers and their own key/value stores. It is declared here so the parts of the host can be
// separate translation units without either of them owning the others' state.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "plugin/services.hpp"
#include "terila/abi.hpp"

namespace terila::plugin {
    namespace internal {

        namespace abi = terila::sdk::abi;

        // The server's ways out: chat to the players, the online player list, a kick, a
        // teleport, the world a plugin reads and writes, and the window it draws. A missing
        // sink answers "unavailable" instead of pretending the call worked.
        std::function<bool(std::int32_t, std::string_view)>& chat_sink();
        PlayerSource& player_source();
        PlayerTeleport& teleport_sink();
        PlayerKick& kick_sink();
        WorldSource& world_source();
        WorldWrite& world_write();
        ItemAccess& item_access();
        GuiOpen& gui_open_sink();
        GuiSet& gui_set_sink();
        GuiClose& gui_close_sink();

        // A window a plugin opened for one player. The connection's own window number is per
        // player, so the plugin id and the entity together name one window.
        struct OpenGui {
            std::string plugin;
            std::int32_t entity = 0;
            std::int32_t window = 0;
            std::int32_t slots = 0;
        };

        std::unordered_map<std::int32_t, OpenGui>& open_guis();
        std::int32_t& next_gui_id();

        // A plugin's own key/value store: one file, owned by the host, named after the id the
        // grant was written for.
        struct StorageStore {
            std::filesystem::path path;
            std::map<std::string, std::string> entries;
            bool dirty = false;
        };

        // The stores the host currently owns, counted by the open and close pair in the wasm
        // side; a build without a runtime has no stores to report.
        std::size_t& opened_stores();

        std::map<std::string, StorageStore, std::less<>>& storage_stores();
        std::filesystem::path& storage_root();

        void write_storage(StorageStore& store, std::string_view id);
        void read_storage(StorageStore& store, std::string_view id);
        void flush_storage(StorageStore& store, std::string_view id);
        // Writes the stores that changed, at most once every thirty seconds.
        void flush_dirty_storage();
        void close_storage(std::string_view id);

        // The packet ids each plugin asked to see, and the ones it may keep the server from
        // handling. Two lists, because seeing a packet and dropping it are separate grants.
        std::map<std::string, std::vector<std::int32_t>>& packet_watches();
        std::map<std::string, std::vector<std::int32_t>>& packet_vetoes();

        // One timer a plugin asked the host for. An interval of zero makes it a single call,
        // and a repeating timer keeps its interval instead of restarting from zero.
        struct Timer {
            std::int32_t id = 0;
            std::int32_t remaining = 0;
            std::int32_t interval = 0;
        };

        std::map<std::string, std::vector<Timer>>& plugin_timers();
        std::int32_t next_timer_id();

        // One command a plugin registered: the plugin that owns the name, the name itself, and
        // the capability level a sender must reach for the host to run the line. Levels are the
        // commands::Capability numbering (Everyone=0 .. Owner=3); the host refuses a sender
        // below the level the word was registered with.
        struct RegisteredCommand {
            std::string plugin;
            std::string name;
            std::int32_t level = 0;
        };

        // The commands the plugins registered, with the plugin that owns each one, in the
        // order the host accepted them.
        std::vector<RegisteredCommand>& registered_commands();

    } // namespace internal
} // namespace terila::plugin
