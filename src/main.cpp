#include <asio.hpp>
#include <csignal>
#ifdef _WIN32
#include <windows.h>
#endif
#include "log/logger.hpp"
#include "network/connection.hpp"
#include "network/weather_sync.hpp"
#include "data/block_light_loader.hpp"
#include "data/recipe_book.hpp"
#include "data/registry_data.hpp"
#include "data/registry_loader.hpp"
#include "config/server_config.hpp"
#include "config/server_files.hpp"
#include "config/runtime_config.hpp"
#include "world/worldgen/gpu/density_device.hpp"
#include "world/light_config.hpp"
#include "network/network_config.hpp"
#include "data/input_store.hpp"
#include "protocol/packet_ids_loader.hpp"
#include "protocol/uuid.hpp"
#include "entity/entity_table.hpp"
#include "entity/mob.hpp"
#include "entity/population.hpp"
#include "entity/experience_bottle.hpp"
#include "entity/villager_store.hpp"
#include "world/villages.hpp"
#include "world/block_world.hpp"
#include "world/falling_blocks.hpp"
#include "world/fluid_flow.hpp"
#include "world/redstone.hpp"
#include "world/chunk_jobs.hpp"
#include "world/world_clock.hpp"
#include "world/world_context.hpp"
#include "world/world_generator.hpp"
#include "version/features.hpp"
#include "version/mc_version.hpp"
#include "world/trf/persist_writer.hpp"
#include "world/trf/trf_store.hpp"
#include "commands/registry.hpp"
#include "permissions/op_store.hpp"
#include "server/plugin_runtime.hpp"
#include "data/json_dom.hpp"
#include <memory>
#include <optional>
#include <thread>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <iostream>
#include <random>
#include <functional>
#include <vector>
#include <string>
#include <unordered_set>
#include <unordered_map>

namespace fs = std::filesystem;

// The world directory lives next to the executable, so a build or a debug run never
// writes into the read-only input tree.
static fs::path executable_directory() {
#ifdef _WIN32
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        return fs::path(buffer).parent_path();
    }
#else
    std::error_code link_ec;
    const auto exe = fs::read_symlink("/proc/self/exe", link_ec);
    if (!link_ec) {
        return exe.parent_path();
    }
#endif
    return fs::current_path();
}

#ifndef TERILA_EMBEDDED_INPUT
static fs::path find_input_dir() {
    auto base = fs::current_path();
    while (true) {
        std::error_code ec;
        if (fs::exists(base / "input", ec) && !ec) return base;
        auto next = base.parent_path();
        if (next == base) return {};
        base = next;
    }
}
#endif

// The EULA is an agreement, not a config value: a first run writes eula=false and the server
// keeps its console open, so typing the agreement there rewrites the file instead of leaving
// the operator with nothing but an exit code.
static bool accept_eula_on_console(const fs::path& eula_path) {
    std::fputs("eula.txt says eula=false. Type 'eula=true' and press Enter to accept the "
        "Minecraft EULA (https://aka.ms/MinecraftEULA), or 'stop' to quit.\n> ", stdout);
    std::fflush(stdout);

    std::string line;
    while (std::getline(std::cin, line)) {
        std::string answer = line;
        answer.erase(answer.begin(), std::find_if(answer.begin(), answer.end(),
            [](unsigned char c) { return !std::isspace(c); }));
        answer.erase(std::find_if(answer.rbegin(), answer.rend(),
            [](unsigned char c) { return !std::isspace(c); }).base(), answer.end());
        for (char& c : answer) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }

        if (answer == "stop" || answer == "quit" || answer == "exit") {
            return false;
        }
        if (answer == "eula=true" || answer == "eula true" || answer == "eula=accept" ||
            answer == "eula accept" || answer == "accept" || answer == "yes") {
            if (!terila::config::write_eula_accepted(eula_path)) {
                std::fputs("cannot write eula.txt, the agreement was not saved\n", stderr);
                return false;
            }
            std::fputs("eula.txt now says eula=true\n", stdout);
            return true;
        }

        std::fputs("Type 'eula=true' to accept the Minecraft EULA or 'stop' to quit.\n> ",
            stdout);
        std::fflush(stdout);
    }
    // A console that closed without an answer is not an agreement.
    return false;
}

// Minimal GameApi for console-origin commands: the console has no entity, no position and no
// inventory, so most mutating operations return false. Commands that need an entity or a
// position already reject console origins (they check Origin.console), so this is safe.
// Player-facing output goes to stdout so the operator sees command results.
class ConsoleGameApi final : public terila::commands::GameApi {
public:
    explicit ConsoleGameApi(terila::network::PlayerHub& hub) : hub_(&hub) {}

    std::vector<terila::commands::Target> players() const override {
        std::vector<terila::commands::Target> out;
        if (hub_) {
            for (const auto& member : hub_->member_info()) {
                out.push_back(terila::commands::Target{ member.entity, member.name,
                    member.x, member.y, member.z, member.yaw, member.pitch });
            }
        }
        return out;
    }

    std::vector<terila::commands::Target> entities() const override { return players(); }

    bool give(std::int32_t, std::int32_t, std::int32_t,
        const terila::item::ComponentsPtr&) override {
        return false;
    }

    bool teleport(std::int32_t, double, double, double, float, float) override {
        return false;
    }

    bool set_gamemode(std::int32_t, int) override { return false; }
    int gamemode(std::int32_t) const override { return 0; }

    bool summon(std::string_view, double, double, double) override { return false; }
    bool summonable(std::string_view) const override { return false; }

