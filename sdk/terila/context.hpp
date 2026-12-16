#pragma once

#include <cstddef>
#include <cstdint>

#include "terila/abi.hpp"
#include "terila/services.hpp"

namespace terila::sdk {

    // The plugin's universe: the service directory the host writes before the entry point
    // runs. Each service is resolved once here, so plugin code names `ctx.log` and never
    // counts entries or computes offsets.
    class Context {
    public:
        // A directory the host did not write, or one written for another ABI, resolves to no
        // service at all instead of to a handle at some guessed offset.
        explicit Context(const abi::ContextHeader* raw) noexcept : raw_{ raw } {
            log = Log{ handle(abi::kLog) };
            chat = Chat{ handle(abi::kChat) };
            players = Players{ handle(abi::kPlayers) };
            commands = Commands{ handle(abi::kCommands) };
            gui = Gui{ handle(abi::kGui) };
            storage = Storage{ handle(abi::kStorage) };
            world = World{ handle(abi::kWorld) };
            packets = Packets{ handle(abi::kPackets) };
            scheduler = Scheduler{ handle(abi::kScheduler) };
            items = Items{ handle(abi::kItems) };
        }

        [[nodiscard]] bool valid() const noexcept {
            return raw_ != nullptr && raw_->magic == abi::kContextMagic &&
                raw_->abi_version == abi::kAbiVersion;
        }

        [[nodiscard]] std::uint32_t flags() const noexcept {
            return valid() ? raw_->flags : 0;
        }

        // True when the grant opened this service. A service may be absent from the
        // directory or listed with a zero handle; both mean the same thing to the plugin.
        [[nodiscard]] bool granted(abi::ApiId id) const noexcept {
            return handle(id) != 0;
        }

        [[nodiscard]] std::uint32_t handle(abi::ApiId id) const noexcept {
            if (!valid()) return 0;
            const std::uint32_t count = raw_->api_count < kMaxEntries
                ? raw_->api_count
                : kMaxEntries;
            for (std::uint32_t i = 0; i < count; ++i) {
                const abi::ApiEntry& entry = entries()[i];
                if (entry.api_id == id) return entry.handle;
            }
            return 0;
        }

        // The escape hatch for a service this SDK does not wrap yet.
        [[nodiscard]] const abi::ContextHeader* raw() const noexcept { return raw_; }

        Log log;
        Chat chat;
        Players players;
        Commands commands;
        Gui gui;
        Storage storage;
        World world;
        Packets packets;
        Scheduler scheduler;
        Items items;

    private:
        // A count from guest memory is not trusted further than this; the host writes far
        // fewer entries than the ceiling.
        static constexpr std::uint32_t kMaxEntries = 64;

        [[nodiscard]] const abi::ApiEntry* entries() const noexcept {
            return reinterpret_cast<const abi::ApiEntry*>(raw_ + 1);
        }

        const abi::ContextHeader* raw_ = nullptr;
    };

} // namespace terila::sdk
