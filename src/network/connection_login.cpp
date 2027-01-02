#include "network/connection.hpp"

#include "network/mojang_profile.hpp"

#include "protocol/command_tree.hpp"

#include "protocol/item.hpp"
#include "protocol/login.hpp"
#include "protocol/packet.hpp"
#include "protocol/packet_ids.hpp"
#include "protocol/play.hpp"
#include "protocol/primitives.hpp"
#include "protocol/uuid.hpp"

#include <algorithm>
#include <array>
#include <thread>

#include "version/features.hpp"
#include "version/mc_version.hpp"

namespace terila::network {

    void Connection::handle_login(std::int32_t id, const std::vector<std::uint8_t>& payload) {
        const auto& ids = terila::protocol::packet_ids();

        if (id == ids.login_start) {
            if (login_started_) {
                LOG_DEBUG(Network, "duplicate login start from {}", remote_);
                return;
            }
            // Every packet this build writes is laid out for its own target, so a client that
            // speaks another release cannot read them: the login finishes as a decode error
            // on its side and looks like a server bug. Refusing here names both numbers.
            if (client_protocol_ != terila::version::protocol()) {
                LOG_WARN(Network, "{} speaks protocol {}, this build runs Minecraft {} ({})",
                    remote_, client_protocol_, terila::version::name(),
                    terila::version::protocol());
                disconnect_with("This server runs Minecraft " + std::string(terila::version::name()) +
                    " (protocol " + std::to_string(terila::version::protocol()) +
                    "), your client sent protocol " + std::to_string(client_protocol_));
                return;
            }

            bool rejected = false;
            auto result = terila::protocol::read_login_start(read_accum_.data(),
                read_accum_.size(), &rejected);

            if (!result.has_value()) {
                if (rejected) {
                    // A complete hello with a name the protocol refuses is answered, not
                    // parked: a socket that says nothing leaves the client on its connecting
                    // screen until it gives up on its own.
                    LOG_WARN(Network, "login from {} rejected: unusable player name", remote_);
                    disconnect_with(
                        "Invalid username: 3 to 16 characters, letters, digits and underscore");
                    return;
                }
                LOG_WARN(Network, "invalid login start packet");
                return;
            }

            login_started_ = true;
            requested_username_ = result->username;
            has_claimed_uuid_ = result->has_uuid &&
                std::any_of(result->uuid.begin(), result->uuid.end(),
                    [](std::uint8_t byte) { return byte != 0; });
            claimed_uuid_ = result->uuid;
            username_ = requested_username_;

            if (!online_mode_ && !network_encryption_) {
                if (!apply_offline_identity()) {
                    LOG_ERROR(Network, "no UUID available for {}, refusing the login",
                        requested_username_);
                    disconnect_with("This server could not build an identity for that username");
                    return;
                }
                send_login_success();
                return;
            }

#ifdef TERILA_HAS_XDH_SESSION_KEYS
            login_session_ = LoginSession::create_xdh(terila::version::protocol(),
                requested_username_, online_mode_);
#else
            login_session_ = LoginSession::create_rsa(online_mode_);
#endif
            if (!login_session_) {
                LOG_ERROR(Network, "login key exchange unavailable for {}", requested_username_);
                disconnect_with("Encryption key exchange failed");
                return;
            }

            std::vector<std::uint8_t> out;
#ifdef TERILA_HAS_XDH_SESSION_KEYS
            const bool written = terila::protocol::write_login_key_request(out, ids.login_client_key,
                login_session_->salt(), "server", login_session_->public_key(),
                login_session_->should_authenticate());
#else
            const bool written = terila::protocol::write_login_hello(out, ids.login_client_key, "",
                login_session_->public_key(), login_session_->challenge(),
                login_session_->should_authenticate());
#endif
            if (!written) {
                LOG_ERROR(Network, "write login key request failed for {}", requested_username_);
                close();
                return;
            }
            login_phase_ = LoginPhase::KeySent;
            send(out);
            LOG_DEBUG(Network, "login key request sent to {} ({})", requested_username_,
                online_mode_ ? "online mode" : "encryption only");
            return;
        }
        else if (id == ids.login_key) {
            handle_login_key(payload);
        }
        else if (ids.login_options_applied >= 0 && id == ids.login_options_applied) {
            handle_login_options_applied(payload);
        }
        else if (id == ids.login_acknowledged) {
            // The acknowledgement is only meaningful once login_success has gone out; any
            // earlier one skips the key exchange, the session check and the cipher setup.
            if (login_phase_ != LoginPhase::Finished) {
                LOG_WARN(Network, "login acknowledged before login finished from {}", remote_);
                disconnect_with("Protocol error");
                return;
            }
            LOG_DEBUG(Network, "state: Login → Configuration");
            state_ = State::Configuration;

            // The client asks for the brand on its debug screen and keeps whatever it received
            // here through the whole session, so it is sent before anything else.
            std::vector<std::uint8_t> brand_out;
            if (terila::protocol::write_server_brand(brand_out, "terila")) {
                send(brand_out);
            }
            else {
                LOG_WARN(Network, "server brand could not be sent");
            }

#ifdef TERILA_HAS_UPDATE_ENABLED_FEATURES
            std::vector<std::uint8_t> features_payload;
            terila::protocol::write_varint(features_payload, 1);
            terila::protocol::write_string(features_payload, "minecraft:vanilla");
            std::vector<std::uint8_t> features_out;
            terila::protocol::write_packet(features_out, ids.config_update_enabled_features, features_payload);
            send(features_out);
            LOG_DEBUG(Network, "update enabled features sent");
#endif

#ifdef TERILA_HAS_SELECT_KNOWN_PACKS
            std::vector<std::uint8_t> select_payload;
            terila::protocol::write_varint(select_payload, 1);
            terila::protocol::write_string(select_payload, "minecraft");
            terila::protocol::write_string(select_payload, "core");
            // The pack version the client compares against its own; it follows the protocol
            // target instead of being pinned to the release this tree started on.
            terila::protocol::write_string(select_payload, std::string(terila::version::known_packs()));

            std::vector<std::uint8_t> select_out;
            terila::protocol::write_packet(select_out, ids.config_select_known_packs, select_payload);
            send(select_out);
            LOG_DEBUG(Network, "select known packs sent");
#endif
        }
        else {
            LOG_DEBUG(Network, "unknown login packet id=0x{:02X}", id);
        }
    }

