#include "plugin/plugin_host.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "log/logger.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

// The runtime is loaded at run time, exactly like the worldgen device's OpenCL loader, so a
// build without the C API header still starts and still enforces the gate. Only when the
// spike/host is compiled with TERILA_HAVE_WASMTIME is there a wasm side at all.
#if defined(TERILA_HAVE_WASMTIME)
#include <wasmtime.h>
#endif

namespace terila::plugin {

    namespace {

        namespace abi = terila::sdk::abi;

        constexpr const char* kManifestFile = "plugin.json";
        constexpr const char* kRequestFile = "permissions.json";

        bool read_json(const std::filesystem::path& path, nlohmann::json& out,
            std::string& error) {
            std::ifstream in(path, std::ios::binary);
            if (!in) {
                error = "cannot be read";
                return false;
            }
            try {
                in >> out;
            }
            catch (const std::exception& failure) {
                error = failure.what();
                return false;
            }
            if (out.is_discarded()) {
                error = "is not valid JSON";
                return false;
            }
            return true;
        }

        std::string refused(const Problem& problem) {
            return "refused: " + problem.text();
        }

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
        struct OpenGui {
            std::string plugin;
            std::int32_t entity = 0;
            std::int32_t window = 0;
            std::int32_t slots = 0;
        };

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
        struct StorageStore {
            std::filesystem::path path;
            std::map<std::string, std::string> entries;
            bool dirty = false;
        };

