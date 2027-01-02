#pragma once

#include "item/components.hpp"
#include "protocol/block.hpp"
#include "protocol/client_info.hpp"
#include "protocol/entity.hpp"
#include "protocol/packet.hpp"
#include "protocol/packet_ids.hpp"
#include "protocol/player_info.hpp"
#include "world/dimension_kind.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terila::network {

    // Registry of the players that are currently in the world.
    //
    // A connection registers itself when it joins and unregisters when it closes,
    // so every client learns about the others (player list entry plus a player
    // entity) and receives their movement. The hub owns the per-viewer
    // bookkeeping, because it is the only place that knows which player entity a
    // given viewer already has; relative-move packets depend on that, and so does
    // not respawning a player every tick.
    class PlayerHub {
    public:
        using Sender = std::function<void(const std::vector<std::uint8_t>&)>;

        struct Position {
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
            float yaw = 0.0f;
            float pitch = 0.0f;
            // Players only see each other inside one dimension.
            terila::world::DimensionKind dimension = terila::world::DimensionKind::Overworld;
        };

        // Handing an item over is not a packet: the hub only knows how to ask the
        // connection that owns the inventory, so a member registers a giver when it joins
        // and /give with a selector walks this list.
        using Giver = std::function<bool(std::int32_t item_id, std::int32_t count,
            const terila::item::ComponentsPtr& components)>;

        // A mob hit lands on a player, and only the connection that owns that player can
        // apply it: its health, its health packet and its death screen all live there.
        using Damager = std::function<bool(float amount, const std::string& cause)>;

        // A client packet, handed on before the server acts on it, for the plugins that asked
        // to see that id. The hub only knows that somebody is watching packets, and whether
        // one of them asked for the packet to be dropped.
        using PacketHook = std::function<bool(std::int32_t packet_id,
            const std::uint8_t* data, std::size_t size)>;

        void set_packet_hook(PacketHook hook) { packet_hook_ = std::move(hook); }

        bool packet_seen(std::int32_t packet_id, const std::uint8_t* data,
            std::size_t size) const
        {
            return packet_hook_ && packet_hook_(packet_id, data, size);
        }

        // A plugin's world write lands on the connection that holds the world, the way a
        // command's edit does; the hub only knows that somebody can put a state at a cell.
        using BlockSetter = std::function<bool(std::int32_t x, std::int32_t y,
            std::int32_t z, std::int32_t state)>;

        // /kill does not go through the damage rules; the owning connection applies the
        // death itself, which is what lets it reach a creative player too.
        using Killer = std::function<bool(const std::string& cause)>;

        // /spawnpoint names a point the owning connection keeps for its own respawn.
        using SpawnSetter = std::function<bool(double x, double y, double z, float yaw,
            float pitch)>;

        // /kick closes the socket the owning connection holds.
        using Kicker = std::function<bool(const std::string& reason)>;

        // Experience is kept by the connection that owns the player, the way health is; a
        // command can name any player, so the hub carries the change over.
        struct Experience {
            std::int32_t points = 0;
            std::int32_t level = 0;
        };

        using ExperienceSetter = std::function<bool(std::int32_t points, std::int32_t level)>;
        using ExperienceReader = std::function<Experience()>;

        // /clear works on the inventory the owning connection holds, the way /give does.
        using Clearer = std::function<std::int32_t(std::int32_t item_id, int max_count)>;

        // /enchant reads the stack in a player's main hand and writes it back, so the two
        // calls travel to the connection that owns the inventory and this side only holds
        // the handover.
        struct Hand {
            std::string id;
            terila::item::ComponentsPtr components;
            bool held = false;
        };

        using HandReader = std::function<Hand()>;
        using HandWriter = std::function<bool(std::string_view id,
            const terila::item::ComponentsPtr& components)>;

        // /save-all asks each connection to write the columns it holds, for the same reason:
        // the chunk stores and the overlay live behind it.
        using Saver = std::function<bool()>;

        // /stop asks the process to end, and whoever owns the io loop decides what that
        // means for sockets and saves.
        void set_stop_requester(std::function<bool()> requester) {
            stop_ = std::move(requester);
        }

        bool request_stop() const { return stop_ && stop_(); }

        // The commands the plugins registered, which each connection adds to the tree it sends
        // so the client lists and completes them like any other command.
        void set_plugin_commands(std::vector<std::string> names) {
            plugin_commands_ = std::move(names);
        }

        const std::vector<std::string>& plugin_commands() const noexcept {
            return plugin_commands_;
        }

        void set_view_distance(int chunks) { view_distance_ = chunks > 0 ? chunks : 10; }

        // /setidletimeout changes one shared value: a quiet player is dropped after this
        // many minutes, and zero turns the check off for the whole server.
        void set_idle_timeout(int minutes) { idle_timeout_ = minutes > 0 ? minutes : 0; }
        int idle_timeout() const { return idle_timeout_; }

        // minecraft:player is a registry entry too, and add_entity takes its id.
        void set_player_type_id(std::int32_t id) { player_type_id_ = id; }

        std::size_t count() const { return players_.size(); }

        void join(std::int32_t entity_id, const std::array<std::uint8_t, 16>& uuid,
            std::string name, int gamemode,
            const std::vector<protocol::ProfileProperty>& properties,
            const Position& position, Sender sender,
            std::uint8_t model_customisation = 0, std::int32_t main_hand = 1)
        {
            if (players_.find(entity_id) != players_.end()) {
                return;
            }

            Member member;
            member.uuid = uuid;
            member.name = name;
            member.gamemode = gamemode;
            member.properties = properties;
            member.position = position;
            member.send = std::move(sender);
            member.model_customisation = model_customisation;
            member.main_hand = main_hand;
            players_.emplace(entity_id, std::move(member));
            ids_dirty_ = true;

            // The player list is sent once, for everyone, regardless of distance:
            // the tab list is not view dependent.
            std::vector<protocol::PlayerListEntry> for_newcomer;
            for_newcomer.reserve(players_.size());
            for (const auto& [id, other] : players_) {
                for_newcomer.push_back(protocol::PlayerListEntry{
                    other.uuid, other.name, other.gamemode, 0, true, other.properties,
                    shows_hat(other.model_customisation) });
            }

            std::vector<std::uint8_t> packet;
            if (protocol::write_player_info_add(packet, for_newcomer)) {
                send_to(entity_id, packet);
            }

            // The owner also receives the model customisation byte, as the game tracks the
            // player's own entity data too: without it the client keeps zero and hides the
            // cape and every outer layer.
            packet.clear();
            if (protocol::write_player_entity_data(packet, entity_id, model_customisation,
                    main_hand)) {
                send_to(entity_id, packet);
            }

            // Only the entities are range dependent. Ids are collected first so a
            // send that closes a connection cannot invalidate this iteration.
            const auto others = member_ids(entity_id);

            for (const auto other_id : others) {
                std::vector<std::uint8_t> info;
                const std::vector<protocol::PlayerListEntry> entry{
                    protocol::PlayerListEntry{ uuid, name, gamemode, 0, true, properties,
                        shows_hat(model_customisation) } };
                if (protocol::write_player_info_add(info, entry)) {
                    send_to(other_id, info);
                }

                sync_pair(entity_id, other_id);
                sync_pair(other_id, entity_id);
            }

            // Last, so a listener that reads the players service already finds this player.
            dispatch_player_event(entity_id, true);
        }

        // A command changes another player, and only the connection that owns that player
        // can apply the change: the same reason the giver and the damager exist.
        using Teleporter = std::function<bool(double x, double y, double z, float yaw,
            float pitch)>;
        // A move into another dimension, which only the owning connection can carry out.
        using Traveler = std::function<bool(terila::world::DimensionKind kind, double x,
            double y, double z, float yaw, float pitch)>;
        using Messenger = std::function<bool(std::string_view text)>;
        using ModeSetter = std::function<bool(int mode)>;

        // /advancement changes progress the owning connection keeps, on the same reasoning
        // as the game mode: the client that has to be told is the one behind that socket.
        using AdvancementSetter = std::function<bool(std::string_view advancement,
            std::string_view criterion, bool grant)>;

        // /effect lands on the owning connection too: it keeps the timer and sends the
        // update and remove packets.
        using EffectApplier = std::function<bool(std::int32_t effect_id,
            std::int32_t duration_ticks, std::int32_t amplifier, bool show_particles)>;
        using EffectRemover = std::function<bool(std::int32_t effect_id)>;

        void set_teleporter(std::int32_t entity_id, Teleporter teleporter)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.teleport = std::move(teleporter);
            }
        }

        void set_traveler(std::int32_t entity_id, Traveler traveler)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.travel = std::move(traveler);
            }
        }

        bool travel_to(std::int32_t entity_id, terila::world::DimensionKind kind, double x,
            double y, double z, float yaw, float pitch)
        {
            const auto it = players_.find(entity_id);
            if (it == players_.end() || !it->second.travel) {
                return false;
            }
            const bool moved = it->second.travel(kind, x, y, z, yaw, pitch);
            if (moved) {
                it->second.position.dimension = kind;
            }
            return moved;
        }

        void set_messenger(std::int32_t entity_id, Messenger messenger)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.message = std::move(messenger);
            }
        }

        void set_mode_setter(std::int32_t entity_id, ModeSetter setter)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.set_mode = std::move(setter);
            }
        }

        void set_advancement_setter(std::int32_t entity_id, AdvancementSetter setter)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.set_advancement = std::move(setter);
            }
        }

        void set_effect_applier(std::int32_t entity_id, EffectApplier applier)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.apply_effect = std::move(applier);
            }
        }

        void set_effect_remover(std::int32_t entity_id, EffectRemover remover)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.remove_effect = std::move(remover);
            }
        }

        bool apply_effect_to(std::int32_t entity_id, std::int32_t effect_id,
            std::int32_t duration_ticks, std::int32_t amplifier, bool show_particles)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.apply_effect &&
                it->second.apply_effect(effect_id, duration_ticks, amplifier, show_particles);
        }

        bool remove_effects_from(std::int32_t entity_id, std::int32_t effect_id)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.remove_effect &&
                it->second.remove_effect(effect_id);
        }

        bool set_advancement_to(std::int32_t entity_id, std::string_view advancement,
            std::string_view criterion, bool grant)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.set_advancement &&
                it->second.set_advancement(advancement, criterion, grant);
        }

        bool teleport_to(std::int32_t entity_id, double x, double y, double z, float yaw,
            float pitch)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.teleport &&
                it->second.teleport(x, y, z, yaw, pitch);
        }

        bool message_to(std::int32_t entity_id, std::string_view text)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.message && it->second.message(text);
        }

        bool set_gamemode_to(std::int32_t entity_id, int mode)
        {
            const auto it = players_.find(entity_id);
            if (it == players_.end() || !it->second.set_mode) {
                return false;
            }
            if (!it->second.set_mode(mode)) {
                return false;
            }
            it->second.gamemode = mode;
            return true;
        }

        // The client's skin customisation and main hand changed. Other clients show the cape
        // and the outer skin layers from the customisation byte, so the new values go to
        // every viewer as player entity data; a change of the hat part also goes out as the
        // player list hat update the game broadcasts to everyone.
        bool update_appearance(std::int32_t entity_id, std::uint8_t model_customisation,
            std::int32_t main_hand)
        {
            const auto it = players_.find(entity_id);
            if (it == players_.end()) {
                return false;
            }
            if (it->second.model_customisation == model_customisation &&
                it->second.main_hand == main_hand) {
                return false;
            }
            const bool hat_changed =
                shows_hat(it->second.model_customisation) != shows_hat(model_customisation);
            const auto uuid = it->second.uuid;
            it->second.model_customisation = model_customisation;
            it->second.main_hand = main_hand;

            thread_local std::vector<std::uint8_t> packet;
            packet.clear();
            if (protocol::write_player_entity_data(packet, entity_id, model_customisation,
                    main_hand)) {
                for (const auto other_id : member_ids(-1)) {
                    if (other_id == entity_id) {
                        send_to(other_id, packet);
                        continue;
                    }
                    const auto viewer = known_.find(other_id);
                    if (viewer != known_.end() &&
                        viewer->second.find(entity_id) != viewer->second.end()) {
                        send_to(other_id, packet);
                    }
                }
            }

            if (hat_changed) {
                packet.clear();
                if (protocol::write_player_info_hat(packet, uuid, shows_hat(model_customisation))) {
                    for (const auto other_id : member_ids(-1)) {
                        send_to(other_id, packet);
                    }
                }
            }
            return true;
        }

        // Replaces the giver of a member that is already in the world.
        void set_giver(std::int32_t entity_id, Giver giver)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.give = std::move(giver);
            }
        }

        void set_damager(std::int32_t entity_id, Damager damager)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.hurt = std::move(damager);
            }
        }

        void set_killer(std::int32_t entity_id, Killer killer)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.slay = std::move(killer);
            }
        }

        void set_clearer(std::int32_t entity_id, Clearer clearer)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.clear = std::move(clearer);
            }
        }

        void set_hand_reader(std::int32_t entity_id, HandReader reader)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.hand_get = std::move(reader);
            }
        }

        void set_hand_writer(std::int32_t entity_id, HandWriter writer)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.hand_set = std::move(writer);
            }
        }

        Hand hand_of(std::int32_t entity_id) const
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.hand_get
                ? it->second.hand_get()
                : Hand{};
        }

        bool set_hand(std::int32_t entity_id, std::string_view id,
            const terila::item::ComponentsPtr& components)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.hand_set &&
                it->second.hand_set(id, components);
        }

        std::int32_t clear_items(std::int32_t entity_id, std::int32_t item_id, int max_count)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.clear
                ? it->second.clear(item_id, max_count)
                : 0;
        }

        void set_experience_setter(std::int32_t entity_id, ExperienceSetter setter)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.experience_set = std::move(setter);
            }
        }

        void set_experience_reader(std::int32_t entity_id, ExperienceReader reader)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.experience_get = std::move(reader);
            }
        }

        bool set_experience(std::int32_t entity_id, std::int32_t points, std::int32_t level)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.experience_set &&
                it->second.experience_set(points, level);
        }

        std::optional<Experience> experience_of(std::int32_t entity_id) const
        {
            const auto it = players_.find(entity_id);
            if (it == players_.end() || !it->second.experience_get) {
                return std::nullopt;
            }
            return it->second.experience_get();
        }

        void set_saver(std::int32_t entity_id, Saver saver)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.save = std::move(saver);
            }
        }

        // Every joined player writes its own columns. A member without a saver cannot happen
        // for one still in the map, so its absence is not a failed save.
        bool save_all() const
        {
            bool any = false;
            for (const auto id : member_list()) {
                const auto it = players_.find(id);
                if (it == players_.end() || !it->second.save) {
                    continue;
                }
                any = true;
                it->second.save();
            }
            return any;
        }

        void set_block_setter(std::int32_t entity_id, BlockSetter setter)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.put_block = std::move(setter);
            }
        }

        using ItemReader = std::function<bool(std::int32_t index, std::int32_t& item_id,
            std::int32_t& count)>;
        using ItemWriter = std::function<bool(std::int32_t index, std::int32_t item_id,
            std::int32_t count)>;

        void set_item_access(std::int32_t entity_id, ItemReader reader, ItemWriter writer)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.item_get = std::move(reader);
                it->second.item_set = std::move(writer);
            }
        }

        bool item_at(std::int32_t entity_id, std::int32_t index, std::int32_t& item_id,
            std::int32_t& count) const
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.item_get &&
                it->second.item_get(index, item_id, count);
        }

        bool set_item(std::int32_t entity_id, std::int32_t index, std::int32_t item_id,
            std::int32_t count)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.item_set &&
                it->second.item_set(index, item_id, count);
        }

        // One plugin edit, applied by a connection standing in that dimension so the overlay,
        // the physics and the saved column all follow. Everyone else in the same dimension is
        // told about the cell, because a block that only one client sees is a ghost block.
        bool set_block(terila::world::DimensionKind kind, std::int32_t x, std::int32_t y,
            std::int32_t z, std::int32_t state)
        {
            bool applied = false;
            std::int32_t applier = -1;
            for (const auto id : member_list()) {
                const auto it = players_.find(id);
                if (it == players_.end() || !it->second.put_block ||
                    it->second.position.dimension != kind) {
                    continue;
                }
                if (!it->second.put_block(x, y, z, state)) {
                    return false;
                }
                applied = true;
                applier = id;
                break;
            }
            if (!applied) {
                return false;
            }

            std::vector<std::uint8_t> packet;
            if (!protocol::write_block_update(packet, x, y, z, state)) {
                return true;
            }
            for (const auto id : member_list()) {
                if (id == applier) {
                    continue;
                }
                const auto it = players_.find(id);
                if (it == players_.end() || it->second.position.dimension != kind) {
                    continue;
                }
                send_to(id, packet);
            }
            return true;
        }

        // A window a plugin draws for one player: only the connection that owns that player
        // can put a frame on the client's screen, so the three calls travel to it.
        using GuiOpener = std::function<std::int32_t(std::int32_t rows,
            std::string_view title)>;
        using GuiSetter = std::function<bool(std::int32_t window, std::int32_t slot,
            std::int32_t item_id, std::int32_t count)>;
        using GuiCloser = std::function<bool(std::int32_t window)>;

        struct GuiAccess {
            GuiOpener open;
            GuiSetter set;
            GuiCloser close;
        };

        void set_gui_access(std::int32_t entity_id, GuiAccess access) {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.gui = std::move(access);
            }
        }

        std::int32_t open_gui(std::int32_t entity_id, std::int32_t rows,
            std::string_view title) {
            const auto it = players_.find(entity_id);
            if (it == players_.end() || !it->second.gui.open) return 0;
            return it->second.gui.open(rows, title);
        }

        bool set_gui_slot(std::int32_t entity_id, std::int32_t window, std::int32_t slot,
            std::int32_t item_id, std::int32_t count) {
            const auto it = players_.find(entity_id);
            if (it == players_.end() || !it->second.gui.set) return false;
            return it->second.gui.set(window, slot, item_id, count);
        }

        bool close_gui(std::int32_t entity_id, std::int32_t window) {
            const auto it = players_.find(entity_id);
            if (it == players_.end() || !it->second.gui.close) return false;
            return it->second.gui.close(window);
        }

        // The click hop: the connection that owns the window reports it here, and the hub
        // carries it out to whoever listens for plugin windows.
        using GuiClickHook = std::function<void(std::int32_t entity, std::int32_t window,
            std::int32_t slot, std::int32_t button)>;

        void set_gui_click_hook(GuiClickHook hook) { gui_click_ = std::move(hook); }

        void dispatch_gui_click(std::int32_t entity, std::int32_t window, std::int32_t slot,
            std::int32_t button) {
            if (gui_click_) gui_click_(entity, window, slot, button);
        }

        void set_kicker(std::int32_t entity_id, Kicker kicker)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.kick = std::move(kicker);
            }
        }

        bool kick_player(std::int32_t entity_id, const std::string& reason)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.kick && it->second.kick(reason);
        }

        void set_spawn_setter(std::int32_t entity_id, SpawnSetter setter)        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.set_spawn = std::move(setter);
            }
        }

        bool set_spawn_location(std::int32_t entity_id, double x, double y, double z,
            float yaw, float pitch)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.set_spawn &&
                it->second.set_spawn(x, y, z, yaw, pitch);
        }

        // Applies an unconditional death. False when nobody with that id is online, or when
        // the connection behind it is already gone.
        bool kill(std::int32_t entity_id, const std::string& cause)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.slay && it->second.slay(cause);
        }

        // Applies a mob hit. False when nobody with that id is online (or the player is
        // gone, e.g. disconnected between the tick and the delivery).
        bool damage_player(std::int32_t entity_id, float amount, const std::string& cause)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.hurt && it->second.hurt(amount, cause);
        }

        // Every joined player receives the packet, e.g. the world clock once a second.
        void broadcast(const std::vector<std::uint8_t>& packet)
        {
            for (const auto id : member_list()) {
                send_to(id, packet);
            }
        }

        // Everyone but one member, used when the owner already received the packet itself.
        void broadcast_except(std::int32_t except, const std::vector<std::uint8_t>& packet)
        {
            for (const auto id : member_list()) {
                if (id != except) {
                    send_to(id, packet);
                }
            }
        }

        // /execute runs a command in another player's context, so a member also has to
        // expose the way to run one, for the same reason it exposes its giver.
        using Runner = std::function<void(const std::string&)>;

        void set_runner(std::int32_t entity_id, Runner runner)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end()) {
                it->second.run = std::move(runner);
            }
        }

        // Runs a command as that member. False when nobody with that id is online.
        bool run_as(std::int32_t entity_id, const std::string& command) const
        {
            const auto it = players_.find(entity_id);
            if (it == players_.end() || !it->second.run) {
                return false;
            }
            it->second.run(command);
            return true;
        }

        // A plugin may own a line the registry has never heard of, so a command is offered to
        // the plugins before the grammar sees it. The hook answers true when one took it. The
        // sender's uuid and name travel with the line: a plugin command can be registered with
        // a permission level, and the level is resolved from the uuid against the operator
        // store. A sender the hub does not know arrives with a zero uuid and an empty name.
        using ChatHook = std::function<bool(std::int32_t sender,
            const std::array<std::uint8_t, 16>& uuid, std::string_view name,
            std::string_view text)>;

        void set_chat_hook(ChatHook hook)
        {
            chat_hook_ = std::move(hook);
        }

        bool dispatch_chat(std::int32_t sender, std::string_view text) const
        {
            if (!chat_hook_) {
                return false;
            }
            std::array<std::uint8_t, 16> uuid{};
            std::string name;
            if (const auto it = players_.find(sender); it != players_.end()) {
                uuid = it->second.uuid;
                name = it->second.name;
            }
            return chat_hook_(sender, uuid, name, text);
        }

        // A join or a leave is news a plugin may want, and it is called after the player list
        // already holds the change, so a listener that reads the players service sees the
        // player it was told about.
        using PlayerEventHook = std::function<void(std::int32_t entity, bool joined)>;

        void set_player_event_hook(PlayerEventHook hook)
        {
            player_event_hook_ = std::move(hook);
        }

        void dispatch_player_event(std::int32_t entity, bool joined) const
        {
            if (player_event_hook_) player_event_hook_(entity, joined);
        }

        // A player's block break or place is offered to the plugins before the connection
        // changes the world. True means a plugin cancelled the edit.
        using BlockEventHook = std::function<bool(std::int32_t entity, std::int32_t x,
            std::int32_t y, std::int32_t z, std::int32_t state, bool placed)>;

        void set_block_event_hook(BlockEventHook hook)
        {
            block_event_hook_ = std::move(hook);
        }

        bool dispatch_block_event(std::int32_t entity, std::int32_t x, std::int32_t y,
            std::int32_t z, std::int32_t state, bool placed) const
        {
            return block_event_hook_ && block_event_hook_(entity, x, y, z, state, placed);
        }

        // Every player in the world, self included. A copy: running a command can end a
        // connection and rebuild the stored list.
        std::vector<std::int32_t> members() const { return member_list(); }

        // A player as a selector sees it: the id, the name and where distance= and sort=
        // are measured from.
        struct MemberInfo {
            std::int32_t entity = 0;
            std::array<std::uint8_t, 16> uuid{};
            std::string name;
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
            float yaw = 0.0f;
            float pitch = 0.0f;
            int gamemode = 0;
            terila::world::DimensionKind dimension = terila::world::DimensionKind::Overworld;
        };

        std::vector<MemberInfo> member_info() const
        {
            std::vector<MemberInfo> out;
            out.reserve(players_.size());
            for (const auto& [id, member] : players_) {
                out.push_back(MemberInfo{ id, member.uuid, member.name, member.position.x,
                    member.position.y, member.position.z, member.position.yaw,
                    member.position.pitch, member.gamemode, member.position.dimension });
            }
            return out;
        }

        // A player named in a command, matched without regard to case. -1 when nobody is
        // called that.
        std::int32_t find_by_name(std::string_view name) const
        {
            if (name.empty()) {
                return -1;
            }
            const auto same = [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) ==
                    std::tolower(static_cast<unsigned char>(b));
            };
            for (const auto& [id, member] : players_) {
                if (name.size() == member.name.size() &&
                    std::equal(name.begin(), name.end(), member.name.begin(), same)) {
                    return id;
                }
            }
            return -1;
        }

        // Every player in the world, self included. Returns how many were served.
        //
        // Handing an item over can end a connection (a full send fails and the peer is
        // dropped), so the ids are collected first and the map is looked into again for
        // each of them; iterating the map itself would be walking freed nodes.
        std::size_t give_to_all(std::int32_t item_id, std::int32_t count,
            const terila::item::ComponentsPtr& components)
        {
            const auto ids = member_list();
            std::size_t delivered = 0;
            for (const auto id : ids) {
                if (give_to(id, item_id, count, components)) {
                    ++delivered;
                }
            }
            return delivered;
        }

        bool give_to(std::int32_t entity_id, std::int32_t item_id, std::int32_t count,
            const terila::item::ComponentsPtr& components)
        {
            const auto it = players_.find(entity_id);
            return it != players_.end() && it->second.give &&
                it->second.give(item_id, count, components);
        }

        // The closest player to a point, which is what @p means.
        std::int32_t nearest_to(double x, double z) const
        {
            std::int32_t best = -1;
            double best_distance = 0.0;
            for (const auto& [id, member] : players_) {
                const double dx = member.position.x - x;
                const double dz = member.position.z - z;
                const double distance = dx * dx + dz * dz;
                if (best < 0 || distance < best_distance) {
                    best = id;
                    best_distance = distance;
                }
            }
            return best;
        }

        // One player picked at random, which is what @r means. -1 when nobody is online.
        std::int32_t random_member() const
        {
            if (players_.empty()) {
                return -1;
            }

            const auto ids = member_list();
            return ids[random() % ids.size()];
        }

        void leave(std::int32_t entity_id)
        {
            const auto it = players_.find(entity_id);
            if (it == players_.end()) {
                return;
            }

            const auto uuid = it->second.uuid;
            players_.erase(it);
            known_.erase(entity_id);
            ids_dirty_ = true;

            const auto others = member_ids(entity_id);
            for (const auto other_id : others) {
                auto viewer = known_.find(other_id);
                if (viewer != known_.end() && viewer->second.erase(entity_id) > 0) {
                    std::vector<std::uint8_t> remove;
                    if (protocol::write_remove_entity(remove, entity_id)) {
                        send_to(other_id, remove);
                    }
                }

                std::vector<std::uint8_t> info;
                if (protocol::write_player_info_remove(info, { uuid })) {
                    send_to(other_id, info);
                }
            }

            // The record is already gone, so a listener that asks for this player is told
            // there is no such player instead of reading a half-removed one.
            dispatch_player_event(entity_id, false);
        }

        void move(std::int32_t entity_id, const Position& position)
        {
            const auto it = players_.find(entity_id);
            if (it == players_.end()) {
                return;
            }
            it->second.position = position;

            // The list is walked in place: this runs for every movement packet, and the
            // copy of the member list cost an allocation each time. A send inside
            // sync_pair may drop a connection, which only marks the list dirty; the
            // vector itself is rebuilt lazily by the next call.
            for (const auto other_id : member_list()) {
                if (other_id == entity_id) {
                    continue;
                }
                sync_pair(other_id, entity_id);   // the others see the mover
                sync_pair(entity_id, other_id);   // the mover sees them from here
            }
        }

    private:
        struct Member {
            std::array<std::uint8_t, 16> uuid{};
            std::string name;
            int gamemode = 0;
            std::vector<protocol::ProfileProperty> properties;
            std::uint8_t model_customisation = 0;
            std::int32_t main_hand = protocol::kMainHandRight;
            Position position;
            Sender send;
            Giver give;
            Runner run;
            Damager hurt;
            Killer slay;
            Clearer clear;
            HandReader hand_get;
            HandWriter hand_set;
            ExperienceSetter experience_set;
            ExperienceReader experience_get;
            Saver save;
            Kicker kick;
            SpawnSetter set_spawn;
            Teleporter teleport;
            BlockSetter put_block;
            ItemReader item_get;
            ItemWriter item_set;
            GuiAccess gui;
            Traveler travel;
            Messenger message;
            ModeSetter set_mode;
            AdvancementSetter set_advancement;
            EffectApplier apply_effect;
            EffectRemover remove_effect;
        };

        // The member list changes only on join and leave, but it is needed on every move
        // packet; rebuilding it from the map each time allocated a vector per packet.
        const std::vector<std::int32_t>& member_list() const
        {
            if (ids_dirty_) {
                ids_.clear();
                ids_.reserve(players_.size());
                for (const auto& [id, member] : players_) {
                    ids_.push_back(id);
                }
                ids_dirty_ = false;
            }
            return ids_;
        }

        std::vector<std::int32_t> member_ids(std::int32_t except) const
        {
            std::vector<std::int32_t> others;
            others.reserve(players_.size());
            for (const auto id : member_list()) {
                if (id != except) {
                    others.push_back(id);
                }
            }
            return others;
        }

        void send_to(std::int32_t entity_id, const std::vector<std::uint8_t>& packet)
        {
            const auto it = players_.find(entity_id);
            if (it != players_.end() && it->second.send) {
                it->second.send(packet);
            }
        }

        static bool shows_hat(std::uint8_t model_customisation)
        {
            return protocol::shows_model_part(model_customisation, protocol::kModelPartHatMask);
        }

        bool in_range(const Position& viewer, const Position& target) const
        {
            if (viewer.dimension != target.dimension) {
                return false;
            }
            const double range = static_cast<double>(view_distance_) * 16.0;
            const double dx = target.x - viewer.x;
            const double dz = target.z - viewer.z;
            return (dx * dx + dz * dz) <= range * range;
        }

        static std::int16_t to_short(double delta)
        {
            const double scaled = delta * 4096.0;
            if (scaled > 32767.0) return static_cast<std::int16_t>(32767);
            if (scaled < -32768.0) return static_cast<std::int16_t>(-32768);
            return static_cast<std::int16_t>(std::lround(scaled));
        }

        // Brings one viewer's view of one target up to date: spawn, despawn, or a
        // relative move. Deltas outside the 1/4096 short range would be lossy, so a
        // large jump despawns and immediately respawns at the new position.
        void sync_pair(std::int32_t viewer_id, std::int32_t target_id)
        {
            if (viewer_id == target_id) {
                return;
            }

            const auto viewer = players_.find(viewer_id);
            const auto target = players_.find(target_id);
            if (viewer == players_.end() || target == players_.end()) {
                return;
            }

            auto& seen = known_[viewer_id];
            const auto seen_it = seen.find(target_id);
            const bool visible = in_range(viewer->second.position, target->second.position);

            // send() copies the packet into the connection's write queue before it
            // returns, so one scratch serves every pair instead of allocating per packet.
            thread_local std::vector<std::uint8_t> packet;
            packet.clear();

            if (!visible) {
                if (seen_it == seen.end()) {
                    return;
                }
                seen.erase(seen_it);
                if (protocol::write_remove_entity(packet, target_id)) {
                    viewer->second.send(packet);
                }
                return;
            }

            const auto& pos = target->second.position;

            if (seen_it == seen.end()) {
                if (protocol::write_add_entity(packet, target_id, target->second.uuid, player_type_id_,
                        pos.x, pos.y, pos.z, pos.yaw, pos.pitch, pos.yaw)) {
                    viewer->second.send(packet);
                    packet.clear();
                    // The model parts and the main hand travel as entity data right after the
                    // entity appears, as the game pairs them.
                    if (protocol::write_player_entity_data(packet, target_id,
                            target->second.model_customisation, target->second.main_hand)) {
                        viewer->second.send(packet);
                    }
                }
                seen.emplace(target_id, pos);
                return;
            }

            const double dx = pos.x - seen_it->second.x;
            const double dy = pos.y - seen_it->second.y;
            const double dz = pos.z - seen_it->second.z;
            const bool turned = pos.yaw != seen_it->second.yaw || pos.pitch != seen_it->second.pitch;

            if (!turned && dx == 0.0 && dy == 0.0 && dz == 0.0) {
                return;
            }

            if (std::abs(dx) > 7.5 || std::abs(dy) > 7.5 || std::abs(dz) > 7.5) {
                seen.erase(seen_it);
                if (protocol::write_remove_entity(packet, target_id)) {
                    viewer->second.send(packet);
                }
                sync_pair(viewer_id, target_id);   // re-adds it at the new position
                return;
            }

            if (protocol::write_move_entity_pos_rot(packet, target_id,
                    to_short(dx), to_short(dy), to_short(dz), pos.yaw, pos.pitch, true)) {
                viewer->second.send(packet);
            }
            seen_it->second = pos;
        }

        // xorshift: /give @r decides who gets an item, and a rotation would hand it to the
        // same players in the same order every time.
        static std::uint64_t random()
        {
            static thread_local std::uint64_t state =
                static_cast<std::uint64_t>(std::chrono::steady_clock::now()
                    .time_since_epoch().count()) | 1u;
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            return state;
        }

        std::function<bool()> stop_;
        ChatHook chat_hook_;
        GuiClickHook gui_click_;
        PlayerEventHook player_event_hook_;
        BlockEventHook block_event_hook_;
        PacketHook packet_hook_;
        std::vector<std::string> plugin_commands_;
        int view_distance_ = 10;
        int idle_timeout_ = 0;
        std::int32_t player_type_id_ = 159;   // registry id of minecraft:player
        std::unordered_map<std::int32_t, Member> players_;
        mutable std::vector<std::int32_t> ids_;
        mutable bool ids_dirty_ = true;
        // viewer -> target -> last position this viewer was told about
        std::unordered_map<std::int32_t, std::unordered_map<std::int32_t, Position>> known_;
    };

}
