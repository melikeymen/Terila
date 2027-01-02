#pragma once

#include <asio.hpp>

#include "async/task.hpp"
#include "data/recipe_book.hpp"
#include "data/registry_data.hpp"
#include "entity/item_drop.hpp"
#include "entity/boat.hpp"
#include "entity/experience_bottle.hpp"
#include "entity/mob.hpp"
#include "item/components.hpp"
#include "log/logger.hpp"
#include "network/mojang_profile.hpp"
#include "network/player_hub.hpp"
#include "network/player_session.hpp"
#include "network/session_crypto.hpp"
#include "permissions/op_store.hpp"
#include "protocol/block.hpp"
#include "protocol/player_state.hpp"
#include "world/advancements.hpp"
#include "world/block_world.hpp"
#include "world/falling_blocks.hpp"
#include "world/fluid_flow.hpp"
#include "world/redstone.hpp"
#include "world/status_effect.hpp"
#include "commands/registry.hpp"
#include "world/world_context.hpp"
#include "world/chunk_jobs.hpp"
#include "world/chunk_timings.hpp"
#include "world/spawn_point.hpp"
#include "world/weather.hpp"
#include "world/world_clock.hpp"
#include "world/world_generator.hpp"
#include "world/trf/trf_store.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <future>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace terila::network {

    // The three bucket items, so pouring and scooping fluids never guesses from names.
    struct FluidItems {
        std::int32_t bucket = 0;
        std::int32_t water_bucket = 0;
        std::int32_t lava_bucket = 0;
    };

    // One TCP peer. The class only declares the state machine: framing and the handshake,
    // status, login, configuration and play handlers live in their own translation units.
    class Connection : public std::enable_shared_from_this<Connection> {
    public:
        explicit Connection(asio::ip::tcp::socket socket, const terila::data::RegistryData& data,
            terila::entity::MobManager& mobs, terila::world::BlockWorld& world,
            terila::world::FallingBlocks& falling,
            terila::world::FluidFlow& fluids,
            terila::world::Redstone& redstone,
            const std::unordered_map<std::int32_t, std::int32_t>& item_block_state,
            std::shared_ptr<PlayerHub> hub,
            const std::array<terila::world::trf::ChunkStore*, terila::world::kDimensionCount>& stores,
            terila::entity::ItemDropManager* drops,
            terila::entity::ExperienceBottleManager* bottles,
            terila::entity::BoatManager* boats,
            const std::unordered_map<std::int32_t, std::int32_t>& boat_items,
            const std::unordered_map<std::int32_t, std::int32_t>& block_state_item,
            std::int32_t item_entity_type,
            const terila::data::RecipeBook* recipes,
            const std::unordered_map<std::int32_t, std::int32_t>& menu_blocks,
            const std::array<std::int32_t, 8>& furnace_states,
            std::int32_t furnace_item_id,
            FluidItems fluid_items,
            std::uint32_t world_seed, terila::world::WorldType world_type,
            std::shared_ptr<terila::world::SpawnPoint> world_spawn,
            std::shared_ptr<terila::world::Weather> weather,
            int view_distance, int simulation_distance, int max_players,
            std::int32_t entity_id, int gamemode,
            std::shared_ptr<terila::entity::Difficulty> world_difficulty,
            std::shared_ptr<int> default_gamemode, bool hardcore,
            std::shared_ptr<terila::world::WorldClock> clock, int sea_level,
            std::filesystem::path players_root, terila::permissions::OpStore* ops,
            bool online_mode, bool network_encryption)
            : socket_(std::move(socket)), keep_alive_timer_(socket_.get_executor()),
              login_timer_(socket_.get_executor()), data_(data),
              mobs_(mobs), world_(world), falling_(falling), fluids_(fluids),
              redstone_(redstone), item_block_state_(item_block_state),
              hub_(std::move(hub)), stores_(stores), store_(stores[0]),
              players_root_(std::move(players_root)), ops_(ops), drops_(drops),
              bottles_(bottles),
              block_state_item_(block_state_item), item_entity_type_(item_entity_type),
              boats_(boats), boat_items_(boat_items),
              recipes_(recipes), menu_blocks_(menu_blocks), furnace_states_(furnace_states),
              furnace_item_id_(furnace_item_id), fluid_items_(fluid_items),
              world_seed_(world_seed),
              world_type_(world_type),
              world_spawn_(std::move(world_spawn)),
              weather_(std::move(weather)),
              terrain_(&terila::world::WorldContext::shared().generator()),
              view_distance_(view_distance), simulation_distance_(simulation_distance),
              max_players_(max_players), entity_id_(entity_id), gamemode_(gamemode),
              hardcore_(hardcore),               clock_(std::move(clock)), sea_level_(sea_level),
              world_difficulty_(std::move(world_difficulty)),
              default_gamemode_(std::move(default_gamemode)),
              online_mode_(online_mode), network_encryption_(network_encryption)
        {
            // A joining player takes the world's own point until a command gives them a
            // personal one.
            if (world_spawn_) {
                spawn_x_ = static_cast<std::int32_t>(std::floor(world_spawn_->x));
                spawn_z_ = static_cast<std::int32_t>(std::floor(world_spawn_->z));
                spawn_y_ = world_spawn_->y;
                spawn_exact_ = world_spawn_->exact;
                if (world_spawn_->exact) {
                    spawn_yaw_ = world_spawn_->yaw;
                    spawn_pitch_ = world_spawn_->pitch;
                    yaw_ = world_spawn_->yaw;
                    pitch_ = world_spawn_->pitch;
                }
            }
        }

        void start();

        void send(const std::vector<std::uint8_t>& data);
        // A caller that is done with its buffer hands it over instead of paying for a copy.
        void send(std::vector<std::uint8_t>&& data);

        // Called by the server tick for every connected player.
        void tick_entities();
        // Sends the world clock once a second, which is what moves the client's sky.
        void tick_time();
        void send_time();

        // A mob hit on this player. False when it did nothing (creative, spectator, already
        // dead).
        bool damage_player(float amount, const std::string& cause);
        // /kill: an unconditional hit, so a creative player dies to it as well.
        bool kill_player(const std::string& cause);
        void send_health();
        // The experience bar, the level and the total the bar is read from.
        void send_experience();
        // Applies a new total and level, then shows the bar they add up to.
        bool set_experience(std::int32_t points, std::int32_t level);
        std::int32_t experience_points() const { return experience_points_; }
        std::int32_t experience_level() const { return experience_level_; }
        // Active status effects: apply one (instant effects resolve at once), remove one or
        // all, resend the current set after a join or respawn, and age them each tick.
        bool apply_effect(std::int32_t effect_id, std::int32_t duration_ticks,
            std::int32_t amplifier, bool show_particles);
        bool remove_effects(std::int32_t effect_id);
        void send_effects();
        void tick_effects();
        // The death screen, the combat message and the state behind them, shared by a hit
        // that empties the health bar and by /kill.
        void die(const std::string& cause);
        // Puts the player back at the world spawn after the death screen's respawn button.
        void respawn_player();
        bool dead() const { return dead_; }

        // Persists a few of the chunks generated while streaming, so the initial chunk
        // burst is not serialised behind region-file writes on the IO thread.
        std::size_t flush_pending_saves(std::size_t budget);

        // The tick drains the save queue through this, so what region writes cost the io
        // thread is reported instead of only paid.
        void tick_persist(std::size_t budget);

        // The tick drives the chunk stream. A batch waiting on a worker while the socket
        // is quiet has nothing else to resume it, so the stream is pumped every tick
        // instead of only when a write completes.
        void tick_chunks() { pump_chunks(); }

        // The block simulation moved a block in the shared overlay: tell this client when it
        // already holds the column, and save a column it touched once per cascade.
        void send_world_block(const terila::world::BlockPos& pos, std::int32_t state);
        // A named sound at a point in the world, sent through the packet the client resolves
        // by name; the redstone simulation uses it for note blocks.
        void send_sound(const std::string& name, double x, double y, double z, float volume,
            float pitch);
        // The weather as it stands, for a client that just joined.
        void send_weather();
        // Applies a weather change and tells everybody, the caller included.
        bool set_weather(terila::world::Weather::Kind kind, std::int64_t ticks);
        // A command edits the world: the state goes into the shared overlay, the falling and
        // fluid simulations hear about it, and every running client is told.
        bool set_block_state(const terila::world::BlockPos& pos, std::int32_t state);
        // The redstone overlay is the overworld's, so an edit in another dimension must not
        // queue cells at the same coordinates that belong to the overworld.
        void notify_redstone(const terila::world::BlockPos& pos) {
            if (simulates_here()) {
                redstone_.block_changed(pos);
            }
        }
        // Falling blocks, fluids and redstone all read their surroundings from the overworld
        // column, so an edit anywhere else would schedule a change in the overworld.
        bool simulates_here() const {
            return dimension_ == terila::world::DimensionKind::Overworld;
        }
        // Whether this player currently holds the column: it is inside his view and its
        // chunks were already streamed. The redstone residency gate asks this so queued
        // cells in columns nobody ticks stop costing terrain reads and overlay writes.
        bool holds_chunk(std::int32_t cx, std::int32_t cz) const {
            return sent_chunks_.count(chunk_key(cx, cz)) != 0;
        }
        void persist_chunk_edits(std::int32_t cx, std::int32_t cz);
        // The same save, built on a worker: a block change is the hot path and a handler must
        // not generate, relight and encode a column for every other player on the io thread.
        void persist_chunk_edits_soon(std::int32_t cx, std::int32_t cz);
        // /save-all: writes every column this player's dimension edited in memory, then the
        // ones still waiting in the queue.
        bool save_world();
        // The region metadata is one file per store, so a save flushes each of them once
        // after every connection wrote its own columns.
        bool flush_stores();

        // The player's own file: what he carried and where he stood, which a relog reads
        // back before the join packet names a position. False when there was nothing to
        // read or write.
        bool load_player_data();
        bool save_player() const;

        // The advancement tree as this player sees it: every shown advancement, then the
        // criteria he has already met. A login resets the client's copy, a change does not.
        bool send_advancements(bool reset);
        // A criterion an action just finished, sent as a one-advancement update.
        void check_inventory_advancements();
        // The tab the client says it opened, which is the only thing the seen packet carries.
        void handle_seen_advancements(const std::vector<std::uint8_t>& payload);
        // The words an argument offers while the client types, answered for the one command
        // that keeps its list on the server.
        void handle_command_suggestion(const std::vector<std::uint8_t>& payload);
        // The client's copy of one advancement after a criterion moved, so a command does
        // not have to re-send the tree.
        void send_advancement_state(std::string_view advancement);
        // /advancement: one criterion, or every criterion when the name is empty. False when
        // the advancement is unknown or nothing changed.
        bool apply_advancement(std::string_view advancement, std::string_view criterion,
            bool grant);
        std::filesystem::path player_file() const;
        // The session as the player file keeps it, and the way a file is put back. The save and
        // the relog both go through these two, so the mapping a test checks is the one that
        // runs; false when the saved dimension cannot be opened, and the caller joins fresh.
        PlayerSession capture_session() const;
        bool apply_session(const PlayerSession& session);
        // True once a saved profile put this session back where it left off.
        bool resumed() const noexcept { return resumed_; }

        bool joined() const { return joined_; }

        // Ends this connection for good: the client is told why, then the socket
        // closes, which is also what flushes the edits still queued here.
        void shutdown(std::string_view reason);

        // /clear: empties matching stacks and reports how many items left the inventory.        // An item of 0 matches every stack; a max_count of 0 means no limit.
        std::int32_t clear_inventory(std::int32_t item_id, int max_count);
        // /kick: the client receives the reason in a disconnect packet, then the socket
        // closes.
        void kick(std::string_view reason);

        // True while a burst of chunks (a login or a dimension change) is still being sent.
        // The tick keeps the expensive world sampling of the natural spawner off the io
        // thread until the player is in, so the first view distance arrives first.
        bool chunks_streaming() const noexcept {
            return !pending_chunks_.empty() || !chunk_stream_.finished();
        }

        terila::world::DimensionKind dimension() const noexcept { return dimension_; }

        terila::entity::PlayerPos player_position() const {
            terila::entity::PlayerPos pos;
            pos.x = player_x_;
            pos.y = player_y_;
            pos.z = player_z_;
            pos.id = entity_id_;
            pos.held_item = held_item_name_;
            pos.creative = gamemode_ == 1 || gamemode_ == 3;
            return pos;
        }

    private:
        // A peer that never completes a packet would otherwise grow the accumulator forever.
        static constexpr std::size_t kMaxReadAccum = 4 * 1024 * 1024;

        // Chunks handed to the workers at once; a small batch bounds how much work a player
        // queues ahead of the others and how much is wasted when the player moves away.
        static constexpr int kChunksPerBatch = 8;
        // Chunk packets are already framed, so a few of them share one write.
        static constexpr std::size_t kChunkGroupBytes = 64 * 1024;

        // Keep a few packets in flight instead of stalling on every single write.
        static constexpr std::size_t kMaxWriteQueue = 8;
        // Finished writes hand their buffers back here, so the next packet reuses the
        // allocation instead of paying for one per packet. Bounded so a burst of large
        // chunk packets cannot pin megabytes of capacity.
        static constexpr std::size_t kMaxWritePool = 64;
        // Saves drain a few per tick, so a player who explores faster than the region file
        // accepts would otherwise queue the whole world in memory.
        static constexpr std::size_t kMaxPendingSaves = 512;

        static constexpr std::int32_t kPlayerAttackDamage = 4;

        struct ChunkPos {
            std::int32_t x = 0;
            std::int32_t z = 0;
        };

        struct KnownEntity {
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
            float yaw = 0.0f;
            float head_yaw = 0.0f;
            std::uint32_t hurt_serial = 0;
            bool death_sent = false;
        };

        struct KnownDrop {
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
        };

        struct KnownBottle {
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
        };

        struct KnownOrb {
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
        };

        struct KnownBoat {
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
            float yaw = 0.0f;
            // The seat the client was last told about, so a change is sent once.
            std::int32_t rider = 0;
        };

        struct InvSlot {
            std::int32_t item_id = 0;
            std::int32_t count = 0;
            terila::item::ComponentsPtr components;
        };

        // Slots 9..44 of the player window: 0..26 main inventory, 27..35 the hotbar.
        static constexpr std::int32_t kFirstInventorySlot = 9;
        static constexpr std::int32_t kInventorySlots = 36;
        // Inventory index where the hotbar starts (protocol slot 36).
        static constexpr std::int32_t kMainInventorySlots = 27;
        static constexpr std::int32_t kMaxStackSize = 64;
        // /execute can nest (/execute as @s run execute ...), and an unbounded chain would
        // recurse until the stack runs out.
        static constexpr std::uint32_t kMaxCommandDepth = 8;

        enum class State {
            Handshake,
            Status,
            Login,
            Configuration,
            Play
        };

        static const char* state_name(State s) noexcept;

        // --- connection.cpp: framing, socket lifecycle, packet dispatch -------------
        void process_packets();
        void do_read();
        void handle_read(const asio::error_code& error, std::size_t bytes_transferred);
        void handle_packet(std::int32_t id, const std::vector<std::uint8_t>& payload);
        // Puts the reason into a packet in the shape of the current state and hangs up once it
        // has been written; a plain close only ever reaches the client as "Connection Lost".
        void disconnect_with(std::string_view reason);
        // Vanilla gives a client 600 ticks to get through the login; a peer that never speaks
        // would otherwise keep its socket, its registry data and its entity id forever.
        void start_login_timeout();
        void close();
        void do_write();
        void start_keep_alive();

        // --- per-state handlers ----------------------------------------------------
        void handle_handshake(std::int32_t id, const std::vector<std::uint8_t>& payload);
        void handle_status(std::int32_t id, const std::vector<std::uint8_t>& payload);
        void handle_login(std::int32_t id, const std::vector<std::uint8_t>& payload);
        void apply_client_information(const protocol::ClientInformation& information);
        // Login key exchange, session verification and stream encryption.
        void handle_login_key(const std::vector<std::uint8_t>& payload);
        void handle_login_options_applied(const std::vector<std::uint8_t>& payload);
        bool apply_offline_identity();
        void start_session_auth();
        void on_session_auth(SessionAuthResult result);
        void on_login_identity_ready();
        void send_login_success();
        void enable_encryption(std::unique_ptr<StreamCipher> inbound,
            std::unique_ptr<StreamCipher> outbound);
        void handle_configuration(std::int32_t id, const std::vector<std::uint8_t>& payload);
        void handle_play(std::int32_t id, const std::vector<std::uint8_t>& payload);

        // --- gamemodes (0 survival, 1 creative, 2 adventure, 3 spectator) -----------
        void handle_change_gamemode(std::int32_t requested);
        void send_gamemode_state();
        // The client's own flight toggle, and the answer to it: the flag is kept here and
        // sent back only when it actually changed, because an abilities packet also resets
        // the flying speed the player picked with the scroll wheel.
        void apply_client_abilities(bool flying);
        void send_abilities();
        bool can_break_blocks() const { return gamemode_ == 0 || gamemode_ == 1; }
        bool can_place_blocks() const { return gamemode_ == 0 || gamemode_ == 1; }
        bool instant_break() const { return gamemode_ == 1; }

        // --- connection_chunks.cpp -------------------------------------------------
        static std::uint64_t chunk_key(std::int32_t cx, std::int32_t cz) noexcept;

        // Floor division by 16: >> rounds towards zero for negative columns.
        static std::int32_t chunk_coordinate(std::int32_t block) {
            return block >= 0 ? block / 16 : -((-block + 15) / 16);
        }

        // The world border keeps positions inside int32 chunk coordinates; beyond it a
        // move packet would mint region files at arbitrary offsets.
        static constexpr double kWorldBorder = 29'999'984.0;

        static double clamp_world_coord(double v) {
            return std::clamp(v, -kWorldBorder, kWorldBorder);
        }

        // A position falls into the column it stands in, so a fractional coordinate rounds
        // down: -0.5 is in column -1, not in column 0. Non-finite input clamps to the
        // border edge rather than casting NaN into int32, which is undefined behaviour.
        static std::int32_t chunk_coordinate(double block) {
            if (!std::isfinite(block)) {
                return 0;
            }
            return chunk_coordinate(
                static_cast<std::int32_t>(std::floor(clamp_world_coord(block))));
        }

        // Resolves the block and biome ids the terrain generator needs.
        void init_terrain();

        // Served from TRF when the region holds the chunk, generated and persisted otherwise.
        std::vector<std::uint8_t> chunk_at(std::int32_t cx, std::int32_t cz);
        // The same chunk, reusing a column the worker pool already generated.
        std::vector<std::uint8_t> chunk_at(std::int32_t cx, std::int32_t cz,
            std::optional<terila::world::PreparedChunk> prepared);
        // True when this connection already holds the payload: a save still waiting its
        // turn or the shared cache. The region is not asked here; a worker reads it, so the
        // io thread never waits for a disk read while a batch is built.
        bool chunk_in_memory(std::int32_t cx, std::int32_t cz);
        // The baseline is passed in because the caller may already hold the generated
        // chunk, and generating it twice per load is the expensive part.
        void apply_loaded_chunk(const terila::world::Chunk& chunk,
            const terila::world::Chunk& generated);
        // Chunks generated while streaming are written back on later ticks.
        void queue_persist(std::int32_t cx, std::int32_t cz,
            const std::vector<std::uint8_t>& encoded, bool edited,
            terila::world::DimensionKind kind);
        // Starts the off-thread build of one edited column from a snapshot of the overlay.
        void start_edit_build(std::int32_t cx, std::int32_t cz,
            terila::world::DimensionKind kind);
        // Runs on the io thread once a build finished: a newer edit throws the answer away
        // and builds again, otherwise the payload joins the save queue.
        void finish_edit_build(std::uint64_t key);
        std::function<void()> edit_completion(std::uint64_t key);
        void persist_block_change(const terila::world::BlockPos& target);
        // Light belongs to a chunk, so an edited chunk has to be lit again before it is
        // encoded: a dug-out cell otherwise keeps the darkness it had while it was solid.
        void relight_chunk(terila::world::Chunk& chunk);
        void queue_chunk_area(std::int32_t center_cx, std::int32_t center_cz,
            std::int32_t dir_x = 0, std::int32_t dir_z = 0);
        void forget_far_chunks(std::int32_t center_cx, std::int32_t center_cz);
        // The stream is a coroutine: one step per pump, so a full write queue only pauses
        // it instead of losing the batch it was in the middle of.
        terila::async::Task<void> stream_chunks();
        void pump_chunks();
        // Says why the chunk stream ended, so a failing column does not look like a client
        // that simply stopped asking for terrain.
        void report_chunk_stream_failure();
        // Handed to the chunk workers so the stream is resumed on the io thread the moment
        // a chunk is ready. Polling once per tick cost up to 50 ms per chunk, which is what
        // made a whole view distance take forty seconds instead of a couple.
        std::function<void()> chunk_completion();
        void update_player_chunk(double x, double z);

        // --- connection_world.cpp --------------------------------------------------
        std::optional<std::int32_t> block_state(std::string_view name) const;
        std::optional<std::int32_t> biome_state(std::string_view name) const;

        // The generated flat world, used when a position has no override yet.
        std::int32_t state_at(const terila::world::BlockPos& pos) const;
        bool inside_world(std::int32_t y) const;
        void send_block_change(const terila::world::BlockPos& pos, std::int32_t state,
            std::int32_t sequence);
        void handle_block_break(const terila::protocol::BlockPosValue& clicked,
            std::int32_t sequence);
        // The cursor is the point inside the clicked cell the player aimed at, which is
        // where a boat starts.
        void handle_block_place(const terila::protocol::BlockPosValue& clicked,
            std::int32_t face, std::int32_t sequence, double cursor_x = 0.5,
            double cursor_y = 0.5, double cursor_z = 0.5);
        void refresh_held_item();

        // --- nether portal (connection_world.cpp) -----------------------------------
        // Flint and steel (or a fire charge) opens the obsidian frame it was used in, or
        // lights a fire when there is no frame. False when the held item is not an igniter,
        // so the normal placement path still runs.
        bool handle_ignite(const terila::protocol::BlockPosValue& clicked, std::int32_t face,
            std::int32_t sequence);
        // Resolves the item and block ids the portal paths need, once per connection.
        void resolve_portal_ids();

        // --- fluids (connection_world.cpp) -----------------------------------------
        // A bucket pours its source into the clicked cell and turns into the empty bucket.
        void place_from_bucket(const terila::protocol::BlockPosValue& clicked, std::int32_t face,
            std::int32_t sequence, terila::world::FluidFlow::Kind kind);
        void pickup_with_bucket(const terila::protocol::BlockPosValue& clicked,
            std::int32_t sequence);
        void set_held_bucket(std::int32_t item_id);

        // --- survival breaking (connection_world.cpp) -------------------------------
        // Survival waits out the block's hardness; creative still removes it at once.
        int break_ticks_for(std::int32_t state) const;
        void start_breaking(const terila::world::BlockPos& pos);
        void abort_breaking();
        void finish_breaking(const terila::world::BlockPos& pos);
        void tick_breaking();
        void break_now(const terila::world::BlockPos& target, std::int32_t sequence);

        // --- dropped items ---------------------------------------------------------
        // Surface a broken block falls onto: the block above the grass layer.
        double drop_ground_y(std::int32_t x, std::int32_t z) const;
        void spawn_block_drop(const terila::world::BlockPos& pos, std::int32_t state);
        void handle_pick_block(const terila::protocol::BlockPosValue& clicked);
        void give_hotbar_item(std::int32_t item_id);
        void send_drop_updates();

        // --- connection_inventory.cpp ----------------------------------------------
        // Puts collected drops into the player inventory, merging into existing stacks
        // first and telling the client about every slot it changes.
        bool add_to_inventory(std::int32_t item_id, std::int32_t count,
            const terila::item::ComponentsPtr& components = nullptr);
        void send_inventory_slot(std::int32_t slot);
        void set_inventory_slot(std::int32_t slot, std::int32_t item_id, std::int32_t count);
        // The plugin items service reads and writes inventory indices 0..35, the same slots
        // the player window carries from 9 upward.
        bool plugin_read_item(std::int32_t index, std::int32_t& item_id,
            std::int32_t& count) const;
        bool plugin_write_item(std::int32_t index, std::int32_t item_id, std::int32_t count);

        // --- connection_menu.cpp: crafting table and furnace windows --------------
        struct MenuSlot {
            std::int32_t item_id = 0;
            std::int32_t count = 0;
            terila::item::ComponentsPtr components;
        };

        enum MenuKind { kMenuNone = 0, kMenuCrafting = 1, kMenuFurnace = 2, kMenuPlugin = 3,
            kMenuMerchant = 4 };

        void open_menu(int kind, std::string_view title);
        void close_menu();
        void send_menu_content();
        void send_menu_slot(std::int32_t slot);
        void handle_container_click(const std::vector<std::uint8_t>& payload);
        void handle_container_close(std::int32_t window_id);
        void recompute_crafting_result();
        void tick_menu();
        void clone_slot(std::int32_t slot);
        void drag_click(std::int32_t button, std::int32_t slot, bool outside);
        bool place_one_from_cursor(std::int32_t slot);
        void quick_move(std::int32_t slot);
        std::int32_t menu_player_room(std::int32_t item_id,
            const terila::item::ComponentsPtr& components) const;
        std::int32_t add_to_menu_player(std::int32_t item_id, std::int32_t count,
            const terila::item::ComponentsPtr& components = nullptr);
        void send_furnace_data(std::int32_t data_id, std::int32_t value);
        int menu_kind_for_state(std::int32_t state) const;
        std::int32_t menu_player_offset() const {
            // A merchant window shows the same three display slots the furnace does
            // before the player's own inventory begins.
            if (menu_kind_ == kMenuCrafting) return 10;
            if (menu_kind_ == kMenuPlugin) return gui_rows_ * 9;
            return 3;
        }

        // --- connection_merchant.cpp: trading with a villager ------------------------
        // Right-clicking a villager that has offers opens its merchant window; the offer
        // list itself is the clientbound merchant_offers packet, not container slots.
        void open_merchant(terila::entity::Mob& mob);
        void send_merchant_offers(terila::entity::Mob& mob);
        void handle_select_trade(const std::vector<std::uint8_t>& payload);
        // Trading works on the real inventory; the merchant window mirrors it into
        // menu_slots_ so clicks behave like every other window, and these two functions
        // move the mirror's player region back and forth across a trade.
        std::int32_t inventory_room(std::int32_t item_id,
            const terila::item::ComponentsPtr& components) const;
        void commit_menu_player_to_inventory();
        void refresh_menu_player_from_inventory();
        // The village record a villager trades for, resolved through VillageBook, and
        // this player's standing in it — what price() and trade() are given.
        std::int32_t trade_village(const terila::entity::Mob& mob) const;
        int trade_reputation(std::int32_t village_id) const;

        // --- connection_gui.cpp: a window a plugin owns -----------------------------
        std::int32_t open_gui(std::int32_t rows, std::string_view title);
        bool set_gui_slot(std::int32_t window, std::int32_t slot, std::int32_t item_id,
            std::int32_t count);
        bool close_gui(std::int32_t window);
        void handle_gui_click(std::int32_t slot, std::int32_t button, std::int32_t click_type);

        // --- connection_health.cpp -------------------------------------------------
        void handle_client_command(std::int32_t action);
        void handle_interact(const std::vector<std::uint8_t>& payload);
        void handle_use_item(const std::vector<std::uint8_t>& payload);
        // The bottle in the hand leaves it and becomes a projectile, so a block
        // placement never sees it. False when the hand holds something else.
        bool throw_experience_bottle();
        // An orb that reached this player: the points join the total the bar is
        // read from.
        void add_experience(std::int32_t amount);
        void resolve_experience_ids();
        std::uint32_t next_effect_random();

        // --- connection_commands.cpp -----------------------------------------------
        friend class CommandBridge;

        void handle_command(const std::string& command);
        void send_system_message(std::string_view text);
        // The stack in the main hand, for /enchant: the item's name and the components on
        // it. False when the hand holds nothing.
        bool main_hand(std::string& id, terila::item::ComponentsPtr& components) const;
        // Replaces the components of that stack, provided the hand still holds the item the
        // command read. False when it does not.
        bool set_main_hand(std::string_view id,
            const terila::item::ComponentsPtr& components);
        bool give_item(std::int32_t item_id, std::int32_t count,
            const terila::item::ComponentsPtr& components);

        // A command acts on another player through the hub; these are the local half of
        // that path, and the bridge in connection_commands.cpp chooses between them.
        bool teleport_player(double x, double y, double z, float yaw, float pitch);
        // /spawnpoint: where this player respawns, which is theirs until the world spawn
        // moves them again.
        bool apply_spawn_point(double x, double y, double z, float yaw, float pitch);
        // Moves this player to another dimension and streams that world instead. False when
        // the dimension is the one already loaded, or when its generator is unavailable.
        bool enter_dimension(terila::world::DimensionKind kind, double x, double y, double z,
            float yaw, float pitch);
        bool apply_gamemode(int mode);
        bool tell_player(std::string_view text);
        bool summon_entity(std::string_view type, double x, double y, double z);

        // Built once, on start: the grammar and the tree both come from it.
        std::unique_ptr<commands::Registry> registry_;

        // --- connection_entities.cpp -----------------------------------------------
        // Spawns and removes mobs as they enter or leave the view distance and sends
        // relative movement for the ones already known to the client.
        void send_entity_updates(const std::vector<terila::entity::Mob>& mobs);
        // The career a villager trades with, sent as entity metadata so the client can
        // name its profession and level before any window opens.
        void send_villager_data(const terila::entity::Mob& mob);
        // Bottles in flight, the orbs they leave and the splash of every break.
        void send_experience_updates();
        // The hulls in the view distance, with the seat each one carries.
        void send_boat_updates();

        // --- connection_boats.cpp ---------------------------------------------------
        // A boat item puts a hull where the player aimed instead of a block; false when the
        // hand holds anything else.
        bool place_boat(const terila::protocol::BlockPosValue& clicked, std::int32_t face,
            double cursor_x, double cursor_y, double cursor_z);
        // The game refuses a hull that would start inside a block: its footprint and its
        // deck have to be free.
        bool boat_room(double x, double y, double z) const;
        // Takes one of the held stack in survival; creative keeps it.
        void consume_held_item();
        // The rider's input carries the shift key, which is what climbs him out, and the
        // position report is what his client steers the hull to.
        void handle_player_input(const std::vector<std::uint8_t>& payload);
        void handle_move_vehicle(const std::vector<std::uint8_t>& payload);
        bool mount_boat(std::int32_t boat_id);
        // Ends the ride either way: the hull is freed, the client is told and the player is
        // put back on his feet next to the boat.
        void leave_boat(bool place_player);
        void break_boat(std::int32_t boat_id);

        asio::ip::tcp::socket socket_;
        std::vector<std::uint8_t> read_accum_;
        std::array<std::uint8_t, 4096> read_buffer_;
        State state_ = State::Handshake;
        std::deque<std::vector<std::uint8_t>> write_queue_;
        // Buffers retired by completed writes, kept for the next send(). See kMaxWritePool.
        std::vector<std::vector<std::uint8_t>> write_pool_;
        bool writing_ = false;
        bool closed_ = false;
        asio::steady_timer keep_alive_timer_;
        asio::steady_timer login_timer_;
        // Set while the goodbye packet is on its way: reads stop and the write that empties
        // the queue is the one that closes the socket.
        bool closing_ = false;
        bool hang_up_after_write_ = false;
        std::int64_t next_keep_alive_id_ = 1;
        std::int32_t next_teleport_id_ = 1;
        std::int64_t pending_keep_alive_id_ = 0;
        bool keep_alive_answered_ = true;
        // The last packet that showed the player doing something. Keep-alive replies and the
        // client's empty tick marker do not count, so /setidletimeout measures real play.
        std::chrono::steady_clock::time_point last_action_ = std::chrono::steady_clock::now();
        std::string username_;
        std::string remote_;
        // Login handshake state: the requested name, the client's claimed UUID and the
        // pending key exchange, ciphers and session authentication.
        enum class LoginPhase { Hello, KeySent, Authenticating, AwaitingOptions, Finished };
        LoginPhase login_phase_ = LoginPhase::Hello;
        bool login_started_ = false;
        std::string requested_username_;
        std::array<std::uint8_t, 16> claimed_uuid_{};
        bool has_claimed_uuid_ = false;
        std::unique_ptr<LoginSession> login_session_;
        std::unique_ptr<StreamCipher> decrypt_cipher_;
        std::unique_ptr<StreamCipher> encrypt_cipher_;
        // The protocol number the client put in its handshake, so a login from a client this
        // build does not speak can be refused with a reason instead of malformed packets.
        std::int32_t client_protocol_ = -1;
        bool joined_ = false;
        bool logged_first_entity_ = false;
        int view_distance_ = 10;
        int simulation_distance_ = 10;
        int max_players_ = 20;
        std::int32_t entity_id_ = 76;
        std::int32_t center_cx_ = 0;
        std::int32_t center_cz_ = 0;
        // Block column every player starts at, chosen by the world generator.
        std::int32_t spawn_x_ = 8;
        std::int32_t spawn_z_ = 8;
        double spawn_y_ = 0.0;
        // True once a command named the exact point; until then the surface above the
        // column is the spawn.
        bool spawn_exact_ = false;
        // The view a respawn at that point is given, kept apart from the player's own
        // rotation so a relog can put both back.
        float spawn_yaw_ = 0.0f;
        float spawn_pitch_ = 0.0f;
        std::shared_ptr<terila::world::SpawnPoint> world_spawn_;
        std::shared_ptr<terila::world::Weather> weather_;
        // Points at the shared generator of the dimension this player is standing in.
        terila::world::DimensionKind dimension_ = terila::world::DimensionKind::Overworld;
        terila::world::WorldGenerator* terrain_ = nullptr;
        // Bumped whenever the dimension changes, so a batch of the old world that is still
        // in flight can tell it is stale and stop instead of streaming over the new one.
        std::uint32_t chunk_epoch_ = 0;
        // Shared with the chunk jobs this connection queued: it is cleared when the
        // connection closes, so the workers stop generating a view distance nobody will see.
        std::shared_ptr<std::atomic<bool>> chunk_work_alive_ =
            std::make_shared<std::atomic<bool>>(true);
        std::deque<ChunkPos> pending_chunks_;
        // Keeps the coroutine frame of the chunk stream, so an unfinished batch survives a
        // full write queue.
        terila::async::Stream chunk_stream_;
        struct PendingSave {
            std::int32_t x = 0;
            std::int32_t z = 0;
            // Shared with the writer: handing the payload over does not take it away, so the
            // column keeps answering as the newest copy of itself until the write lands.
            std::shared_ptr<const std::vector<std::uint8_t>> bytes;
            // A column that carries player edits must not be written back as pristine.
            bool edited = false;
            // A save queued before a dimension change still belongs to the old world.
            terila::world::DimensionKind dimension = terila::world::DimensionKind::Overworld;
            // Set once the writer owns a copy, with the sequence its write will finish at.
            bool handed_off = false;
            std::uint64_t sequence = 0;
        };
        std::deque<PendingSave> pending_saves_;
        // The edited columns whose build is running on a worker. A column carries the version
        // its snapshot was taken at, so a completion can tell whether the answer is already
        // older than the overlay.
        struct EditBuild {
            std::future<terila::world::PreparedChunk> result;
            std::uint64_t version = 0;
            terila::world::DimensionKind dimension = terila::world::DimensionKind::Overworld;
        };
        std::unordered_map<std::uint64_t, EditBuild> edit_builds_;
        // Where the io thread spent the batch it is building: reset when a batch starts and
        // reported with the batch line, so a change can be measured against these numbers.
        terila::world::ColumnStages chunk_stages_{};
        // Time spent building edited columns since the last persist report, which is the
        // other half of the io thread's chunk work.
        std::chrono::microseconds edit_build_time_{};
        std::unordered_set<std::uint64_t> sent_chunks_;
        std::unordered_map<std::int32_t, KnownEntity> known_entities_;
        // Reused every tick: the entity and drop streams both need a set of the ids that
        // are still around, and rebuilding it twenty times a second churns the allocator.
        std::unordered_set<std::int32_t> alive_scratch_;
        double player_x_ = 8.5;
        double player_y_ = 0.0;
        double player_z_ = 8.5;
        const terila::data::RegistryData& data_;
        terila::entity::MobManager& mobs_;
        terila::world::BlockWorld& world_;
        terila::world::FallingBlocks& falling_;
        terila::world::FluidFlow& fluids_;
        terila::world::Redstone& redstone_;
        const std::unordered_map<std::int32_t, std::int32_t>& item_block_state_;
        std::shared_ptr<PlayerHub> hub_;
        std::array<terila::world::trf::ChunkStore*, terila::world::kDimensionCount> stores_{};
        // The store of the dimension this player currently stands in.
        terila::world::trf::ChunkStore* store_ = nullptr;
        // Where this world keeps its player files; empty when persistence is off.
        std::filesystem::path players_root_;
        // The world's permission store; null when the build has none, which grants nobody.
        terila::permissions::OpStore* ops_ = nullptr;
        bool resumed_ = false;
        terila::entity::ItemDropManager* drops_ = nullptr;
        const std::unordered_map<std::int32_t, std::int32_t>& block_state_item_;
        std::int32_t item_entity_type_ = 0;
        // Which hull each boat item places, and the hulls currently floating.
        terila::entity::BoatManager* boats_ = nullptr;
        const std::unordered_map<std::int32_t, std::int32_t>& boat_items_;
        std::unordered_map<std::int32_t, KnownBoat> known_boats_;
        // Boats placed by this player; capped to prevent entity spam.
        std::int32_t boat_placement_count_ = 0;
        // Entities summoned by this player via /summon; capped to prevent entity spam.
        std::int32_t summon_count_ = 0;
        std::int32_t riding_boat_ = 0;
        // The client's shift key. A boat is boarded with it up and left with it down.
        bool sneaking_ = false;
        std::unordered_map<std::int32_t, KnownDrop> known_drops_;
        std::unordered_map<std::int32_t, KnownBottle> known_bottles_;
        std::unordered_map<std::int32_t, KnownOrb> known_orbs_;
        terila::entity::ExperienceBottleManager* bottles_ = nullptr;
        std::int32_t experience_bottle_item_ = 0;
        std::int32_t bottle_entity_type_ = 0;
        std::int32_t orb_entity_type_ = 0;
        bool experience_ids_ready_ = false;
        // Throws, splashes and orb pickups are random on the client too, so the
        // server keeps its own small source for them.
        std::uint32_t effect_rng_ = 0x2545F491u;
        std::array<InvSlot, kInventorySlots> inventory_{};
        // The block a survival player is holding the button down on, and how far that dig
        // has got. Cleared whenever the dig stops for any reason.
        terila::world::BlockPos breaking_pos_{};
        std::int32_t breaking_state_ = 0;
        int break_progress_ = 0;
        int break_ticks_ = 0;
        bool breaking_ = false;
        bool menu_open_ = false;
        MenuKind menu_kind_ = kMenuNone;
        std::int32_t menu_id_ = 0;
        std::int32_t menu_state_id_ = 0;
        std::vector<MenuSlot> menu_slots_;
        // How many rows the plugin's window has; the container section is that many rows of
        // nine and the player's own slots follow it.
        std::int32_t gui_rows_ = 0;
        MenuSlot cursor_{};
        // The villager whose offers the open merchant window is showing; 0 when the open
        // menu is not a trade.
        std::int32_t merchant_entity_id_ = 0;
        bool dragging_ = false;
        int drag_mode_ = 0;
        std::vector<std::int32_t> drag_slots_;
        int furnace_burn_ = 0;
        int furnace_burn_total_ = 0;
        int furnace_cook_ = 0;
        std::int32_t last_burn_ = -1;
        std::int32_t last_burn_total_ = -1;
        std::int32_t last_cook_ = -1;
        std::int32_t last_cook_total_ = -1;
        const terila::data::RecipeBook* recipes_ = nullptr;
        const std::unordered_map<std::int32_t, std::int32_t>& menu_blocks_;
        // Furnace variants indexed [facing * 2 + lit]: 0 north, 1 south, 2 west, 3 east.
        const std::array<std::int32_t, 8>& furnace_states_;
        std::int32_t furnace_item_id_ = 0;
        FluidItems fluid_items_;
        std::uint32_t world_seed_ = 0;
        terila::world::WorldType world_type_ = terila::world::WorldType::Terrain;
        terila::item::ComponentIds component_ids_{};
        std::array<std::uint8_t, 16> uuid_{};
        // The signed skin properties of the account, sent with its player list entries.
        std::vector<protocol::ProfileProperty> profile_properties_;
        // The client options, including the skin customisation mask that lets other clients
        // show the cape and the outer skin layers.
        protocol::ClientInformation client_information_;
        float yaw_ = 0.0f;
        float pitch_ = 0.0f;
        int gamemode_ = 1;
        // Flight travels both ways: the client toggles it, the mode decides what it may do.
        bool flying_ = false;
        float flying_speed_ = 0.05f;
        // 0 peaceful, 1 easy, 2 normal, 3 hard, the same numbering the packet uses.
        // Shared with the server loop: /difficulty changes the value the spawner and the
        // mobs read, and /defaultgamemode changes what a joining player starts in.
        std::shared_ptr<terila::entity::Difficulty> world_difficulty_;
        std::shared_ptr<int> default_gamemode_;
        bool online_mode_ = false;
        bool network_encryption_ = false;
        bool hardcore_ = false;
        float health_ = 20.0f;
        std::int32_t food_ = 20;
        float saturation_ = 5.0f;
        // Experience travels as a total and the level it reached; the bar is derived from
        // the two when the packet is built.
        std::int32_t experience_points_ = 0;
        std::int32_t experience_level_ = 0;
        terila::world::EffectSet effects_;
        bool dead_ = false;
        int time_sync_ticks_ = 0;
        int regen_ticks_ = 0;
        std::string held_item_name_;
        std::shared_ptr<terila::world::WorldClock> clock_;
        int sea_level_ = 63;
        std::int32_t air_state_ = 0;
        // init_terrain() runs once per dimension: resolving the ids and the generator on
        // every streamed chunk made a 1089 chunk view distance do 1089 times the same work.
        bool terrain_ready_ = false;
        std::int32_t carried_slot_ = 0;
        std::int32_t held_item_id_ = 0;
        std::int32_t flint_and_steel_item_ = 0;
        std::int32_t fire_charge_item_ = 0;
        std::int32_t obsidian_state_ = -1;
        std::int32_t portal_state_x_ = -1;
        std::int32_t portal_state_z_ = -1;
        std::int32_t fire_state_ = -1;
        bool portal_ids_ready_ = false;
        std::unordered_map<std::int32_t, std::int32_t> creative_slots_;
        terila::world::advancements::Progress advancement_progress_;
        bool advancement_screen_seen_ = false;
    };

} // namespace terila::network