        std::map<std::string, StorageStore>& storage_stores() {
            static std::map<std::string, StorageStore> stores;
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
            const auto it = storage_stores().find(std::string(id));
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
        struct Timer {
            std::int32_t id = 0;
            std::int32_t remaining = 0;
            std::int32_t interval = 0;
        };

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

#if defined(TERILA_HAVE_WASMTIME)

        // What one plugin's host functions share: its id for prefixes and its share of the
        // event budget. The design budgets the plugin, not the function, so every host
        // function of a plugin draws from this one window. The slot owns the record and the
        // runtime is handed the pointer as the function environment.
        struct HostCall {
            std::string id;
            std::int32_t per_second = 0;
            std::int32_t used = 0;
            std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();

            // The handles this plugin was given, by api id, in id order. A call names one and
            // the host answers from this table, so a number the plugin made up reaches nothing.
            std::map<std::uint16_t, std::uint32_t> handles;

            std::uint16_t api_of(std::uint32_t handle) const {
                for (const auto& entry : handles) {
                    if (entry.second == handle) return entry.first;
                }
                return 0;
            }

            bool holds(std::uint32_t handle, std::uint16_t api) const {
                return handle != 0 && api_of(handle) == api;
            }

            bool take() {
                if (per_second <= 0) return true;
                const auto now = std::chrono::steady_clock::now();
                if (now - window >= std::chrono::seconds(1)) {
                    window = now;
                    used = 0;
                }
                if (used >= per_second) return false;
                ++used;
                return true;
            }
        };

        struct Slot {
            wasmtime_store_t* store = nullptr;
            wasmtime_instance_t instance{};
            std::int32_t fuel = kDefaultFuelPerCall;
            std::int32_t traps = 0;
            // Outlives every host function that points at it: the store is closed first.
            std::unique_ptr<HostCall> call;
        };

        // Loaded plugins own one store each, so a runaway plugin cannot disturb another one's
        // fuel or state. The instance is a handle and is kept by value, so there is no
        // allocation of its own that could be lost.
        std::map<std::string, Slot>& slots() {
            static std::map<std::string, Slot> store;
            return store;
        }

        template <typename Fn>
        Fn symbol(void* library, const char* name) {
#ifdef _WIN32
            return reinterpret_cast<Fn>(::GetProcAddress(static_cast<HMODULE>(library), name));
#else
            return reinterpret_cast<Fn>(::dlsym(library, name));
#endif
        }

        // The part of the C API the host uses. Resolved by name so nothing is linked in.
        struct WasmApi {
            decltype(&::wasm_engine_new) engine_new = nullptr;
            decltype(&::wasm_engine_delete) engine_delete = nullptr;
            decltype(&::wasm_config_new) config_new = nullptr;
            decltype(&::wasmtime_config_consume_fuel_set) consume_fuel_set = nullptr;
            decltype(&::wasm_engine_new_with_config) engine_new_with_config = nullptr;
            decltype(&::wasmtime_store_new) store_new = nullptr;
            decltype(&::wasmtime_store_delete) store_delete = nullptr;
            decltype(&::wasmtime_store_context) store_context = nullptr;
            decltype(&::wasmtime_module_new) module_new = nullptr;
            decltype(&::wasmtime_module_delete) module_delete = nullptr;
            decltype(&::wasmtime_instance_export_get) export_get = nullptr;
            decltype(&::wasmtime_func_call) func_call = nullptr;
            decltype(&::wasmtime_context_set_fuel) context_set_fuel = nullptr;
            decltype(&::wasmtime_error_delete) error_delete = nullptr;
            decltype(&::wasmtime_error_message) error_message = nullptr;
            decltype(&::wasm_trap_delete) trap_delete = nullptr;
            decltype(&::wasm_valtype_new) valtype_new = nullptr;
            decltype(&::wasm_valtype_vec_new) valtype_vec_new = nullptr;
            decltype(&::wasm_functype_new) functype_new = nullptr;
            decltype(&::wasm_functype_delete) functype_delete = nullptr;
            decltype(&::wasm_byte_vec_delete) byte_vec_delete = nullptr;
            decltype(&::wasmtime_linker_new) linker_new = nullptr;
            decltype(&::wasmtime_linker_define_func) linker_define_func = nullptr;
            decltype(&::wasmtime_linker_instantiate) linker_instantiate = nullptr;
            decltype(&::wasmtime_linker_delete) linker_delete = nullptr;
            decltype(&::wasmtime_caller_context) caller_context = nullptr;
            decltype(&::wasmtime_caller_export_get) caller_export_get = nullptr;
            decltype(&::wasmtime_memory_data) memory_data = nullptr;
            decltype(&::wasmtime_memory_data_size) memory_data_size = nullptr;

            bool resolve(void* library) {
                engine_new = symbol<decltype(engine_new)>(library, "wasm_engine_new");
                engine_delete = symbol<decltype(engine_delete)>(library, "wasm_engine_delete");
                config_new = symbol<decltype(config_new)>(library, "wasm_config_new");
                consume_fuel_set = symbol<decltype(consume_fuel_set)>(library,
                    "wasmtime_config_consume_fuel_set");
                engine_new_with_config = symbol<decltype(engine_new_with_config)>(library,
                    "wasm_engine_new_with_config");
                store_new = symbol<decltype(store_new)>(library, "wasmtime_store_new");
                store_delete = symbol<decltype(store_delete)>(library, "wasmtime_store_delete");
                store_context = symbol<decltype(store_context)>(library,
                    "wasmtime_store_context");
                module_new = symbol<decltype(module_new)>(library, "wasmtime_module_new");
                module_delete = symbol<decltype(module_delete)>(library, "wasmtime_module_delete");
                export_get = symbol<decltype(export_get)>(library,
                    "wasmtime_instance_export_get");
                func_call = symbol<decltype(func_call)>(library, "wasmtime_func_call");
                context_set_fuel = symbol<decltype(context_set_fuel)>(library,
                    "wasmtime_context_set_fuel");
                error_delete = symbol<decltype(error_delete)>(library, "wasmtime_error_delete");
                error_message = symbol<decltype(error_message)>(library,
                    "wasmtime_error_message");
                trap_delete = symbol<decltype(trap_delete)>(library, "wasm_trap_delete");
                valtype_new = symbol<decltype(valtype_new)>(library, "wasm_valtype_new");
                valtype_vec_new = symbol<decltype(valtype_vec_new)>(library,
                    "wasm_valtype_vec_new");
                functype_new = symbol<decltype(functype_new)>(library, "wasm_functype_new");
                functype_delete = symbol<decltype(functype_delete)>(library,
                    "wasm_functype_delete");
                byte_vec_delete = symbol<decltype(byte_vec_delete)>(library,
                    "wasm_byte_vec_delete");
                linker_new = symbol<decltype(linker_new)>(library, "wasmtime_linker_new");
                linker_define_func = symbol<decltype(linker_define_func)>(library,
                    "wasmtime_linker_define_func");
                linker_instantiate = symbol<decltype(linker_instantiate)>(library,
                    "wasmtime_linker_instantiate");
                linker_delete = symbol<decltype(linker_delete)>(library,
                    "wasmtime_linker_delete");
                caller_context = symbol<decltype(caller_context)>(library,
                    "wasmtime_caller_context");
                caller_export_get = symbol<decltype(caller_export_get)>(library,
                    "wasmtime_caller_export_get");
                memory_data = symbol<decltype(memory_data)>(library, "wasmtime_memory_data");
                memory_data_size = symbol<decltype(memory_data_size)>(library,
                    "wasmtime_memory_data_size");
                return engine_new && engine_delete && config_new && consume_fuel_set &&
                    engine_new_with_config && store_new && store_delete && store_context &&
                    module_new && module_delete && export_get && func_call &&
                    context_set_fuel && error_delete && error_message && trap_delete &&
                    valtype_new && valtype_vec_new && functype_new && functype_delete &&
                    byte_vec_delete && linker_new && linker_define_func &&
                    linker_instantiate && linker_delete && caller_context &&
                    caller_export_get && memory_data && memory_data_size;
            }
        };

        WasmApi& wasm() {
            static WasmApi api;
            return api;
        }

        // Stores the host currently owns. Every open is paired with a close, so a plugin that
        // cannot start and an unload both bring this back to where it was.
        std::size_t opened_stores = 0;

        wasmtime_store_t* open_store(wasm_engine_t* engine) {
            wasmtime_store_t* store = wasm().store_new(engine, nullptr, nullptr);
            if (store != nullptr) ++opened_stores;
            return store;
        }

        void close_store(wasmtime_store_t* store) {
            wasm().store_delete(store);
            --opened_stores;
        }

        // Fuel bounds the work of one call: a hook that never returns is stopped by the
        // runtime instead of holding the thread. Every call gets the same budget again, so a
        // plugin cannot save up work for a later call.
        void set_fuel(wasmtime_context_t* context, std::int32_t fuel) {
            if (wasmtime_error_t* failure = wasm().context_set_fuel(context,
                    static_cast<std::uint64_t>(fuel))) {
                wasm().error_delete(failure);
            }
        }

        // The host surface of ABI version 1. The import layer is the security boundary: a
        // function is defined only when the plugin holds the capability behind it, and every
        // call names a handle the host handed out for exactly that service.
        constexpr const char* kHostModule = "terila";
        constexpr const char* kEntryPoint = "terila_main";
        constexpr std::int32_t kMaxLogLine = 1024;
        constexpr std::int32_t kMaxChatLine = 256;

        // A plugin window is a generic container: one to six rows of nine slots above the
        // player's own, and a title short enough for the client's frame.
        constexpr std::int32_t kGuiMaxRows = 6;
        constexpr std::int32_t kGuiColumns = 9;
        constexpr std::int32_t kMaxGuiTitle = 64;
        // Long enough for every vanilla command name and short enough that the tree a client
        // has to hold stays small.
        constexpr std::int32_t kMaxCommandName = 32;
        constexpr std::int32_t kPositionSize =
            static_cast<std::int32_t>(sizeof(abi::Position));

        bool is_command_word(std::string_view name) {
            if (name.empty() || name.size() > static_cast<std::size_t>(kMaxCommandName)) return false;
            for (const char c : name) {
                const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '-';
                if (!ok) return false;
            }
            return true;
        }

        // The event export a plugin declares to be given chat lines, and the address in the
        // same window its text arrives at. Answering 1 means the plugin took the line.
        constexpr const char* kChatHandler = "terila_chat";
        constexpr const char* kPacketHandler = "terila_packet";
        constexpr const char* kTimerHandler = "terila_tick";
        // Enough for the packets a plugin realistically inspects and few enough that one
        // plugin cannot turn every packet of every connection into a call. The watch and the
        // cancel list are bounded apart, the same way.
        constexpr std::size_t kMaxPacketWatch = 64;
        // A plugin's own timers are few, because each one is a call on every tick it comes
        // due and the tick loop belongs to the whole server.
        constexpr std::size_t kMaxTimers = 16;
        // An hour of ticks, which is longer than any plugin announcement needs and short
        // enough that a bad count cannot overflow the countdown.
        constexpr std::int32_t kMaxTimerTicks = 20 * 60 * 60;
        constexpr const char* kJoinHandler = "terila_join";
        constexpr const char* kLeaveHandler = "terila_leave";
        constexpr const char* kGuiClickHandler = "terila_gui_click";
        constexpr std::uint32_t kEventText = abi::kEventAddress;
        constexpr std::size_t kMaxEventText = abi::kMaxEventText;
        // A packet gets a window of its own: the text window is sized for a chat line and most
        // of what a client sends in play is longer than one.
        constexpr std::uint32_t kPacketText = abi::kPacketAddress;
        constexpr std::size_t kMaxPacketBytes = abi::kMaxPacketBytes;

        // The directory sits at the bottom of the guest's reserved host window, past a zero
        // page so the address the entry point receives is never read as "there is no
        // directory". A plugin built against the SDK keeps this window free.
        constexpr std::uint32_t kContextAddress = abi::kContextAddress;

        // A call that names a service this plugin was not given, which is what a guessed or a
        // stale handle looks like. Distinct from a bad argument: the caller was reachable, the
        // service behind the handle was not.
        constexpr std::int32_t kStatusNoService = -6;

        // The revision of one service's surface, written into its directory entry. A service
        // that grows appends to this number and leaves every other entry alone.
        constexpr std::uint16_t kServiceMinor = 1;

        // The values that cross the boundary are fixed width, so they are written out
        // explicitly little-endian instead of copied from a host struct.
        void put_u16(std::uint8_t* out, std::uint16_t value) {
            out[0] = static_cast<std::uint8_t>(value);
            out[1] = static_cast<std::uint8_t>(value >> 8);
        }

        void put_u32(std::uint8_t* out, std::uint32_t value) {
            for (int i = 0; i < 4; ++i) out[i] = static_cast<std::uint8_t>(value >> (8 * i));
        }

        void put_i32(std::uint8_t* out, std::int32_t value) {
            put_u32(out, static_cast<std::uint32_t>(value));
        }

        void put_i64(std::uint8_t* out, std::int64_t value) {
            const auto bits = static_cast<std::uint64_t>(value);
            for (int i = 0; i < 8; ++i) out[i] = static_cast<std::uint8_t>(bits >> (8 * i));
        }

        void put_f64(std::uint8_t* out, double value) {
            std::uint64_t bits = 0;
            std::memcpy(&bits, &value, sizeof bits);
            for (int i = 0; i < 8; ++i) out[i] = static_cast<std::uint8_t>(bits >> (8 * i));
        }

        // The module's own memory, for the host's writes outside a call: the directory goes in
        // before the entry point runs, when there is no caller yet.
        bool guest_memory(wasmtime_context_t* context, const wasmtime_instance_t& instance,
            std::uint8_t*& data, std::size_t& size) {
            wasmtime_extern_t item{};
            if (!wasm().export_get(context, &instance, "memory", 6, &item) ||
                item.kind != WASMTIME_EXTERN_MEMORY) {
                return false;
            }
            data = wasm().memory_data(context, &item.of.memory);
            size = wasm().memory_data_size(context, &item.of.memory);
            return data != nullptr && size != 0;
        }

        // The directory the guest reads: the header, then one entry per service this plugin was
        // given, in api id order. A service the grant left out is absent from the list instead
        // of listed with a zero handle, so a plugin reads "not granted" from a missing entry
        // and the SDK answers skipped without entering the host.
        bool write_directory(wasmtime_context_t* context, const wasmtime_instance_t& instance,
            const HostCall& call, std::string& error) {
            std::uint8_t* memory = nullptr;
            std::size_t size = 0;
            if (!guest_memory(context, instance, memory, size)) {
                error = "the module exports no memory for the service directory";
                return false;
            }
            const std::size_t bytes = sizeof(abi::ContextHeader) +
                call.handles.size() * sizeof(abi::ApiEntry);
            if (static_cast<std::size_t>(kContextAddress) + bytes > size) {
                error = "the module's memory cannot hold the service directory";
                return false;
            }
            std::uint8_t* out = memory + kContextAddress;
            std::fill(out, out + bytes, 0);
            put_u32(out, abi::kContextMagic);
            put_u32(out + 4, abi::kAbiVersion);
            put_u32(out + 8, abi::kFlagTrustLocal | abi::kFlagHasRuntime);
            put_u32(out + 12, static_cast<std::uint32_t>(call.handles.size()));
            std::size_t offset = sizeof(abi::ContextHeader);
            for (const auto& entry : call.handles) {
                put_u16(out + offset, entry.first);
                put_u16(out + offset + 2, kServiceMinor);
                put_u32(out + offset + 4, entry.second);
                offset += sizeof(abi::ApiEntry);
            }
            return true;
        }

        // The record's offsets, checked against the struct both halves compile: a mismatch
        // would hand a plugin the wrong field without anything failing.
        static_assert(offsetof(abi::PlayerView, entity_id) == 0, "player record layout");
        static_assert(offsetof(abi::PlayerView, player_id) == 8, "player record layout");
        static_assert(offsetof(abi::PlayerView, uuid) == 16, "player record layout");
        static_assert(offsetof(abi::PlayerView, name) == 32, "player record layout");
        static_assert(offsetof(abi::PlayerView, dimension) == 64, "player record layout");
        static_assert(offsetof(abi::PlayerView, x) == 72, "player record layout");
        static_assert(offsetof(abi::PlayerView, y) == 80, "player record layout");
        static_assert(offsetof(abi::PlayerView, z) == 88, "player record layout");
        static_assert(offsetof(abi::PlayerView, game_mode) == 96, "player record layout");
        static_assert(offsetof(abi::PlayerView, ping_ms) == 100, "player record layout");

        // One record, laid out as the SDK's PlayerView: the reserved bytes are zeroed rather
        // than left holding whatever the host's buffer held.
        void write_player(std::uint8_t* out, const PlayerRow& row) {
            std::fill(out, out + kPlayerRecordSize, 0);
            put_i32(out, row.entity);
            put_i64(out + 8, row.player_id);
            std::memcpy(out + 16, row.uuid.data(), row.uuid.size());
            const std::size_t name = std::min<std::size_t>(row.name.size(),
                static_cast<std::size_t>(kPlayerNameSize) - 1);
            std::memcpy(out + 32, row.name.data(), name);
            put_i32(out + 64, row.dimension);
            put_f64(out + 72, row.x);
            put_f64(out + 80, row.y);
            put_f64(out + 88, row.z);
            put_i32(out + 96, row.game_mode);
            // ping_ms stays zero: the server does not measure a round trip for the host.
        }

        // The guest's own window into its memory for this call, or nullptr when the range does
        // not fit or the module exports no memory. The guest is never handed a host pointer
        // and the host never aliases guest memory past the call.
        std::uint8_t* guest_buffer(wasmtime_caller_t* caller, std::int32_t pointer,
            std::int32_t length) {
            if (pointer < 0 || length < 0) return nullptr;
            wasmtime_extern_t item{};
            if (!wasm().caller_export_get(caller, "memory", 6, &item) ||
                item.kind != WASMTIME_EXTERN_MEMORY) {
                return nullptr;
            }
            wasmtime_context_t* context = wasm().caller_context(caller);
            const std::size_t start = static_cast<std::size_t>(pointer);
            const std::size_t size = wasm().memory_data_size(context, &item.of.memory);
            if (start + static_cast<std::size_t>(length) > size) return nullptr;
            return wasm().memory_data(context, &item.of.memory) + start;
        }

        // Reads a (pointer, length) pair out of the guest's memory and folds it to a single
        // line.
        bool read_guest_line(wasmtime_caller_t* caller, std::int32_t pointer, std::int32_t length,
            std::int32_t limit, std::string& out) {
            if (length <= 0 || length > limit) return false;
            const std::uint8_t* data = guest_buffer(caller, pointer, length);
            if (data == nullptr) return false;
            out.assign(reinterpret_cast<const char*>(data), static_cast<std::size_t>(length));
            // A line is what gets logged or shown: anything that could forge or split one is
            // replaced, and the padding at both ends is dropped.
            for (char& c : out) {
                if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
            }
            const auto first = out.find_first_not_of(' ');
            if (first == std::string::npos) {
                out.clear();
                return true;
            }
            out = out.substr(first, out.find_last_not_of(' ') - first + 1);
            return true;
        }

        // Every host function takes a (pointer, length) text argument after charging the
        // plugin's budget, and answers with the same documented values: 0 success, -1 bad
        // arguments, -2 over the events_per_second budget, -3 the host cannot serve it.
        // Errors are values, so a bad call is never a trap.
        std::int32_t read_argument(HostCall* call, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::int32_t limit, std::string& line) {
            if (!call->take()) return -2;
            if (!read_guest_line(caller, args[0].of.i32, args[1].of.i32, limit, line)) return -1;
            return 0;
        }

        // terila_log_write(handle, pointer, length) -> status
        wasm_trap_t* log_write(void* env, wasmtime_caller_t* caller, const wasmtime_val_t* args,
            std::size_t nargs, wasmtime_val_t* results, std::size_t nresults) {
            if (nargs != 3 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kLog)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            std::string line;
            results[0].of.i32 = read_argument(call, caller, args + 1, kMaxLogLine, line);
            if (results[0].of.i32 == 0 && !line.empty()) {
                LOG_INFO(Plugin, "[{}] {}", call->id, line);
            }
            return nullptr;
        }

        // terila_chat_send(handle, target, pointer, length) -> status. Target 0 is every player
        // and a positive id is one player; the sink says whether anything was delivered.
        wasm_trap_t* chat_send(void* env, wasmtime_caller_t* caller, const wasmtime_val_t* args,
            std::size_t nargs, wasmtime_val_t* results, std::size_t nresults) {
            if (nargs != 4 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kChat)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            std::string line;
            results[0].of.i32 = read_argument(call, caller, args + 2, kMaxChatLine, line);
            if (results[0].of.i32 != 0 || line.empty()) return nullptr;
            if (!chat_sink()) {
                results[0].of.i32 = -3;  // nothing is listening, e.g. before the world exists
                return nullptr;
            }
            if (!chat_sink()(args[1].of.i32, line)) {
                results[0].of.i32 = -1;  // no such player
            }
            return nullptr;
        }

        // terila_players_online(handle) -> the number of online players, or -2 over the budget
        // and -3 when the host has no player source. Zero players is a valid answer.
        wasm_trap_t* players_online(void* env, wasmtime_caller_t*, const wasmtime_val_t* args,
            std::size_t nargs, wasmtime_val_t* results, std::size_t nresults) {
            if (nargs != 1 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kPlayers)) {
                results[0].of.i32 = kStatusNoService;
            } else if (!call->take()) {
                results[0].of.i32 = -2;
            } else if (!player_source().count) {
                results[0].of.i32 = -3;
            } else {
                results[0].of.i32 = static_cast<std::int32_t>(player_source().count());
            }
            return nullptr;
        }

