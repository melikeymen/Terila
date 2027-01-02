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

    TERILA_IMPORT("terila_gui_open")
    std::int32_t terila_gui_open(std::uint32_t gui_handle, std::int32_t entity,
        std::int32_t rows, terila::sdk::Pointer title, std::uint32_t len);

    TERILA_IMPORT("terila_gui_set")
    std::int32_t terila_gui_set(std::uint32_t gui_handle, std::int32_t gui,
        std::int32_t slot, std::int32_t item_id, std::int32_t count);

    TERILA_IMPORT("terila_gui_close")
    std::int32_t terila_gui_close(std::uint32_t gui_handle, std::int32_t gui);

    TERILA_IMPORT("terila_command_register")
    std::int32_t terila_command_register(std::uint32_t commands_handle,
        terila::sdk::Pointer name, std::uint32_t len, std::int32_t level);

    TERILA_IMPORT("terila_storage_get")
    std::int32_t terila_storage_get(std::uint32_t storage_handle,
        terila::sdk::Pointer key, std::uint32_t key_len,
        terila::sdk::Pointer out, std::uint32_t capacity, terila::sdk::Pointer out_size);

    TERILA_IMPORT("terila_storage_set")
    std::int32_t terila_storage_set(std::uint32_t storage_handle,
        terila::sdk::Pointer key, std::uint32_t key_len,
        terila::sdk::Pointer value, std::uint32_t value_len);

    TERILA_IMPORT("terila_storage_delete")
    std::int32_t terila_storage_delete(std::uint32_t storage_handle,
        terila::sdk::Pointer key, std::uint32_t key_len);

    TERILA_IMPORT("terila_world_block_at")
    std::int32_t terila_world_block_at(std::uint32_t world_handle, std::int32_t dimension,
        std::int32_t x, std::int32_t y, std::int32_t z, terila::sdk::Pointer out_state);

    TERILA_IMPORT("terila_world_biome_at")
    std::int32_t terila_world_biome_at(std::uint32_t world_handle, std::int32_t dimension,
        std::int32_t x, std::int32_t z, terila::sdk::Pointer out_biome);

    TERILA_IMPORT("terila_packet_watch")
    std::int32_t terila_packet_watch(std::uint32_t packets_handle, std::int32_t packet_id);

    TERILA_IMPORT("terila_packet_cancel")
    std::int32_t terila_packet_cancel(std::uint32_t packets_handle, std::int32_t packet_id);

    TERILA_IMPORT("terila_timer_start")
    std::int32_t terila_timer_start(std::uint32_t scheduler_handle, std::int32_t ticks,
        std::int32_t repeat);

    TERILA_IMPORT("terila_timer_cancel")
    std::int32_t terila_timer_cancel(std::uint32_t scheduler_handle, std::int32_t timer);

    TERILA_IMPORT("terila_world_set_block")
    std::int32_t terila_world_set_block(std::uint32_t world_handle, std::int32_t dimension,
        std::int32_t x, std::int32_t y, std::int32_t z, std::int32_t state);

    TERILA_IMPORT("terila_items_read")
    std::int32_t terila_items_read(std::uint32_t items_handle, std::int32_t entity,
        std::int32_t index, terila::sdk::Pointer out);

    TERILA_IMPORT("terila_items_write")
    std::int32_t terila_items_write(std::uint32_t items_handle, std::int32_t entity,
        std::int32_t index, std::int32_t item_id, std::int32_t count);

    TERILA_IMPORT("terila_items_give")
    std::int32_t terila_items_give(std::uint32_t items_handle, std::int32_t entity,
        std::int32_t item_id, std::int32_t count);

}

#undef TERILA_IMPORT
