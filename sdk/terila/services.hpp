#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "terila/abi.hpp"
#include "terila/imports.hpp"
#include "terila/status.hpp"

namespace terila::sdk {

    // One opened service. A zero handle means the grant did not include it; every method of
    // such a service answers without entering the host.
    struct Service {
        std::uint32_t handle = 0;

        explicit constexpr operator bool() const noexcept { return handle != 0; }
    };

    // The answer a call that returns a count rather than a Status gives when the grant did
    // not open the service: the same code the host uses for a handle it never handed out.
    inline constexpr std::int32_t kStatusMissingService = -6;

    class Log {
    public:
        constexpr Log() = default;
        explicit constexpr Log(std::uint32_t handle) noexcept : service_{ handle } {}

        // One line, already folded by the host: the level comes from the logger, not from
        // the text, so there is nothing to prefix here.
        [[nodiscard]] Status write(std::string_view line) const {
            if (!service_) return Status::skipped();
            return Status{ terila_log_write(service_.handle,
                reinterpret_cast<Pointer>(line.data()), static_cast<std::uint32_t>(line.size())) };
        }

        [[nodiscard]] constexpr Service service() const noexcept { return service_; }

    private:
        Service service_;
    };

    class Chat {
    public:
        static constexpr std::int32_t kEveryone = 0;

        constexpr Chat() = default;
        explicit constexpr Chat(std::uint32_t handle) noexcept : service_{ handle } {}

        // Target zero reaches every player and a positive id reaches one of them. The host
        // answers a negative code when that player is not online.
        [[nodiscard]] Status send(std::int32_t target, std::string_view line) const {
            if (!service_) return Status::skipped();
            return Status{ terila_chat_send(service_.handle, target,
                reinterpret_cast<Pointer>(line.data()), static_cast<std::uint32_t>(line.size())) };
        }

        [[nodiscard]] Status broadcast(std::string_view line) const {
            return send(kEveryone, line);
        }

        [[nodiscard]] constexpr Service service() const noexcept { return service_; }

    private:
        Service service_;
    };

    // The commands this plugin wants offered to the client. Registering a name is what puts it
    // in the tree every player receives, so typing "/" lists it and tab completes it; the line
    // itself still arrives as a chat line, which is the only path a plugin has to see it.
    class Commands {
    public:
        constexpr Commands() = default;
        explicit constexpr Commands(std::uint32_t handle) noexcept : service_{ handle } {}

        // The name is written without the slash and in lowercase, at most 32 bytes: the host
        // refuses anything else rather than letting the client's tree hold a word its parser
        // could not match. Registering the same name twice is the host's first name winning.
        // The level is the commands::Capability numbering (0 Everyone .. 3 Owner): the host
        // refuses the line for a sender whose store level is below it, so a command can ask
        // for exactly the operators who should run it. A level outside 0..3 is refused with
        // -6, and a sender the host cannot resolve is refused at every level.
        [[nodiscard]] Status register_command(std::string_view name, std::int32_t level) const {
            if (!service_) return Status::skipped();
            return Status{ terila_command_register(service_.handle,
                reinterpret_cast<Pointer>(name.data()), static_cast<std::uint32_t>(name.size()),
                level) };
        }

        [[nodiscard]] constexpr Service service() const noexcept { return service_; }

    private:
        Service service_;
    };

    // The online players, in the order the server fixes, so an index that online() covered
    // stays valid for at() during the same callback.
    class Players {
    public:
        constexpr Players() = default;
        explicit constexpr Players(std::uint32_t handle) noexcept : service_{ handle } {}

        // Zero when the service is absent as well as when nobody is online; service() says
        // which of the two it was.
        [[nodiscard]] std::int32_t online() const {
            if (!service_) return 0;
            return terila_players_online(service_.handle);
        }