    bool Connection::apply_offline_identity() {
        PlayerProfile profile;
        std::array<std::uint8_t, 16> uuid{};
        if (has_claimed_uuid_) {
            uuid = claimed_uuid_;
        }
        else if (const auto looked_up = lookup_mojang_profile(requested_username_);
                 looked_up.found) {
            profile = looked_up;
            uuid = looked_up.uuid;
        }
        else if (const auto offline = terila::protocol::offline_uuid(requested_username_)) {
            uuid = *offline;
        }
        else {
            return false;
        }
        uuid_ = uuid;
        username_ = profile.found && !profile.name.empty() ? profile.name : requested_username_;
        profile_properties_ = profile.properties;
        LOG_INFO(Network, "{}[/{}] logging in (uuid {}, {})", username_, remote_,
            terila::protocol::uuid_to_string(uuid),
            has_claimed_uuid_ ? "client profile" : profile.found ? "account" : "offline identity");
        return true;
    }

    void Connection::send_login_success() {
        std::array<std::uint8_t, 16> session_id{};
        std::vector<std::uint8_t> out;
        if (!terila::protocol::write_login_success(out, username_, uuid_, session_id,
                profile_properties_)) {
            LOG_ERROR(Network, "write_login_success failed for username={}", username_);
            close();
            return;
        }
        send(out);
        login_phase_ = LoginPhase::Finished;
        LOG_DEBUG(Network, "login success sent: username={}", username_);
    }

