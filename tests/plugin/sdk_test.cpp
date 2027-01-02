// The SDK is the guest's half of the plugin ABI: it reads the service directory the host
// writes and turns a host call into a checkable Status. These cases drive it against a fake
// host, so no WebAssembly runtime is involved.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "terila.hpp"

namespace {

    using terila::sdk::abi::ApiEntry;
    using terila::sdk::abi::ContextHeader;
    using terila::sdk::abi::PlayerView;
    using terila::sdk::Pointer;

    struct LogCall {
        std::uint32_t handle = 0;
        std::string text;
    };

    struct ChatCall {
        std::uint32_t handle = 0;
        std::int32_t target = 0;
        std::string text;
    };

    struct CommandCall {
        std::uint32_t handle = 0;
        std::string name;
        std::int32_t level = 0;
    };

    struct TeleportCall {
        std::uint32_t handle = 0;
        std::int32_t entity = 0;
        terila::sdk::abi::Position position{};
    };

    std::vector<TeleportCall> teleport_calls;

    struct KickCall {
        std::uint32_t handle = 0;
        std::int32_t entity = 0;
        std::string reason;
    };

    std::vector<KickCall> kick_calls;

    struct GuiCall {
        std::uint32_t handle = 0;
        std::int32_t id = 0;
        std::int32_t entity = 0;
        std::int32_t rows = 0;
        std::int32_t slot = -1;
        std::int32_t item_id = 0;
        std::int32_t count = 0;
        std::string title;
    };

    std::vector<GuiCall> gui_calls;
    std::int32_t gui_next_id = 7;

    struct StorageCall {
        std::uint32_t handle = 0;
        std::string key;
        std::string value;
    };

    struct WorldCall {
        std::uint32_t handle = 0;
        std::int32_t dimension = 0;
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::int32_t z = 0;
        std::uint32_t state = 0;
    };

    struct PacketCall {
        std::uint32_t handle = 0;
        std::int32_t id = 0;
    };

    struct TimerCall {
        std::uint32_t handle = 0;
        std::int32_t ticks = 0;
        bool repeat = false;
    };

    std::vector<PacketCall> packet_calls;
    std::vector<PacketCall> cancel_calls;
    std::vector<TimerCall> timer_calls;
    std::vector<PacketCall> timer_cancel_calls;
    std::int32_t next_timer = 1;
    std::vector<WorldCall> world_calls;
    std::vector<LogCall> log_calls;
    std::vector<CommandCall> command_calls;
    std::vector<ChatCall> chat_calls;
    std::vector<StorageCall> storage_calls;
    std::map<std::string, std::string> storage_values;
    std::vector<PlayerView> players;
    std::int32_t online = 0;

    std::string text_at(Pointer ptr, std::uint32_t len) {
        return std::string(reinterpret_cast<const char*>(ptr), len);
    }

    // A directory shaped like the one the host writes: log and chat opened, players listed
    // with a zero handle because the grant did not include it.
    class GuestDirectory {
    public:
        GuestDirectory() : bytes_(size(), std::byte{ 0 }) {
            auto* header = reinterpret_cast<ContextHeader*>(bytes_.data());
            header->magic = terila::sdk::abi::kContextMagic;
            header->abi_version = terila::sdk::abi::kAbiVersion;
            header->flags = terila::sdk::abi::kFlagTrustLocal;
            header->api_count = 9;
            auto* entries = reinterpret_cast<ApiEntry*>(header + 1);
            entries[0] = ApiEntry{ terila::sdk::abi::kLog, 1, 7 };
            entries[1] = ApiEntry{ terila::sdk::abi::kChat, 1, 9 };
            entries[2] = ApiEntry{ terila::sdk::abi::kPlayers, 1, 0 };
            entries[3] = ApiEntry{ terila::sdk::abi::kCommands, 1, 13 };
            entries[4] = ApiEntry{ terila::sdk::abi::kGui, 1, 0 };
            entries[5] = ApiEntry{ terila::sdk::abi::kStorage, 1, 0 };
            entries[6] = ApiEntry{ terila::sdk::abi::kWorld, 1, 0 };
            entries[7] = ApiEntry{ terila::sdk::abi::kPackets, 1, 0 };
            entries[8] = ApiEntry{ terila::sdk::abi::kScheduler, 1, 0 };
        }