        // One record, copied out of the host. An index outside the list answers nothing.
        [[nodiscard]] std::optional<abi::PlayerView> at(std::uint32_t index) const {
            if (!service_) return std::nullopt;
            abi::PlayerView view{};
            const std::int32_t status = terila_players_read(service_.handle, index,
                reinterpret_cast<Pointer>(&view));
            if (status != static_cast<std::int32_t>(sizeof view)) return std::nullopt;
            return view;
        }

        // Removes a player, and the reason is what that player is told on the way out. An
        // empty reason is replaced by the host with a line of its own, so a disconnect never
        // arrives with nothing in it.
        [[nodiscard]] Status kick(std::int32_t entity, std::string_view reason) const {
            if (!service_) return Status::skipped();
            return Status{ terila_player_kick(service_.handle, entity,
                reinterpret_cast<Pointer>(reason.data()),
                static_cast<std::uint32_t>(reason.size())) };
        }

        // A player is moved by the host, which is where the connection that owns the entity
        // lives. Only the position travels; nothing about the destination is checked here.
        [[nodiscard]] Status teleport(std::int32_t entity, double x, double y, double z,
            double yaw, double pitch) const {
            if (!service_) return Status::skipped();
            const abi::Position position{ x, y, z, yaw, pitch };
            return Status{ terila_player_teleport(service_.handle, entity,
                reinterpret_cast<Pointer>(&position)) };
        }

        [[nodiscard]] constexpr Service service() const noexcept { return service_; }

    private:
        Service service_;
    };

    // A window the plugin draws itself. The host owns the frame, the title and the player's
    // own slots; everything above them is whatever the plugin last wrote, and the client
    // clicks come back as events rather than as item moves.
    class Gui {
    public:
        static constexpr std::int32_t kMaxRows = 6;

        constexpr Gui() = default;
        explicit constexpr Gui(std::uint32_t handle) noexcept : service_{ handle } {}

        // Rows are one to six, which is what the client's generic container offers. The id
        // that comes back names this window for every later call, and it is the id the click
        // event carries, so a plugin with two windows open can tell them apart.
        [[nodiscard]] Status open(std::int32_t entity, std::int32_t rows,
            std::string_view title, std::int32_t& id) const {
            if (!service_) return Status::skipped();
            id = terila_gui_open(service_.handle, entity, rows,
                reinterpret_cast<Pointer>(title.data()),
                static_cast<std::uint32_t>(title.size()));
            return Status{ id > 0 ? 0 : id };
        }

        // Writes one slot of the container section; the player's own slots are the host's and
        // cannot be written here. A count of zero empties the slot.
        [[nodiscard]] Status set_slot(std::int32_t id, std::int32_t slot,
            std::int32_t item_id, std::int32_t count) const {
            if (!service_) return Status::skipped();
            return Status{ terila_gui_set(service_.handle, id, slot, item_id, count) };
        }

        [[nodiscard]] Status close(std::int32_t id) const {
            if (!service_) return Status::skipped();
            return Status{ terila_gui_close(service_.handle, id) };
        }

        [[nodiscard]] constexpr Service service() const noexcept { return service_; }

    private:
        Service service_;
    };

    // What the world holds at one cell. Read-only: the generated world and the edits on top of
    // it, exactly what a player standing there sees, and nothing a plugin can change.
    class World {
    public:
        constexpr World() = default;
        explicit constexpr World(std::uint32_t handle) noexcept : service_{ handle } {}

        // The block state id at a cell, or nothing when the position is outside the world. The
        // dimension is the number the players service reports: 0 overworld, 1 nether, 2 end.
        [[nodiscard]] std::optional<std::uint32_t> block_at(std::int32_t dimension,
            std::int32_t x, std::int32_t y, std::int32_t z) const {
            if (!service_) return std::nullopt;
            std::uint32_t state = 0;
            const std::int32_t status = terila_world_block_at(service_.handle, dimension, x, y,
                z, reinterpret_cast<Pointer>(&state));
            if (status != 0) return std::nullopt;
            return state;
        }

