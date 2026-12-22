#include "plugin/host_state.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "log/logger.hpp"

namespace terila::plugin {
    namespace internal {

        // The chat sink is the host's one way out to the players; the server installs it and
        // the plugin host only knows that a line of text leaves. It lives outside the wasm
        // side so the gate stays buildable without a runtime.
        std::function<bool(std::int32_t, std::string_view)>& chat_sink() {
            static std::function<bool(std::int32_t, std::string_view)> sink;
            return sink;
        }

        // Same for the player list: the host knows only that somebody can enumerate the online
        // players and read one of them by index.
        PlayerSource& player_source() {
            static PlayerSource source;
            return source;
        }

        // And the way a plugin asks for a player to be moved, which only the connection that
        // owns that player can carry out.
        PlayerTeleport& teleport_sink() {
            static PlayerTeleport sink;
            return sink;
        }

        // And the way a plugin asks for a player to be removed, which the connection that owns
        // that player carries out.
        PlayerKick& kick_sink() {
            static PlayerKick sink;
            return sink;
        }

        // The world a plugin reads: the generated columns with the edits on top of them, which
        // only the server can answer.
        WorldSource& world_source() {
            static WorldSource source;
            return source;
        }

        // The server's one way to put a state into the world. A plugin never writes the
        // overlay itself: the world is the server's, and physics and the saved column hang
        // off the same path a command takes.
        WorldWrite& world_write() {
            static WorldWrite sink;
            return sink;
        }

        // The player inventory a plugin reads or changes: only the connection that owns the
        // slots can answer.
        ItemAccess& item_access() {
            static ItemAccess access;
            return access;
        }

        // And the window a plugin draws for a player: the connection that owns that player
        // shows it and reports every click back through the same path.
        GuiOpen& gui_open_sink() {
            static GuiOpen sink;
            return sink;
        }

        GuiSet& gui_set_sink() {
            static GuiSet sink;
            return sink;
        }

        GuiClose& gui_close_sink() {
            static GuiClose sink;
            return sink;
        }

        // The windows plugins have open, under the id each plugin was given. The connection's
        // own window number is per player, so the id and the entity together name one window.
        std::unordered_map<std::int32_t, OpenGui>& open_guis() {
            static std::unordered_map<std::int32_t, OpenGui> windows;
            return windows;
        }

        std::int32_t& next_gui_id() {
            static std::int32_t next = 0;
            return next;
        }

        // A plugin's own key/value store. The host owns the file next to the grants, so the
        // plugin id is the namespace and one plugin's keys can never name another's data.
        std::map<std::string, StorageStore, std::less<>>& storage_stores() {
            static std::map<std::string, StorageStore, std::less<>> stores;
            return stores;
        }

        // Where the stores live; load_all sets it before the first package is read.
        std::filesystem::path& storage_root() {
            static std::filesystem::path root;
            return root;
        }

        constexpr char kStorageMagic[4] = { 'T', 'K', 'V', 'S' };
        constexpr std::uint32_t kStorageVersion = 1;

        std::uint32_t storage_u32(const std::uint8_t* in) {
            return static_cast<std::uint32_t>(in[0]) |
                (static_cast<std::uint32_t>(in[1]) << 8) |
                (static_cast<std::uint32_t>(in[2]) << 16) |
                (static_cast<std::uint32_t>(in[3]) << 24);
        }

        void storage_u32_out(std::string& out, std::uint32_t value) {
            for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>(value >> (8 * i)));
        }

        // Writes one store, length-prefixed records after a short header. The bytes go to a
        // temporary file that is then renamed, so a crash leaves the old store or the new one
        // and never half of each.
        void write_storage(StorageStore& store, std::string_view id) {
            std::error_code ec;
            std::filesystem::create_directories(store.path.parent_path(), ec);
            std::string bytes(kStorageMagic, 4);
            storage_u32_out(bytes, kStorageVersion);
            storage_u32_out(bytes, static_cast<std::uint32_t>(store.entries.size()));
            for (const auto& [key, value] : store.entries) {
                storage_u32_out(bytes, static_cast<std::uint32_t>(key.size()));
                bytes += key;
                storage_u32_out(bytes, static_cast<std::uint32_t>(value.size()));
                bytes += value;
            }
            const auto temporary = store.path.string() + ".tmp";
            {
                std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
                if (!out) {
                    LOG_WARN(Plugin, "{}: cannot write its store at {}", id, store.path.string());
                    return;
                }
                out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                if (!out) {
                    LOG_WARN(Plugin, "{}: its store was only partly written", id);
                    return;
                }
            }
            std::filesystem::remove(store.path, ec);
            std::filesystem::rename(temporary, store.path, ec);
            if (ec) {
                LOG_WARN(Plugin, "{}: cannot install its store at {}", id, store.path.string());
                return;
            }
            store.dirty = false;
        }