        terila::sdk::Context context() const {
            return terila::sdk::Context{
                reinterpret_cast<const ContextHeader*>(bytes_.data()) };
        }

        ContextHeader* header() {
            return reinterpret_cast<ContextHeader*>(bytes_.data());
        }

    private:
        static std::size_t size() {
            return sizeof(ContextHeader) + 9 * sizeof(ApiEntry);
        }

        std::vector<std::byte> bytes_;
    };

    class SdkTest : public ::testing::Test {
    protected:
        void SetUp() override {
            log_calls.clear();
            chat_calls.clear();
            command_calls.clear();
            teleport_calls.clear();
            kick_calls.clear();
            gui_calls.clear();
            storage_calls.clear();
            world_calls.clear();
            packet_calls.clear();
            cancel_calls.clear();
            timer_calls.clear();
            timer_cancel_calls.clear();
            next_timer = 1;
            storage_values.clear();
            gui_next_id = 7;
            players.clear();
            online = 0;
        }
    };

} // namespace

extern "C" std::int32_t terila_log_write(std::uint32_t log_handle, Pointer ptr,
    std::uint32_t len) {
    log_calls.push_back(LogCall{ log_handle, text_at(ptr, len) });
    return 0;
}

extern "C" std::int32_t terila_chat_send(std::uint32_t chat_handle, std::int32_t target,
    Pointer ptr, std::uint32_t len) {
    chat_calls.push_back(ChatCall{ chat_handle, target, text_at(ptr, len) });
    return 0;
}

extern "C" std::int32_t terila_gui_open(std::uint32_t gui_handle, std::int32_t entity,
    std::int32_t rows, Pointer title, std::uint32_t len) {
    GuiCall call;
    call.handle = gui_handle;
    call.entity = entity;
    call.rows = rows;
    call.title.assign(reinterpret_cast<const char*>(title), len);
    gui_calls.push_back(call);
    return gui_next_id;
}

extern "C" std::int32_t terila_gui_set(std::uint32_t gui_handle, std::int32_t gui,
    std::int32_t slot, std::int32_t item_id, std::int32_t count) {
    GuiCall call;
    call.handle = gui_handle;
    call.id = gui;
    call.slot = slot;
    call.item_id = item_id;
    call.count = count;
    gui_calls.push_back(call);
    return 0;
}

extern "C" std::int32_t terila_gui_close(std::uint32_t gui_handle, std::int32_t gui) {
    GuiCall call;
    call.handle = gui_handle;
    call.id = gui;
    gui_calls.push_back(call);
    return 0;
}

extern "C" std::int32_t terila_player_kick(std::uint32_t players_handle,
    std::int32_t entity, Pointer reason, std::uint32_t len) {
    KickCall call;
    call.handle = players_handle;
    call.entity = entity;
    call.reason.assign(reinterpret_cast<const char*>(reason), len);
    kick_calls.push_back(call);
    return 0;
}

extern "C" std::int32_t terila_player_teleport(std::uint32_t players_handle,
    std::int32_t entity, Pointer position) {
    TeleportCall call;
    call.handle = players_handle;
    call.entity = entity;
    std::memcpy(&call.position, reinterpret_cast<const void*>(position),
        sizeof(terila::sdk::abi::Position));
    teleport_calls.push_back(call);
    return 0;
}

extern "C" std::int32_t terila_command_register(std::uint32_t commands_handle,
    Pointer name, std::uint32_t len, std::int32_t level) {
    command_calls.push_back(CommandCall{ commands_handle, text_at(name, len), level });
    return 0;
}