    void Connection::enable_encryption(std::unique_ptr<StreamCipher> inbound,
        std::unique_ptr<StreamCipher> outbound) {
        decrypt_cipher_ = std::move(inbound);
        encrypt_cipher_ = std::move(outbound);
        LOG_DEBUG(Network, "connection encryption enabled for {}",
            username_.empty() ? requested_username_ : username_);
    }

    void Connection::start_session_auth() {
        if (!login_session_) {
            disconnect_with("Protocol error");
            return;
        }
        auto self = shared_from_this();
        auto executor = socket_.get_executor();
        std::string name = requested_username_;
        std::string digest = login_session_->authentication_digest();
        std::thread([self, executor, name = std::move(name),
                        digest = std::move(digest)]() mutable {
            try {
                SessionAuthResult result = verify_session(name, digest);
                asio::post(executor, [self, result]() {
                    self->on_session_auth(result);
                });
            }
            catch (const std::exception& e) {
                LOG_ERROR(Network, "auth thread threw for {}: {}", name, e.what());
            }
            catch (...) {
                LOG_ERROR(Network, "auth thread threw an unknown exception for {}", name);
            }
        }).detach();
    }

    void Connection::on_session_auth(SessionAuthResult result) {
        if (closed_ || login_phase_ != LoginPhase::Authenticating) {
            return;
        }
        if (result.status == SessionAuthStatus::Verified) {
            uuid_ = result.profile.uuid;
            username_ = result.profile.name.empty() ? requested_username_ : result.profile.name;
            profile_properties_ = result.profile.properties;
            LOG_INFO(Network, "{}[/{}] logged in (uuid {}, account)", username_, remote_,
                terila::protocol::uuid_to_string(uuid_));
            on_login_identity_ready();
            return;
        }
        if (result.status == SessionAuthStatus::Rejected) {
            LOG_WARN(Network, "{}[/{}] failed session verification", requested_username_, remote_);
            disconnect_with("Failed to verify username!");
            return;
        }
        LOG_WARN(Network, "{}[/{}] session server unavailable", requested_username_, remote_);
        disconnect_with("Authentication servers are down. Please try again later!");
    }

    void Connection::on_login_identity_ready() {
#ifdef TERILA_HAS_XDH_SESSION_KEYS
        const auto& ids = terila::protocol::packet_ids();
        std::vector<std::uint8_t> out;
        if (!terila::protocol::write_login_apply_options(out, ids.login_apply_options, 1)) {
            LOG_ERROR(Network, "write apply options failed for {}", username_);
            close();
            return;
        }
        login_phase_ = LoginPhase::AwaitingOptions;
        send(out);
        LOG_DEBUG(Network, "apply options (encryption) sent to {}", username_);
#else
        send_login_success();
#endif
    }

    void Connection::handle_login_key(const std::vector<std::uint8_t>& payload) {
        if (login_phase_ != LoginPhase::KeySent || !login_session_) {
            LOG_WARN(Network, "unexpected key packet from {}", remote_);
            return;
        }
#ifdef TERILA_HAS_XDH_SESSION_KEYS
        const auto response = terila::protocol::read_login_key_response(payload.data(),
            payload.size());
        if (!response.has_value()) {
            LOG_WARN(Network, "malformed key packet from {}", remote_);
            disconnect_with("Protocol error");
            return;
        }
        if (!login_session_->accept_client_key(response->client_key, response->signature)) {
            disconnect_with("Protocol error");
            return;
        }
#else
        const auto response = terila::protocol::read_legacy_key_response(payload.data(),
            payload.size());
        if (!response.has_value()) {
            LOG_WARN(Network, "malformed key packet from {}", remote_);
            disconnect_with("Protocol error");
            return;
        }
        if (!login_session_->accept_rsa_key(response->encrypted_key,
                response->encrypted_challenge)) {
            disconnect_with("Protocol error");
            return;
        }
        // The legacy exchange switches the stream ciphers on as soon as the key arrives.
        enable_encryption(login_session_->make_inbound(), login_session_->make_outbound());
#endif
        login_phase_ = LoginPhase::Authenticating;
        if (online_mode_) {
            start_session_auth();
            return;
        }
        if (!apply_offline_identity()) {
            LOG_ERROR(Network, "no UUID available for {}, refusing the login", requested_username_);
            disconnect_with("This server could not build an identity for that username");
            return;
        }
        on_login_identity_ready();
    }