        // terila_players_read(handle, index, out) -> kPlayerRecordSize on success, or -1 for an
        // index that is not online, -2 over the budget, -3 no player source, -5 a buffer that
        // is not entirely inside the guest's memory.
        wasm_trap_t* players_read(void* env, wasmtime_caller_t* caller, const wasmtime_val_t* args,
            std::size_t nargs, wasmtime_val_t* results, std::size_t nresults) {
            if (nargs != 3 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kPlayers)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            if (!player_source().read) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            std::uint8_t* out = guest_buffer(caller, args[2].of.i32, kPlayerRecordSize);
            if (out == nullptr) {
                results[0].of.i32 = -5;
                return nullptr;
            }
            PlayerRow row;
            if (args[1].of.i32 < 0 ||
                !player_source().read(static_cast<std::size_t>(args[1].of.i32), row)) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            write_player(out, row);
            results[0].of.i32 = kPlayerRecordSize;
            return nullptr;
        }

        // terila_command_register(handle, pointer, length) -> status. The name becomes a literal
        // in the tree every connection is sent, which is what makes the client list and complete
        // it; the line a player then types is still delivered as a chat line. -1 for a name the
        // host cannot put in a tree, -4 for a duplicate of the same plugin's own earlier name,
        // -5 for a name another plugin already registered.
        wasm_trap_t* command_register(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            if (nargs != 3 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kCommands)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            std::string name;
            if (!read_guest_line(caller, args[1].of.i32, args[2].of.i32, kMaxCommandName, name) ||
                !is_command_word(name)) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            auto& registry = registered_commands();
            for (const auto& entry : registry) {
                if (entry.second != name) continue;
                results[0].of.i32 = entry.first == call->id ? -4 : -5;
                return nullptr;
            }
            registry.emplace_back(call->id, std::move(name));
            results[0].of.i32 = 0;
            return nullptr;
        }

        // terila_player_kick(handle, entity, reason, length) -> status. An empty reason is
        // replaced with a line of the host's own, because a disconnect with no text is what a
        // client shows as a bare screen; a zero length means the plugin gave no reason at all.
        // -1 a buffer outside the guest's memory, -2 over the budget, -3 nothing is listening,
        // -4 no player with that entity id.
        wasm_trap_t* player_kick(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            if (nargs != 4 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kPlayers)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!kick_sink()) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            std::string reason;
            if (args[3].of.i32 > 0) {
                const std::int32_t read = read_argument(call, caller, args + 2, kMaxChatLine,
                    reason);
                if (read != 0) {
                    results[0].of.i32 = read;
                    return nullptr;
                }
            }
            if (reason.empty()) reason = "Kicked by a plugin";
            results[0].of.i32 = kick_sink()(args[1].of.i32, reason) ? 0 : -4;
            return nullptr;
        }