extern "C" std::int32_t terila_storage_get(std::uint32_t storage_handle, Pointer key,
    std::uint32_t key_len, Pointer out, std::uint32_t capacity, Pointer out_size) {
    StorageCall call;
    call.handle = storage_handle;
    call.key = text_at(key, key_len);
    storage_calls.push_back(call);

    const auto it = storage_values.find(call.key);
    const std::uint32_t needed = it == storage_values.end()
        ? 0
        : static_cast<std::uint32_t>(it->second.size());
    if (out_size != 0) *reinterpret_cast<std::uint32_t*>(out_size) = needed;
    if (needed == 0) return 0;
    if (capacity < needed) return -4;
    std::memcpy(reinterpret_cast<void*>(out), it->second.data(), needed);
    return static_cast<std::int32_t>(needed);
}

extern "C" std::int32_t terila_storage_set(std::uint32_t storage_handle, Pointer key,
    std::uint32_t key_len, Pointer value, std::uint32_t value_len) {
    StorageCall call;
    call.handle = storage_handle;
    call.key = text_at(key, key_len);
    call.value = text_at(value, value_len);
    storage_calls.push_back(call);
    return 0;
}

extern "C" std::int32_t terila_storage_delete(std::uint32_t storage_handle, Pointer key,
    std::uint32_t key_len) {
    StorageCall call;
    call.handle = storage_handle;
    call.key = text_at(key, key_len);
    storage_calls.push_back(call);
    return 0;
}

extern "C" std::int32_t terila_packet_watch(std::uint32_t packets_handle,
    std::int32_t packet_id) {
    packet_calls.push_back(PacketCall{ packets_handle, packet_id });
    return 0;
}

extern "C" std::int32_t terila_packet_cancel(std::uint32_t packets_handle,
    std::int32_t packet_id) {
    cancel_calls.push_back(PacketCall{ packets_handle, packet_id });
    return 0;
}

extern "C" std::int32_t terila_timer_start(std::uint32_t scheduler_handle,
    std::int32_t ticks, std::int32_t repeat) {
    timer_calls.push_back(TimerCall{ scheduler_handle, ticks, repeat != 0 });
    return next_timer++;
}

extern "C" std::int32_t terila_timer_cancel(std::uint32_t scheduler_handle,
    std::int32_t timer) {
    timer_cancel_calls.push_back(PacketCall{ scheduler_handle, timer });
    return 0;
}

extern "C" std::int32_t terila_world_block_at(std::uint32_t world_handle,
    std::int32_t dimension, std::int32_t x, std::int32_t y, std::int32_t z,
    Pointer out_state) {
    WorldCall call;
    call.handle = world_handle;
    call.dimension = dimension;
    call.x = x;
    call.y = y;
    call.z = z;
    world_calls.push_back(call);
    *reinterpret_cast<std::uint32_t*>(out_state) = 42;
    return 0;
}

extern "C" std::int32_t terila_world_biome_at(std::uint32_t world_handle,
    std::int32_t dimension, std::int32_t x, std::int32_t z, Pointer out_biome) {
    WorldCall call;
    call.handle = world_handle;
    call.dimension = dimension;
    call.x = x;
    call.z = z;
    world_calls.push_back(call);
    *reinterpret_cast<std::uint32_t*>(out_biome) = 7;
    return 0;
}

extern "C" std::int32_t terila_world_set_block(std::uint32_t world_handle,
    std::int32_t dimension, std::int32_t x, std::int32_t y, std::int32_t z,
    std::int32_t state) {
    WorldCall call;
    call.handle = world_handle;
    call.dimension = dimension;
    call.x = x;
    call.y = y;
    call.z = z;
    call.state = static_cast<std::uint32_t>(state);
    world_calls.push_back(call);
    return 0;
}

extern "C" std::int32_t terila_players_online(std::uint32_t players_handle) {
    if (players_handle == 0) return -1;
    return online;
}

extern "C" std::int32_t terila_players_read(std::uint32_t players_handle, std::uint32_t index,
    Pointer out_ptr) {
    if (players_handle == 0) return -1;
    if (index >= players.size()) return -1;
    std::memcpy(reinterpret_cast<void*>(out_ptr), &players[index], sizeof(PlayerView));
    return static_cast<std::int32_t>(sizeof(PlayerView));
}