        // The biome the column belongs to, as the registry id the client knows. A biome is a
        // property of a column, so there is no height.
        [[nodiscard]] std::optional<std::uint32_t> biome_at(std::int32_t dimension,
            std::int32_t x, std::int32_t z) const {
            if (!service_) return std::nullopt;
            std::uint32_t biome = 0;
            const std::int32_t status = terila_world_biome_at(service_.handle, dimension, x, z,
                reinterpret_cast<Pointer>(&biome));
            if (status != 0) return std::nullopt;
            return biome;
        }

        // Replaces one cell with a state id the world already knows, the same edit a command
        // makes: the overlay, the physics and the saved column all follow. A position or a
        // state the server refuses comes back as a failed status.
        [[nodiscard]] Status set_block_at(std::int32_t dimension, std::int32_t x,
            std::int32_t y, std::int32_t z, std::uint32_t state) const {
            if (!service_) return Status::skipped();
            return Status{ terila_world_set_block(service_.handle, dimension, x, y, z,
                static_cast<std::int32_t>(state)) };
        }

        [[nodiscard]] constexpr Service service() const noexcept { return service_; }

    private:
        Service service_;
    };

    // The client packets a plugin asked to see. The host calls the plugin's `terila_packet`
    // export with one the plugin named, so a plugin never holds a pointer into a connection.
    class Packets {
    public:
        constexpr Packets() = default;
        explicit constexpr Packets(std::uint32_t handle) noexcept : service_{ handle } {}

        // Names one client packet id the plugin wants to see. Watching the same id twice is
        // one subscription; the host keeps a bounded list per plugin.
        [[nodiscard]] Status watch(std::int32_t packet_id) const {
            if (!service_) return Status::skipped();
            return Status{ terila_packet_watch(service_.handle, packet_id) };
        }

        // Names one client packet id the plugin may drop. The id is delivered like a watched
        // one, and answering anything but zero from `terila_packet` keeps the server from
        // handling that packet. An id that was only watched is seen and still handled.
        [[nodiscard]] Status cancel(std::int32_t packet_id) const {
            if (!service_) return Status::skipped();
            return Status{ terila_packet_cancel(service_.handle, packet_id) };
        }

        [[nodiscard]] constexpr Service service() const noexcept { return service_; }

    private:
        Service service_;
    };

    // The host's clock. A plugin asks to be called back after a number of server ticks, once
    // or over and over, and the host calls its `terila_tick` export with the id it was given,
    // so a timer is a number the plugin holds rather than a thread it started.
    class Scheduler {
    public:
        constexpr Scheduler() = default;
        explicit constexpr Scheduler(std::uint32_t handle) noexcept : service_{ handle } {}

        // One call after `ticks`, a twentieth of a second each. A count below one is refused
        // rather than rounded up to the next tick.
        [[nodiscard]] Status after(std::int32_t ticks, std::int32_t& id) const {
            return start(ticks, false, id);
        }

        // One call every `ticks` until the timer is cancelled, the first after that many.
        [[nodiscard]] Status every(std::int32_t ticks, std::int32_t& id) const {
            return start(ticks, true, id);
        }

        // Stops a timer the host gave out. A number this plugin never received is a failed
        // status and stops nothing.
        [[nodiscard]] Status cancel(std::int32_t id) const {
            if (!service_) return Status::skipped();
            return Status{ terila_timer_cancel(service_.handle, id) };
        }

        [[nodiscard]] constexpr Service service() const noexcept { return service_; }

    private:
        [[nodiscard]] Status start(std::int32_t ticks, bool repeat, std::int32_t& id) const {
            if (!service_) return Status::skipped();
            id = terila_timer_start(service_.handle, ticks, repeat ? 1 : 0);
            return Status{ id > 0 ? 0 : id };
        }

        Service service_;
    };

