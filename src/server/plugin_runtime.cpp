#include "server/plugin_runtime.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "log/logger.hpp"
#include "network/player_hub.hpp"
#include "plugin/plugin_host.hpp"
#include "world/block_world.hpp"
#include "world/world_context.hpp"

namespace terila::server {

    void PluginRuntime::load(const std::filesystem::path& install_root) {
        auto& host = plugin::PluginHost::instance();
        host.load_all(install_root / "plugins", install_root / "config" / "plugin-grants",
            install_root / "plugins-data");
        LOG_INFO(Plugin, "plugins: {} package(s), runtime {}", host.plugins().size(),
            host.has_runtime() ? host.runtime_name() : std::string("none"));
        // A package that did not start is reported, never dropped: an operator sees why.
        for (const auto& plugin : host.plugins()) {
            if (plugin.enabled) {
                LOG_INFO(Plugin, "enabled {} v{} with {} capabilities", plugin.manifest.id,
                    plugin.manifest.version, plugin.effective.size());
            }
            else {
                LOG_WARN(Plugin, "{} v{}: {}", plugin.manifest.id, plugin.manifest.version,
                    plugin.status);
            }
        }
    }

    void PluginRuntime::set_op_store(permissions::OpStore* store) {
        plugin::PluginHost::instance().set_op_store(store);
    }