TEST_F(SdkTest, ReadsTheServiceDirectory) {
    const GuestDirectory directory;
    const terila::sdk::Context ctx = directory.context();

    EXPECT_TRUE(ctx.valid());
    EXPECT_EQ(ctx.flags(), terila::sdk::abi::kFlagTrustLocal);
    EXPECT_EQ(ctx.log.service().handle, 7u);
    EXPECT_EQ(ctx.chat.service().handle, 9u);
    EXPECT_FALSE(ctx.players.service());
    EXPECT_TRUE(ctx.granted(terila::sdk::abi::kLog));
    EXPECT_FALSE(ctx.granted(terila::sdk::abi::kPlayers));
    EXPECT_EQ(ctx.handle(terila::sdk::abi::kWorld), 0u);
}

TEST_F(SdkTest, RejectsADirectoryForAnotherAbi) {
    GuestDirectory directory;
    directory.header()->abi_version = 99;
    const terila::sdk::Context ctx = directory.context();

    EXPECT_FALSE(ctx.valid());
    EXPECT_FALSE(ctx.log.service());
    EXPECT_EQ(ctx.handle(terila::sdk::abi::kLog), 0u);
    EXPECT_EQ(ctx.flags(), 0u);
}

TEST_F(SdkTest, LogWithoutTheGrantNeverCallsTheHost) {
    const terila::sdk::Context ctx{ nullptr };
    const terila::sdk::Status status = ctx.log.write("hello");

    EXPECT_FALSE(status.is_ok());
    EXPECT_FALSE(status.service_present());
    EXPECT_TRUE(log_calls.empty());
}

TEST_F(SdkTest, LogWriteCarriesTheHandleAndTheLine) {
    const GuestDirectory directory;
    const terila::sdk::Context ctx = directory.context();
    const terila::sdk::Status status = ctx.log.write("player joined");

    EXPECT_TRUE(status.is_ok());
    EXPECT_EQ(status.code(), 0);
    ASSERT_EQ(log_calls.size(), 1u);
    EXPECT_EQ(log_calls[0].handle, 7u);
    EXPECT_EQ(log_calls[0].text, "player joined");
}

TEST_F(SdkTest, ChatBroadcastTargetsEveryone) {
    const GuestDirectory directory;
    const terila::sdk::Context ctx = directory.context();

    EXPECT_TRUE(ctx.chat.broadcast("restarting").is_ok());
    EXPECT_TRUE(ctx.chat.send(42, "welcome back").is_ok());

    ASSERT_EQ(chat_calls.size(), 2u);
    EXPECT_EQ(chat_calls[0].handle, 9u);
    EXPECT_EQ(chat_calls[0].target, terila::sdk::Chat::kEveryone);
    EXPECT_EQ(chat_calls[0].text, "restarting");
    EXPECT_EQ(chat_calls[1].target, 42);
    EXPECT_EQ(chat_calls[1].text, "welcome back");
}

TEST_F(SdkTest, ARegisteredCommandCarriesTheHandleAndTheName) {
    const GuestDirectory directory;
    const terila::sdk::Context ctx = directory.context();

    EXPECT_TRUE(ctx.commands.register_command("selam", 2).is_ok());
    ASSERT_EQ(command_calls.size(), 1u);
    EXPECT_EQ(command_calls[0].handle, 13u);
    EXPECT_EQ(command_calls[0].name, "selam");
    EXPECT_EQ(command_calls[0].level, 2);
}

TEST_F(SdkTest, CommandsWithoutTheGrantNeverCallTheHost) {
    const terila::sdk::Context ctx{ nullptr };
    const terila::sdk::Status status = ctx.commands.register_command("selam", 0);

    EXPECT_FALSE(status.is_ok());
    EXPECT_FALSE(status.service_present());
    EXPECT_TRUE(command_calls.empty());
}