        // A store the host cannot parse is set aside rather than deleted, so an operator still
        // has the bytes the plugin wrote; the plugin starts empty instead of failing to load.
        void discard_storage(StorageStore& store, std::string_view id) {
            std::error_code ec;
            const auto stamp = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const auto aside = store.path.string() + ".corrupt-" + std::to_string(stamp);
            std::filesystem::rename(store.path, aside, ec);
            LOG_WARN(Plugin, "{}: its store at {} is not readable and was set aside as {}", id,
                store.path.string(), aside);
            store.entries.clear();
            store.dirty = false;
        }

        void read_storage(StorageStore& store, std::string_view id) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(store.path, ec)) return;
            std::ifstream in(store.path, std::ios::binary);
            if (!in) {
                discard_storage(store, id);
                return;
            }
            const std::string bytes{ std::istreambuf_iterator<char>(in),
                std::istreambuf_iterator<char>() };
            // Windows will not rename a file that is still open, and a corrupt store is
            // renamed aside below.
            in.close();
            const auto* raw = reinterpret_cast<const std::uint8_t*>(bytes.data());
            if (bytes.size() < 12 || std::memcmp(raw, kStorageMagic, 4) != 0 ||
                storage_u32(raw + 4) != kStorageVersion) {
                discard_storage(store, id);
                return;
            }

            const std::uint32_t count = storage_u32(raw + 8);
            std::size_t offset = 12;
            std::map<std::string, std::string> entries;
            std::size_t total = 0;
            bool good = true;
            for (std::uint32_t i = 0; i < count && good; ++i) {
                good = offset + 4 <= bytes.size();
                if (!good) break;
                const std::uint32_t key_length = storage_u32(raw + offset);
                offset += 4;
                good = key_length >= 1 && key_length <= abi::kMaxStorageKey &&
                    offset + key_length + 4 <= bytes.size();
                if (!good) break;
                const std::string key(bytes.data() + offset, key_length);
                offset += key_length;
                const std::uint32_t value_length = storage_u32(raw + offset);
                offset += 4;
                good = value_length <= abi::kMaxStorageValue &&
                    offset + value_length <= bytes.size() &&
                    total + value_length <= abi::kMaxStorageTotal;
                if (!good) break;
                total += value_length;
                entries[key] = std::string(bytes.data() + offset, value_length);
                offset += value_length;
            }
            if (!good || offset != bytes.size() || entries.size() != count) {
                discard_storage(store, id);
                return;
            }
            store.entries = std::move(entries);
            store.dirty = false;
        }

        void flush_storage(StorageStore& store, std::string_view id) {
            if (!store.dirty) return;
            write_storage(store, id);
        }

        // At most one pass every thirty seconds, checked when a store changes, so a plugin that
        // never writes never causes a write and a busy one does not write on every call.
        void flush_dirty_storage() {
            static auto last = std::chrono::steady_clock::now() - std::chrono::seconds(30);
            const auto now = std::chrono::steady_clock::now();
            if (now - last < std::chrono::seconds(30)) return;
            last = now;
            for (auto& [id, store] : storage_stores()) {
                flush_storage(store, id);
            }
        }

        void close_storage(std::string_view id) {
            const auto it = storage_stores().find(id);
            if (it == storage_stores().end()) return;
            flush_storage(it->second, id);
            storage_stores().erase(it);
        }

        // The command names the plugins registered, each with the plugin that owns it, in the
        // order the host accepted them. A name outlives nothing: it leaves with the plugin that
        // registered it, so a connection that asks later sees the set still answerable.
        // The packet ids each plugin asked to see. One list per plugin, dropped with it, so a
        // released plugin hears nothing more.
        std::map<std::string, std::vector<std::int32_t>>& packet_watches() {
            static std::map<std::string, std::vector<std::int32_t>> watches;
            return watches;
        }

        // The packet ids each plugin may drop. Separate from the watches, because seeing a
        // packet and being allowed to keep the server from handling it are two grants.
        std::map<std::string, std::vector<std::int32_t>>& packet_vetoes() {
            static std::map<std::string, std::vector<std::int32_t>> vetoes;
            return vetoes;
        }

        // One timer a plugin asked the host for. The id is what its terila_tick export
        // receives; an interval of zero makes it a single call, and a repeating timer keeps
        // its interval instead of restarting from zero, so a late tick does not drift.
        std::map<std::string, std::vector<Timer>>& plugin_timers() {
            static std::map<std::string, std::vector<Timer>> timers;
            return timers;
        }

        // Timer ids come from the host, never from the plugin, so one plugin cannot name a
        // timer another one holds. The counter wraps rather than handing out zero, which is
        // what a failed start answers.
        std::int32_t next_timer_id() {
            static std::int32_t last = 0;
            if (++last <= 0) last = 1;
            return last;
        }

        std::vector<std::pair<std::string, std::string>>& registered_commands() {
            static std::vector<std::pair<std::string, std::string>> list;
            return list;
        }


    } // namespace internal
} // namespace terila::plugin
