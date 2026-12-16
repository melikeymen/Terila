#include "plugin/guest_abi.hpp"
#include "plugin/plugin_host.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "log/logger.hpp"

#if defined(TERILA_HAVE_WASMTIME)
#include <wasmtime.h>

namespace terila::plugin {
    namespace internal {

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
            if (holds("items.read")) {
                open(abi::kItems);
                if (!define_function(linker, "terila_items_read", 4, &items_read, call.get(),
                        error)) {
                    return false;
                }
            }
            if (holds("items.write")) {
                open(abi::kItems);
                if (!define_function(linker, "terila_items_write", 5, &items_write,
                        call.get(), error) ||
                    !define_function(linker, "terila_items_give", 4, &items_give, call.get(),
                        error)) {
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


    } // namespace internal
} // namespace terila::plugin

#endif // TERILA_HAVE_WASMTIME