TEST_F(SdkTest, PlayersWithoutTheGrantAnswerNothing) {
    GuestDirectory directory;
    auto* entries = reinterpret_cast<ApiEntry*>(directory.header() + 1);
    entries[2].handle = 0;
    online = 5;

    const terila::sdk::Context ctx = directory.context();
    EXPECT_EQ(ctx.players.online(), 0);
    EXPECT_FALSE(ctx.players.at(0).has_value());
}

TEST_F(SdkTest, PlayersAreReadByIndex) {
    GuestDirectory directory;
    auto* entries = reinterpret_cast<ApiEntry*>(directory.header() + 1);
    entries[2].handle = 11;

    PlayerView view{};
    view.entity_id = 3;
    view.player_id = 42;
    std::memcpy(view.name, "Vahap", 5);
    view.x = 1.5;
    view.y = 64.0;
    view.z = -3.25;
    players.push_back(view);
    online = 1;

    const terila::sdk::Context ctx = directory.context();
    ASSERT_EQ(ctx.players.online(), 1);
    const auto read = ctx.players.at(0);
    ASSERT_TRUE(read.has_value());
    EXPECT_EQ(read->entity_id, 3);
    EXPECT_EQ(read->player_id, 42);
    EXPECT_EQ(std::string(terila::sdk::player_name(*read)), "Vahap");
    EXPECT_DOUBLE_EQ(read->x, 1.5);
    EXPECT_DOUBLE_EQ(read->z, -3.25);
    EXPECT_FALSE(ctx.players.at(1).has_value());
}

TEST_F(SdkTest, AGuiOpenCarriesThePlayerTheRowsAndTheTitle) {
    GuestDirectory directory;
    auto* entries = reinterpret_cast<ApiEntry*>(directory.header() + 1);
    entries[4].handle = 21;

    const terila::sdk::Context ctx = directory.context();
    std::int32_t id = 0;
    const terila::sdk::Status status = ctx.gui.open(4, 3, "shop", id);

    EXPECT_TRUE(status.is_ok());
    EXPECT_EQ(id, 7);
    ASSERT_EQ(gui_calls.size(), 1u);
    EXPECT_EQ(gui_calls[0].handle, 21u);
    EXPECT_EQ(gui_calls[0].entity, 4);
    EXPECT_EQ(gui_calls[0].rows, 3);
    EXPECT_EQ(gui_calls[0].title, "shop");
}

TEST_F(SdkTest, AGuiSlotAndCloseCarryTheWindowBack) {
    GuestDirectory directory;
    auto* entries = reinterpret_cast<ApiEntry*>(directory.header() + 1);
    entries[4].handle = 21;

    const terila::sdk::Context ctx = directory.context();
    EXPECT_TRUE(ctx.gui.set_slot(7, 5, 100, 2).is_ok());
    EXPECT_TRUE(ctx.gui.close(7).is_ok());

    ASSERT_EQ(gui_calls.size(), 2u);
    EXPECT_EQ(gui_calls[0].id, 7);
    EXPECT_EQ(gui_calls[0].slot, 5);
    EXPECT_EQ(gui_calls[0].item_id, 100);
    EXPECT_EQ(gui_calls[0].count, 2);
    EXPECT_EQ(gui_calls[1].id, 7);
    EXPECT_EQ(gui_calls[1].slot, -1);
}

TEST_F(SdkTest, GuiWithoutTheGrantNeverCallsTheHost) {
    const terila::sdk::Context ctx{ nullptr };
    std::int32_t id = 0;
    const terila::sdk::Status opened = ctx.gui.open(4, 3, "shop", id);
    const terila::sdk::Status moved = ctx.gui.set_slot(7, 5, 100, 2);
    const terila::sdk::Status closed = ctx.gui.close(7);

    EXPECT_FALSE(opened.is_ok());
    EXPECT_FALSE(opened.service_present());
    EXPECT_EQ(id, 0);
    EXPECT_FALSE(moved.is_ok());
    EXPECT_FALSE(closed.is_ok());
    EXPECT_TRUE(gui_calls.empty());
}