    bool tell(std::int32_t, std::string_view text) override {
        std::fputs(text.data(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
        return true;
    }

    std::size_t broadcast(std::string_view text) override {
        std::fputs(text.data(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
        return 1;
    }

    bool kill(std::int32_t, std::string_view) override { return false; }
    bool damage(std::int32_t, float, std::string_view) override { return false; }

    bool stop_server() override {
        return hub_ != nullptr && hub_->request_stop();
    }

    bool kick(std::int32_t, std::string_view) override { return false; }

    std::int64_t game_time() const override { return 0; }
    std::int64_t time_of_day() const override { return 0; }
    bool night() const override { return false; }
    void set_time(std::int64_t) override {}
    void add_time(std::int64_t) override {}
    void sync_time() override {}

private:
    terila::network::PlayerHub* hub_;
};

int main() {
#ifdef TERILA_EMBEDDED_INPUT
    // The data travels in the binary, so there is no input/ directory to find; the executable's
    // own directory anchors server.properties, eula.txt and the world.
    const fs::path base = executable_directory();
#else
    const auto base = find_input_dir();
    if (base.empty()) {
        const std::string cwd = fs::current_path().string();
        std::fprintf(stderr, "input/ not found. cwd=%s\n", cwd.c_str());
        return 7;
    }
#endif

    // A first run has neither file. Write both instead of failing, and read eula.txt back:
    // eula=false keeps the world closed until the console accepts the agreement.
    const fs::path properties_path = base / "server.properties";
    const fs::path eula_path = base / "eula.txt";
    bool properties_created = false;
    bool eula_created = false;
    const bool config_files_written =
        terila::config::ensure_default_file(properties_path,
            terila::config::kDefaultProperties, &properties_created) &&
        terila::config::ensure_default_file(eula_path, terila::config::kDefaultEula,
            &eula_created);
    if (!config_files_written) {
        std::fprintf(stderr, "cannot write server.properties or eula.txt next to %s\n",
            base.string().c_str());
        return 7;
    }
    bool eula_ok = terila::config::eula_accepted(eula_path);

    terila::config::ServerConfig srv;
    terila::config::load(srv, properties_path.string());

    terila::log::Config cfg;
    if (auto lvl = terila::log::parse_level(srv.log_level)) cfg.min_level = *lvl;
    cfg.file_path = srv.log_file;
    if (srv.log_exit_level == "never") {
        cfg.exit_enabled = false;
        LOG_CRITICAL(Config, "log-exit-level=never: FATAL will not terminate the process — "
            "crashes may leave inconsistent state");
    }
    else if (auto exit_level = terila::log::parse_level(srv.log_exit_level)) {
        cfg.exit_on_level = *exit_level;
    }
    terila::log::init(cfg);

    LOG_INFO(Main, "server starting");
    if (const auto data = terila::entity::data::load_catalog(); !data.ok()) {
        LOG_WARN(Main, "mob data: {}", data.error);
    }
    else {
        LOG_INFO(Main, "mob data: {} types, {} goals, {} biomes read from the game data",
            data.mobs, data.goals, data.biomes);
    }
    if (properties_created) {
        LOG_INFO(Config, "server.properties was missing, wrote the defaults to {}",
            properties_path.string());
    }
    if (eula_created) {
        LOG_INFO(Config, "eula.txt was missing, wrote it with eula=false ({})",
            eula_path.string());
    }
    if (!eula_ok) {
        // The server stays up and asks, so the first run ends with a world instead of a wall.
        if (!accept_eula_on_console(eula_path)) {
            LOG_INFO(Config, "stopped without accepting the Minecraft EULA");
            terila::log::shutdown();
            return 0;
        }
        eula_ok = true;
        LOG_INFO(Config, "EULA accepted, starting the world");
    }
    LOG_DEBUG(Main, "config: bind={} port={} log_level={} log_exit_level={} online_mode={} network_encryption={} view_distance={} simulation_distance={} level_type={}",
        srv.bind_address, srv.port, srv.log_level, srv.log_exit_level, srv.online_mode,
        srv.network_encryption, srv.view_distance, srv.simulation_distance, srv.level_type);
    if (srv.log_exit_level != "never" && !terila::log::parse_level(srv.log_exit_level)) {
        LOG_WARN(Config, "unknown log-exit-level '{}', keeping fatal", srv.log_exit_level);
    }

    // How much of the machine the process may use is its own file: the chunk pool, the
    // chunk caches and the working set all read the same ceiling. The directory and the
    // file are created when they are missing and never rewritten afterwards.
    const fs::path configs_dir = base / "configs";
    const fs::path runtime_config_path = configs_dir / terila::config::kRuntimeConfigFile;
    terila::config::RuntimeConfig resources;
    fs::path resources_written;
    if (!terila::config::ensure_runtime_config(configs_dir, resources, &resources_written)) {
        LOG_CRITICAL(Config, "cannot prepare '{}'; the built-in resource limits apply",
            configs_dir.string());
    }
    else if (!resources_written.empty()) {
        LOG_INFO(Config, "wrote the default resource config to {}",
            resources_written.string());
    }
    terila::config::load_runtime_config(resources, runtime_config_path);
    LOG_INFO(Config, "resources: {} MiB ceiling, {} MiB reserve ({} MiB usable), {} workers",
        resources.max_memory_mb, resources.min_memory_mb, resources.usable_memory_mb(),
        resources.worker_threads());
    terila::world::worldgen::gpu::set_backend(
        resources.worldgen_backend == terila::config::WorldgenBackend::Gpu
            ? terila::world::worldgen::gpu::Backend::Gpu
            : (resources.worldgen_backend == terila::config::WorldgenBackend::Auto
                    ? terila::world::worldgen::gpu::Backend::Auto
                    : terila::world::worldgen::gpu::Backend::Cpu));
    LOG_INFO(Config, "worldgen backend: {} (density field)",
        terila::config::worldgen_backend_name(resources.worldgen_backend));
    terila::config::apply_worldgen_cache(resources,
        terila::world::worldgen::cache_config());
    terila::config::apply_light_cache(resources, terila::world::light_cache_config());
    terila::config::apply_network_config(resources, terila::network::network_config());
    LOG_DEBUG(Config, "light caches: rule-memo={} property-memo={}",
        resources.light_cache.rule_memo_slots, resources.light_cache.property_memo_slots);
    LOG_DEBUG(Config, "network: read-bytes={} chunks-per-batch={} group-bytes={} "
        "write-queue={} write-pool={} pending-saves={}",
        resources.network.max_read_bytes, resources.network.chunks_per_batch,
        resources.network.chunk_group_bytes, resources.network.max_write_queue,
        resources.network.max_write_pool, resources.network.max_pending_saves);
    LOG_DEBUG(Config, "worldgen caches: surface={} raw-biome={} block-biome={} "
        "carver-biome={} column-sets={} ore-quarter={} ore-height={} retain={} "
        "block-sample={} cell={} grid={} mask={} terrain={} climate={} depth-column={} "
        "structure-plan={} density-column={} dense-lattices={}",
        resources.worldgen_cache.surface_height_slots,
        resources.worldgen_cache.raw_biome_slots,
        resources.worldgen_cache.block_biome_slots,
        resources.worldgen_cache.carver_biome_slots,
        resources.worldgen_cache.column_sets,
        resources.worldgen_cache.ore_biome_quarter,
        resources.worldgen_cache.ore_height_slots,
        resources.worldgen_cache.retain_margin,
        resources.worldgen_cache.block_sample_slots,
        resources.worldgen_cache.cell_slots,
        resources.worldgen_cache.grid_slots,
        resources.worldgen_cache.mask_slots,
        resources.worldgen_cache.terrain_slots,
        resources.worldgen_cache.climate_slots,
        resources.worldgen_cache.depth_column_slots,
        resources.worldgen_cache.structure_plan_slots,
        resources.worldgen_cache.density_column_slots,
        resources.worldgen_cache.dense_lattices);

    terila::config::apply_memory_limits(resources);
    terila::world::ChunkJobs::set_thread_limit(resources.worker_threads());

    // The structure catalogs parse their JSON and build their index tables lazily on first
    // use; without this the first chunk a player streams pays that cost mid-join. The
    // tables sit behind function-local statics, so racing the first real lookup is safe.
    std::thread([] { terila::world::worldgen::prewarm_structures(); }).detach();

    if (srv.online_mode) {
        LOG_INFO(Main, "online mode: players are verified with the Mojang session server");
    }
    else if (srv.network_encryption) {
        LOG_INFO(Main, "network encryption: connections use AES/CFB8 with offline identities");
    }

    // level-type picks which generator the server streams.
    terila::world::WorldType world_type = terila::world::WorldType::Terrain;
    if (const auto parsed = terila::world::parse_world_type(srv.level_type)) {
        world_type = *parsed;
    }
    else {
        LOG_WARN(Main, "unknown level-type '{}', using normal", srv.level_type);
    }

#ifndef TERILA_EMBEDDED_INPUT
    // A build that carries its data has no directory to point at; everything goes through the
    // input store from here on.
    terila::data::input::mount((base / "input").string());
#endif
    LOG_INFO(Main, "input data: {}", terila::data::input::describe());

    if (!terila::protocol::load_packet_ids("packets/ids.json")) {
        LOG_FATAL(Protocol, "cannot load packet ids: packets/ids.json");
        return 7;
    }

    // The ids and every payload layout below them belong to one release. A dump from
    // another protocol would resolve to the wrong numbers, so it is refused instead of
    // starting a server that answers with packets its clients cannot read.
    if (const auto& source = terila::protocol::packet_id_source();
        !terila::version::matches_source(source.protocol)) {
        LOG_FATAL(Main, "input/ was extracted from {} (protocol {}), this build speaks {}",
            source.version.empty() ? "another release" : source.version, source.protocol,
            terila::version::label());
        return 7;
    }

    LOG_INFO(Main, "speaking Minecraft {}", terila::version::label());

    terila::data::RegistryData data;

    // Registry NBT payloads. The store lists them, so the same walk works against the
    // generated table and against a directory.
    static const std::string kNbtPrefix = "registries/nbt/";
    std::size_t registry_payloads = 0;
    for (const auto& file : terila::data::input::files_under(kNbtPrefix)) {
        if (file.size() <= kNbtPrefix.size() + 4 ||
            file.compare(file.size() - 4, 4, ".nbt") != 0) {
            continue;
        }
        std::string id = file.substr(kNbtPrefix.size(), file.size() - kNbtPrefix.size() - 4);
        const auto slash = id.find('/');
        if (slash != std::string::npos) id[slash] = ':';
        if (terila::data::load_binary(data.nbt_payloads[id], file)) {
            ++registry_payloads;
        }
    }
    if (registry_payloads == 0) {
        LOG_FATAL(Registry, "no registry payloads under {}", kNbtPrefix);
        return 7;
    }

    terila::data::load_binary(data.tag_payload, "tags/client_tags.bin");

    // Datapack registry filter
    {
        std::string index_text;
        if (!terila::data::input::read_text("registries/index.json", index_text)) {
            LOG_FATAL(Registry, "index.json not found in the input data");
            return 7;
        }
        terila::data::json::Document index_document;
        if (std::string index_error; !index_document.load_text(index_text, index_error)) {
            LOG_FATAL(Registry, "index.json is not valid JSON: {}", index_error);
            return 7;
        }
        const terila::data::json::Value idx{ index_document.root(), true };

        static const std::vector<std::string> keep = {
            "minecraft:worldgen/biome", "minecraft:painting_variant", "minecraft:damage_type",
            "minecraft:banner_pattern", "minecraft:enchantment", "minecraft:jukebox_song",
            "minecraft:decorated_pot_pattern", "minecraft:chat_type", "minecraft:trim_pattern",
            "minecraft:trim_material", "minecraft:wolf_variant", "minecraft:wolf_sound_variant",
            "minecraft:pig_variant", "minecraft:pig_sound_variant", "minecraft:frog_variant",
            "minecraft:cat_variant", "minecraft:cat_sound_variant", "minecraft:cow_sound_variant",
            "minecraft:cow_variant", "minecraft:chicken_sound_variant", "minecraft:chicken_variant",
            "minecraft:zombie_nautilus_variant", "minecraft:sulfur_cube_archetype", "minecraft:dimension_type",
            "minecraft:test_environment", "minecraft:test_instance", "minecraft:dialog",
            "minecraft:instrument", "minecraft:world_clock", "minecraft:timeline",
            "minecraft:block_transformer", "minecraft:worldgen/block_state_provider",
#ifdef TERILA_HAS_SYNCED_BLOCK_SOUND_SET
            "minecraft:block_sound_set",
#endif
#ifdef TERILA_HAS_SYNCED_DISPENSE_BEHAVIOR
            "minecraft:dispense_behavior",
#endif
        };
        for (const terila::data::json::Value entry : idx.at("index")) {
            if (entry.value("source", std::string()) != "datapack") continue;
            const auto id = entry.value("id", std::string());
            if (std::find(keep.begin(), keep.end(), id) != keep.end())
                data.datapack_registries.push_back(id);
        }
    }

    terila::data::load_binary(data.recipe_payload, "recipes/minecraft.nbt");
    terila::data::load_binary(data.loot_payload, "loot/minecraft.nbt");
    terila::data::load_binary(data.advancement_payload, "advancements/minecraft.nbt");
    terila::data::load_command_tree(data.command_tree_payload, "commands/tree.nbt");

    terila::data::load_blocks(data, "blocks/state_ids.json");
    // The light engine is fed the game's own block data, so a window, a slab or a tuft of
    // grass lets light through the way it does in the game.
    terila::data::load_block_light(data, "blocks/minecraft.json");
    // After the state ids: breaking is answered per state, not per block kind.
    terila::data::load_block_break_info(data, "blocks/minecraft.json");
    // The other half of "how long does this dig take": which tags a block is in, and how
    // fast each tool item works.
    terila::data::load_block_tags(data, "tags/blocks.json");
    terila::data::load_tool_rules(data, "items/minecraft.json");
    terila::data::load_biome_ids(data.biome_ids, "worldgen/biomes.json");
    terila::data::load_dimensions(data.overworld, "worldgen/dimensions.json");
    terila::data::load_entity_type_ids(data.entity_type_ids, "entities/minecraft.json");
    terila::data::load_entity_categories(data.entity_categories, "entities/minecraft.json");
    terila::data::load_item_ids(data.item_ids, "items/minecraft.json");
    // The advancement tree is read after the item ids, because an icon is carried as an id
    // and the pack names it.
    {
        std::string advancement_text;
        std::string item_tags_text;
        if (terila::data::input::read_text("advancements/minecraft.json", advancement_text) &&
            terila::data::input::read_text("tags/items.json", item_tags_text)) {
            data.advancements = std::make_shared<const terila::world::advancements::Tree>(
                terila::world::advancements::Tree::load(advancement_text, item_tags_text,
                    data.item_ids));
        }
        else {
            LOG_WARN(Registry, "advancement data is missing; no tree is sent to a client");
        }
    }
    terila::data::load_data_component_ids(data.component_ids,
        "registries/dump/minecraft/data_component_type.json");
    terila::data::load_data_component_ids(data.villager_type_ids,
        "registries/dump/minecraft/villager_type.json");
    terila::data::load_data_component_ids(data.villager_profession_ids,
        "registries/dump/minecraft/villager_profession.json");
    terila::data::load_command_argument_types(data.command_argument_types,
        "registries/dump/minecraft/command_argument_type.json");
    terila::data::load_command_argument_types(data.command_suggestion_types,
        "registries/dump/minecraft/command_suggestion_type.json");
    terila::data::load_mob_effect_ids(data.mob_effect_ids,
        "registries/dump/minecraft/mob_effect.json");
    terila::data::load_enchantment_ids(data.enchantment_ids,
        "registries/dump/minecraft/enchantment.json");

    if (data.block_state_ids.empty()) { LOG_FATAL(Data, "block_state_ids empty"); return 7; }
    if (data.biome_ids.empty()) { LOG_FATAL(Data, "biome_ids empty");       return 7; }
    if (data.entity_type_ids.empty()) {
        LOG_CRITICAL(Data, "entity_type_ids is empty — the mob subsystem is disabled");
    }

    LOG_DEBUG(Registry, "datapack registries: {}", data.datapack_registries.size());
    LOG_DEBUG(Registry, "registry payloads: {}", data.nbt_payloads.size());

    // The chunk cache is sized from the memory budget: one entry is a column's block array
    // plus its wire payload, so a view distance of sixteen fits instead of being evicted
    // and regenerated whenever the ring comes back around. The [cache] section can override
    // the byte ceiling and column count and turn LZ4 compression on or off.
    {
        const auto capacity = terila::config::chunk_cache_capacity(resources,
            data.overworld.height / 16);
        const auto cache_bytes = terila::config::chunk_cache_max_bytes(resources);
        const auto compression = resources.cache_compression ==
                terila::config::CacheCompression::Lz4
            ? terila::world::ChunkCacheCompression::Lz4
            : terila::world::ChunkCacheCompression::None;
        for (const auto kind : { terila::world::DimensionKind::Overworld,
                 terila::world::DimensionKind::Nether,
                 terila::world::DimensionKind::End }) {
            auto& cache = terila::world::WorldContext::shared().chunks(kind);
            cache.set_compression(compression);
            cache.set_capacity(capacity);
            cache.set_max_bytes(cache_bytes);
        }
        LOG_INFO(Config, "chunk cache: {} columns per dimension, {} MiB each, {} compression",
            capacity, cache_bytes / (1024 * 1024),
            terila::config::cache_compression_name(resources.cache_compression));
    }

    // The port is taken before the world is built: a server that answers a login only after
    // its terrain is ready looks dead to everyone who tries, and the game itself listens
    // first and prepares the spawn area afterwards. Work still runs on this thread, so a
    // client that connects now waits in the backlog instead of being refused.
    asio::io_context io;
    std::error_code ec;

    asio::ip::address bind_addr = asio::ip::make_address(srv.bind_address, ec);
    if (ec) {
        LOG_FATAL(Network, "invalid bind address '{}': {}", srv.bind_address, ec.message());
        return 7;
    }

    asio::ip::tcp::endpoint endpoint(bind_addr, srv.port);
    asio::ip::tcp::acceptor acceptor(io);

    acceptor.open(endpoint.protocol(), ec);
#ifndef _WIN32
    // On Windows SO_REUSEADDR lets a second process bind a port that is already listening,
    // so two servers would answer at once; there it stays off.
    if (!ec) acceptor.set_option(asio::ip::tcp::acceptor::reuse_address(true), ec);
#endif
    if (!ec) acceptor.bind(endpoint, ec);
    if (!ec) acceptor.listen(asio::socket_base::max_listen_connections, ec);

    if (ec) {
        LOG_FATAL(Network, "failed to bind to {}:{} — {}", srv.bind_address, srv.port, ec.message());
        return 7;
    }

    LOG_INFO(Network, "listening on {}:{}", srv.bind_address, srv.port);

    // One terrain generator decides where the ground is, so mobs stand on the surface
    // instead of the old flat layer.
    // The one generator of the overworld: the chunk workers and the connections read this
    // same object, so the spawn search and the streamed chunks can never disagree.
    terila::world::WorldGenerator& world_terrain =
        terila::world::WorldContext::shared().generator(terila::world::DimensionKind::Overworld);
    const auto resolve_block_id = [&data](std::string_view name) -> std::optional<std::int32_t> {
        const auto it = data.block_state_ids.find(name);
        return it == data.block_state_ids.end() ? std::nullopt
            : std::optional<std::int32_t>(it->second);
    };
    const auto resolve_biome_id = [&data](std::string_view name) -> std::optional<std::int32_t> {
        const auto it = data.biome_ids.find(name);
        return it == data.biome_ids.end() ? std::nullopt
            : std::optional<std::int32_t>(it->second);
    };
    // The seed belongs to the world: an explicit level-seed gets its own folder (so naming
    // another seed starts another world instead of streaming the old one), while a random
    // world keeps one folder and takes the seed drawn into its descriptor on first run.
    const auto explicit_seed = srv.random_seed()
        ? std::optional<std::uint32_t>{}
        : std::optional<std::uint32_t>{ srv.seed_value() };
    std::string world_name{ terila::world::world_type_name(world_type) };
    if (explicit_seed) {
        world_name += "-" + std::to_string(*explicit_seed);
    }
    const fs::path world_root = executable_directory() / "world" / world_name;
    auto world_identity = terila::world::trf::load_or_create_world(world_root, explicit_seed);
    if (!world_identity) {
        LOG_FATAL(Main, "cannot prepare the world directory '{}': {}", world_root.string(),
            world_identity.error().detail);
        return 7;
    }
    // Player files live in the world they belong to, beside the region directories.
    const fs::path players_root = world_root / "players";
    {
        std::error_code players_ec;
        fs::create_directories(players_root, players_ec);
        if (players_ec) {
            LOG_WARN(Main, "cannot create the player directory '{}': {}", players_root.string(),
                players_ec.message());
        }
    }
    // The permission store is the world's own: ops.json sits beside the player files,
    // and a world that cannot be read grants nobody.
    const fs::path ops_path = world_root / "ops.json";
    terila::permissions::OpStore ops = terila::permissions::OpStore::load(ops_path);
    const auto world_seed = static_cast<std::uint32_t>(world_identity->seed);
    if (!srv.random_seed() && world_seed != srv.seed_value()) {
        LOG_WARN(Main, "world keeps its own seed {}; level-seed {} applies to new worlds",
            world_seed, srv.seed_value());
    }

    // Structure palettes name a full block state, not just a block, so handing the generator
    // the variant table keeps stairs and slabs facing the way the template drew them.
    const terila::world::worldgen::StateTextResolver resolve_state_text = [&data](std::string_view text) {
        return terila::world::worldgen::template_state_id(text, data.block_states, data.block_state_ids);
    };
    // A structure piece may be laid down with a quarter turn, so the registry also hands the
    // generator the turned form of every state a template can hold.
    const terila::world::worldgen::StateRotator rotate_state =
        terila::world::worldgen::template_rotator(data);
    // The light engine is fed the game's own block data: every state says how much light it
    // emits, how much it takes away, and whether it has a collision box the spawner respects.
    terila::world::LightTable light_table;
    light_table.reserve(data.block_light.size());
    for (const auto& [state, info] : data.block_light) {
        light_table.emplace(state, terila::world::LightBlock{
            info.emission, info.dampening, info.sky_down });
    }
    if (!world_terrain.ready() &&
        !world_terrain.init(world_type, data.overworld.min_y, data.overworld.height / 16,
            world_seed, resolve_block_id, resolve_biome_id, resolve_state_text,
            terila::world::worldgen::DimensionKind::Overworld, rotate_state, &light_table)) {
        LOG_FATAL(Data, "{} world generator failed to initialise",
            terila::world::world_type_name(world_type));
        return 7;
    }

    // The spawn column is searched, not assumed: a fixed (8, 8) is whatever the seed puts
    // there, which on a mountainous seed is a peak the player has to jump down from.
    const auto spawn = world_terrain.spawn_point();
    const int spawn_surface = spawn.surface_y;
    // Where a joining player starts. /setworldspawn replaces this while the server runs,
    // so the accept path reads one shared value instead of a copy taken at boot.
    auto world_spawn = std::make_shared<terila::world::SpawnPoint>();
    world_spawn->x = spawn.x + 0.5;
    world_spawn->z = spawn.z + 0.5;
    world_spawn->y = static_cast<double>(spawn_surface + 1);
    // Rain and thunder belong to the world, so one value is shared by every connection
    // and by the command that changes it.
    auto weather = std::make_shared<terila::world::Weather>();
    LOG_INFO(Chunk, "{} world ready: seed {} (level-seed '{}'), spawn at ({}, {}) stands on y={}, sea level {}",
        terila::world::world_type_name(world_type), world_terrain.seed(),
        srv.random_seed() ? std::string("random") : srv.level_seed,
        spawn.x, spawn.z, spawn_surface, world_terrain.sea_level());

    terila::entity::MobManager mobs;
    // Mobs follow the terrain: every column reports its own surface, so nobody spawns in
    // the air or inside a hill and wandering herds walk over the landscape.
    mobs.set_ground(static_cast<double>(spawn_surface + 1));
    mobs.set_ground_resolver([&world_terrain](double x, double z) {
        return static_cast<double>(world_terrain.surface_height(
            static_cast<std::int32_t>(std::floor(x)),
            static_cast<std::int32_t>(std::floor(z))) + 1.0);
        });
    // No leash: a mob walks where its goals send it, and the natural spawner fills the
    // world around the players, so the population grows with the explored area.

    // The population a world starts with comes from the biome's own spawn list: weights,
    // pack sizes and the per-category caps are all in input/worldgen/biomes.json.
    mobs.set_entity_type_ids(&data.entity_type_ids);

    const auto configured_difficulty = terila::entity::difficulty_from(srv.difficulty);
    // Shared, because /difficulty changes the value the spawner and the mobs read while the
    // server is running.
    auto world_difficulty = std::make_shared<terila::entity::Difficulty>(
        configured_difficulty.value_or(terila::entity::Difficulty::Normal));
    // /defaultgamemode changes the mode a player joining the world starts in.
    auto default_gamemode = std::make_shared<int>(srv.gamemode);
    if (!configured_difficulty) {
        LOG_WARN(Config, "unknown difficulty '{}', using normal", srv.difficulty);
    }

    terila::entity::Population spawner;
    terila::entity::SpawnWorld spawn_world;
    spawn_world.biome_index = [&world_terrain](std::int32_t x, std::int32_t z) {
        return world_terrain.biome_at(x, z);
        };
    spawn_world.surface_y = [&world_terrain](std::int32_t x, std::int32_t z) {
        return world_terrain.surface_height(x, z) + 1;
        };
    spawn_world.is_water = [&world_terrain](std::int32_t x, std::int32_t z) {
        return world_terrain.surface_height(x, z) + 1 <= world_terrain.sea_level();
        };
    spawn_world.height_at = [&world_terrain](std::int32_t x, std::int32_t z) {
        return world_terrain.sky_top(x, z) + 1;
        };
    // The stored light of a column, read out of the chunk the clients already received. An
    // unloaded column reports -1, and the spawner skips it: the game never spawns in terrain
    // nobody holds either.
    const auto stored_light = [](std::int32_t x, std::int32_t y, std::int32_t z,
        terila::world::LightLayer layer) -> int {
        auto& cache = terila::world::WorldContext::shared().chunks();
        const auto* entry = cache.find(x >> 4, z >> 4);
        if (entry == nullptr) {
            return -1;
        }
        return entry->light_level(x, y, z, layer);
    };
    spawn_world.block_light = [stored_light](std::int32_t x, std::int32_t y, std::int32_t z) {
        return stored_light(x, y, z, terila::world::LightLayer::Block);
        };
    spawn_world.sky_light = [stored_light](std::int32_t x, std::int32_t y, std::int32_t z) {
        return stored_light(x, y, z, terila::world::LightLayer::Sky);
        };
    spawn_world.sea_level = world_terrain.sea_level();
    spawn_world.min_y = data.overworld.min_y;
    spawn_world.monster_spawn_light_min = data.overworld.monster_spawn_light_min;
    spawn_world.monster_spawn_light_max = data.overworld.monster_spawn_light_max;
    spawn_world.monster_spawn_block_light_limit = data.overworld.monster_spawn_block_light_limit;
    // SpawnPlacements asks three things of a position: is it empty, what is below it, and is
    // that surface the animals tag. The world generator answers with one classification.
    spawn_world.block_kind = [&world_terrain](std::int32_t x, std::int32_t y,
        std::int32_t z) { return world_terrain.block_kind_at(x, y, z); };
    // The box a mob would fill is tested against the states that actually collide, and the
    // animal rule against the game's own animals tag, not against a guessed block kind.
    std::unordered_set<std::int32_t> colliding_states;
    colliding_states.reserve(data.block_light.size());
    for (const auto& [state, info] : data.block_light) {
        if (info.collides) colliding_states.insert(state);
    }
    std::unordered_set<std::int32_t> animals_states;
    for (const auto& [name, variants] : data.block_states) {
        const auto tags = data.block_tags.find(name);
        if (tags == data.block_tags.end() ||
            tags->second.count("minecraft:animals_spawnable_on") == 0) {
            continue;
        }
        for (const auto& variant : variants) {
            animals_states.insert(variant.id);
        }
    }
    spawn_world.collides = [&world_terrain, &colliding_states](std::int32_t x, std::int32_t y,
        std::int32_t z) {
        return colliding_states.count(world_terrain.state_at(x, y, z)) != 0;
        };
    spawn_world.animals_spawnable = [&world_terrain, &animals_states](std::int32_t x,
        std::int32_t y, std::int32_t z) {
        return animals_states.count(world_terrain.state_at(x, y, z)) != 0;
        };
    LOG_DEBUG(Entity, "spawn world: {} colliding states, {} animal surfaces",
        colliding_states.size(), animals_states.size());

    // The village scan tables. A bed counts once, at its head half; the bell is the
    // meeting point; and each job-site block maps to the profession vanilla's PoiTypes
    // gives it, so a claimed site can name a career later.
    std::unordered_set<std::int32_t> village_bed_states;
    std::unordered_set<std::int32_t> village_bell_states;
    std::unordered_map<std::int32_t, std::string> village_job_sites;
    for (const auto& [name, variants] : data.block_states) {
        const auto tags = data.block_tags.find(name);
        const bool is_bed = tags != data.block_tags.end() &&
            tags->second.count("minecraft:beds") != 0;
        if (name == "minecraft:bell") {
            for (const auto& variant : variants) {
                village_bell_states.insert(variant.id);
            }
        }
        else if (is_bed) {
            for (const auto& variant : variants) {
                const auto part = variant.properties.find("part");
                if (part == variant.properties.end() || part->second == "head") {
                    village_bed_states.insert(variant.id);
                }
            }
        }
    }
    static const std::pair<std::string_view, std::string_view> job_site_blocks[] = {
        { "minecraft:blast_furnace", "minecraft:armorer" },
        { "minecraft:smoker", "minecraft:butcher" },
        { "minecraft:cartography_table", "minecraft:cartographer" },
        { "minecraft:brewing_stand", "minecraft:cleric" },
        { "minecraft:composter", "minecraft:farmer" },
        { "minecraft:barrel", "minecraft:fisherman" },
        { "minecraft:fletching_table", "minecraft:fletcher" },
        { "minecraft:cauldron", "minecraft:leatherworker" },
        { "minecraft:water_cauldron", "minecraft:leatherworker" },
        { "minecraft:lava_cauldron", "minecraft:leatherworker" },
        { "minecraft:powder_snow_cauldron", "minecraft:leatherworker" },
        { "minecraft:lectern", "minecraft:librarian" },
        { "minecraft:stonecutter", "minecraft:mason" },
        { "minecraft:loom", "minecraft:shepherd" },
        { "minecraft:smithing_table", "minecraft:toolsmith" },
        { "minecraft:grindstone", "minecraft:weaponsmith" },
    };
    for (const auto& [block, profession] : job_site_blocks) {
        const auto variants = data.block_states.find(std::string(block));
        if (variants == data.block_states.end()) {
            continue;
        }
        for (const auto& variant : variants->second) {
            village_job_sites[variant.id] = std::string(profession);
        }
    }
    const auto village_bed_count = village_bed_states.size();
    const auto village_bell_count = village_bell_states.size();
    const auto village_site_count = village_job_sites.size();
    terila::world::VillageBook::shared().configure(std::move(village_bed_states),
        std::move(village_job_sites), std::move(village_bell_states));
    LOG_DEBUG(Entity, "village scan: {} beds, {} bells, {} job-site states",
        village_bed_count, village_bell_count, village_site_count);

    spawner.set_world(spawn_world);
    spawner.set_spawn_point(spawn.x, spawn.z);
    spawner.set_difficulty(*world_difficulty);

    // Undead keep out of the sun: a column whose sky top is above the mob is shaded.
    mobs.set_shade_resolver([&world_terrain](double x, double y, double z) {
        return y < static_cast<double>(world_terrain.sky_top(
            static_cast<std::int32_t>(std::floor(x)),
            static_cast<std::int32_t>(std::floor(z))));
        });

    // Mobs that swim in the biome's water entries need to know when they are in it.
    mobs.set_water_resolver([&world_terrain](double x, double z) {
        return world_terrain.surface_height(
            static_cast<std::int32_t>(std::floor(x)),
            static_cast<std::int32_t>(std::floor(z))) + 1 <= world_terrain.sea_level();
        });

    // The world clock: twenty ticks a second, 24000 ticks a day. It drives the sky the
    // clients see and the monster rule of the natural spawner.
    auto clock = std::make_shared<terila::world::WorldClock>();
    clock->set_time_of_day(terila::world::WorldClock::kNoon);

    // The starting population is placed on the first tick that has a joined player, not
    // while the server boots: a mob only exists in a chunk somebody holds, which is what the
    // game does, and the light a spawn is tested against only exists once its chunk does.
    std::uint32_t population_rng = static_cast<std::uint32_t>(world_terrain.seed()) ^ 0x5EED5EEDu;
    std::mt19937 village_rng(static_cast<std::uint32_t>(world_terrain.seed()) ^ 0x71E1A9E5u);
    int village_claim_cooldown = 0;
    bool population_started = false;
    spawner.set_sky_darkening(clock->sky_darken_level());
    spawner.set_moon_brightness(clock->moon_brightness());

    // The villagers the last run saved are put back where they stood, careers intact;
    // everyone else the population spawns starts a fresh one.
    const fs::path villagers_file = world_root / "villagers.nbt";
    terila::entity::restore_villagers(mobs,
        terila::entity::read_villagers(villagers_file));

    // The village records the last run saved come back with their points of interest,
    // and every restored villager is counted towards the village it stands in so the
    // book does not top the settlement up with replacements for people it already has.
    const fs::path villages_file = world_root / "villages.nbt";
    auto& village_book = terila::world::VillageBook::shared();
    village_book.load(villages_file);
    for (const auto& mob : mobs.mobs()) {
        if (mob.is_villager && !mob.dead) {
            village_book.note_villager(mob.x, mob.z);
        }
    }
    if (village_book.village_count() > 0) {
        LOG_INFO(Entity, "{} villages restored", village_book.village_count());
    }

    // Items whose id doubles as a placeable block, e.g. minecraft:stone.
    std::unordered_map<std::int32_t, std::int32_t> item_block_state;
    for (const auto& entry : data.item_ids) {
        const auto block = data.block_state_ids.find(entry.first);
        if (block == data.block_state_ids.end()) continue;
        item_block_state[entry.second] = block->second;
    }
    // Redstone dust is the wire block under another name, so the name match above misses
    // it: without this the placement is refused and the client's predicted dust vanishes.
    if (const auto item = data.item_ids.find("minecraft:redstone");
        item != data.item_ids.end()) {
        if (const auto wire = data.block_state_ids.find("minecraft:redstone_wire");
            wire != data.block_state_ids.end()) {
            item_block_state[item->second] = wire->second;
        }
    }
    LOG_DEBUG(Data, "placeable block items: {}", item_block_state.size());

    // The reverse of the table above: which item a block state turns into when it is
    // broken or picked with the middle mouse button. Every variant of a block drops that
    // block's item, not only its default state.
    std::unordered_map<std::int32_t, std::int32_t> block_state_item;
    for (const auto& entry : item_block_state) {
        if (block_state_item.find(entry.second) == block_state_item.end()) {
            block_state_item[entry.second] = entry.first;
        }
    }
    for (const auto& [name, variants] : data.block_states) {
        const auto item = data.item_ids.find(name);
        if (item == data.item_ids.end()) {
            continue;
        }
        for (const auto& variant : variants) {
            block_state_item.try_emplace(variant.id, item->second);
        }
    }
    // The wire block is redstone_wire while its item is redstone, and a wall torch is a
    // separate block from the torch that placed it.
    const auto map_block_to_item = [&](std::string_view block_name,
        std::string_view item_name) {
        const auto block = data.block_states.find(block_name);
        const auto item = data.item_ids.find(item_name);
        if (block == data.block_states.end() || item == data.item_ids.end()) {
            return;
        }
        for (const auto& variant : block->second) {
            block_state_item.try_emplace(variant.id, item->second);
        }
    };
    map_block_to_item("minecraft:redstone_wire", "minecraft:redstone");
    map_block_to_item("minecraft:redstone_wall_torch", "minecraft:redstone_torch");

    std::int32_t item_entity_type = 0;
    if (const auto it = data.entity_type_ids.find("minecraft:item");
        it != data.entity_type_ids.end()) {
        item_entity_type = it->second;
    }
    else {
        LOG_CRITICAL(Entity, "minecraft:item is missing from the entity registry — block drops "
            "and the pickup chain are disabled");
    }

    terila::entity::ItemDropManager drops;

    // Bottles and orbs fly over the same ground the mobs walk on.
    terila::entity::ExperienceBottleManager bottles;
    bottles.set_ground_resolver([&world_terrain](double x, double z) {
        return static_cast<double>(world_terrain.surface_height(
            static_cast<std::int32_t>(std::floor(x)),
            static_cast<std::int32_t>(std::floor(z))) + 1.0);
        });

    terila::data::RecipeBook recipes;
    if (!recipes.load("recipes/minecraft.json", "tags/items.json",
            data.item_ids, data.block_state_ids)) {
        LOG_CRITICAL(Data, "recipes failed to load — crafting tables and furnaces stay closed");
    }

    // Blocks that open a window when used: 1 = crafting table, 2 = furnace. Every furnace
    // variant opens the menu, not only the default state.
    std::unordered_map<std::int32_t, std::int32_t> menu_blocks;
    for (const auto& entry : data.block_state_ids) {
        if (entry.first.rfind("minecraft:crafting_table", 0) == 0) {
            menu_blocks[entry.second] = 1;
        }
    }
    for (const auto& entry : data.block_states) {
        if (entry.first.rfind("minecraft:furnace", 0) != 0) continue;
        for (const auto& variant : entry.second) {
            menu_blocks[variant.id] = 2;
        }
    }

    // Furnace variants indexed [facing * 2 + lit]: 0 north, 1 south, 2 west, 3 east.
    std::array<std::int32_t, 8> furnace_states{};
    furnace_states.fill(-1);
    if (const auto furnace = data.block_states.find("minecraft:furnace");
        furnace != data.block_states.end()) {
        static const std::unordered_map<std::string, int> kFacing{
            { "north", 0 }, { "south", 1 }, { "west", 2 }, { "east", 3 }
        };
        for (const auto& variant : furnace->second) {
            const auto facing = variant.properties.find("facing");
            const auto lit = variant.properties.find("lit");
            if (facing == variant.properties.end() || lit == variant.properties.end()) continue;
            const auto index = kFacing.find(facing->second);
            if (index == kFacing.end()) continue;
            furnace_states[static_cast<std::size_t>(index->second * 2 +
                (lit->second == "true" ? 1 : 0))] = variant.id;
        }
    }
    const auto furnace_item = data.item_ids.find("minecraft:furnace");
    const std::int32_t furnace_item_id =
        furnace_item == data.item_ids.end() ? 0 : furnace_item->second;

    // The bucket trio: pouring a fluid or scooping a source turns one into the other.
    terila::network::FluidItems fluid_items;
    for (const auto& entry : data.item_ids) {
        if (entry.first == "minecraft:bucket") fluid_items.bucket = entry.second;
        else if (entry.first == "minecraft:water_bucket") fluid_items.water_bucket = entry.second;
        else if (entry.first == "minecraft:lava_bucket") fluid_items.lava_bucket = entry.second;
    }
    LOG_DEBUG(Data, "blocks with a window: {}, furnace variants: {}", menu_blocks.size(),
        std::count_if(furnace_states.begin(), furnace_states.end(),
            [](std::int32_t state) { return state >= 0; }));

    terila::world::BlockWorld world;

    // Block physics: sand, gravel and the concrete powders are not stable. The states that
    // fall are the vanilla FallingBlock kinds, and the states they fall through are the
    // game's own #minecraft:replaceable tag (air, water, lava, plants, fire, snow layers),
    // so neither list is guessed from a hard-coded set of ids.
    terila::world::FallingBlocks falling;
    {
        std::unordered_set<std::int32_t> falling_states;
        std::unordered_set<std::int32_t> passes_through;
        for (const auto& [name, variants] : data.block_states) {
            const bool falls = terila::world::is_falling_block(name);
            const auto tags = data.block_tags.find(name);
            const bool replaceable = tags != data.block_tags.end() &&
                tags->second.count("minecraft:replaceable") != 0;
            if (!falls && !replaceable) {
                continue;
            }
            for (const auto& variant : variants) {
                if (falls) falling_states.insert(variant.id);
                if (replaceable) passes_through.insert(variant.id);
            }
        }
        const auto falling_count = falling_states.size();
        const auto through_count = passes_through.size();
        falling.set_world(&world, resolve_block_id("minecraft:air").value_or(0),
            data.overworld.min_y, data.overworld.min_y + data.overworld.height - 1);
        falling.set_states(std::move(falling_states), std::move(passes_through));
        falling.set_state_at([&world, &world_terrain](const terila::world::BlockPos& pos) {
            return world_terrain.state_at(pos.x, pos.y, pos.z);
            });
        LOG_DEBUG(Chunk, "block physics: {} falling states, {} states they fall through",
            falling_count, through_count);
    }

    // Fluid physics: water and lava each carry their own levels. The state ids come from the
    // registry, so both fluids and their sixteen levels match whatever the data dump
    // carries instead of a guessed offset.
    // The water a hull floats in is the same water the fluid simulation was given.
    std::unordered_set<std::int32_t> water_states;

    terila::world::FluidFlow fluids;
    {
        const auto load_levels = [&data](std::string_view name,
            terila::world::FluidFlow::Fluid& out) {
            const auto block = data.block_states.find(name);
            if (block == data.block_states.end()) {
                return false;
            }
            for (const auto& variant : block->second) {
                int value = 0;
                const auto level = variant.properties.find("level");
                if (level != variant.properties.end()) {
                    try {
                        value = std::stoi(level->second);
                    }
                    catch (...) {
                        continue;
                    }
                }
                if (value >= 0 && value < terila::world::FluidFlow::kLevels) {
                    out.states[static_cast<std::size_t>(value)] = variant.id;
                }
            }
            return out.states[0] >= 0;
        };

        terila::world::FluidFlow::Fluid water;
        if (!load_levels("minecraft:water", water)) {
            LOG_CRITICAL(Chunk, "minecraft:water is missing from the registry - water physics "
                "stays off");
        }
        for (const auto state : water.states) {
            if (state >= 0) {
                water_states.insert(state);
            }
        }
        water.drop_off = 1;
        water.slope_find = 4;
        water.tick_delay = 5;
        water.source_conversion = true;
        fluids.set_fluid(terila::world::FluidFlow::Kind::Water, water);

        terila::world::FluidFlow::Fluid lava;
        if (!load_levels("minecraft:lava", lava)) {
            LOG_CRITICAL(Chunk, "minecraft:lava is missing from the registry - lava physics "
                "stays off");
        }
        // Overworld lava: two levels per block, three blocks of reach, thirty ticks a step.
        lava.drop_off = 2;
        lava.slope_find = 2;
        lava.tick_delay = 30;
        lava.source_conversion = false;
        fluids.set_fluid(terila::world::FluidFlow::Kind::Lava, lava);

        std::unordered_set<std::int32_t> replaceable;
        for (const auto& [name, variants] : data.block_states) {
            const auto tags = data.block_tags.find(name);
            if (tags == data.block_tags.end() ||
                tags->second.count("minecraft:washed_away_by_fluids") == 0) {
                continue;
            }
            for (const auto& variant : variants) {
                replaceable.insert(variant.id);
            }
        }
        const auto replaceable_count = replaceable.size();
        fluids.set_world(&world, resolve_block_id("minecraft:air").value_or(0),
            data.overworld.min_y, data.overworld.min_y + data.overworld.height - 1);
        fluids.set_replaceable(std::move(replaceable));
        fluids.set_solids(resolve_block_id("minecraft:obsidian").value_or(-1),
            resolve_block_id("minecraft:cobblestone").value_or(-1),
            resolve_block_id("minecraft:stone").value_or(-1));
        fluids.set_state_at([&world_terrain](const terila::world::BlockPos& pos) {
            return world_terrain.state_at(pos.x, pos.y, pos.z);
            });
        LOG_DEBUG(Chunk, "fluid physics: water level 0 is state {}, lava level 0 is state {}, "
            "{} states can hold fluid", water.states[0], lava.states[0], replaceable_count);
    }

    // Redstone: wire, its sources and the blocks that follow them. Every state table comes
    // from the registry, so a lever's faces, a repeater's four delays and a lamp's lit
    // state are exactly the ids the dump carries.
    terila::world::Redstone redstone;
    {
        // The engine keeps properties sorted so a variant key stays stable; the registry
        // hands them out hash-ordered, so each one is copied into the sorted map.
        const auto to_variant = [](const terila::data::BlockStateInfo& state) {
            terila::world::RedstoneVariant out;
            out.id = state.id;
            for (const auto& [name, value] : state.properties) {
                out.properties.emplace(name, value);
            }
            return out;
        };
        std::unordered_map<std::string, std::vector<terila::world::RedstoneVariant>> named;
        const auto collect = [&](std::string_view name) {
            const auto it = data.block_states.find(name);
            if (it == data.block_states.end()) {
                return;
            }
            auto& out = named[std::string(name)];
            out.reserve(it->second.size());
            for (const auto& variant : it->second) {
                out.push_back(to_variant(variant));
            }
        };
        for (const auto name : { "minecraft:redstone_wire", "minecraft:redstone_torch",
                 "minecraft:redstone_wall_torch", "minecraft:lever", "minecraft:repeater",
                 "minecraft:comparator", "minecraft:redstone_lamp",
                 "minecraft:redstone_block", "minecraft:piston", "minecraft:sticky_piston",
                 "minecraft:piston_head", "minecraft:observer", "minecraft:note_block",
                 "minecraft:daylight_detector", "minecraft:tripwire",
                 "minecraft:tripwire_hook", "minecraft:target" }) {
            collect(name);
        }

        std::vector<terila::world::RedstoneVariant> doors;
        std::vector<terila::world::RedstoneVariant> trapdoors;
        std::vector<terila::world::RedstoneVariant> gates;
        std::vector<terila::world::RedstoneVariant> buttons;
        std::vector<terila::world::RedstoneVariant> bulbs;
        const auto append = [&to_variant](std::vector<terila::world::RedstoneVariant>& out,
            const std::vector<terila::data::BlockStateInfo>& variants) {
            for (const auto& variant : variants) {
                out.push_back(to_variant(variant));
            }
        };
        for (const auto& [name, variants] : data.block_states) {
            if (name.ends_with("_trapdoor")) {
                append(trapdoors, variants);
            }
            else if (name.ends_with("_fence_gate")) {
                append(gates, variants);
            }
            else if (name.ends_with("_door")) {
                append(doors, variants);
            }
            else if (name.ends_with("_button")) {
                append(buttons, variants);
            }
            else if (name.ends_with("copper_bulb")) {
                append(bulbs, variants);
            }
        }

        const auto variants = [&](std::string_view name)
            -> const std::vector<terila::world::RedstoneVariant>& {
            static const std::vector<terila::world::RedstoneVariant> empty;
            const auto it = named.find(std::string(name));
            return it == named.end() ? empty : it->second;
        };

        terila::world::RedstoneStates states;
        states.wire = terila::world::build_wire_states(variants("minecraft:redstone_wire"));
        states.torch = terila::world::build_switch(variants("minecraft:redstone_torch"),
            "lit");
        states.wall_torch = terila::world::build_switch(
            variants("minecraft:redstone_wall_torch"), "lit");
        states.lever = terila::world::build_switch(variants("minecraft:lever"), "powered");
        states.button = terila::world::build_switch(buttons, "powered");
        states.repeater_powered = terila::world::build_switch(
            variants("minecraft:repeater"), "powered");
        states.repeater_locked = terila::world::build_switch(
            variants("minecraft:repeater"), "locked");
        states.repeater_facing = terila::world::build_facing(variants("minecraft:repeater"));
        states.repeater_delays = terila::world::build_delays(variants("minecraft:repeater"));
        states.comparator_powered = terila::world::build_switch(
            variants("minecraft:comparator"), "powered");
        states.comparator_mode = terila::world::build_modes(
            variants("minecraft:comparator"), "compare", "subtract");
        states.comparator_facing = terila::world::build_facing(
            variants("minecraft:comparator"));
        states.lamp = terila::world::build_switch(variants("minecraft:redstone_lamp"), "lit");
        states.door = terila::world::build_switch(doors, "open");
        states.door_powered = terila::world::build_switch(doors, "powered");
        states.door_upper = terila::world::build_upper_half(doors);
        states.trapdoor = terila::world::build_switch(trapdoors, "open");
        states.trapdoor_powered = terila::world::build_switch(trapdoors, "powered");
        states.gate = terila::world::build_switch(gates, "open");
        states.gate_powered = terila::world::build_switch(gates, "powered");
        states.pistons = terila::world::build_pistons(variants("minecraft:piston"),
            variants("minecraft:sticky_piston"), variants("minecraft:piston_head"));
        states.observer_powered = terila::world::build_switch(
            variants("minecraft:observer"), "powered");
        states.observer_facing = terila::world::build_facing(variants("minecraft:observer"));
        states.notes = terila::world::build_notes(variants("minecraft:note_block"));
        states.daylight = terila::world::build_daylight(
            variants("minecraft:daylight_detector"));
        states.tripwire = terila::world::build_tripwire(variants("minecraft:tripwire"));
        states.tripwire_hook = terila::world::build_tripwire_hook(
            variants("minecraft:tripwire_hook"));
        states.target = terila::world::build_plate_levels(variants("minecraft:target"));
        states.bulb_lit = terila::world::build_switch(bulbs, "lit");
        states.bulb_powered = terila::world::build_switch(bulbs, "powered");
        states.redstone_block = resolve_block_id("minecraft:redstone_block").value_or(-1);

        // Comparator analog readings that come from the block state alone: composter and
        // cauldron levels, cake bites and a lit copper bulb. Containers with storage stay on
        // the analog source callback.
        for (const auto& [name, variants] : data.block_states) {
            if (name.ends_with("copper_bulb")) {
                for (const auto& variant : variants) {
                    const auto lit = variant.properties.find(std::string("lit"));
                    if (lit != variant.properties.end() && lit->second == "true") {
                        states.analog[variant.id] = 15;
                    }
                }
                continue;
            }
            const char* property = nullptr;
            bool cake = false;
            if (name == "minecraft:composter" || name.ends_with("_cauldron")) {
                property = "level";
            }
            else if (name == "minecraft:cake") {
                property = "bites";
                cake = true;
            }
            if (property == nullptr) {
                continue;
            }
            for (const auto& variant : variants) {
                const auto entry = variant.properties.find(std::string(property));
                if (entry == variant.properties.end()) {
                    continue;
                }
                int value = 0;
                try {
                    value = std::stoi(entry->second);
                }
                catch (...) {
                    continue;
                }
                const int signal = cake ? (7 - value) * 2 : value;
                if (signal > 0) {
                    states.analog[variant.id] = signal > 15 ? 15 : signal;
                }
            }
        }

        // A plate reads the bodies that stand on it: a plain one is on or off, a weighted
        // one counts its load. Gold caps at fifteen and iron at a hundred and fifty, which
        // is what turns a count into a signal level.
        std::vector<terila::world::RedstoneVariant> plates;
        for (const auto& [name, variants] : data.block_states) {
            if (!name.ends_with("_pressure_plate")) {
                continue;
            }
            const bool weighted = name.find("weighted") != std::string::npos;
            const int weight = name.find("heavy_weighted") != std::string::npos ? 150 : 15;
            std::vector<terila::world::RedstoneVariant> block;
            for (const auto& variant : variants) {
                const auto mapped = to_variant(variant);
                block.push_back(mapped);
                plates.push_back(mapped);
                if (weighted) {
                    states.plate_max[variant.id] = weight;
                }
            }
            if (weighted) {
                states.weighted_plate.merge(terila::world::build_plate_levels(block));
            }
        }
        states.plate = terila::world::build_switch(plates, "powered");

        // A wooden button stays pressed one and a half seconds where a stone one holds
        // for one, so the hold comes from the game's own wooden button list.
        for (const auto& [name, variants] : data.block_states) {
            const auto tags = data.block_tags.find(name);
            if (tags == data.block_tags.end() ||
                tags->second.count("minecraft:wooden_buttons") == 0) {
                continue;
            }
            for (const auto& variant : variants) {
                states.button_ticks[variant.id] = 30;
            }
        }

        // Slime and honey hold the blocks around them when a piston moves one, but they
        // never hold each other, so the two kinds stay in separate tables.
        for (const auto& [name, variants] : data.block_states) {
            auto* held = name == "minecraft:slime_block" ? &states.slime
                : name == "minecraft:honey_block" ? &states.honey
                : nullptr;
            if (held == nullptr) {
                continue;
            }
            for (const auto& variant : variants) {
                held->insert(variant.id);
            }
        }

        // What a piston may never move, name by name, and what it may push into: air, the
        // fluids and whatever a fluid washes away.
        for (const auto name : { "minecraft:obsidian", "minecraft:crying_obsidian",
                 "minecraft:respawn_anchor", "minecraft:enchanting_table",
                 "minecraft:anvil", "minecraft:chipped_anvil", "minecraft:damaged_anvil",
                 "minecraft:beacon", "minecraft:bedrock", "minecraft:reinforced_deepslate",
                 "minecraft:ancient_debris", "minecraft:end_portal",
                 "minecraft:end_portal_frame", "minecraft:end_gateway", "minecraft:barrier",
                 "minecraft:command_block", "minecraft:chain_command_block",
                 "minecraft:repeating_command_block", "minecraft:jigsaw",
                 "minecraft:structure_block", "minecraft:moving_piston" }) {
            const auto block = data.block_states.find(name);
            if (block == data.block_states.end()) {
                continue;
            }
            for (const auto& variant : block->second) {
                states.immovable.insert(variant.id);
            }
        }
        states.replaceable.insert(resolve_block_id("minecraft:air").value_or(0));
        for (const auto state : water_states) {
            states.replaceable.insert(state);
        }
        for (const auto& [name, variants] : data.block_states) {
            const auto tags = data.block_tags.find(name);
            if (tags == data.block_tags.end() ||
                tags->second.count("minecraft:washed_away_by_fluids") == 0) {
                continue;
            }
            for (const auto& variant : variants) {
                states.replaceable.insert(variant.id);
            }
        }
        for (const auto& [state, light] : data.block_light) {
            if (light.collides) {
                states.solid.insert(state);
            }
        }
        // Blocks with a block entity never move under a piston, and redstone parts that
        // sit loose on a block break when a piston pushes into them.
        for (const auto& [state, info] : data.block_break_info) {
            if (info.has_block_entity) {
                states.block_entity.insert(state);
            }
        }
        for (const auto& [name, variants] : data.block_states) {
            const bool pops = name == "minecraft:redstone_wire" || name == "minecraft:lever" ||
                name == "minecraft:tripwire" || name == "minecraft:tripwire_hook" ||
                name.ends_with("_torch") || name.ends_with("_button") ||
                name.ends_with("_pressure_plate");
            if (!pops) {
                continue;
            }
            for (const auto& variant : variants) {
                states.popped.insert(variant.id);
            }
        }

        const auto fill_placement = [](const std::vector<terila::world::RedstoneVariant>& list,
            std::unordered_map<std::string, std::int32_t>& out) {
            for (const auto& variant : list) {
                out[terila::world::variant_key(variant.properties)] = variant.id;
            }
        };
        fill_placement(variants("minecraft:lever"), states.lever_place);
        fill_placement(buttons, states.button_place);
        fill_placement(variants("minecraft:repeater"), states.repeater_place);
        fill_placement(variants("minecraft:comparator"), states.comparator_place);
        fill_placement(variants("minecraft:piston"), states.piston_place);
        fill_placement(variants("minecraft:sticky_piston"), states.piston_place);
        fill_placement(variants("minecraft:observer"), states.observer_place);

        const auto attach = [&states](const std::vector<terila::world::RedstoneVariant>& list) {
            for (const auto& [id, dir] : terila::world::build_attachment(list)) {
                states.attachment[id] = dir;
            }
        };
        attach(variants("minecraft:lever"));
        attach(variants("minecraft:redstone_torch"));
        attach(variants("minecraft:redstone_wall_torch"));
        attach(buttons);

        const auto wire_count = states.wire.power.size();
        redstone.set_world(&world, resolve_block_id("minecraft:air").value_or(0),
            data.overworld.min_y, data.overworld.min_y + data.overworld.height - 1);
        redstone.set_state_at([&world_terrain](const terila::world::BlockPos& pos) {
            return world_terrain.state_at(pos.x, pos.y, pos.z);
            });
        redstone.set_states(std::move(states));
        LOG_DEBUG(Chunk, "redstone: {} wire states, {} levers, {} repeaters, {} doors, "
            "{} gates, {} pistons, {} observers", wire_count, redstone.states().lever.on.size(),
            redstone.states().repeater_powered.on.size(), redstone.states().door.on.size(),
            redstone.states().gate.on.size(), redstone.states().pistons.body.size(),
            redstone.states().observer_powered.on.size());
    }

    // A hull floats in that water and rests on the same surface the mobs walk on.
    terila::entity::BoatManager boats;
    boats.set_ground_resolver([&world_terrain](double x, double z) {
        return static_cast<double>(world_terrain.surface_height(
            static_cast<std::int32_t>(std::floor(x)),
            static_cast<std::int32_t>(std::floor(z))) + 1.0);
        });
    boats.set_water_resolver([&world, &world_terrain, &water_states](double x, double y,
        double z) {
        const terila::world::BlockPos pos{ static_cast<std::int32_t>(std::floor(x)),
            static_cast<std::int32_t>(std::floor(y)),
            static_cast<std::int32_t>(std::floor(z)) };
        const std::int32_t state = world.get(pos,
            world_terrain.state_at(pos.x, pos.y, pos.z));
        return water_states.count(state) != 0;
        });


    // TRF region files live beside the executable, one folder per generator so a flat world
    // never streams chunks a terrain run saved. The seed lives in the descriptor inside.
    const auto region_dir = terila::world::trf::default_region_directory(world_root);
    terila::world::trf::ChunkStore chunk_store(region_dir, *world_identity);
    // Every dimension owns its region files, under the names vanilla writes them to, so the
    // nether never reads a column the overworld saved at the same coordinates.
    terila::world::trf::ChunkStore nether_store(
        terila::world::trf::default_region_directory(world_root, "the_nether"),
        *world_identity);
    terila::world::trf::ChunkStore end_store(
        terila::world::trf::default_region_directory(world_root, "the_end"),
        *world_identity);
    const std::array<terila::world::trf::ChunkStore*, terila::world::kDimensionCount> chunk_stores{
        &chunk_store, &nether_store, &end_store };
    LOG_INFO(Main, "world directory: {}", world_root.string());
    LOG_DEBUG(Main, "region directory: {}", region_dir.string());

    // Plugins are optional and the gate never trusts the package: a folder without a
    // permission request is not a plugin, and a package without a grant stays disabled.
    terila::server::PluginRuntime plugins;
    plugins.load(executable_directory());
    // The plugin commands answer to the same operator list the server's own commands do:
    // the host resolves a sender's level from the world's ops.json before a plugin runs,
    // and refuses the line when the sender is below the level the command was registered
    // with. ops outlives the plugins here, so the host's pointer stays valid.
    plugins.set_op_store(&ops);

    // The operator's own view of the plugins: /plugins lists what the gate decided about
    // every package, and /plugins reload reads one again after a rebuild or a grant change,
    // so the server does not have to restart to pick either up.
    terila::commands::set_plugin_admin({
        [&plugins] { return plugins.report(); },
        [&plugins](std::string_view id) { return plugins.reload(id); },
        [&plugins](std::string_view id) { return plugins.stop(id); },
        [&plugins](std::string_view id) { return plugins.describe(id); } });

    std::vector<std::weak_ptr<terila::network::Connection>> players;

    // The simulation edits the overlay itself, so the tick loop collects the changed cells:
    // every player that holds the column is told at once, and the column is saved when the
    // cascade is over instead of once per moved cell.
    std::unordered_set<std::uint64_t> falling_dirty_chunks;
    int falling_dirty_ticks = 0;
    // Ticks left before the next natural spawn cycle; see the tick loop below.
    int spawn_cooldown = 0;
    // Ticks left before the next write of every player file. A session that ends in a crash or
    // a power cut then costs at most this much play instead of the whole session.
    constexpr int kAutosaveTicks = 60 * 20;
    int autosave_cooldown = kAutosaveTicks;
    falling.set_change_sink([&](const terila::world::BlockPos& pos, std::int32_t state) {
        for (const auto& player : players) {
            const auto conn = player.lock();
            // These simulations run on the overworld's cells, so a player in another
            // dimension would be shown a block that is not in the world he stands in.
            if (conn && conn->simulates_here()) {
                conn->send_world_block(pos, state);
            }
        }
        falling_dirty_chunks.insert(
            terila::world::BlockWorld::chunk_key(pos.x >> 4, pos.z >> 4));
        });

    fluids.set_change_sink([&](const terila::world::BlockPos& pos, std::int32_t state) {
        for (const auto& player : players) {
            const auto conn = player.lock();
            if (conn && conn->simulates_here()) {
                conn->send_world_block(pos, state);
            }
        }
        falling_dirty_chunks.insert(
            terila::world::BlockWorld::chunk_key(pos.x >> 4, pos.z >> 4));
        });

    // Redstone only ticks columns a player actually holds, like vanilla's ticking
    // chunks: without the gate a queued cell in an unloaded column reads generated
    // terrain and writes overlay entries nobody will ever read.
    redstone.set_resident([&players](std::int32_t cx, std::int32_t cz) {
        for (const auto& player : players) {
            const auto conn = player.lock();
            if (conn && conn->simulates_here() && conn->holds_chunk(cx, cz)) {
                return true;
            }
        }
        return false;
        });

    redstone.set_change_sink([&](const terila::world::BlockPos& pos, std::int32_t state) {
        for (const auto& player : players) {
            const auto conn = player.lock();
            if (conn && conn->simulates_here()) {
                conn->send_world_block(pos, state);
            }
        }
        falling_dirty_chunks.insert(
            terila::world::BlockWorld::chunk_key(pos.x >> 4, pos.z >> 4));
        });

    // A note block plays to every player standing in the overworld, centred on the block.
    redstone.set_sound_sink([&players](const terila::world::BlockPos& pos,
        const std::string& sound, float pitch) {
        for (const auto& player : players) {
            const auto conn = player.lock();
            if (conn && conn->simulates_here()) {
                conn->send_sound(sound, pos.x + 0.5, pos.y + 0.5, pos.z + 0.5, 3.0f,
                    pitch);
            }
        }
        });

    // One registry for the whole server: connections register themselves when
    // they join, which is what lets players see each other and the status
    // response report a real online count.
    auto player_hub = std::make_shared<terila::network::PlayerHub>();
    // /stop has to close the sockets itself: io.stop() alone would drop the edits still
    // queued in each connection and skip their final flush.
    player_hub->set_stop_requester([&io, &players]() {
        asio::post(io, [&io, &players]() {
            for (const auto& weak : players) {
                if (const auto connection = weak.lock()) {
                    // The goodbye is queued, and the close after it is what still
                    // flushes the edits this player made: a write already in flight
                    // keeps the socket open, and the loop is about to stop.
                    connection->shutdown("Server stopped");
                }
            }
            io.stop();
        });
        return true;
    });
    player_hub->set_view_distance(srv.view_distance);
    if (const auto it = data.entity_type_ids.find("minecraft:player"); it != data.entity_type_ids.end()) {
        player_hub->set_player_type_id(it->second);
    }

    plugins.attach(*player_hub, world);

    // /op, /deop and /ops read and write the world's permission store; the commands
    // module never includes it, so the server installs the four hooks once, the way
    // the plugin admin does.
    terila::commands::set_op_admin({
        [hub = player_hub](std::int32_t entity, std::string& uuid, std::string& name) -> bool {
            for (const auto& member : hub->member_info()) {
                if (member.entity == entity) {
                    uuid = terila::protocol::uuid_to_string(member.uuid);
                    name = member.name;
                    return true;
                }
            }
            return false;
        },
        [&ops](std::string_view uuid, std::string_view name,
               terila::commands::Capability level) {
            return ops.set(uuid, name, level);
        },
        [&ops](std::string_view uuid) { return ops.remove(uuid); },
        [&ops] {
            std::vector<terila::commands::OpEntry> out;
            for (const auto& entry : ops.entries()) {
                out.push_back(terila::commands::OpEntry{ entry.uuid, entry.name, entry.level });
            }
            return out;
        },
    });

    // Boat items put a hull in the world instead of a block. The chest variants are left out
    // for now: a boat with a chest wants a container this server does not open yet.
    std::unordered_map<std::int32_t, std::int32_t> boat_items;
    for (const auto& [name, item_id] : data.item_ids) {
        if (name.find("_boat") == std::string::npos &&
            name.find("_raft") == std::string::npos) {
            continue;
        }
        if (name.find("chest") != std::string::npos) {
            continue;
        }
        const auto entity = data.entity_type_ids.find(name);
        if (entity == data.entity_type_ids.end()) {
            continue;
        }
        boat_items[item_id] = entity->second;
    }
    LOG_DEBUG(Data, "boat items: {}", boat_items.size());

    // Mobs use 1..N, so player entities start well above them.
    std::int32_t next_player_entity_id = 1000;

    auto do_accept = [&](auto&& self) -> void {
        acceptor.async_accept(
            [&acceptor, &data, &mobs, &world, &falling, &fluids, &redstone, &item_block_state, &block_state_item, &drops, &bottles, &boats, &boat_items, &item_entity_type, &recipes, &menu_blocks, &furnace_states, furnace_item_id, fluid_items, world_type, world_seed, world_spawn, &srv, &players, &player_hub, &chunk_stores, &next_player_entity_id, &world_terrain, players_root, &ops, clock, &world_difficulty, &default_gamemode, weather, self](const asio::error_code& error, asio::ip::tcp::socket socket) {
                if (error) {
                    LOG_ERROR(Network, "accept failed: {} ({})", error.message(), error.value());
                    self(self);
                    return;
                }
                asio::error_code ep_ec;
                auto remote_ep = socket.remote_endpoint(ep_ec);
                if (!ep_ec) {
                    LOG_DEBUG(Network, "new connection from {}:{}", remote_ep.address().to_string(), remote_ep.port());
                }
                auto conn = std::make_shared<terila::network::Connection>(std::move(socket), data, mobs,
                    world, falling, fluids, redstone, item_block_state, player_hub, chunk_stores, &drops, &bottles, &boats, boat_items, block_state_item,
                    item_entity_type, &recipes, menu_blocks, furnace_states, furnace_item_id,
                    fluid_items, world_seed, world_type, world_spawn, weather,
                    srv.view_distance,
                    srv.simulation_distance, static_cast<int>(srv.max_players),
                    next_player_entity_id++, *default_gamemode, world_difficulty,
                    default_gamemode, srv.hardcore, clock, world_terrain.sea_level(),
                    players_root, &ops, srv.online_mode, srv.network_encryption);
                conn->start();
                players.push_back(conn);
                self(self);
            }
        );
        };

    do_accept(do_accept);

    // A tick that runs past its own 50 ms slot is what holds every player's packets, so a
    // slow one is reported; the report is throttled because a bad second would otherwise
    // bury the console in the same line.
    constexpr auto kSlowTickThreshold = std::chrono::milliseconds(20);
    auto last_slow_tick_report = std::chrono::steady_clock::time_point{};

    asio::steady_timer tick_timer(io);
    std::function<void()> schedule_tick = [&]() {
        tick_timer.expires_after(std::chrono::milliseconds(50));
        tick_timer.async_wait([&](const asio::error_code& error) {
            if (error) {
                return;
            }

            const auto tick_started = std::chrono::steady_clock::now();

            // One game tick per loop pass, the same twenty a second the client expects.
            clock->tick();
            // A plugin's timer is measured in those same ticks, so it is moved with the clock.
            plugins.tick();
            if (weather->tick()) {
                for (const auto& packet : terila::network::weather_packets(*weather)) {
                    player_hub->broadcast(packet);
                }
            }

            std::vector<terila::entity::PlayerPos> player_positions;
            player_positions.reserve(players.size());
            bool streaming = false;
            for (const auto& player : players) {
                if (const auto conn = player.lock()) {
                    if (conn->joined() && conn->chunks_streaming()) {
                        streaming = true;
                    }
                    // A dead player is not a target: the mobs lose interest until the
                    // respawn button puts them back in the world. The mobs, the drops and
                    // the fluid simulation are the overworld's, so a player standing in
                    // another dimension takes no part in them.
                    if (conn->joined() && !conn->dead() &&
                        conn->dimension() == terila::world::DimensionKind::Overworld) {
                        player_positions.push_back(conn->player_position());
                    }
                }
            }

            // The spawner samples the terrain around every player and a single column costs
            // real noise work, so it runs ten times a second instead of every tick, and not
            // at all while a player is still receiving a burst of chunks: the io thread
            // belongs to the stream until the view distance is in.
            spawner.set_sky_darkening(clock->sky_darken_level());
            spawner.set_game_time(clock->game_time);
            spawner.set_moon_brightness(clock->moon_brightness());
            if (!population_started && !player_positions.empty() && !streaming) {
                population_started = true;
                const auto& first = player_positions.front();
                const std::size_t spawned = spawner.initial(mobs, player_positions, 96.0,
                    population_rng, clock->night());
                LOG_INFO(Entity, "spawned {} mobs around ({}, {}), each from the spawn list "
                    "of its own biome", spawned, static_cast<std::int32_t>(std::floor(first.x)),
                    static_cast<std::int32_t>(std::floor(first.z)));
                if (spawned == 0) {
                    LOG_WARN(Entity, "the biome spawn list produced nothing near the first "
                        "player — check the entity registry and the loaded chunks");
                }
            }
            if (!streaming && spawn_cooldown == 0) {
                spawner.tick(mobs, player_positions, clock->night(), mobs.rng());
                spawn_cooldown = 10;
            }
            else if (spawn_cooldown > 0) {
                --spawn_cooldown;
            }
            spawner.set_difficulty(*world_difficulty);
            mobs.tick(player_positions, *world_difficulty, clock->night(), clock->game_time);

            // A village tops itself up while a player is near: the book queues spawn
            // positions and each becomes a persistent villager carrying its village id,
            // so homes, meetings and careers all have a settlement to hang off.
            village_book.top_up([&player_positions](double x, double z) {
                for (const auto& player : player_positions) {
                    const double dx = player.x - x;
                    const double dz = player.z - z;
                    if (dx * dx + dz * dz <= 25600.0) { // 160 blocks
                        return true;
                    }
                }
                return false;
            }, village_rng);
            for (const auto& spot : village_book.take_spawn_requests()) {
                mobs.spawn("minecraft:villager", spot.x, spot.z, false, true, spot.village);
            }

            // A dead villager's job sites go back to the village the tick it dies; the
            // corpse only lives ~20 ticks, too few to wait for the claim pass below.
            for (auto& mob : mobs.mobs()) {
                if (mob.dead && mob.is_villager) {
                    village_book.release_claims(mob.uuid);
                }
            }

            // Homes, meetings and careers are claimed, not rolled: once a second every
            // villager in a village takes the anchors its schedule walks between — the
            // nearest free bed, the bell, and for the unemployed a free workstation that
            // names its new profession.
            if (++village_claim_cooldown >= 20) {
                village_claim_cooldown = 0;
                for (auto& mob : mobs.mobs()) {
                    if (!mob.is_villager || mob.dead) {
                        continue;
                    }
                    std::optional<terila::world::VillageInfo> village;
                    if (mob.villager.village_id >= 0) {
                        village = village_book.village_by_id(mob.villager.village_id);
                    }
                    if (!village) {
                        village = village_book.village_near(mob.x, mob.z, 160.0);
                    }
                    if (!village) {
                        continue;
                    }

                    if (!mob.villager.has_meet && village->has_meeting_point) {
                        mob.villager.meet_x = village->meeting.x;
                        mob.villager.meet_y = village->meeting.y;
                        mob.villager.meet_z = village->meeting.z;
                        mob.villager.has_meet = true;
                    }
                    if (!mob.villager.has_home) {
                        if (const auto bed = village_book.claim_bed(
                                village->id, mob.x, mob.z, mob.uuid)) {
                            mob.villager.home_x = bed->x;
                            mob.villager.home_y = bed->y;
                            mob.villager.home_z = bed->z;
                            mob.villager.has_home = true;
                        }
                    }
                    if (mob.baby) {
                        continue; // children do not work
                    }
                    if (mob.villager.profession == "minecraft:none") {
                        if (const auto claim = village_book.claim_job_site(
                                village->id, mob.x, mob.z, mob.uuid)) {
                            const auto fresh = terila::entity::create(
                                claim->profession, mobs.rng());
                            mob.villager.profession = fresh.profession;
                            mob.villager.offers = fresh.offers;
                            mob.villager.work_x = claim->pos.x;
                            mob.villager.work_y = claim->pos.y;
                            mob.villager.work_z = claim->pos.z;
                            mob.villager.has_work = true;
                            LOG_DEBUG(Entity,
                                "villager {} claimed {} in village {}",
                                mob.id, claim->profession, village->id);
                        }
                    }
                    else if (!mob.villager.has_work) {
                        // A villager that arrived with a career — a restored save, a
                        // summon — still needs the workstation its profession names.
                        if (const auto claim = village_book.claim_job_site(
                                village->id, mob.x, mob.z, mob.uuid,
                                mob.villager.profession)) {
                            mob.villager.work_x = claim->pos.x;
                            mob.villager.work_y = claim->pos.y;
                            mob.villager.work_z = claim->pos.z;
                            mob.villager.has_work = true;
                        }
                    }
                }
            }

            // The mobs that landed a hit this tick: only the owning connection can take the
            // damage, so the hub routes it by entity id.
            if (player_hub) {
                for (const auto& hit : mobs.hits()) {
                    player_hub->damage_player(hit.player, static_cast<float>(hit.damage),
                        hit.attacker);
                }
            }

            drops.tick(player_positions);
            bottles.tick(player_positions);
            boats.tick(player_positions);

            falling.tick();
            fluids.tick();
            std::vector<terila::world::EntityPos> bodies;
            bodies.reserve(player_positions.size());
            for (const auto& position : player_positions) {
                bodies.push_back({ position.x, position.y, position.z });
            }
            redstone.set_time_of_day(clock->time_of_day);
            redstone.tick(bodies);
            if (!falling_dirty_chunks.empty()) {
                ++falling_dirty_ticks;
                // Re-encoding a column re-lights it and generates its neighbours, so the
                // save waits for the end of the cascade (or a second of continuous falling)
                // and then writes every touched column once.
                if ((falling.pending() == 0 && fluids.pending() == 0 &&
                        redstone.pending() == 0) ||
                    falling_dirty_ticks >= 20) {
                    // The keys belong to the overworld, so only a connection standing
                    // there can write them; one in another dimension would address its own
                    // region store with overworld coordinates.
                    for (const auto& player : players) {
                        const auto conn = player.lock();
                        if (!conn || !conn->simulates_here()) {
                            continue;
                        }
                        for (const auto chunk : falling_dirty_chunks) {
                            conn->persist_chunk_edits_soon(
                                static_cast<std::int32_t>(chunk >> 32),
                                static_cast<std::int32_t>(chunk & 0xFFFFFFFFu));
                        }
                        break;
                    }
                    falling_dirty_chunks.clear();
                    falling_dirty_ticks = 0;
                }
            }

            for (auto it = players.begin(); it != players.end();) {
                if (const auto conn = it->lock()) {
                    conn->tick_entities();
                    conn->tick_chunks();
                    conn->tick_time();
                    // Region writes block the io thread for everyone, so a connection
                    // drains a handful per tick instead of a whole burst, and reports what
                    // that cost to the debug log.
                    conn->tick_persist(8);
                    ++it;
                }
                else {
                    it = players.erase(it);
                }
            }

            // The player files are small and the io thread is already writing chunk columns,
            // so one autosave a minute is cheap enough to be worth the data it keeps.
            if (autosave_cooldown == 0) {
                autosave_cooldown = kAutosaveTicks;
                std::size_t autosaved = 0;
                for (const auto& player : players) {
                    if (const auto conn = player.lock()) {
                        if (conn->joined() && conn->save_player()) {
                            ++autosaved;
                        }
                    }
                }
                if (autosaved > 0) {
                    LOG_DEBUG(Network, "autosaved {} player files", autosaved);
                }
            }
            else {
                --autosave_cooldown;
            }

            const auto tick_elapsed = std::chrono::steady_clock::now() - tick_started;
            if (tick_elapsed > kSlowTickThreshold &&
                (last_slow_tick_report.time_since_epoch().count() == 0 ||
                    tick_started - last_slow_tick_report >= std::chrono::seconds(1))) {
                last_slow_tick_report = tick_started;
                LOG_WARN(Main, "tick took {:.1f} ms, over the {} ms budget",
                    std::chrono::duration<double, std::milli>(tick_elapsed).count(),
                    kSlowTickThreshold.count());
            }

            schedule_tick();
        });
        };

    // Without a handler, Ctrl+C kills the process before the log and the
    // connections get a chance to shut down.
    asio::signal_set signals(io, SIGINT, SIGTERM);
    signals.async_wait([&](const asio::error_code& error, int) {
        if (error) {
            return;
        }
        LOG_INFO(Network, "shutdown requested, stopping");
        io.stop();
    });

    // The console reads stdin on a separate thread and posts each line as a command with an
    // Owner console origin. Console EOF does not stop the server: the thread simply exits and
    // io.run() keeps running until a signal or /stop stops it.
    auto console_registry = std::make_shared<terila::commands::Registry>(data,
        terila::item::ComponentIds{});
    console_registry->install_all();
    ConsoleGameApi console_api(*player_hub);
    std::thread console_thread([&io, &console_registry, &console_api]() {
        std::string line;
        while (std::getline(std::cin, line)) {
            if (line.empty()) {
                continue;
            }
            asio::post(io, [&console_registry, &console_api, line]() {
                terila::commands::Origin origin;
                origin.entity = 0;
                origin.name = "Console";
                origin.console = true;
                origin.capability = terila::commands::Capability::Owner;
                origin.reply = [](std::string_view text) {
                    std::fputs(text.data(), stdout);
                    std::fputc('\n', stdout);
                    std::fflush(stdout);
                };
                origin.game = &console_api;
                terila::commands::RunScope scope;
                console_registry->run(origin, line, scope);
            });
        }
    });

    schedule_tick();
    io.run();

    console_thread.join();

    // Each connection is owned by the read operation it was waiting on when the loop
    // stopped. Closing the sockets and running the completions already queued releases
    // every connection here, while the context and the world still exist; leaving that to
    // the context's destructor closes sockets and timers against services that are already
    // shutting down, which is an access violation on the way out.
    io.restart();
    for (const auto& weak : players) {
        if (const auto connection = weak.lock()) {
            connection->shutdown("Server stopped");
        }
    }
    for (int round = 0; round < 4 && io.poll() > 0; ++round) {
    }
    players.clear();

    // Plugin instances hold engine stores and wasm memory, so they are released while the
    // log still writes.
    plugins.unload();

    // Every column the writer still holds is written before the metadata is flushed and the
    // stores go away with this function's locals.
    terila::world::trf::PersistWriter::shared().stop();

    for (auto* store : chunk_stores) {
        if (auto flushed = store->flush(); !flushed) {
            LOG_WARN(Main, "flushing region metadata failed: {}", flushed.error().detail);
        }
    }

    // The villager file is written with the chunks: a traded career survives the restart
    // the same way an edited column does.
    if (!terila::entity::write_villagers(villagers_file, mobs)) {
        LOG_WARN(Main, "villager state was not saved to '{}'", villagers_file.string());
    }
    if (!village_book.save(villages_file)) {
        LOG_WARN(Main, "village data was not saved to '{}'", villages_file.string());
    }

    terila::log::shutdown();
    return 0;
}