        // terila_gui_open(handle, entity, rows, title, length) -> the window id, or -1 a row
        // count or title the client cannot draw, -2 over the budget, -3 nothing is listening,
        // -4 the player is not online. The id names the window for every later call and is what
        // a click event carries back.
        wasm_trap_t* gui_open(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            if (nargs != 5 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kGui)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!gui_open_sink()) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            const std::int32_t rows = args[2].of.i32;
            if (rows < 1 || rows > kGuiMaxRows) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            std::string title;
            if (args[4].of.i32 > 0) {
                const std::int32_t read = read_argument(call, caller, args + 3, kMaxGuiTitle,
                    title);
                if (read != 0) {
                    results[0].of.i32 = read;
                    return nullptr;
                }
            }
            if (title.empty()) title = "Menu";
            const std::int32_t entity = args[1].of.i32;
            const std::int32_t window = gui_open_sink()(entity, rows, title);
            if (window <= 0) {
                results[0].of.i32 = -4;
                return nullptr;
            }
            const std::int32_t id = ++next_gui_id();
            open_guis()[id] = OpenGui{ call->id, entity, window, rows * kGuiColumns };
            results[0].of.i32 = id;
            return nullptr;
        }

        // terila_gui_set(handle, window, slot, item, count) -> status. Only the container
        // section is writable; the player's own slots stay the host's. -1 no such window of
        // this plugin, -2 over the budget, -3 nothing is listening, -4 a slot or a stack the
        // client would not draw.
        wasm_trap_t* gui_set(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            (void)caller;
            if (nargs != 5 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kGui)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            const auto it = open_guis().find(args[1].of.i32);
            if (it == open_guis().end() || it->second.plugin != call->id) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            if (!gui_set_sink()) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            const std::int32_t slot = args[2].of.i32;
            const std::int32_t item = args[3].of.i32;
            const std::int32_t count = args[4].of.i32;
            if (slot < 0 || slot >= it->second.slots || item < 0 || count < 0 || count > 64) {
                results[0].of.i32 = -4;
                return nullptr;
            }
            const OpenGui& gui = it->second;
            results[0].of.i32 = gui_set_sink()(gui.entity, gui.window, slot, item, count)
                ? 0
                : -1;
            return nullptr;
        }

        // terila_gui_close(handle, window) -> status. The frame goes away and the plugin's id
        // with it, so a later call naming it answers -1 instead of reaching another window.
        wasm_trap_t* gui_close(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            (void)caller;
            if (nargs != 2 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kGui)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            const auto it = open_guis().find(args[1].of.i32);
            if (it == open_guis().end() || it->second.plugin != call->id) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            const OpenGui gui = it->second;
            open_guis().erase(it);
            if (!gui_close_sink()) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            results[0].of.i32 = gui_close_sink()(gui.entity, gui.window) ? 0 : -1;
            return nullptr;
        }

        // terila_player_teleport(handle, entity, position) -> status. The guest wrote five
        // doubles at the address it passes and the host reads the same fixed layout back.
        // -1 no such player, -2 over the budget, -3 nothing is listening, -4 a position the
        // host will not apply, -5 a buffer outside the guest's memory.
        wasm_trap_t* player_teleport(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            if (nargs != 3 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kPlayers)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            if (!teleport_sink()) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            const std::uint8_t* raw = guest_buffer(caller, args[2].of.i32, kPositionSize);
            if (raw == nullptr) {
                results[0].of.i32 = -5;
                return nullptr;
            }
            abi::Position position{};
            std::memcpy(&position, raw, sizeof position);

            // A coordinate that is not a number, or one past the world's edge, is refused
            // rather than handed to a connection that would put the player into the void.
            const auto usable = [](double value) {
                return std::isfinite(value) && std::fabs(value) <= 3.0e7;
            };
            if (!usable(position.x) || !usable(position.y) || !usable(position.z)) {
                results[0].of.i32 = -4;
                return nullptr;
            }
            results[0].of.i32 = teleport_sink()(args[1].of.i32, position.x, position.y,
                position.z, position.yaw, position.pitch) ? 0 : -1;
            return nullptr;
        }

        // A storage key: 1 to 64 bytes, copied out of the guest. -1 for a length the store
        // will not take, -5 for a range that is not inside the guest's memory.
        std::int32_t read_storage_key(wasmtime_caller_t* caller, std::int32_t pointer,
            std::int32_t length, std::string& key) {
            if (length <= 0 || length > static_cast<std::int32_t>(abi::kMaxStorageKey)) return -1;
            const std::uint8_t* data = guest_buffer(caller, pointer, length);
            if (data == nullptr) return -5;
            key.assign(reinterpret_cast<const char*>(data), static_cast<std::size_t>(length));
            return 0;
        }

        // terila_storage_get(handle, key, key_len, out, capacity, out_size) -> the bytes
        // written, zero for an absent key, or a negative status: -1 a key the store will not
        // take, -2 over the budget, -3 no store for this plugin, -4 the caller's buffer is too
        // small and out_size holds the length it needs, -5 a range outside guest memory.
        wasm_trap_t* storage_get(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            if (nargs != 6 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kStorage)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            std::string key;
            const std::int32_t read = read_storage_key(caller, args[1].of.i32, args[2].of.i32,
                key);
            if (read != 0) {
                results[0].of.i32 = read;
                return nullptr;
            }
            const auto store = storage_stores().find(call->id);
            if (store == storage_stores().end()) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            const auto it = store->second.entries.find(key);
            const std::size_t needed = it == store->second.entries.end()
                ? 0
                : it->second.size();

            // The length is reported whenever the caller asked for it, so a buffer that was
            // too small tells the plugin how big one has to be. A zero pointer means the
            // caller does not want the length.
            if (args[5].of.i32 > 0) {
                if (std::uint8_t* size_out = guest_buffer(caller, args[5].of.i32, 4)) {
                    put_u32(size_out, static_cast<std::uint32_t>(needed));
                }
            }
            if (needed == 0) {
                results[0].of.i32 = 0;
                return nullptr;
            }
            const std::int32_t capacity = args[4].of.i32;
            if (capacity < 0 || static_cast<std::size_t>(capacity) < needed) {
                results[0].of.i32 = -4;
                return nullptr;
            }
            std::uint8_t* out = guest_buffer(caller, args[3].of.i32, capacity);
            if (out == nullptr) {
                results[0].of.i32 = -5;
                return nullptr;
            }
            std::memcpy(out, it->second.data(), needed);
            results[0].of.i32 = static_cast<std::int32_t>(needed);
            return nullptr;
        }

        // terila_storage_set(handle, key, key_len, value, value_len) -> status. The stored
        // total is the one the host enforces, so a plugin replacing a key pays only for the
        // difference. -1 a key or value the store will not take, -2 over the budget, -3 no
        // store, -4 the store is full, -5 a range outside guest memory.
        wasm_trap_t* storage_set(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            if (nargs != 5 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kStorage)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            std::string key;
            const std::int32_t read = read_storage_key(caller, args[1].of.i32, args[2].of.i32,
                key);
            if (read != 0) {
                results[0].of.i32 = read;
                return nullptr;
            }
            const std::int32_t value_length = args[4].of.i32;
            if (value_length < 0 ||
                static_cast<std::uint32_t>(value_length) > abi::kMaxStorageValue) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            std::string value;
            if (value_length > 0) {
                const std::uint8_t* raw = guest_buffer(caller, args[3].of.i32, value_length);
                if (raw == nullptr) {
                    results[0].of.i32 = -5;
                    return nullptr;
                }
                value.assign(reinterpret_cast<const char*>(raw),
                    static_cast<std::size_t>(value_length));
            }
            const auto store = storage_stores().find(call->id);
            if (store == storage_stores().end()) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            // The store is small enough that the size it would have is cheaper to count
            // than a running total that every path has to remember to keep right.
            std::size_t total = value.size();
            for (const auto& [existing_key, existing_value] : store->second.entries) {
                if (existing_key != key) total += existing_value.size();
            }
            if (total > abi::kMaxStorageTotal) {
                results[0].of.i32 = -4;
                return nullptr;
            }
            store->second.entries[key] = std::move(value);
            store->second.dirty = true;
            flush_dirty_storage();
            results[0].of.i32 = 0;
            return nullptr;
        }

        // terila_storage_delete(handle, key, key_len) -> status. -1 a key the store will not
        // take, -2 over the budget, -3 no store, -4 the key is not there, -5 a range outside
        // guest memory.
        wasm_trap_t* storage_delete(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            if (nargs != 3 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kStorage)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            std::string key;
            const std::int32_t read = read_storage_key(caller, args[1].of.i32, args[2].of.i32,
                key);
            if (read != 0) {
                results[0].of.i32 = read;
                return nullptr;
            }
            const auto store = storage_stores().find(call->id);
            if (store == storage_stores().end()) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            const auto entry = store->second.entries.find(key);
            if (entry == store->second.entries.end()) {
                results[0].of.i32 = -4;
                return nullptr;
            }
            store->second.entries.erase(entry);
            store->second.dirty = true;
            flush_dirty_storage();
            results[0].of.i32 = 0;
            return nullptr;
        }

        // terila_world_block_at(handle, dimension, x, y, z, out) -> status. The source answers
        // the state a player standing in that cell would see, edits included. -1 a position no
        // dimension holds, -2 over the budget, -3 no world source, -5 a buffer outside the
        // guest's memory.
        wasm_trap_t* world_block_at(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            if (nargs != 6 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kWorld)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            if (!world_source().state) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            std::uint8_t* out = guest_buffer(caller, args[5].of.i32, 4);
            if (out == nullptr) {
                results[0].of.i32 = -5;
                return nullptr;
            }
            std::uint32_t state = 0;
            if (!world_source().state(args[1].of.i32, args[2].of.i32, args[3].of.i32,
                    args[4].of.i32, state)) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            put_u32(out, state);
            results[0].of.i32 = 0;
            return nullptr;
        }

        // terila_world_biome_at(handle, dimension, x, z, out) -> status. A biome belongs to a
        // column, so there is no height; the same three statuses as the block read apply.
        wasm_trap_t* world_biome_at(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            if (nargs != 5 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kWorld)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            if (!world_source().biome) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            std::uint8_t* out = guest_buffer(caller, args[4].of.i32, 4);
            if (out == nullptr) {
                results[0].of.i32 = -5;
                return nullptr;
            }
            std::uint32_t biome = 0;
            if (!world_source().biome(args[1].of.i32, args[2].of.i32, args[3].of.i32, biome)) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            put_u32(out, biome);
            results[0].of.i32 = 0;
            return nullptr;
        }

        // terila_world_set_block(handle, dimension, x, y, z, state) -> status. The state is a
        // registry id the caller already knows; the server applies it as a command would, so
        // the overlay, the physics and the saved column all follow. -1 a position or a state
        // the server refused, -2 over the budget, -3 no world writer.
        wasm_trap_t* world_set_block(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            (void)caller;
            if (nargs != 6 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kWorld)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            if (!world_write()) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            const std::int32_t state = args[5].of.i32;
            if (state < 0) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            results[0].of.i32 = world_write()(args[1].of.i32, args[2].of.i32, args[3].of.i32,
                args[4].of.i32, static_cast<std::uint32_t>(state))
                ? 0
                : -1;
            return nullptr;
        }

        // terila_packet_watch(handle, packet_id) -> status. The plugin names one client
        // packet id it wants to see; the host copies each matching packet into the guest's
        // event window and calls terila_packet before the server handles it. -1 a negative
        // id, -2 over the budget, -4 the list is already at its bound.
        wasm_trap_t* packet_watch(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            (void)caller;
            if (nargs != 2 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kPackets)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            const std::int32_t id = args[1].of.i32;
            if (id < 0) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            auto& watched = packet_watches()[call->id];
            if (std::find(watched.begin(), watched.end(), id) != watched.end()) {
                results[0].of.i32 = 0;
                return nullptr;
            }
            if (watched.size() >= kMaxPacketWatch) {
                results[0].of.i32 = -4;
                return nullptr;
            }
            watched.push_back(id);
            results[0].of.i32 = 0;
            return nullptr;
        }

        // terila_packet_cancel(handle, packet_id) -> status. The plugin names one client
        // packet id it may drop: that id is delivered like a watched one, and an answer other
        // than zero from terila_packet keeps the server from handling it. -1 a negative id,
        // -2 over the budget, -4 the list is already at its bound.
        wasm_trap_t* packet_cancel(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            (void)caller;
            if (nargs != 2 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kPackets)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            const std::int32_t id = args[1].of.i32;
            if (id < 0) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            auto& vetoed = packet_vetoes()[call->id];
            if (std::find(vetoed.begin(), vetoed.end(), id) != vetoed.end()) {
                results[0].of.i32 = 0;
                return nullptr;
            }
            if (vetoed.size() >= kMaxPacketWatch) {
                results[0].of.i32 = -4;
                return nullptr;
            }
            vetoed.push_back(id);
            results[0].of.i32 = 0;
            return nullptr;
        }

        // terila_timer_start(handle, ticks, repeat) -> id. The plugin asks to be called back
        // after that many server ticks, once or every interval; the id is what terila_tick
        // receives and what cancels it. -1 a count outside 1..kMaxTimerTicks, -2 over the
        // budget, -4 the plugin already holds its share of timers.
        wasm_trap_t* timer_start(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            (void)caller;
            if (nargs != 3 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kScheduler)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            const std::int32_t ticks = args[1].of.i32;
            if (ticks < 1 || ticks > kMaxTimerTicks) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            auto& timers = plugin_timers()[call->id];
            if (timers.size() >= kMaxTimers) {
                results[0].of.i32 = -4;
                return nullptr;
            }
            const bool repeat = args[2].of.i32 > 0;
            const std::int32_t id = next_timer_id();
            timers.push_back(Timer{ id, ticks, repeat ? ticks : 0 });
            results[0].of.i32 = id;
            return nullptr;
        }

        // terila_timer_cancel(handle, id) -> status. A timer that already fired is a failed
        // status and stops nothing, which is what a plugin that cancels from its own callback
        // sees for a one-shot.
        wasm_trap_t* timer_cancel(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            (void)caller;
            if (nargs != 2 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kScheduler)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            auto& timers = plugin_timers()[call->id];
            const auto found = std::find_if(timers.begin(), timers.end(),
                [id = args[1].of.i32](const Timer& timer) { return timer.id == id; });
            if (found == timers.end()) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            timers.erase(found);
            results[0].of.i32 = 0;
            return nullptr;
        }

        // The only function shape the host serves: i32 parameters in, one i32 status out.
        wasm_functype_t* i32_function(std::size_t parameters) {
            std::vector<wasm_valtype_t*> params(parameters);
            for (auto*& type : params) type = wasm().valtype_new(WASM_I32);
            wasm_valtype_t* results[1] = { wasm().valtype_new(WASM_I32) };
            wasm_valtype_vec_t param_vec{};
            wasm_valtype_vec_t result_vec{};
            wasm().valtype_vec_new(&param_vec, params.size(), params.data());
            wasm().valtype_vec_new(&result_vec, 1, results);
            return wasm().functype_new(&param_vec, &result_vec);
        }

        using HostCallback = wasm_trap_t* (*)(void*, wasmtime_caller_t*, const wasmtime_val_t*,
            std::size_t, wasmtime_val_t*, std::size_t);

        // One host function on the linker. The environment is the plugin's own record, owned
        // by its slot, so the runtime is given nothing to free.
        bool define_function(wasmtime_linker_t* linker, const char* name,
            std::size_t parameters, HostCallback callback, HostCall* call, std::string& error) {
            wasm_functype_t* type = i32_function(parameters);
            if (type == nullptr) {
                error = std::string("the runtime refused the ") + name + " signature";
                return false;
            }
            const std::size_t length = std::char_traits<char>::length(name);
            wasmtime_error_t* failure = wasm().linker_define_func(linker, kHostModule,
                std::char_traits<char>::length(kHostModule), name, length, type, callback, call,
                nullptr);
            wasm().functype_delete(type);
            if (failure != nullptr) {
                wasm().error_delete(failure);
                error = std::string("the runtime refused to link ") + name;
                return false;
            }
            return true;
        }

        // Defines the host functions this plugin holds and hands out one handle per service. A
        // capability it was not granted is simply not defined, so the module fails to
        // instantiate instead of trapping later.
        bool define_host_functions(wasmtime_linker_t* linker, const Plugin& plugin,
            std::unique_ptr<HostCall>& call, std::string& error) {
            const auto holds = [&](std::string_view capability) {
                return std::find(plugin.effective.begin(), plugin.effective.end(), capability) !=
                    plugin.effective.end();
            };
            call = std::make_unique<HostCall>();
            call->id = plugin.manifest.id;
            call->per_second = plugin.events_per_second;

            // Handles start at one: zero is what the SDK reads as "this service is absent", so
            // it can never name anything.
            std::uint32_t next = 1;
            const auto open = [&](std::uint16_t api) {
                // One handle per service: several capabilities reach the players service, and
                // a second number would leave the first one naming nothing.
                if (call->handles.find(api) != call->handles.end()) return;
                call->handles[api] = next++;
            };

            if (holds("log.write")) {
                open(abi::kLog);
                if (!define_function(linker, "terila_log_write", 3, &log_write, call.get(),
                        error)) {
                    return false;
                }
            }
            if (holds("chat.send")) {
                open(abi::kChat);
                if (!define_function(linker, "terila_chat_send", 4, &chat_send, call.get(),
                        error)) {
                    return false;
                }
            }
            if (holds("command.register")) {
                open(abi::kCommands);
                if (!define_function(linker, "terila_command_register", 3, &command_register,
                        call.get(), error)) {
                    return false;
                }
            }
            const bool reads_players = holds("player.read");
            if (reads_players) {
                open(abi::kPlayers);
                if (!define_function(linker, "terila_players_online", 1, &players_online,
                        call.get(), error) ||
                    !define_function(linker, "terila_players_read", 3, &players_read,
                        call.get(), error)) {
                    return false;
                }
            }
            if (holds("gui.open")) {
                // A window is a service of its own: the frame, the title and the player's own
                // slots belong to the host, and only what sits above them is the plugin's.
                open(abi::kGui);
                if (!define_function(linker, "terila_gui_open", 5, &gui_open, call.get(),
                        error) ||
                    !define_function(linker, "terila_gui_set", 5, &gui_set, call.get(), error) ||
                    !define_function(linker, "terila_gui_close", 2, &gui_close, call.get(),
                        error)) {
                    return false;
                }
            }
            if (holds("player.kick")) {
                // The players service carries this too, the same handle either way.
                open(abi::kPlayers);
                if (!define_function(linker, "terila_player_kick", 4, &player_kick,
                        call.get(), error)) {
                    return false;
                }
            }
            if (holds("player.teleport")) {
                // The players service carries this too, so a plugin that only teleports holds
                // the same handle it would have been given for reading.
                if (!reads_players) open(abi::kPlayers);
                if (!define_function(linker, "terila_player_teleport", 3, &player_teleport,
                        call.get(), error)) {
                    return false;
                }
            }
            if (holds("packet.read")) {
                // Watching is one service: the ids are the plugin's whole subscription.
                open(abi::kPackets);
                if (!define_function(linker, "terila_packet_watch", 2, &packet_watch,
                        call.get(), error)) {
                    return false;
                }
            }
            if (holds("packet.cancel")) {
                // The same service, and the same handle when a plugin also watches; the ids it
                // names here are the only ones whose answer can keep a packet from arriving.
                open(abi::kPackets);
                if (!define_function(linker, "terila_packet_cancel", 2, &packet_cancel,
                        call.get(), error)) {
                    return false;
                }
            }
            if (holds("scheduler.timer")) {
                // The clock is one service; the ids it hands back are the plugin's own timers.
                open(abi::kScheduler);
                if (!define_function(linker, "terila_timer_start", 3, &timer_start, call.get(),
                        error) ||
                    !define_function(linker, "terila_timer_cancel", 2, &timer_cancel, call.get(),
                        error)) {
                    return false;
                }
            }
            if (holds("world.read")) {
                // Reading the world is one service, shared by the block and the biome read.
                open(abi::kWorld);
                if (!define_function(linker, "terila_world_block_at", 6, &world_block_at,
                        call.get(), error) ||
                    !define_function(linker, "terila_world_biome_at", 5, &world_biome_at,
                        call.get(), error)) {
                    return false;
                }
            }
            if (holds("world.write")) {
                // The same world service, and the same handle when a plugin also reads.
                open(abi::kWorld);
                if (!define_function(linker, "terila_world_set_block", 6, &world_set_block,
                        call.get(), error)) {
                    return false;
                }
            }
            if (holds("storage.kv")) {
                // The store is the plugin's own file, named by the id the host already trusts;
                // the handle is what a call must name before any key is touched.
                open(abi::kStorage);
                if (!define_function(linker, "terila_storage_get", 6, &storage_get, call.get(),
                        error) ||
                    !define_function(linker, "terila_storage_set", 5, &storage_set, call.get(),
                        error) ||
                    !define_function(linker, "terila_storage_delete", 3, &storage_delete,
                        call.get(), error)) {
                    return false;
                }
            }
            return true;
        }

        // The runtime's own message names the import that could not be linked, which is what
        // an operator needs to fix the pack or the grant.
        std::string error_text(wasmtime_error_t* failure) {
            wasm_name_t text{};
            wasm().error_message(failure, &text);
            std::string message;
            if (text.data != nullptr && text.size > 0) {
                message.assign(text.data, text.size);
                wasm().byte_vec_delete(&text);
            }
            return message;
        }

        // One exported function, called with the arguments the caller built. Every export the
        // host serves hands back a single i32.
        bool call_function(wasmtime_context_t* context, const wasmtime_instance_t& instance,
            const char* function, const wasmtime_val_t* args, std::size_t nargs,
            std::int32_t& result, std::string& error) {
            const WasmApi& api = wasm();
            wasmtime_extern_t item{};
            if (!api.export_get(context, &instance, function,
                    std::char_traits<char>::length(function), &item)) {
                error = std::string("no export named ") + function;
                return false;
            }
            if (item.kind != WASMTIME_EXTERN_FUNC) {
                error = std::string(function) + " is not a function";
                return false;
            }

            wasmtime_val_t returned{};
            wasm_trap_t* trap = nullptr;
            wasmtime_error_t* failure = api.func_call(context, &item.of.func, args, nargs,
                &returned, 1, &trap);

            if (failure != nullptr) {
                error = "trapped";
                api.error_delete(failure);
                if (trap != nullptr) api.trap_delete(trap);
                return false;
            }
            if (trap != nullptr) {
                api.trap_delete(trap);
                error = "trapped";
                return false;
            }
            result = returned.of.i32;
            return true;
        }

        bool call_export(wasmtime_context_t* context, const wasmtime_instance_t& instance,
            const char* function, std::int32_t first, std::int32_t second,
            std::int32_t& result, std::string& error) {
            wasmtime_val_t args[2]{};
            args[0].kind = WASMTIME_I32;
            args[0].of.i32 = first;
            args[1].kind = WASMTIME_I32;
            args[1].of.i32 = second;
            return call_function(context, instance, function, args, 2, result, error);
        }

        // The entry point takes the address of the directory and answers the plugin's own
        // status. A module without one is still a plugin: it just never learns what it holds.
        bool call_entry(wasmtime_context_t* context, const wasmtime_instance_t& instance,
            std::int32_t& result, std::string& error) {
            wasmtime_val_t argument{};
            argument.kind = WASMTIME_I32;
            argument.of.i32 = static_cast<std::int32_t>(kContextAddress);
            return call_function(context, instance, kEntryPoint, &argument, 1, result, error);
        }