TEST_F(SdkTest, AKickCarriesTheHandleThePlayerAndTheReason) {
    GuestDirectory directory;
    auto* entries = reinterpret_cast<ApiEntry*>(directory.header() + 1);
    entries[2].handle = 13;

    const terila::sdk::Context ctx = directory.context();
    EXPECT_TRUE(ctx.players.kick(9, "bye").is_ok());

    ASSERT_EQ(kick_calls.size(), 1u);
    EXPECT_EQ(kick_calls[0].handle, 13u);
    EXPECT_EQ(kick_calls[0].entity, 9);
    EXPECT_EQ(kick_calls[0].reason, "bye");
}

TEST_F(SdkTest, KickWithoutTheGrantNeverCallsTheHost) {
    const terila::sdk::Context ctx{ nullptr };
    const terila::sdk::Status status = ctx.players.kick(9, "bye");

    EXPECT_FALSE(status.is_ok());
    EXPECT_FALSE(status.service_present());
    EXPECT_TRUE(kick_calls.empty());
}

TEST_F(SdkTest, ATeleportCarriesTheHandleThePlayerAndThePosition) {
    GuestDirectory directory;
    auto* entries = reinterpret_cast<ApiEntry*>(directory.header() + 1);
    entries[2].handle = 11;

    const terila::sdk::Context ctx = directory.context();
    EXPECT_TRUE(ctx.players.teleport(3, 1.5, 64.0, -3.25, 90.0, 15.0).is_ok());

    ASSERT_EQ(teleport_calls.size(), 1u);
    EXPECT_EQ(teleport_calls[0].handle, 11u);
    EXPECT_EQ(teleport_calls[0].entity, 3);
    EXPECT_DOUBLE_EQ(teleport_calls[0].position.x, 1.5);
    EXPECT_DOUBLE_EQ(teleport_calls[0].position.y, 64.0);
    EXPECT_DOUBLE_EQ(teleport_calls[0].position.z, -3.25);
    EXPECT_DOUBLE_EQ(teleport_calls[0].position.yaw, 90.0);
    EXPECT_DOUBLE_EQ(teleport_calls[0].position.pitch, 15.0);
}

TEST_F(SdkTest, TeleportWithoutTheGrantNeverCallsTheHost) {
    const terila::sdk::Context ctx{ nullptr };
    const terila::sdk::Status status = ctx.players.teleport(3, 0.0, 0.0, 0.0, 0.0, 0.0);

    EXPECT_FALSE(status.is_ok());
    EXPECT_FALSE(status.service_present());
    EXPECT_TRUE(teleport_calls.empty());
}

TEST_F(SdkTest, AStorageWriteAndEraseCarryTheKeyAndTheValue) {
    GuestDirectory directory;
    auto* entries = reinterpret_cast<ApiEntry*>(directory.header() + 1);
    entries[5].handle = 31;

    const terila::sdk::Context ctx = directory.context();
    EXPECT_TRUE(ctx.storage.set("level", "7").is_ok());
    EXPECT_TRUE(ctx.storage.erase("old").is_ok());

    ASSERT_EQ(storage_calls.size(), 2u);
    EXPECT_EQ(storage_calls[0].handle, 31u);
    EXPECT_EQ(storage_calls[0].key, "level");
    EXPECT_EQ(storage_calls[0].value, "7");
    EXPECT_EQ(storage_calls[1].key, "old");
    EXPECT_TRUE(storage_calls[1].value.empty());
}

TEST_F(SdkTest, AStorageReadCopiesTheValueAndReportsTheNeededLength) {
    GuestDirectory directory;
    auto* entries = reinterpret_cast<ApiEntry*>(directory.header() + 1);
    entries[5].handle = 31;
    storage_values["level"] = "7";

    const terila::sdk::Context ctx = directory.context();
    char buffer[8]{};
    std::uint32_t needed = 0;
    EXPECT_EQ(ctx.storage.get("level", buffer, sizeof buffer, &needed), 1);
    EXPECT_EQ(std::string(buffer, 1), "7");
    EXPECT_EQ(needed, 1u);

    char small[1]{};
    EXPECT_EQ(ctx.storage.get("missing", small, sizeof small, &needed), 0);
    EXPECT_EQ(needed, 0u);
}

