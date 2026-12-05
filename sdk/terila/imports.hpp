#pragma once

#include <cstdint>

// The host functions the SDK calls. On a wasm guest each one is an import from the "terila"
// module, so a plugin that never calls a service does not import it either. Every other
// build (the SDK's tests, a host-side tool) supplies a definition instead of an import.
#if defined(__wasm__)
#define TERILA_IMPORT(name) __attribute__((import_module("terila"), import_name(name)))
#else
#define TERILA_IMPORT(name)
#endif

namespace terila::sdk {

    // Guest pointers travel as the ABI's 32-bit address in a wasm module; a native build
    // keeps the platform width so the same source can be exercised by a test harness.
#if defined(__wasm__)
    using Pointer = std::uint32_t;
#else
    using Pointer = std::uintptr_t;
#endif

} // namespace terila::sdk

extern "C" {

    TERILA_IMPORT("terila_log_write")
    std::int32_t terila_log_write(std::uint32_t log_handle, terila::sdk::Pointer ptr,
        std::uint32_t len);

    TERILA_IMPORT("terila_chat_send")
    std::int32_t terila_chat_send(std::uint32_t chat_handle, std::int32_t target,
        terila::sdk::Pointer ptr, std::uint32_t len);

    TERILA_IMPORT("terila_players_online")
    std::int32_t terila_players_online(std::uint32_t players_handle);

    TERILA_IMPORT("terila_players_read")
    std::int32_t terila_players_read(std::uint32_t players_handle, std::uint32_t index,
        terila::sdk::Pointer out_ptr);

    TERILA_IMPORT("terila_player_kick")
    std::int32_t terila_player_kick(std::uint32_t players_handle, std::int32_t entity,
        terila::sdk::Pointer reason, std::uint32_t len);

    TERILA_IMPORT("terila_player_teleport")
    std::int32_t terila_player_teleport(std::uint32_t players_handle, std::int32_t entity,
        terila::sdk::Pointer position);

    TERILA_IMPORT("terila_command_register")
    std::int32_t terila_command_register(std::uint32_t commands_handle,
        terila::sdk::Pointer name, std::uint32_t len);

}

#undef TERILA_IMPORT
