#pragma once

// The parts of the host's WebAssembly side that more than one translation unit needs: the
// per-plugin call record, the slot that owns a store, the C API the host binds to by name, the
// fixed numbers of the guest surface, and the helpers that read and write guest memory. The
// whole header disappears when the build has no runtime, exactly like the code behind it.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "plugin/host_state.hpp"
#include "plugin/plugin_host.hpp"
#include "plugin/services.hpp"

#if defined(TERILA_HAVE_WASMTIME)
#ifdef _WIN32
#include <windows.h>
#endif
#include <wasmtime.h>

namespace terila::plugin {
    namespace internal {

        namespace abi = terila::sdk::abi;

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

        // Inline because every translation unit on the wasm side reads it: one instance of the
        // resolved table is the point, and a second definition would be a link error.
        inline WasmApi& wasm() {
            static WasmApi api;
            return api;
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

        inline bool is_command_word(std::string_view name) {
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
        // The export of the plugin that registered a command, called with the word and its
        // arguments; answering anything but zero keeps the line from the server's own registry.
        constexpr const char* kCommandHandler = "terila_command";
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
        constexpr const char* kBlockBreakHandler = "terila_block_break";
        constexpr const char* kBlockPlaceHandler = "terila_block_place";
        constexpr const char* kGuiClickHandler = "terila_gui_click";
        constexpr std::uint32_t kEventText = abi::kEventAddress;
        constexpr std::size_t kMaxEventText = abi::kMaxEventText;
        // A command name travels in a window of its own, so a handler reads the word and its
        // arguments instead of cutting a sentence apart. Its length is kMaxCommandName, the
        // same cap the registration enforces.
        constexpr std::uint32_t kCommandText = abi::kCommandAddress;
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


        // The store a plugin's calls run in, kept per plugin id so a released plugin leaves
        // nothing behind.
        std::map<std::string, Slot, std::less<>>& slots();

        wasmtime_store_t* open_store(wasm_engine_t* engine);
        void close_store(wasmtime_store_t* store);

        // Fuel bounds the work of one call, and every call is given the same budget again.
        void set_fuel(wasmtime_context_t* context, std::int32_t fuel);

        // The values that cross the boundary are fixed width, so they are written out
        // explicitly little-endian instead of copied from a host struct. The trampolines and the
        // linker both write them, which is why they are declared here and defined once.
        void put_u16(std::uint8_t* out, std::uint16_t value);
        void put_u32(std::uint8_t* out, std::uint32_t value);
        void put_i32(std::uint8_t* out, std::int32_t value);
        void put_i64(std::uint8_t* out, std::int64_t value);
        void put_f64(std::uint8_t* out, double value);

        // The guest's own memory window, and the helpers that read a (pointer, length) pair
        // out of it or write the host's records into it.
        bool guest_memory(wasmtime_context_t* context, const wasmtime_instance_t& instance,
            std::uint8_t*& data, std::size_t& size);
        bool write_directory(wasmtime_context_t* context, const wasmtime_instance_t& instance,
            const HostCall& call, std::string& error);
        void write_player(std::uint8_t* out, const PlayerRow& row);
        std::uint8_t* guest_buffer(wasmtime_caller_t* caller, std::int32_t pointer,
            std::int32_t length);
        bool read_guest_line(wasmtime_caller_t* caller, std::int32_t pointer,
            std::int32_t length, std::int32_t limit, std::string& out);
        std::int32_t read_argument(HostCall* call, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::int32_t limit, std::string& line);

        // Every host function has the same shape: the runtime hands it the plugin's record and
        // the guest's arguments, and it answers one i32 status. The trampolines live in one
        // translation unit, the linker that names them in another, so the alias is what they
        // share.
        using HostCallback = wasm_trap_t* (*)(void*, wasmtime_caller_t*, const wasmtime_val_t*,
            std::size_t, wasmtime_val_t*, std::size_t);

        wasm_trap_t* log_write(void*, wasmtime_caller_t*, const wasmtime_val_t*, std::size_t,
            wasmtime_val_t*, std::size_t);
        wasm_trap_t* chat_send(void*, wasmtime_caller_t*, const wasmtime_val_t*, std::size_t,
            wasmtime_val_t*, std::size_t);
        wasm_trap_t* players_online(void*, wasmtime_caller_t*, const wasmtime_val_t*,
            std::size_t, wasmtime_val_t*, std::size_t);
        wasm_trap_t* players_read(void*, wasmtime_caller_t*, const wasmtime_val_t*,
            std::size_t, wasmtime_val_t*, std::size_t);
        wasm_trap_t* command_register(void*, wasmtime_caller_t*, const wasmtime_val_t*,
            std::size_t, wasmtime_val_t*, std::size_t);
        wasm_trap_t* player_kick(void*, wasmtime_caller_t*, const wasmtime_val_t*,
            std::size_t, wasmtime_val_t*, std::size_t);
        wasm_trap_t* gui_open(void*, wasmtime_caller_t*, const wasmtime_val_t*, std::size_t,
            wasmtime_val_t*, std::size_t);
        wasm_trap_t* gui_set(void*, wasmtime_caller_t*, const wasmtime_val_t*, std::size_t,
            wasmtime_val_t*, std::size_t);
        wasm_trap_t* gui_close(void*, wasmtime_caller_t*, const wasmtime_val_t*, std::size_t,
            wasmtime_val_t*, std::size_t);
        wasm_trap_t* player_teleport(void*, wasmtime_caller_t*, const wasmtime_val_t*,
            std::size_t, wasmtime_val_t*, std::size_t);
        wasm_trap_t* storage_get(void*, wasmtime_caller_t*, const wasmtime_val_t*, std::size_t,
            wasmtime_val_t*, std::size_t);
        wasm_trap_t* storage_set(void*, wasmtime_caller_t*, const wasmtime_val_t*, std::size_t,
            wasmtime_val_t*, std::size_t);
        wasm_trap_t* storage_delete(void*, wasmtime_caller_t*, const wasmtime_val_t*,
            std::size_t, wasmtime_val_t*, std::size_t);
        wasm_trap_t* world_block_at(void*, wasmtime_caller_t*, const wasmtime_val_t*,
            std::size_t, wasmtime_val_t*, std::size_t);
        wasm_trap_t* world_biome_at(void*, wasmtime_caller_t*, const wasmtime_val_t*,
            std::size_t, wasmtime_val_t*, std::size_t);
        wasm_trap_t* world_set_block(void*, wasmtime_caller_t*, const wasmtime_val_t*,
            std::size_t, wasmtime_val_t*, std::size_t);
        wasm_trap_t* items_read(void*, wasmtime_caller_t*, const wasmtime_val_t*, std::size_t,
            wasmtime_val_t*, std::size_t);
        wasm_trap_t* items_write(void*, wasmtime_caller_t*, const wasmtime_val_t*, std::size_t,
            wasmtime_val_t*, std::size_t);
        wasm_trap_t* items_give(void*, wasmtime_caller_t*, const wasmtime_val_t*, std::size_t,
            wasmtime_val_t*, std::size_t);
        wasm_trap_t* packet_watch(void*, wasmtime_caller_t*, const wasmtime_val_t*,
            std::size_t, wasmtime_val_t*, std::size_t);
        wasm_trap_t* packet_cancel(void*, wasmtime_caller_t*, const wasmtime_val_t*,
            std::size_t, wasmtime_val_t*, std::size_t);
        wasm_trap_t* timer_start(void*, wasmtime_caller_t*, const wasmtime_val_t*, std::size_t,
            wasmtime_val_t*, std::size_t);
        wasm_trap_t* timer_cancel(void*, wasmtime_caller_t*, const wasmtime_val_t*, std::size_t,
            wasmtime_val_t*, std::size_t);

        // Defines the functions this plugin's grant allows and hands out one handle per
        // service. A capability it was not granted is not defined at all, so the module fails
        // to instantiate instead of trapping later.
        bool define_host_functions(wasmtime_linker_t* linker, const Plugin& plugin,
            std::unique_ptr<HostCall>& call, std::string& error);

        std::string error_text(wasmtime_error_t* failure);
        bool call_function(wasmtime_context_t* context, const wasmtime_instance_t& instance,
            const char* function, const wasmtime_val_t* args, std::size_t nargs,
            std::int32_t& result, std::string& error);
        bool call_export(wasmtime_context_t* context, const wasmtime_instance_t& instance,
            const char* function, std::int32_t first, std::int32_t second,
            std::int32_t& result, std::string& error);
        bool call_entry(wasmtime_context_t* context, const wasmtime_instance_t& instance,
            std::int32_t& result, std::string& error);

    } // namespace internal
} // namespace terila::plugin

#endif // TERILA_HAVE_WASMTIME
