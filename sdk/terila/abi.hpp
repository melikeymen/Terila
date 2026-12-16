#pragma once

// The bytes a plugin and the host agree on. Every type here is fixed size and is read or
// written without a parser, so a service that is added later appends a context entry or a
// struct field and never moves what an existing plugin already reads.

#include <cstdint>
#include <string_view>

namespace terila::sdk::abi {

    inline constexpr std::uint32_t kContextMagic = 0x54435458u;  // 'TCTX'
    inline constexpr std::uint32_t kAbiVersion = 1;

    // The host's window in guest memory: the service directory at kContextAddress, the text
    // of the event being delivered at kEventAddress and a client packet's payload at
    // kPacketAddress. A plugin keeps what it owns above kReservedEnd, which is why the SDK's
    // build puts its data at 0x4000.
    inline constexpr std::uint32_t kContextAddress = 0x0400;
    inline constexpr std::uint32_t kEventAddress = 0x0800;
    inline constexpr std::uint32_t kPacketAddress = 0x1000;
    inline constexpr std::uint32_t kReservedEnd = 0x4000;

    // The longest event text the host delivers: a chat line, and a chat line is a sentence.
    inline constexpr std::uint32_t kMaxEventText = 512;

    // The command name when the host calls the plugin that registered it: the word alone, at
    // kCommandAddress, with the arguments in the event window. It is never longer than the name
    // the registration accepted.
    inline constexpr std::uint32_t kCommandAddress = 0x0C00;
    inline constexpr std::uint32_t kMaxCommandName = 32;

    // The longest client packet a plugin sees whole. A play packet that carries an edited book
    // or a written sign is past any chat line, so packets are copied into a window of their
    // own; one longer than this still arrives cut rather than not at all.
    inline constexpr std::uint32_t kMaxPacketBytes = 8192;

    // bit0: the plugin runs from the server's own directory; bit1: a wasm runtime is
    // present, so the plugin can actually call the services it was given.
    inline constexpr std::uint32_t kFlagTrustLocal = 1u << 0;
    inline constexpr std::uint32_t kFlagHasRuntime = 1u << 1;

    // Service ids. Append only: a renumbered id silently points a released plugin at the
    // wrong service, and nothing in the format would catch it.
    enum ApiId : std::uint16_t {
        kLog = 1,
        kChat = 2,
        kCommands = 3,
        kPlayers = 4,
        kWorld = 5,
        kItems = 6,
        kEnchants = 7,
        kPackets = 8,
        kStorage = 9,
        kScheduler = 10,
        kEvents = 11,
        kEffects = 12,
        kEntities = 13,
        kMessaging = 14,
        kConfig = 15,
        kRandom = 16,
        kGui = 17,
    };

    // One line of the context directory. The host sorts the entries by id; a handle of zero
    // means the service was not opened for this plugin, which the SDK reports as skipped
    // rather than as a host failure.
    struct ApiEntry {
        std::uint16_t api_id;
        std::uint16_t abi_minor;
        std::uint32_t handle;
    };

    static_assert(sizeof(ApiEntry) == 8, "the context directory is read as a packed array");

    // The context the host writes into guest memory before the entry point runs. The entries
    // follow this header, `api_count` of them.
    struct ContextHeader {
        std::uint32_t magic;
        std::uint32_t abi_version;
        std::uint32_t flags;
        std::uint32_t api_count;
    };

    static_assert(sizeof(ContextHeader) == 16, "the context header is fixed at 16 bytes");

    // A player as the players service reports one. The layout is frozen for abi_version 1:
    // the padding after entity_id and after dimension is part of it, which is why the
    // reserved tail is sized rather than left to the compiler.
    struct PlayerView {
        std::int32_t entity_id;
        std::int64_t player_id;  // the stable half of the UUID, the key plugin state uses
        std::uint8_t uuid[16];
        char name[32];
        std::int32_t dimension;
        double x;
        double y;
        double z;
        std::int32_t game_mode;
        std::int32_t ping_ms;
        std::uint8_t reserved[12];
    };

    static_assert(sizeof(PlayerView) == 120, "the player record crosses the boundary at 120 bytes");

    // Where a plugin asks for a player to be put: three coordinates and the facing. All five
    // are doubles, so the guest writes the bytes it means and nothing has to be scaled.
    struct Position {
        double x;
        double y;
        double z;
        double yaw;
        double pitch;
    };

    static_assert(sizeof(Position) == 40, "the position crosses the boundary at 40 bytes");

    // One player inventory slot as the items service reports it: the item registry id and
    // the stack size. Slots 0..8 are the hotbar, 9..35 the main inventory.
    struct ItemSlot {
        std::int32_t item_id;
        std::int32_t count;
    };

    static_assert(sizeof(ItemSlot) == 8, "an item slot crosses the boundary at 8 bytes");

    inline constexpr std::int32_t kInventorySlots = 36;

    // The shape of a plugin's own store. The host owns the file and the plugin only names a
    // key and passes a blob, so these are the only sizes a plugin has to plan its data around.
    inline constexpr std::uint32_t kMaxStorageKey = 64;
    inline constexpr std::uint32_t kMaxStorageValue = 4096;
    inline constexpr std::uint32_t kMaxStorageTotal = 65536;

} // namespace terila::sdk::abi