    void Connection::handle_login_options_applied(const std::vector<std::uint8_t>& payload) {
        if (login_phase_ != LoginPhase::AwaitingOptions || !login_session_) {
            LOG_WARN(Network, "unexpected options applied packet from {}", remote_);
            return;
        }
        if (!terila::protocol::read_login_options_applied(payload.data(), payload.size())) {
            LOG_WARN(Network, "malformed options applied packet from {}", remote_);
            return;
        }
        enable_encryption(login_session_->make_inbound(), login_session_->make_outbound());
        login_session_.reset();
        send_login_success();
    }

    void Connection::apply_client_information(
        const terila::protocol::ClientInformation& information) {
        const bool appearance_changed =
            information.model_customisation != client_information_.model_customisation ||
            information.main_hand != client_information_.main_hand;
        client_information_ = information;
        LOG_DEBUG(Network, "{} client options: language={}, view={}, layers=0x{:02X}, main hand={}",
            username_, client_information_.language,
            static_cast<int>(client_information_.view_distance),
            static_cast<int>(client_information_.model_customisation),
            client_information_.main_hand);
        if (appearance_changed && hub_) {
            hub_->update_appearance(entity_id_, client_information_.model_customisation,
                client_information_.main_hand);
        }
    }

    void Connection::handle_configuration(std::int32_t id, const std::vector<std::uint8_t>& payload) {
        const auto& ids = terila::protocol::packet_ids();

        if (id == ids.config_client_information_serverbound) {
            if (const auto information =
                    terila::protocol::read_client_information(payload.data(), payload.size())) {
                apply_client_information(*information);
            }
            else {
                LOG_WARN(Network, "invalid client information ({} bytes)", payload.size());
            }
        }
        else if (id == ids.config_select_known_packs_serverbound) {
            LOG_DEBUG(Registry, "sending configuration data: {} registries", data_.datapack_registries.size());

            int count = 0;
            for (const auto& registry_id : data_.datapack_registries) {
                auto it = data_.nbt_payloads.find(registry_id);
                if (it == data_.nbt_payloads.end()) {
                    LOG_WARN(Registry, "missing payload for registry: {}", registry_id);
                    continue;
                }

                std::vector<std::uint8_t> out;
                if (!terila::protocol::write_packet(out, ids.config_registry_data, it->second)) {
                    LOG_ERROR(Registry, "write_packet failed for registry: {}", registry_id);
                    continue;
                }
                send(out);
                ++count;
            }
            LOG_DEBUG(Registry, "sent {} registry data packets", count);

            std::vector<std::uint8_t> tags_out;
            if (!terila::protocol::write_packet(tags_out, ids.config_update_tags, data_.tag_payload)) {
                LOG_ERROR(Registry, "write_packet failed for tags ({} bytes)", data_.tag_payload.size());
                close();
                return;
            }
            send(tags_out);
            LOG_DEBUG(Registry, "update tags sent ({} bytes)", data_.tag_payload.size());

            std::vector<std::uint8_t> finish_out;
            if (!terila::protocol::write_packet(finish_out, ids.config_finish, {})) {
                LOG_ERROR(Network, "finish_configuration failed");
                close();
                return;
            }
            send(finish_out);

            LOG_DEBUG(Network, "configuration data sent, awaiting client ack");
        }
        else if (id == ids.config_finish_serverbound) {
            LOG_DEBUG(Network, "state: Configuration → Play");

            init_terrain();
            if (!terrain_->ready()) {
                LOG_ERROR(Network, "terrain generator unavailable, closing the connection");
                close();
                return;
            }

            // The file this player left behind decides where the session starts; a player
            // without one joins at the world spawn.
            load_player_data();

            std::vector<std::uint8_t> out;

            if (!terila::protocol::write_login_play(out, entity_id_, hardcore_,
                static_cast<std::uint8_t>(gamemode_),
                terila::world::worldgen::dimension_name(dimension_), max_players_,
                view_distance_, simulation_distance_,
                terila::world::worldgen::dimension_type_id(dimension_))) {
                LOG_ERROR(Network, "login_play failed");
                close();
                return;
            }
            send(out); out.clear();

            // Difficulty follows the login packet: the client shows it and locks it on
            // hardcore worlds.
            if (!terila::protocol::write_change_difficulty(out,
                static_cast<std::uint8_t>(*world_difficulty_), hardcore_)) {
                LOG_ERROR(Network, "change_difficulty failed");
                close();
                return;
            }
            send(out); out.clear();

            // Vanilla sends the teleport before the game event, then the cache
            // center, then the chunks wrapped in a batch.
            const double spawn_x = resumed_ ? player_x_ : spawn_x_ + 0.5;
            const double spawn_z = resumed_ ? player_z_ : spawn_z_ + 0.5;
            const double spawn_y = resumed_
                ? player_y_
                : (spawn_exact_
                    ? spawn_y_
                    : static_cast<double>(terrain_->surface_height(spawn_x_, spawn_z_) + 1));
            const float join_yaw = resumed_ ? yaw_ : 0.0f;
            const float join_pitch = resumed_ ? pitch_ : 0.0f;
            if (!terila::protocol::write_player_position(out, next_teleport_id_++,
                spawn_x, spawn_y, spawn_z, 0.0, 0.0, 0.0, join_yaw, join_pitch)) {
                LOG_ERROR(Network, "player_position failed");
                close();
                return;
            }
            send(out); out.clear();

            if (!terila::protocol::write_game_event(out, 13, 0.0f)) {
                LOG_ERROR(Network, "game_event failed");
                close();
                return;
            }
            send(out); out.clear();

            // The centre follows the position the player actually joins at, which is his
            // saved spot when he resumes and the world spawn only on a first join.
            if (!terila::protocol::write_set_center_chunk(out,
                chunk_coordinate(spawn_x), chunk_coordinate(spawn_z))) {
                LOG_ERROR(Network, "set_center_chunk failed");
                close();
                return;
            }
            send(out);

            // Permissions, the starting gamemode and matching abilities (flight for
            // creative and spectator) before the first chunk arrives.
            send_gamemode_state();

            // What the file carried into the window, one slot at a time, so the server stays
            // the authority on every stack the client is shown.
            if (resumed_) {
                std::vector<std::uint8_t> held;
                if (terila::protocol::write_set_held_slot(held, carried_slot_)) {
                    send(held);
                }
                for (std::int32_t index = 0; index < kInventorySlots; ++index) {
                    if (inventory_[static_cast<std::size_t>(index)].count > 0) {
                        send_inventory_slot(kFirstInventorySlot + index);
                    }
                }
                refresh_held_item();
            }

            // Without the tree the client shows no command list at all: a bare "/" lists
            // nothing and every word the player types is flagged as unknown. The tree is
            // built from the commands this server actually runs, because the dump in
            // input/commands is not a tree the client accepts (it cycles).
            {
                // The tree is generated from the same registry the parser uses, so a command
                // exists in exactly one place.
                const auto nodes = registry_ ? registry_->wire_tree()
                                             : std::vector<terila::protocol::CommandNode>{};
                const auto tree = terila::protocol::write_command_tree(nodes, 0);
                if (!tree.empty() &&
                    terila::protocol::write_packet(out, ids.play_commands, tree)) {
                    send(out);
                    out.clear();
                    LOG_DEBUG(Protocol, "command tree sent: {} nodes, {} bytes",
                        nodes.size(), tree.size());
                }
                else {
                    LOG_ERROR(Protocol, "commands packet failed ({} nodes)", nodes.size());
                }
            }

            // The tree goes out before the player can look at it, and the inventory he joined
            // with is checked once so a resumed player is credited for what he carries.
            send_advancements(true);
            check_inventory_advancements();

            state_ = State::Play;
            joined_ = true;
            {
                // The join is done, so the login deadline has nothing left to guard.
                asio::error_code ignored;
                login_timer_.cancel(ignored);
            }
            start_keep_alive();
            // The client starts at full health, but the server has to say so once: the value
            // it shows is the one set_health carried, not the one it guessed.
            send_health();
            send_experience();
            send_effects();
            send_time();
            send_weather();
            LOG_INFO(Network, "{} joined the game", username_);

            // From here chunks stream in batches, both at spawn and while walking.
            center_cx_ = chunk_coordinate(spawn_x);
            center_cz_ = chunk_coordinate(spawn_z);
            player_x_ = spawn_x;
            player_y_ = spawn_y;
            player_z_ = spawn_z;
            queue_chunk_area(center_cx_, center_cz_);
            if (hub_) {
                const auto weak_self = weak_from_this();
                hub_->join(entity_id_, uuid_, username_, gamemode_, profile_properties_,
                    PlayerHub::Position{ player_x_, player_y_, player_z_, yaw_, pitch_,
                        dimension_ },
                    [weak_self](const std::vector<std::uint8_t>& packet) {
                        if (const auto connection = weak_self.lock()) {
                            connection->send(packet);
                        }
                    },
                    client_information_.model_customisation, client_information_.main_hand);
                hub_->set_giver(entity_id_,
                    [weak_self](std::int32_t item_id, std::int32_t count,
                        const terila::item::ComponentsPtr& components) {
                        if (const auto connection = weak_self.lock()) {
                            return connection->give_item(item_id, count, components);
                        }
                        return false;
                    });
                hub_->set_item_access(entity_id_,
                    [weak_self](std::int32_t index, std::int32_t& item_id, std::int32_t& count) {
                        if (const auto connection = weak_self.lock()) {
                            return connection->plugin_read_item(index, item_id, count);
                        }
                        return false;
                    },
                    [weak_self](std::int32_t index, std::int32_t item_id, std::int32_t count) {
                        if (const auto connection = weak_self.lock()) {
                            return connection->plugin_write_item(index, item_id, count);
                        }
                        return false;
                    });
                hub_->set_block_setter(entity_id_, [weak_self](std::int32_t x,
                                                 std::int32_t y, std::int32_t z,
                                                 std::int32_t state) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->set_block_state(
                            terila::world::BlockPos{ x, y, z }, state);
                    }
                    return false;
                });
                hub_->set_runner(entity_id_, [weak_self](const std::string& nested) {
                    if (const auto connection = weak_self.lock()) {
                        connection->handle_command(nested);
                    }
                });
                hub_->set_teleporter(entity_id_, [weak_self](double x, double y, double z,
                    float yaw, float pitch) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->teleport_player(x, y, z, yaw, pitch);
                    }
                    return false;
                });
                hub_->set_traveler(entity_id_, [weak_self](
                    terila::world::DimensionKind kind, double x, double y, double z,
                    float yaw, float pitch) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->enter_dimension(kind, x, y, z, yaw, pitch);
                    }
                    return false;
                });
                hub_->set_messenger(entity_id_, [weak_self](std::string_view text) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->tell_player(text);
                    }
                    return false;
                });
                hub_->set_mode_setter(entity_id_, [weak_self](int mode) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->apply_gamemode(mode);
                    }
                    return false;
                });
                // /advancement from anybody's connection lands here when the target is this
                // player: the progress and the client behind it are this connection's.
                hub_->set_advancement_setter(entity_id_, [weak_self](
                    std::string_view advancement, std::string_view criterion, bool grant) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->apply_advancement(advancement, criterion, grant);
                    }
                    return false;
                });
                // Mob hits arrive from the mob manager through the hub: it knows the entity
                // ids, this connection owns the health behind one of them.
                hub_->set_damager(entity_id_, [weak_self](float amount, const std::string& cause) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->damage_player(amount, cause);
                    }
                    return false;
                });
                // /kill from another player's connection arrives here; the health and the
                // death screen belong to this one.
                // A plugin's window: the frame, its slots and its clicks all belong to this
                // connection, so the hub hands the three calls over here.
                hub_->set_gui_access(entity_id_, PlayerHub::GuiAccess{
                    [weak_self](std::int32_t rows, std::string_view title) {
                        if (const auto connection = weak_self.lock()) {
                            return connection->open_gui(rows, title);
                        }
                        return 0;
                    },
                    [weak_self](std::int32_t window, std::int32_t slot,
                        std::int32_t item_id, std::int32_t count) {
                        if (const auto connection = weak_self.lock()) {
                            return connection->set_gui_slot(window, slot, item_id, count);
                        }
                        return false;
                    },
                    [weak_self](std::int32_t window) {
                        if (const auto connection = weak_self.lock()) {
                            return connection->close_gui(window);
                        }
                        return false;
                    }});
                hub_->set_kicker(entity_id_, [weak_self](const std::string& reason) {
                    if (const auto connection = weak_self.lock()) {
                        connection->kick(reason);
                        return true;
                    }
                    return false;
                });
                hub_->set_clearer(entity_id_, [weak_self](std::int32_t item_id,
                    int max_count) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->clear_inventory(item_id, max_count);
                    }
                    return 0;
                });
                // /enchant reads and rewrites the stack the player holds, so both halves of
                // that live on the connection that owns the inventory.
                hub_->set_hand_reader(entity_id_, [weak_self]() {
                    PlayerHub::Hand hand;
                    if (const auto connection = weak_self.lock()) {
                        hand.held = connection->main_hand(hand.id, hand.components);
                    }
                    return hand;
                });
                hub_->set_hand_writer(entity_id_, [weak_self](std::string_view id,
                    const terila::item::ComponentsPtr& components) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->set_main_hand(id, components);
                    }
                    return false;
                });
                // Experience lives on the connection that owns the player, like the health
                // and the inventory, so a command naming anybody is carried over here.
                hub_->set_experience_reader(entity_id_, [weak_self]() {
                    PlayerHub::Experience out;
                    if (const auto connection = weak_self.lock()) {
                        out.points = connection->experience_points();
                        out.level = connection->experience_level();
                    }
                    return out;
                });
                hub_->set_experience_setter(entity_id_, [weak_self](std::int32_t points,
                    std::int32_t level) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->set_experience(points, level);
                    }
                    return false;
                });
                hub_->set_effect_applier(entity_id_, [weak_self](std::int32_t effect_id,
                    std::int32_t duration_ticks, std::int32_t amplifier, bool show_particles) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->apply_effect(effect_id, duration_ticks, amplifier,
                            show_particles);
                    }
                    return false;
                });
                hub_->set_effect_remover(entity_id_, [weak_self](std::int32_t effect_id) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->remove_effects(effect_id);
                    }
                    return false;
                });
                hub_->set_saver(entity_id_, [weak_self]() {
                    if (const auto connection = weak_self.lock()) {
                        return connection->save_player() && connection->save_world();
                    }
                    return false;
                });
                hub_->set_spawn_setter(entity_id_, [weak_self](double x, double y,
                    double z, float yaw, float pitch) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->apply_spawn_point(x, y, z, yaw, pitch);
                    }
                    return false;
                });
                hub_->set_killer(entity_id_, [weak_self](const std::string& cause) {
                    if (const auto connection = weak_self.lock()) {
                        return connection->kill_player(cause);
                    }
                    return false;
                });
            }
        }
    }

} // namespace terila::network