    // A small store of the plugin's own. The host keeps it under the plugin id, so the plugin
    // never sees a path and one plugin's keys can never reach another's data.
    class Storage {
    public:
        static constexpr std::uint32_t kMaxKey = abi::kMaxStorageKey;
        static constexpr std::uint32_t kMaxValue = abi::kMaxStorageValue;
        static constexpr std::uint32_t kMaxTotal = abi::kMaxStorageTotal;

        constexpr Storage() = default;
        explicit constexpr Storage(std::uint32_t handle) noexcept : service_{ handle } {}

        // Copies the value into the caller's buffer and answers the bytes written, zero when
        // the key is absent. A buffer that is too small answers -4 and writes the length the
        // value needs to `needed` when it was given. A key the store will not take is -1, the
        // event budget is -2, a missing store is -3, and a buffer outside the guest's memory
        // is -5.
        [[nodiscard]] std::int32_t get(std::string_view key, void* out, std::uint32_t capacity,
            std::uint32_t* needed = nullptr) const {
            if (!service_) return kStatusMissingService;
            return terila_storage_get(service_.handle,
                reinterpret_cast<Pointer>(key.data()), static_cast<std::uint32_t>(key.size()),
                reinterpret_cast<Pointer>(out), capacity,
                reinterpret_cast<Pointer>(needed));
        }

        // Writes one key, replacing what it held. A key is 1 to 64 bytes, a value at most
        // 4 KiB, and the whole store at most 64 KiB; anything else is refused rather than
        // truncated.
        [[nodiscard]] Status set(std::string_view key, std::string_view value) const {
            if (!service_) return Status::skipped();
            return Status{ terila_storage_set(service_.handle,
                reinterpret_cast<Pointer>(key.data()), static_cast<std::uint32_t>(key.size()),
                reinterpret_cast<Pointer>(value.data()),
                static_cast<std::uint32_t>(value.size())) };
        }

        [[nodiscard]] Status erase(std::string_view key) const {
            if (!service_) return Status::skipped();
            return Status{ terila_storage_delete(service_.handle,
                reinterpret_cast<Pointer>(key.data()),
                static_cast<std::uint32_t>(key.size())) };
        }

        [[nodiscard]] constexpr Service service() const noexcept { return service_; }

    private:
        Service service_;
    };

    // A player inventory: slots 0..8 are the hotbar, 9..35 the main inventory. Reading needs
    // items.read, writing and giving need items.write.
    class Items {
    public:
        static constexpr std::int32_t kSlots = abi::kInventorySlots;

        constexpr Items() = default;
        explicit constexpr Items(std::uint32_t handle) noexcept : service_{ handle } {}

        [[nodiscard]] Status read(std::int32_t entity, std::int32_t index,
            abi::ItemSlot& out) const {
            if (!service_) return Status::skipped();
            out = abi::ItemSlot{};
            const std::int32_t status = terila_items_read(service_.handle, entity, index,
                reinterpret_cast<Pointer>(&out));
            return Status{ status == static_cast<std::int32_t>(sizeof out) ? 0 : status };
        }

        [[nodiscard]] Status write(std::int32_t entity, std::int32_t index,
            std::int32_t item_id, std::int32_t count) const {
            if (!service_) return Status::skipped();
            return Status{ terila_items_write(service_.handle, entity, index, item_id, count) };
        }

        [[nodiscard]] Status give(std::int32_t entity, std::int32_t item_id,
            std::int32_t count) const {
            if (!service_) return Status::skipped();
            return Status{ terila_items_give(service_.handle, entity, item_id, count) };
        }

        [[nodiscard]] constexpr Service service() const noexcept { return service_; }

    private:
        Service service_;
    };

    // The host truncates the name to 31 bytes, so this is a view into the record and never
    // allocates.
    inline std::string_view player_name(const abi::PlayerView& view) noexcept {
        std::size_t length = 0;
        while (length < sizeof view.name && view.name[length] != '\0') ++length;
        return std::string_view(view.name, length);
    }

} // namespace terila::sdk