TEST_F(SdkTest, StorageWithoutTheGrantNeverCallsTheHost) {
    const terila::sdk::Context ctx{ nullptr };
    char buffer[8]{};
    const terila::sdk::Status written = ctx.storage.set("level", "7");
    const terila::sdk::Status erased = ctx.storage.erase("level");
    const std::int32_t read = ctx.storage.get("level", buffer, sizeof buffer);

    EXPECT_FALSE(written.is_ok());
    EXPECT_FALSE(written.service_present());
    EXPECT_FALSE(erased.is_ok());
    EXPECT_FALSE(erased.service_present());
    EXPECT_EQ(read, terila::sdk::kStatusMissingService);
    EXPECT_TRUE(storage_calls.empty());
}

TEST_F(SdkTest, ATimerAsksForATickCountAndKeepsTheId) {
    GuestDirectory directory;
    auto* entries = reinterpret_cast<ApiEntry*>(directory.header() + 1);
    entries[8].handle = 61;

    const terila::sdk::Context ctx = directory.context();
    std::int32_t id = 0;
    EXPECT_TRUE(ctx.scheduler.every(20, id).is_ok());
    EXPECT_EQ(id, 1);
    ASSERT_EQ(timer_calls.size(), 1u);
    EXPECT_EQ(timer_calls[0].handle, 61u);
    EXPECT_EQ(timer_calls[0].ticks, 20);
    EXPECT_TRUE(timer_calls[0].repeat);

    std::int32_t once = 0;
    EXPECT_TRUE(ctx.scheduler.after(5, once).is_ok());
    EXPECT_EQ(once, 2);
    ASSERT_EQ(timer_calls.size(), 2u);
    EXPECT_EQ(timer_calls[1].ticks, 5);
    EXPECT_FALSE(timer_calls[1].repeat);

    EXPECT_TRUE(ctx.scheduler.cancel(once).is_ok());
    ASSERT_EQ(timer_cancel_calls.size(), 1u);
    EXPECT_EQ(timer_cancel_calls[0].handle, 61u);
    EXPECT_EQ(timer_cancel_calls[0].id, once);
}

TEST_F(SdkTest, ASchedulerWithoutTheGrantNeverCallsTheHost) {
    const terila::sdk::Context ctx{ nullptr };
    std::int32_t id = 0;

    EXPECT_FALSE(ctx.scheduler.after(5, id).is_ok());
    EXPECT_FALSE(ctx.scheduler.every(5, id).is_ok());
    EXPECT_FALSE(ctx.scheduler.cancel(1).is_ok());
    EXPECT_TRUE(timer_calls.empty());
    EXPECT_TRUE(timer_cancel_calls.empty());
}

TEST_F(SdkTest, APacketWatchNamesTheId) {
    GuestDirectory directory;
    auto* entries = reinterpret_cast<ApiEntry*>(directory.header() + 1);
    entries[7].handle = 51;

    const terila::sdk::Context ctx = directory.context();
    EXPECT_TRUE(ctx.packets.watch(0x0C).is_ok());

    ASSERT_EQ(packet_calls.size(), 1u);
    EXPECT_EQ(packet_calls[0].handle, 51u);
    EXPECT_EQ(packet_calls[0].id, 0x0C);
}

TEST_F(SdkTest, APacketViewIsCutToThePacketWindow) {
    const auto cut = terila::sdk::packet_view(7, 0x1000,
        terila::sdk::abi::kMaxPacketBytes + 1);
    EXPECT_EQ(cut.id, 7);
    EXPECT_EQ(cut.length, terila::sdk::abi::kMaxPacketBytes);

    const auto whole = terila::sdk::packet_view(7, 0x1000, 700);
    EXPECT_EQ(whole.length, 700u);
}

