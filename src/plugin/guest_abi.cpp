#include "plugin/guest_abi.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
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


        // Loaded plugins own one store each, so a runaway plugin cannot disturb another one's
        // fuel or state. The instance is a handle and is kept by value, so there is no
        // allocation of its own that could be lost.
        std::map<std::string, Slot>& slots() {
            static std::map<std::string, Slot> store;
            return store;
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


    } // namespace internal
} // namespace terila::plugin

#endif // TERILA_HAVE_WASMTIME