    void PluginRuntime::attach(terila::network::PlayerHub& hub,
        terila::world::BlockWorld& world) {
        auto& host = plugin::PluginHost::instance();

        // The host asks by index, so the answer needs a stable order: ascending entity id.
        // Both halves read that same order, which keeps an index valid across join and leave.
        const auto online_rows = [&hub] {
            auto members = hub.member_info();
            std::sort(members.begin(), members.end(), [](const auto& left, const auto& right) {
                return left.entity < right.entity;
            });
            std::vector<plugin::PlayerRow> rows;
            rows.reserve(members.size());
            for (const auto& member : members) {
                plugin::PlayerRow row;
                row.entity = member.entity;
                row.player_id = plugin::player_id_of(member.uuid);
                row.uuid = member.uuid;
                row.name = member.name;
                row.dimension = static_cast<std::int32_t>(member.dimension);
                row.x = member.x;
                row.y = member.y;
                row.z = member.z;
                row.game_mode = member.gamemode;
                rows.push_back(std::move(row));
            }
            return rows;
        };
        host.set_player_source({ [&hub] { return hub.count(); },
            [online_rows](std::size_t index, plugin::PlayerRow& row) {
                const auto all = online_rows();
                if (index >= all.size()) return false;
                row = all[index];
                return true;
            } });

        // What the plugins registered as commands travels with the hub, so a connection builds
        // its tree from the same list the plugins were loaded into.
        hub.set_plugin_commands(host.commands());

        // A typed line reaches the plugins before the command registry: a plugin that holds
        // chat.receive answers whether the line was its own, and one it leaves alone is still
        // the server's command. The sender's uuid and name travel with it, so a plugin command
        // registered with a permission level can be checked against the operator store.
        hub.set_chat_hook([&host](std::int32_t sender,
            const std::array<std::uint8_t, 16>& uuid, std::string_view name,
            std::string_view text) {
            return host.dispatch_chat(sender, uuid, name, text);
        });

        // A plugin's window lands on the connection that owns the player, and the clicks come
        // back the same way, so the hub stays the one place that knows which player is which.
        host.set_gui_sinks(
            [&hub](std::int32_t entity, std::int32_t rows, std::string_view title) {
                return hub.open_gui(entity, rows, title);
            },
            [&hub](std::int32_t entity, std::int32_t window, std::int32_t slot,
                std::int32_t item_id, std::int32_t count) {
                return hub.set_gui_slot(entity, window, slot, item_id, count);
            },
            [&hub](std::int32_t entity, std::int32_t window) {
                return hub.close_gui(entity, window);
            });
        hub.set_gui_click_hook([&host](std::int32_t entity, std::int32_t window,
                                  std::int32_t slot, std::int32_t button) {
            host.dispatch_gui_click(entity, window, slot, button);
        });

        // A plugin's kick lands on the hub too: the reason travels as the disconnect text.
        host.set_player_kick([&hub](std::int32_t entity, std::string_view reason) {
            return hub.kick_player(entity, std::string(reason));
        });

        // A plugin's teleport lands on the hub, which asks the connection that owns that player
        // to apply it; a player who is not online answers false.
        host.set_player_teleport([&hub](std::int32_t entity, double x, double y, double z,
                                    double yaw, double pitch) {
            return hub.teleport_to(entity, x, y, z, static_cast<float>(yaw),
                static_cast<float>(pitch));
        });

        // A join or a leave reaches the plugins that asked for player.events, with the entity
        // id the players service uses.
        hub.set_player_event_hook([&host](std::int32_t entity, bool joined) {
            host.dispatch_player_event(entity, joined);
        });

        // A block a player is about to break or place reaches the plugins that asked for
        // block.events before the connection touches the world; a non-zero answer cancels it.
        hub.set_block_event_hook([&host](std::int32_t entity, std::int32_t x, std::int32_t y,
                                      std::int32_t z, std::int32_t state, bool placed) {
            return host.dispatch_block_event(entity, x, y, z, state, placed);
        });

        // A plugin reads what a player standing in that cell sees: the generated block with
        // the edits the server holds on top of it. A dimension, a height or an x/z past the
        // world's edge answers nothing, so a read outside the world is a refusal.
        const auto kind_of = [](std::int32_t dimension) -> std::optional<world::DimensionKind> {
            if (dimension < 0 || dimension >= world::kDimensionCount) return std::nullopt;
            return static_cast<world::DimensionKind>(dimension);
        };
        host.set_world_source(
            { [&world, kind_of](std::int32_t dimension, std::int32_t x, std::int32_t y,
                  std::int32_t z, std::uint32_t& state) {
                const auto kind = kind_of(dimension);
                if (!kind || std::abs(x) > 30000000 || std::abs(z) > 30000000) return false;
                const auto& generator = world::WorldContext::shared().generator(*kind);
                if (y < generator.min_y() ||
                    y >= generator.min_y() + generator.section_count() * 16) {
                    return false;
                }
                const std::int32_t generated = generator.state_at(x, y, z);
                state = static_cast<std::uint32_t>(
                    world.get(world::BlockPos{ x, y, z }, generated, *kind));
                return true;
            },
            [kind_of](std::int32_t dimension, std::int32_t x, std::int32_t z,
                std::uint32_t& biome) {
                const auto kind = kind_of(dimension);
                if (!kind || std::abs(x) > 30000000 || std::abs(z) > 30000000) return false;
                const int id = world::WorldContext::shared().generator(*kind)
                    .biome_registry_id_at(x, z);
                if (id < 0) return false;
                biome = static_cast<std::uint32_t>(id);
                return true;
            } });

        // Every client packet passes the hub once, and the host copies it to the plugins that
        // named its id. Its answer says whether one of them asked for the packet to be dropped.
        hub.set_packet_hook([&host](std::int32_t id, const std::uint8_t* data,
                                std::size_t size) {
            return host.dispatch_packet(id, data, size);
        });

        // Player inventory slots live on the connection that owns the player, so the items
        // service forwards to the hub the same way the block and kick calls do.
        host.set_item_access(plugin::ItemAccess{
            [&hub](std::int32_t entity, std::int32_t index, std::int32_t& item_id,
                std::int32_t& count) {
                return hub.item_at(entity, index, item_id, count);
            },
            [&hub](std::int32_t entity, std::int32_t index, std::int32_t item_id,
                std::int32_t count) {
                return hub.set_item(entity, index, item_id, count);
            },
            [&hub](std::int32_t entity, std::int32_t item_id, std::int32_t count) {
                return hub.give_to(entity, item_id, count, nullptr);
            } });

        // A plugin's edit goes the way a command's does: the connection that holds the world
        // applies it, and every other player in that dimension is told about the cell.
        host.set_world_write([&hub, kind_of](std::int32_t dimension, std::int32_t x,
                                 std::int32_t y, std::int32_t z, std::uint32_t state) {
            const auto kind = kind_of(dimension);
            if (!kind || std::abs(x) > 30000000 || std::abs(z) > 30000000) return false;
            return hub.set_block(*kind, x, y, z, static_cast<std::int32_t>(state));
        });

        // A plugin's chat.send leaves through the server's own system-chat packet, so it
        // reaches exactly the players a server message reaches.
        host.set_chat_sink([&hub](std::int32_t target, std::string_view text) {
            // Target 0 is everyone; the hub answers false when a named player is not online,
            // which is what turns chat.send's bad target into -1.
            if (target != 0) return hub.message_to(target, text);
            for (const std::int32_t id : hub.members()) {
                hub.message_to(id, text);
            }
            return true;
        });
    }

    void PluginRuntime::tick() {
        plugin::PluginHost::instance().tick();
    }

    void PluginRuntime::unload() {
        plugin::PluginHost::instance().unload_all();
    }

    std::vector<std::string> PluginRuntime::report() const {
        return plugin::PluginHost::instance().report();
    }

    bool PluginRuntime::reload(std::string_view id) {
        auto& host = plugin::PluginHost::instance();
        // An empty id is the command's way of asking for every package, and the host answers
        // false when it was never given a directory to scan.
        if (id.empty()) {
            return host.reload_all();
        }
        return host.reload(id);
    }

    std::vector<std::string> PluginRuntime::describe(std::string_view id) const {
        return plugin::PluginHost::instance().describe(id);
    }

    bool PluginRuntime::stop(std::string_view id) {
        return plugin::PluginHost::instance().stop(id);
    }

} // namespace terila::server
