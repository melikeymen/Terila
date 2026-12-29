#pragma once

#include "protocol/packet_ids.hpp"
#include "data/input_store.hpp"
#include "data/json_dom.hpp"
#include "log/logger.hpp"
#include "version/features.hpp"
#include <string>

namespace terila::protocol {

    // The path is relative to the input root, so the embedded and the disk build read the same
    // file through the same call.
    inline bool load_packet_ids(const std::string& path) {
        std::string text;
        if (!terila::data::input::read_text(path, text)) {
            LOG_WARN(Protocol, "packet ids not found: {}", path);
            return false;
        }

        terila::data::json::Document document;
        if (std::string error; !document.load_text(text, error)) {
            LOG_WARN(Protocol, "invalid packet ids json: {} ({})", path, error);
            return false;
        }
        namespace json = terila::data::json;
        const json::Value root{ document.root(), true };
        if (!root.contains("states")) {
            LOG_WARN(Protocol, "invalid packet ids json: {}", path);
            return false;
        }

        auto& ids = packet_ids();

        // Which release the dump was extracted from; main compares it with the build. A dump
        // without the block cannot be checked at all, which is worth saying out loud.
        const json::Value meta = root["_meta"];
        if (meta.valid()) {
            packet_id_source().version = meta["minecraft_version"].text();
            packet_id_source().protocol =
                static_cast<std::int32_t>(meta.value("protocol_version", -1));
        }
        else {
            LOG_WARN(Protocol, "packet ids have no _meta block: the release cannot be verified");
        }

        const json::Value states = root["states"];
        const auto find = [&](const char* state, const char* direction,
            const char* name) -> std::int32_t {
                for (const json::Value packet : states[state][direction]) {
                    if (packet["name"].text() == name) {
                        return static_cast<std::int32_t>(packet.value("protocol_id", -1));
                    }
                }
                return -1;
            };

        auto find_any = [&](std::initializer_list<const char*> names) -> std::int32_t {
            for (auto name : names) {
                auto v = find("play", "clientbound", name);
                if (v >= 0) return v;
            }
            return -1;
            };

        auto set = [&](std::int32_t& target, std::int32_t value, const char* label) {
            if (value >= 0) {
                target = value;
            }
            else {
                LOG_WARN(Protocol, "packet id missing: {}", label);
            }
            };

        // Handshake
        set(ids.handshake, find("handshake", "serverbound", "minecraft:intention"), "handshake");

        // Status
        set(ids.status_request, find("status", "serverbound", "minecraft:status_request"), "status_request");
        set(ids.status_response, find("status", "clientbound", "minecraft:status_response"), "status_response");
        set(ids.ping, find("status", "serverbound", "minecraft:ping_request"), "ping");
        set(ids.status_pong, find("status", "clientbound", "minecraft:pong_response"), "status_pong");

        // Login
        set(ids.login_start, find("login", "serverbound", "minecraft:hello"), "login_start");
        set(ids.login_disconnect, find("login", "clientbound", "minecraft:login_disconnect"), "login_disconnect");
        set(ids.login_success, find("login", "clientbound", "minecraft:login_finished"), "login_success");
        set(ids.login_acknowledged, find("login", "serverbound", "minecraft:login_acknowledged"), "login_acknowledged");
        set(ids.login_key, find("login", "serverbound", "minecraft:key"), "login_key");
#ifdef TERILA_HAS_XDH_SESSION_KEYS
        set(ids.login_client_key, find("login", "clientbound", "minecraft:key"), "login_client_key");
        set(ids.login_apply_options, find("login", "clientbound", "minecraft:apply_options"), "login_apply_options");
        set(ids.login_options_applied, find("login", "serverbound", "minecraft:options_applied"), "login_options_applied");
#else
        set(ids.login_client_key, find("login", "clientbound", "minecraft:hello"), "login_client_key");
#endif

        // Configuration
        set(ids.config_update_enabled_features, find("configuration", "clientbound", "minecraft:update_enabled_features"), "config_update_enabled_features");
        set(ids.config_custom_payload, find("configuration", "clientbound", "minecraft:custom_payload"), "config_custom_payload");
        set(ids.config_select_known_packs, find("configuration", "clientbound", "minecraft:select_known_packs"), "config_select_known_packs");
        set(ids.config_registry_data, find("configuration", "clientbound", "minecraft:registry_data"), "config_registry_data");
        set(ids.config_update_tags, find("configuration", "clientbound", "minecraft:update_tags"), "config_update_tags");
        set(ids.config_disconnect, find("configuration", "clientbound", "minecraft:disconnect"), "config_disconnect");
        set(ids.config_finish, find("configuration", "clientbound", "minecraft:finish_configuration"), "config_finish");
        set(ids.config_client_information_serverbound, find("configuration", "serverbound", "minecraft:client_information"), "config_client_information_serverbound");
        set(ids.config_select_known_packs_serverbound, find("configuration", "serverbound", "minecraft:select_known_packs"), "config_select_known_packs_serverbound");
        set(ids.config_finish_serverbound, find("configuration", "serverbound", "minecraft:finish_configuration"), "config_finish_serverbound");

        // Play — set_chunk_cache_center is 26.3's real name for what we call "set_center_chunk"
        set(ids.play_login, find("play", "clientbound", "minecraft:login"), "play_login");
        set(ids.play_player_position, find("play", "clientbound", "minecraft:player_position"), "play_player_position");
        set(ids.play_game_event, find("play", "clientbound", "minecraft:game_event"), "play_game_event");
#ifdef TERILA_HAS_CHUNK_CACHE_CENTER
        set(ids.play_set_center_chunk, find_any({ "minecraft:set_chunk_cache_center",
                                                  "minecraft:set_center_chunk" }), "play_set_center_chunk");
#else
        set(ids.play_set_center_chunk, find("play", "clientbound", "minecraft:set_center_chunk"),
            "play_set_center_chunk");
#endif
        set(ids.play_level_chunk, find("play", "clientbound", "minecraft:level_chunk_with_light"), "play_level_chunk");
        set(ids.play_chunk_batch_start, find("play", "clientbound", "minecraft:chunk_batch_start"), "play_chunk_batch_start");
        set(ids.play_chunk_batch_finished, find("play", "clientbound", "minecraft:chunk_batch_finished"), "play_chunk_batch_finished");
        set(ids.play_keep_alive, find("play", "clientbound", "minecraft:keep_alive"), "play_keep_alive");
        set(ids.play_disconnect, find("play", "clientbound", "minecraft:disconnect"), "play_disconnect");
        set(ids.play_keep_alive_serverbound, find("play", "serverbound", "minecraft:keep_alive"), "play_keep_alive_serverbound");
        set(ids.play_client_information_serverbound,
            find("play", "serverbound", "minecraft:client_information"),
            "play_client_information_serverbound");
        set(ids.play_move_player_pos, find("play", "serverbound", "minecraft:move_player_pos"), "play_move_player_pos");
        set(ids.play_move_player_pos_rot, find("play", "serverbound", "minecraft:move_player_pos_rot"), "play_move_player_pos_rot");
        set(ids.play_move_player_rot, find("play", "serverbound", "minecraft:move_player_rot"), "play_move_player_rot");
        set(ids.play_attack, find("play", "serverbound", "minecraft:attack"), "play_attack");
        set(ids.play_player_action, find("play", "serverbound", "minecraft:player_action"), "play_player_action");
        set(ids.play_use_item_on, find("play", "serverbound", "minecraft:use_item_on"), "play_use_item_on");
        set(ids.play_use_item, find("play", "serverbound", "minecraft:use_item"), "play_use_item");
        set(ids.play_set_creative_mode_slot, find("play", "serverbound", "minecraft:set_creative_mode_slot"), "play_set_creative_mode_slot");
        set(ids.play_set_carried_item, find("play", "serverbound", "minecraft:set_carried_item"), "play_set_carried_item");
        set(ids.play_pick_item_from_block, find("play", "serverbound", "minecraft:pick_item_from_block"), "play_pick_item_from_block");
        set(ids.play_change_game_mode, find("play", "serverbound", "minecraft:change_game_mode"), "play_change_game_mode");
        set(ids.play_container_click, find("play", "serverbound", "minecraft:container_click"), "play_container_click");
        set(ids.play_container_close_serverbound, find("play", "serverbound", "minecraft:container_close"), "play_container_close_serverbound");
        set(ids.play_container_close, find("play", "clientbound", "minecraft:container_close"), "play_container_close");

        // Inventory and dropped items
        set(ids.play_container_set_slot, find("play", "clientbound", "minecraft:container_set_slot"), "play_container_set_slot");
        set(ids.play_player_abilities, find("play", "clientbound", "minecraft:player_abilities"), "play_player_abilities");
        set(ids.play_player_abilities_serverbound,
            find("play", "serverbound", "minecraft:player_abilities"),
            "play_player_abilities_serverbound");
        set(ids.play_open_screen, find("play", "clientbound", "minecraft:open_screen"), "play_open_screen");
        set(ids.play_container_set_content, find("play", "clientbound", "minecraft:container_set_content"), "play_container_set_content");
        set(ids.play_container_set_data, find("play", "clientbound", "minecraft:container_set_data"), "play_container_set_data");
        set(ids.play_chat_command, find("play", "serverbound", "minecraft:chat_command"), "play_chat_command");
        set(ids.play_system_chat, find("play", "clientbound", "minecraft:system_chat"), "play_system_chat");
        set(ids.play_commands, find("play", "clientbound", "minecraft:commands"), "play_commands");
        set(ids.play_update_advancements, find("play", "clientbound", "minecraft:update_advancements"), "play_update_advancements");
        set(ids.play_seen_advancements, find("play", "serverbound", "minecraft:seen_advancements"), "play_seen_advancements");
        set(ids.play_command_suggestion, find("play", "serverbound", "minecraft:command_suggestion"), "play_command_suggestion");
        set(ids.play_command_suggestions, find("play", "clientbound", "minecraft:command_suggestions"), "play_command_suggestions");
        set(ids.play_set_held_slot, find("play", "clientbound", "minecraft:set_held_slot"), "play_set_held_slot");
        set(ids.play_set_entity_data, find("play", "clientbound", "minecraft:set_entity_data"), "play_set_entity_data");
        set(ids.play_take_item_entity, find("play", "clientbound", "minecraft:take_item_entity"), "play_take_item_entity");
        set(ids.play_set_health, find("play", "clientbound", "minecraft:set_health"), "play_set_health");
        set(ids.play_set_time, find("play", "clientbound", "minecraft:set_time"), "play_set_time");
        set(ids.play_set_experience,
            find("play", "clientbound", "minecraft:set_experience"),
            "play_set_experience");
        set(ids.play_update_mob_effect,
            find("play", "clientbound", "minecraft:update_mob_effect"),
            "play_update_mob_effect");
        set(ids.play_remove_mob_effect,
            find("play", "clientbound", "minecraft:remove_mob_effect"),
            "play_remove_mob_effect");
        set(ids.play_change_difficulty,
            find("play", "clientbound", "minecraft:change_difficulty"),
            "play_change_difficulty");
        set(ids.play_player_combat_kill, find("play", "clientbound", "minecraft:player_combat_kill"), "play_player_combat_kill");
        set(ids.play_respawn, find("play", "clientbound", "minecraft:respawn"), "play_respawn");
        set(ids.play_client_command, find("play", "serverbound", "minecraft:client_command"), "play_client_command");
        set(ids.play_interact, find("play", "serverbound", "minecraft:interact"), "play_interact");
        set(ids.play_player_input, find("play", "serverbound", "minecraft:player_input"), "play_player_input");
        set(ids.play_paddle_boat, find("play", "serverbound", "minecraft:paddle_boat"), "play_paddle_boat");
        set(ids.play_move_vehicle, find("play", "serverbound", "minecraft:move_vehicle"), "play_move_vehicle");
        set(ids.play_move_vehicle_clientbound,
            find("play", "clientbound", "minecraft:move_vehicle"),
            "play_move_vehicle_clientbound");
        set(ids.play_set_passengers, find("play", "clientbound", "minecraft:set_passengers"), "play_set_passengers");

        // Entity tracking
        set(ids.play_add_entity, find("play", "clientbound", "minecraft:add_entity"), "play_add_entity");
        set(ids.play_remove_entities, find("play", "clientbound", "minecraft:remove_entities"), "play_remove_entities");
        set(ids.play_entity_position_sync, find("play", "clientbound", "minecraft:entity_position_sync"), "play_entity_position_sync");
        set(ids.play_move_entity_pos_rot, find("play", "clientbound", "minecraft:move_entity_pos_rot"), "play_move_entity_pos_rot");
        set(ids.play_move_entity_rot, find("play", "clientbound", "minecraft:move_entity_rot"), "play_move_entity_rot");
        set(ids.play_move_entity_pos, find("play", "clientbound", "minecraft:move_entity_pos"), "play_move_entity_pos");
        set(ids.play_rotate_head, find("play", "clientbound", "minecraft:rotate_head"), "play_rotate_head");
        set(ids.play_entity_event, find("play", "clientbound", "minecraft:entity_event"), "play_entity_event");
        set(ids.play_hurt_animation, find("play", "clientbound", "minecraft:hurt_animation"), "play_hurt_animation");
        set(ids.play_level_event, find("play", "clientbound", "minecraft:level_event"), "play_level_event");
        set(ids.play_sound, find("play", "clientbound", "minecraft:sound"), "play_sound");
        set(ids.play_player_info_update, find("play", "clientbound", "minecraft:player_info_update"), "play_player_info_update");
        set(ids.play_player_info_remove, find("play", "clientbound", "minecraft:player_info_remove"), "play_player_info_remove");
        set(ids.play_block_update, find("play", "clientbound", "minecraft:block_update"), "play_block_update");
        set(ids.play_block_changed_ack, find("play", "clientbound", "minecraft:block_changed_ack"), "play_block_changed_ack");
        set(ids.play_section_blocks_update, find("play", "clientbound", "minecraft:section_blocks_update"), "play_section_blocks_update");
        set(ids.play_merchant_offers, find("play", "clientbound", "minecraft:merchant_offers"), "play_merchant_offers");
        set(ids.play_select_trade, find("play", "serverbound", "minecraft:select_trade"), "play_select_trade");

        LOG_DEBUG(Protocol, "resolved IDs: login=0x{:02X} pos=0x{:02X} event=0x{:02X} center=0x{:02X} chunk=0x{:02X}",
            ids.play_login, ids.play_player_position, ids.play_game_event,
            ids.play_set_center_chunk, ids.play_level_chunk);

        const auto& source = packet_id_source();
        LOG_INFO(Protocol, "packet ids loaded from {} ({}, protocol {})", path,
            source.version.empty() ? "unknown release" : source.version, source.protocol);
        return true;
    }

}