#endif // TERILA_HAVE_WASMTIME

    } // namespace

    PluginHost& PluginHost::instance() {
        static PluginHost host;
        return host;
    }

    void PluginHost::set_chat_sink(std::function<bool(std::int32_t, std::string_view)> sink) {
        chat_sink() = std::move(sink);
    }

    void PluginHost::set_world_write(WorldWrite sink) {
        world_write() = std::move(sink);
    }

    void PluginHost::set_world_source(WorldSource source) {
        world_source() = std::move(source);
    }

    void PluginHost::set_player_source(PlayerSource source) {
        player_source() = std::move(source);
    }

    std::vector<std::string> PluginHost::commands() const {
        // Only what a running plugin registered: an entry whose plugin is not enabled any more
        // names a command nothing would answer.
        std::vector<std::string> names;
        for (const auto& entry : registered_commands()) {
            const bool live = std::any_of(plugins_.begin(), plugins_.end(),
                [&entry](const Plugin& plugin) {
                    return plugin.enabled && plugin.manifest.id == entry.first;
                });
            if (!live) continue;
            if (std::find(names.begin(), names.end(), entry.second) == names.end()) {
                names.push_back(entry.second);
            }
        }
        return names;
    }

    void PluginHost::set_gui_sinks(GuiOpen open, GuiSet set, GuiClose close) {
        gui_open_sink() = std::move(open);
        gui_set_sink() = std::move(set);
        gui_close_sink() = std::move(close);
    }

    void PluginHost::set_player_kick(PlayerKick sink) {
        kick_sink() = std::move(sink);
    }

    void PluginHost::set_player_teleport(PlayerTeleport sink) {
        teleport_sink() = std::move(sink);
    }

    void PluginHost::disable(std::string_view id, std::int32_t traps) {
#if defined(TERILA_HAVE_WASMTIME)
        const auto found = slots().find(std::string(id));
        if (found != slots().end()) {
            close_store(found->second.store);
            slots().erase(found);
        }
#endif
        for (Plugin& plugin : plugins_) {
            if (plugin.manifest.id != id) continue;
            plugin.enabled = false;
            plugin.status = "disabled: it trapped " + std::to_string(traps) + " times";
        }
        auto& registry = registered_commands();
        registry.erase(std::remove_if(registry.begin(), registry.end(),
                           [id](const auto& entry) { return entry.first == id; }),
            registry.end());
        auto& windows = open_guis();
        for (auto it = windows.begin(); it != windows.end();) {
            if (it->second.plugin == id) {
                it = windows.erase(it);
            }
            else {
                ++it;
            }
        }
        packet_watches().erase(std::string(id));
        packet_vetoes().erase(std::string(id));
        plugin_timers().erase(std::string(id));
        // The store goes with the instance: a plugin that is released mid-run still keeps
        // what it wrote before it trapped out.
        close_storage(id);
        LOG_WARN(Plugin, "{} was disabled after {} traps", id, traps);
    }

    void PluginHost::unload_all() {
#if defined(TERILA_HAVE_WASMTIME)
        for (auto& entry : slots()) {
            close_store(entry.second.store);
        }
        slots().clear();
        if (engine_ != nullptr) {
            wasm().engine_delete(static_cast<wasm_engine_t*>(engine_));
            engine_ = nullptr;
        }
#endif
        // Every store is written before its plugin stops existing, so nothing a plugin did
        // during this run is lost with the instance.
        for (auto& entry : storage_stores()) {
            flush_storage(entry.second, entry.first);
        }
        storage_stores().clear();
        plugins_.clear();
        registered_commands().clear();
        packet_watches().clear();
        packet_vetoes().clear();
        plugin_timers().clear();
        open_guis().clear();
    }

    void PluginHost::load_all(const std::filesystem::path& packs,
        const std::filesystem::path& grants, const std::filesystem::path& data) {
        unload_all();

        // The store root is decided before any package is read: an explicit directory wins,
        // and otherwise it sits next to the packs, where an operator already looks.
        storage_root() = data.empty() ? packs.parent_path() / "plugins-data" : data;

#if defined(TERILA_HAVE_WASMTIME)
        // Candidate list, in the same shape as the OpenCL loader: an environment override
        // first, then the names the runtime ships under on each platform.
        std::vector<std::string> candidates;
        if (const char* override_path = std::getenv("TERILA_WASM_RUNTIME")) {
            if (*override_path != '\0') candidates.emplace_back(override_path);
        }
#ifdef _WIN32
        candidates.insert(candidates.end(), { "wasmtime.dll", "wasmer.dll", "wasm3.dll" });
#else
        candidates.insert(candidates.end(), { "libwasmtime.so", "libwasmer.so", "libwasm3.so" });
#endif
        for (const std::string& candidate : candidates) {
#ifdef _WIN32
            void* library = static_cast<void*>(::LoadLibraryA(candidate.c_str()));
#else
            void* library = ::dlopen(candidate.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
            if (library == nullptr) continue;
            if (!wasm().resolve(library)) {
#ifdef _WIN32
                ::FreeLibrary(static_cast<HMODULE>(library));
#else
                ::dlclose(library);
#endif
                continue;
            }
            library_ = library;
            runtime_ = candidate;
            break;
        }

        if (library_ != nullptr) {
            wasm_config_t* config = wasm().config_new();
            wasm().consume_fuel_set(config, true);
            engine_ = wasm().engine_new_with_config(config);
            if (engine_ == nullptr) {
                runtime_.clear();
                library_ = nullptr;
            }
        }
#endif

        std::error_code ec;
        if (!std::filesystem::is_directory(packs, ec)) return;

        std::vector<std::filesystem::path> directories;
        for (const auto& entry : std::filesystem::directory_iterator(packs, ec)) {
            if (!entry.is_directory(ec)) continue;
            directories.push_back(entry.path());
        }
        std::sort(directories.begin(), directories.end());
        for (const auto& directory : directories) {
            load_one(directory, grants);
        }
    }

    void PluginHost::load_one(const std::filesystem::path& directory,
        const std::filesystem::path& grants) {
        std::error_code ec;
        const auto request_path = directory / kRequestFile;
        // Without a permission request the folder is not a plugin, so it is not listed at all.
        if (!std::filesystem::is_regular_file(request_path, ec)) return;

        Plugin plugin;
        plugin.directory = directory;

        // Every path below either enables the plugin or records one printable line saying why
        // it did not: a package is never silently dropped.
        const auto stop = [&](std::string status) {
            // A store opened for a package that then refuses to start leaves with it, so a
            // failed load never leaves a file behind that says it ran.
            storage_stores().erase(plugin.manifest.id);
            plugin.status = std::move(status);
            plugins_.push_back(std::move(plugin));
        };

        nlohmann::json manifest_json;
        std::string error;
        const auto manifest_path = directory / kManifestFile;
        if (!std::filesystem::is_regular_file(manifest_path, ec)) {
            stop("refused: plugin.json is missing");
            return;
        }
        if (!read_json(manifest_path, manifest_json, error)) {
            stop("refused: plugin.json " + error);
            return;
        }
        ManifestResult manifest = parse_manifest(manifest_json);
        if (!manifest) {
            stop(refused(*manifest.problem));
            return;
        }
        plugin.manifest = manifest.manifest;
        // The folder names the grant file and the log lines, so it must agree with the id.
        if (directory.filename().string() != plugin.manifest.id) {
            stop("refused: folder name does not match id '" + plugin.manifest.id + "'");
            return;
        }

        nlohmann::json request_json;
        if (!read_json(request_path, request_json, error)) {
            stop("refused: permissions.json " + error);
            return;
        }
        RequestResult request = parse_request(request_json);
        if (!request) {
            stop(refused(*request.problem));
            return;
        }
        if (request.id != plugin.manifest.id) {
            stop("refused: permissions.json id '" + request.id +
                "' does not match plugin.json id '" + plugin.manifest.id + "'");
            return;
        }
        plugin.requested = std::move(request.requested);

        // The grant is the operator's file, never the package's. A package cannot grant
        // itself anything.
        const auto grant_path = grants / (plugin.manifest.id + ".json");
        nlohmann::json grant_json;
        if (!std::filesystem::is_regular_file(grant_path, ec)) {
            plugin.accepted = true;
            stop("disabled: no grant file at " + grant_path.string());
            return;
        }
        if (!read_json(grant_path, grant_json, error)) {
            stop("disabled: grant " + error);
            return;
        }
        GrantResult grant = parse_grant(grant_json);
        if (!grant) {
            stop("disabled: grant " + grant.problem->text());
            return;
        }
        if (grant.id != plugin.manifest.id) {
            stop("disabled: the grant names '" + grant.id + "'");
            return;
        }
        plugin.granted = std::move(grant.granted);
        plugin.fuel_per_call = grant.limits.fuel_per_call;
        plugin.events_per_second = grant.limits.events_per_second;
        plugin.effective = effective_capabilities(plugin.requested, plugin.granted);
        plugin.accepted = true;
        if (plugin.effective.empty()) {
            stop("disabled: the grant allows none of the requested capabilities");
            return;
        }

#if defined(TERILA_HAVE_WASMTIME)
        if (library_ == nullptr || engine_ == nullptr) {
            stop("disabled: no WebAssembly runtime was found");
            return;
        }

        // A plugin that asked for a store gets its own file before the entry point runs, so a
        // read from terila_main already sees what the previous run left there.
        if (std::find(plugin.effective.begin(), plugin.effective.end(),
                std::string("storage.kv")) != plugin.effective.end()) {
            StorageStore store;
            store.path = storage_root() / plugin.manifest.id / "kv.bin";
            read_storage(store, plugin.manifest.id);
            storage_stores()[plugin.manifest.id] = std::move(store);
        }

        const auto module_path = directory / plugin.manifest.module;
        std::ifstream module_file(module_path, std::ios::binary);
        if (!module_file) {
            stop("refused: module '" + plugin.manifest.module + "' is missing");
            return;
        }
        const std::vector<char> bytes{ std::istreambuf_iterator<char>(module_file),
            std::istreambuf_iterator<char>() };

        wasmtime_module_t* module = nullptr;
        if (wasmtime_error_t* failure = wasm().module_new(static_cast<wasm_engine_t*>(engine_),
                reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(), &module)) {
            const std::string detail = error_text(failure);
            wasm().error_delete(failure);
            // The runtime names the offset and the opcode, which is what an author needs.
            stop(detail.empty() ? "refused: the module is not valid WebAssembly"
                                : "refused: the module is not valid WebAssembly: " + detail);
            return;
        }

        // The store is opened once and closed on every failure below, so a plugin that cannot
        // start leaves no store behind.
        wasmtime_store_t* store = open_store(static_cast<wasm_engine_t*>(engine_));
        wasmtime_context_t* context = wasm().store_context(store);
        Slot slot;
        slot.store = store;
        slot.fuel = plugin.fuel_per_call;

        wasmtime_linker_t* linker = wasm().linker_new(static_cast<wasm_engine_t*>(engine_));
        std::string link_error;
        if (linker == nullptr || !define_host_functions(linker, plugin, slot.call, link_error)) {
            if (linker != nullptr) wasm().linker_delete(linker);
            wasm().module_delete(module);
            close_store(store);
            stop("refused: " + (link_error.empty() ? std::string("no import namespace")
                                                  : link_error));
            return;
        }

        wasm_trap_t* trap = nullptr;
        wasmtime_error_t* failure = wasm().linker_instantiate(linker, context, module,
            &slot.instance, &trap);
        wasm().linker_delete(linker);
        wasm().module_delete(module);
        if (failure != nullptr) {
            const std::string message = error_text(failure);
            wasm().error_delete(failure);
            if (trap != nullptr) wasm().trap_delete(trap);
            close_store(store);
            // The message names the import that was not granted, or the module's own fault.
            stop("refused: " + (message.empty() ? std::string("the module could not be linked")
                                                : message));
            return;
        }
        if (trap != nullptr) {
            wasm().trap_delete(trap);
            close_store(store);
            stop("refused: instantiation trapped");
            return;
        }

        // The directory goes in before the entry point runs, so a plugin reads its handles
        // exactly once and the host never has to tell it anything later.
        std::string directory_error;
        if (!write_directory(context, slot.instance, *slot.call, directory_error)) {
            close_store(store);
            stop("refused: " + directory_error);
            return;
        }

        // The entry point is optional: a plugin without one is still a plugin, it just never
        // gets its directory. It runs before the instance is registered, so a plugin that
        // refuses to start never becomes callable and holds no store.
        set_fuel(context, slot.fuel);
        std::int32_t result = 0;
        std::string hook_error;
        const bool entered = call_entry(context, slot.instance, result, hook_error);
        if (!entered && hook_error != std::string("no export named ") + kEntryPoint) {
            close_store(store);
            stop("refused: " + std::string(kEntryPoint) + " " + hook_error);
            return;
        }
        // The entry point's own answer is the plugin's status: zero keeps it, anything else is
        // the plugin saying it cannot run, and that code is what the operator sees.
        if (entered && result != 0) {
            close_store(store);
            stop("refused: " + std::string(kEntryPoint) + " returned " +
                std::to_string(result));
            return;
        }

        slots()[plugin.manifest.id] = std::move(slot);
        plugin.enabled = true;
        plugin.status = "enabled";
        plugins_.push_back(std::move(plugin));
#else
        stop("disabled: this build has no WebAssembly runtime support");
#endif
    }

    std::size_t PluginHost::live_stores() const noexcept {
#if defined(TERILA_HAVE_WASMTIME)
        return opened_stores;
#else
        return 0;
#endif
    }

    bool PluginHost::dispatch_chat(std::int32_t sender, std::string_view text) {
#if defined(TERILA_HAVE_WASMTIME)
        if (text.empty() || text.size() > kMaxEventText) return false;

        // The ids first: a plugin that traps is released mid-loop, and the list the host is
        // iterating is its own.
        std::vector<std::string> listeners;
        for (const Plugin& plugin : plugins_) {
            if (!plugin.enabled) continue;
            if (std::find(plugin.effective.begin(), plugin.effective.end(),
                    std::string("chat.receive")) != plugin.effective.end()) {
                listeners.push_back(plugin.manifest.id);
            }
        }

        for (const std::string& id : listeners) {
            const auto found = slots().find(id);
            if (found == slots().end()) continue;
            Slot& slot = found->second;
            wasmtime_context_t* context = wasm().store_context(slot.store);
            std::uint8_t* memory = nullptr;
            std::size_t size = 0;
            if (!guest_memory(context, slot.instance, memory, size)) continue;
            // The text is copied in, not passed as a host pointer, and the window is checked
            // against the module's memory before a byte is written.
            if (static_cast<std::size_t>(kEventText) + text.size() > size) continue;
            std::memcpy(memory + kEventText, text.data(), text.size());

            wasmtime_val_t args[3]{};
            args[0].kind = WASMTIME_I32;
            args[0].of.i32 = sender;
            args[1].kind = WASMTIME_I32;
            args[1].of.i32 = static_cast<std::int32_t>(kEventText);
            args[2].kind = WASMTIME_I32;
            args[2].of.i32 = static_cast<std::int32_t>(text.size());

            set_fuel(context, slot.fuel);
            std::int32_t result = 0;
            std::string error;
            if (!call_function(context, slot.instance, kChatHandler, args, 3, result, error)) {
                // A module without the export simply leaves the line alone; a trap counts, as
                // it does for any other host call.
                if (error == "trapped" && ++slot.traps >= kMaxTraps) disable(id, slot.traps);
                continue;
            }
            if (result != 0) return true;
        }
        return false;
#else
        (void)sender;
        (void)text;
        return false;
#endif
    }

    bool PluginHost::dispatch_packet(std::int32_t id, const std::uint8_t* data,
        std::size_t size) {
#if defined(TERILA_HAVE_WASMTIME)
        if (data == nullptr) return false;
        // A packet longer than the window still reaches its watchers, cut to the window,
        // because staying silent would look like the packet never arrived.
        if (size > kMaxPacketBytes) size = kMaxPacketBytes;

        // True when the plugin named this id in one of its two lists.
        const auto names = [id](const std::map<std::string, std::vector<std::int32_t>>& lists,
                                const std::string& plugin_id) {
            const auto found = lists.find(plugin_id);
            return found != lists.end() &&
                std::find(found->second.begin(), found->second.end(), id) != found->second.end();
        };

        struct Listener {
            std::string id;
            bool may_cancel = false;
        };

        // The ids first: a plugin that traps is released mid-loop, and the list the host is
        // iterating is its own. Naming an id to cancel is also naming it to see, so a plugin
        // appears once with the answer that counts.
        std::vector<Listener> listeners;
        for (const Plugin& plugin : plugins_) {
            if (!plugin.enabled) continue;
            const bool watching = names(packet_watches(), plugin.manifest.id);
            const bool cancelling = names(packet_vetoes(), plugin.manifest.id);
            if (watching || cancelling) {
                listeners.push_back(Listener{ plugin.manifest.id, cancelling });
            }
        }

        for (const Listener& listener : listeners) {
            const auto found = slots().find(listener.id);
            if (found == slots().end()) continue;
            Slot& slot = found->second;
            // The same per-plugin window every host call draws from, so a flood of packets
            // cannot turn one connection into unlimited calls.
            if (slot.call && !slot.call->take()) continue;
            wasmtime_context_t* context = wasm().store_context(slot.store);
            std::uint8_t* memory = nullptr;
            std::size_t memory_size = 0;
            if (!guest_memory(context, slot.instance, memory, memory_size)) continue;
            if (static_cast<std::size_t>(kPacketText) + size > memory_size) continue;
            if (size > 0) std::memcpy(memory + kPacketText, data, size);

            wasmtime_val_t args[3]{};
            args[0].kind = WASMTIME_I32;
            args[0].of.i32 = id;
            args[1].kind = WASMTIME_I32;
            args[1].of.i32 = static_cast<std::int32_t>(kPacketText);
            args[2].kind = WASMTIME_I32;
            args[2].of.i32 = static_cast<std::int32_t>(size);

            set_fuel(context, slot.fuel);
            std::int32_t result = 0;
            std::string error;
            if (!call_function(context, slot.instance, kPacketHandler, args, 3, result, error)) {
                // A plugin without the export simply does not handle the packet; a trap counts
                // as it does for any other call into the plugin.
                if (error == "trapped" && ++slot.traps >= kMaxTraps) disable(listener.id, slot.traps);
                continue;
            }
            // Only a plugin that named the id to cancel holds that answer. A watcher's return
            // value says nothing about the packet, so it can never drop one by accident.
            if (result != 0 && listener.may_cancel) {
                LOG_TRACE(Plugin, "{} cancelled client packet {}", listener.id, id);
                return true;
            }
        }
        return false;
#else
        (void)id;
        (void)data;
        (void)size;
        return false;
#endif
    }

    void PluginHost::tick() {
#if defined(TERILA_HAVE_WASMTIME)
        struct Due {
            std::string plugin;
            std::int32_t timer = 0;
            bool repeating = false;
        };

        // The countdowns move first, so a callback that cancels a repeating timer which was
        // already due still stops that call, and a timer started from a callback is not run in
        // the tick that started it.
        std::vector<Due> due;
        for (auto& [plugin_id, timers] : plugin_timers()) {
            for (auto it = timers.begin(); it != timers.end();) {
                if (it->remaining > 0) --it->remaining;
                if (it->remaining > 0) {
                    ++it;
                    continue;
                }
                due.push_back(Due{ plugin_id, it->id, it->interval > 0 });
                if (it->interval > 0) {
                    it->remaining += it->interval;
                    ++it;
                }
                else {
                    it = timers.erase(it);
                }
            }
        }

        for (const Due& entry : due) {
            const auto found = slots().find(entry.plugin);
            if (found == slots().end()) continue;
            if (entry.repeating) {
                const auto list = plugin_timers().find(entry.plugin);
                const bool live = list != plugin_timers().end() &&
                    std::any_of(list->second.begin(), list->second.end(),
                        [&entry](const Timer& timer) { return timer.id == entry.timer; });
                if (!live) continue;
            }
            Slot& slot = found->second;
            wasmtime_context_t* context = wasm().store_context(slot.store);

            wasmtime_val_t args[1]{};
            args[0].kind = WASMTIME_I32;
            args[0].of.i32 = entry.timer;

            set_fuel(context, slot.fuel);
            std::int32_t result = 0;
            std::string error;
            if (!call_function(context, slot.instance, kTimerHandler, args, 1, result, error)) {
                // A module without the export never asked to hear about timers; a trap counts
                // as it does for any other call into the plugin.
                if (error == "trapped" && ++slot.traps >= kMaxTraps) {
                    disable(entry.plugin, slot.traps);
                }
            }
        }
#endif
    }

    void PluginHost::dispatch_player_event(std::int32_t entity, bool joined) {
        // A player who left takes their windows with them, so a later player who happens to
        // receive the same entity id never inherits them.
        if (!joined) {
            auto& windows = open_guis();
            for (auto it = windows.begin(); it != windows.end();) {
                if (it->second.entity == entity) {
                    it = windows.erase(it);
                }
                else {
                    ++it;
                }
            }
        }
#if defined(TERILA_HAVE_WASMTIME)
        // News rather than a claim: every holder hears it, and there is nothing to answer. The
        // ids are collected first because a plugin that traps is released mid-loop.
        std::vector<std::string> listeners;
        for (const Plugin& plugin : plugins_) {
            if (!plugin.enabled) continue;
            if (std::find(plugin.effective.begin(), plugin.effective.end(),
                    std::string("player.events")) != plugin.effective.end()) {
                listeners.push_back(plugin.manifest.id);
            }
        }

        const char* handler = joined ? kJoinHandler : kLeaveHandler;
        for (const std::string& id : listeners) {
            const auto found = slots().find(id);
            if (found == slots().end()) continue;
            Slot& slot = found->second;
            wasmtime_context_t* context = wasm().store_context(slot.store);

            wasmtime_val_t args[1]{};
            args[0].kind = WASMTIME_I32;
            args[0].of.i32 = entity;

            set_fuel(context, slot.fuel);
            std::int32_t result = 0;
            std::string error;
            if (!call_function(context, slot.instance, handler, args, 1, result, error)) {
                // A plugin without the export does not care about this one; a trap counts, as
                // it does for any other call into the plugin.
                if (error == "trapped" && ++slot.traps >= kMaxTraps) disable(id, slot.traps);
            }
        }
#else
        (void)entity;
        (void)joined;
#endif
    }

    void PluginHost::dispatch_gui_click(std::int32_t entity, std::int32_t window,
        std::int32_t slot, std::int32_t button) {
#if defined(TERILA_HAVE_WASMTIME)
        // A click names a window by the connection's number, so it is matched against the
        // ids this host handed out rather than trusted on its own.
        std::vector<std::pair<std::int32_t, std::string>> matches;
        for (const auto& entry : open_guis()) {
            if (entry.second.entity != entity || entry.second.window != window) continue;
            if (slot < 0 || slot >= entry.second.slots) continue;
            matches.emplace_back(entry.first, entry.second.plugin);
        }

        for (const auto& [gui, id] : matches) {
            const auto plugin = std::find_if(plugins_.begin(), plugins_.end(),
                [&id](const Plugin& candidate) { return candidate.manifest.id == id; });
            if (plugin == plugins_.end() || !plugin->enabled) continue;
            if (std::find(plugin->effective.begin(), plugin->effective.end(),
                    std::string("gui.open")) == plugin->effective.end()) {
                continue;
            }
            const auto found = slots().find(id);
            if (found == slots().end()) continue;

            Slot& held = found->second;
            wasmtime_context_t* context = wasm().store_context(held.store);

            wasmtime_val_t args[3]{};
            args[0].kind = WASMTIME_I32;
            args[0].of.i32 = gui;
            args[1].kind = WASMTIME_I32;
            args[1].of.i32 = slot;
            args[2].kind = WASMTIME_I32;
            args[2].of.i32 = button;

            set_fuel(context, held.fuel);
            std::int32_t result = 0;
            std::string error;
            if (!call_function(context, held.instance, kGuiClickHandler, args, 3, result,
                    error)) {
                // A module without the export does not listen for clicks; a trap counts, as it
                // does for any other call into the plugin.
                if (error == "trapped" && ++held.traps >= kMaxTraps) disable(id, held.traps);
            }
        }
#else
        (void)entity;
        (void)window;
        (void)slot;
        (void)button;
#endif
    }

    bool PluginHost::call(std::string_view id, std::string_view function, std::int32_t first,
        std::int32_t second, std::int32_t& result, std::string& error) {
#if defined(TERILA_HAVE_WASMTIME)
        const auto found = slots().find(std::string(id));
        if (found == slots().end()) {
            error = "not loaded";
            return false;
        }
        Slot& slot = found->second;
        wasmtime_context_t* context = wasm().store_context(slot.store);
        set_fuel(context, slot.fuel);
        const bool ok = call_export(context, slot.instance, std::string(function).c_str(),
            first, second, result, error);
        // A trap drops the call and counts against the plugin; a plugin that keeps trapping is
        // released instead of being allowed to fail on every event for the rest of the run.
        if (!ok && error == "trapped" && ++slot.traps >= kMaxTraps) {
            disable(id, slot.traps);
        }
        return ok;
#else
        (void)id;
        (void)function;
        (void)first;
        (void)second;
        (void)result;
        error = "this build has no WebAssembly runtime support";
        return false;
#endif
    }

} // namespace terila::plugin