TEST_F(SdkTest, PacketsWithoutTheGrantNeverCallTheHost) {
    const terila::sdk::Context ctx{ nullptr };
    const terila::sdk::Status status = ctx.packets.watch(0x0C);
    const terila::sdk::Status cancel = ctx.packets.cancel(0x0C);

    EXPECT_FALSE(status.is_ok());
    EXPECT_FALSE(status.service_present());
    EXPECT_FALSE(cancel.is_ok());
    EXPECT_TRUE(packet_calls.empty());
    EXPECT_TRUE(cancel_calls.empty());
}

TEST_F(SdkTest, AWorldReadAnswersTheBlockAndTheBiome) {
    GuestDirectory directory;
    auto* entries = reinterpret_cast<ApiEntry*>(directory.header() + 1);
    entries[6].handle = 41;

    const terila::sdk::Context ctx = directory.context();
    const auto block = ctx.world.block_at(0, 5, 64, 7);
    const auto biome = ctx.world.biome_at(1, 5, 7);

    ASSERT_TRUE(block.has_value());
    EXPECT_EQ(*block, 42u);
    ASSERT_TRUE(biome.has_value());
    EXPECT_EQ(*biome, 7u);
    ASSERT_EQ(world_calls.size(), 2u);
    EXPECT_EQ(world_calls[0].handle, 41u);
    EXPECT_EQ(world_calls[0].dimension, 0);
    EXPECT_EQ(world_calls[0].x, 5);
    EXPECT_EQ(world_calls[0].y, 64);
    EXPECT_EQ(world_calls[0].z, 7);
    EXPECT_EQ(world_calls[1].dimension, 1);
    EXPECT_EQ(world_calls[1].x, 5);
    EXPECT_EQ(world_calls[1].z, 7);
}

TEST_F(SdkTest, AWorldWriteCarriesThePositionAndTheState) {
    GuestDirectory directory;
    auto* entries = reinterpret_cast<ApiEntry*>(directory.header() + 1);
    entries[6].handle = 41;

    const terila::sdk::Context ctx = directory.context();
    EXPECT_TRUE(ctx.world.set_block_at(1, 5, 64, 7, 99).is_ok());

    ASSERT_EQ(world_calls.size(), 1u);
    EXPECT_EQ(world_calls[0].handle, 41u);
    EXPECT_EQ(world_calls[0].dimension, 1);
    EXPECT_EQ(world_calls[0].x, 5);
    EXPECT_EQ(world_calls[0].y, 64);
    EXPECT_EQ(world_calls[0].z, 7);
    EXPECT_EQ(world_calls[0].state, 99u);
}

TEST_F(SdkTest, AWorldWriteWithoutTheGrantNeverCallsTheHost) {
    const terila::sdk::Context ctx{ nullptr };
    const terila::sdk::Status status = ctx.world.set_block_at(0, 0, 64, 0, 1);

    EXPECT_FALSE(status.is_ok());
    EXPECT_FALSE(status.service_present());
    EXPECT_TRUE(world_calls.empty());
}

TEST_F(SdkTest, WorldWithoutTheGrantAnswersNothing) {
    const GuestDirectory directory;
    const terila::sdk::Context ctx = directory.context();

    EXPECT_FALSE(ctx.world.block_at(0, 0, 64, 0).has_value());
    EXPECT_FALSE(ctx.world.biome_at(0, 0, 0).has_value());
    EXPECT_TRUE(world_calls.empty());
}

TEST_F(SdkTest, StatusSeparatesAHostFailureFromAMissingGrant) {
    const terila::sdk::Status ok{ 0 };
    const terila::sdk::Status note{ 2 };
    const terila::sdk::Status failure{ -1 };
    const terila::sdk::Status skipped = terila::sdk::Status::skipped();

    EXPECT_TRUE(ok.is_ok());
    EXPECT_TRUE(note.is_ok());
    EXPECT_FALSE(failure.is_ok());
    EXPECT_FALSE(skipped.is_ok());
    EXPECT_TRUE(ok.service_present());
    EXPECT_FALSE(skipped.service_present());
}
