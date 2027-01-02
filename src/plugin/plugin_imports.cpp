#include "plugin/guest_abi.hpp"
#include "plugin/host_state.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "commands/registry.hpp"
#include "log/logger.hpp"

#if defined(TERILA_HAVE_WASMTIME)
#include <wasmtime.h>

namespace terila::plugin {
    namespace internal {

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

        // terila_command_register(handle, pointer, length, level) -> status. The name becomes a
        // literal in the tree every connection is sent, which is what makes the client list and
        // complete it; the line a player then types is still delivered as a chat line. -1 for a
        // name the host cannot put in a tree, -4 for a duplicate of the same plugin's own
        // earlier name, -5 for a name another plugin already registered, -6 for a level outside
        // 0..3, the commands::Capability numbering the host checks a sender against.
        wasm_trap_t* command_register(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            if (nargs != 4 || nresults != 1) return nullptr;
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
            // The level is the capability a sender must reach; anything outside the numbering
            // is refused here rather than stored as a word nobody could ever run.
            const std::int32_t level = args[3].of.i32;
            if (level < 0 || level > 3) {
                results[0].of.i32 = -6;
                return nullptr;
            }
            std::string name;
            if (!read_guest_line(caller, args[1].of.i32, args[2].of.i32, kMaxCommandName, name) ||
                !is_command_word(name)) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            // A plugin may not claim a word the server's own grammar already owns: the client
            // tree would have two meanings for one line, and the plugin would steal a command
            // every connection is told exists.
            if (terila::commands::is_builtin_command(name)) {
                results[0].of.i32 = -7;
                return nullptr;
            }
            auto& registry = registered_commands();
            for (const auto& entry : registry) {
                if (entry.name != name) continue;
                results[0].of.i32 = entry.plugin == call->id ? -4 : -5;
                return nullptr;
            }
            registry.push_back(RegisteredCommand{ call->id, std::move(name), level });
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

        // terila_items_read(handle, entity, index, out) -> 8 on success. The record is the
        // SDK's ItemSlot: the item id and the stack count, both little-endian i32. -1 no such
        // player or slot, -2 over the budget, -3 no inventory source, -5 a buffer outside the
        // guest's memory, -6 the service was not opened for this plugin.
        wasm_trap_t* items_read(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            if (nargs != 4 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kItems)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            if (!item_access().read) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            std::uint8_t* out = guest_buffer(caller, args[3].of.i32,
                static_cast<std::int32_t>(sizeof(abi::ItemSlot)));
            if (out == nullptr) {
                results[0].of.i32 = -5;
                return nullptr;
            }
            std::int32_t item_id = 0;
            std::int32_t count = 0;
            if (!item_access().read(args[1].of.i32, args[2].of.i32, item_id, count)) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            put_i32(out, item_id);
            put_i32(out + 4, count);
            results[0].of.i32 = static_cast<std::int32_t>(sizeof(abi::ItemSlot));
            return nullptr;
        }

        // terila_items_write(handle, entity, index, item_id, count) -> status. A zero count
        // empties the slot; the connection sends the changed slot to the client. -1 the slot
        // or stack was refused, -2 over the budget, -3 no inventory sink, -6 no service.
        wasm_trap_t* items_write(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            (void)caller;
            if (nargs != 5 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kItems)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            if (!item_access().write) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            const std::int32_t item_id = args[3].of.i32;
            const std::int32_t count = args[4].of.i32;
            if (item_id < 0 || count < 0) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            results[0].of.i32 = item_access().write(args[1].of.i32, args[2].of.i32, item_id,
                count)
                ? 0
                : -1;
            return nullptr;
        }

        // terila_items_give(handle, entity, item_id, count) -> status. The stack goes through
        // the same giver a command uses, so it stacks and reports the slots it touched. -1
        // refused (bad item, count or no room), -2 over the budget, -3 no giver, -6 no service.
        wasm_trap_t* items_give(void* env, wasmtime_caller_t* caller,
            const wasmtime_val_t* args, std::size_t nargs, wasmtime_val_t* results,
            std::size_t nresults) {
            (void)caller;
            if (nargs != 4 || nresults != 1) return nullptr;
            auto* call = static_cast<HostCall*>(env);
            results[0].kind = WASMTIME_I32;
            if (!call->holds(static_cast<std::uint32_t>(args[0].of.i32), abi::kItems)) {
                results[0].of.i32 = kStatusNoService;
                return nullptr;
            }
            if (!call->take()) {
                results[0].of.i32 = -2;
                return nullptr;
            }
            if (!item_access().give) {
                results[0].of.i32 = -3;
                return nullptr;
            }
            const std::int32_t item_id = args[2].of.i32;
            const std::int32_t count = args[3].of.i32;
            if (item_id <= 0 || count <= 0) {
                results[0].of.i32 = -1;
                return nullptr;
            }
            results[0].of.i32 = item_access().give(args[1].of.i32, item_id, count) ? 0 : -1;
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


    } // namespace internal
} // namespace terila::plugin

#endif // TERILA_HAVE_WASMTIME
