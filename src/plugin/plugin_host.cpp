#include "plugin/guest_abi.hpp"
#include "plugin/host_state.hpp"
#include "plugin/plugin_host.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "log/logger.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

// The runtime is loaded at run time, exactly like the worldgen device's OpenCL loader, so a
// build without the C API header still starts and still enforces the gate. Only when the
// spike/host is compiled with TERILA_HAVE_WASMTIME is there a wasm side at all.
#if defined(TERILA_HAVE_WASMTIME)
#include <wasmtime.h>
#endif

namespace terila::plugin {

    namespace {

        constexpr const char* kManifestFile = "plugin.json";
        constexpr const char* kRequestFile = "permissions.json";
        // The operator's stops, kept next to the pack directory so a restart reads the same
        // answer instead of starting a package that misbehaved.
        constexpr const char* kStateFile = "plugins-state.json";
        constexpr const char* kStoppedStatus = "disabled: an operator stopped it";

        bool read_json(const std::filesystem::path& path, nlohmann::json& out,
            std::string& error) {
            std::ifstream in(path, std::ios::binary);
            if (!in) {
                error = "cannot be read";
                return false;
            }
            try {
                in >> out;
            }
            catch (const std::exception& failure) {
                error = failure.what();
                return false;
            }
            if (out.is_discarded()) {
                error = "is not valid JSON";
                return false;
            }
            return true;
        }

        std::string refused(const Problem& problem) {
            return "refused: " + problem.text();
        }

        // The one line both the list and the detail view open with, so the same package never
        // reads two different ways.
        std::string headline(const Plugin& plugin) {
            const std::string head = plugin.manifest.id + " " + plugin.manifest.version;
            if (plugin.enabled) {
                return head + ": enabled with " +
                    std::to_string(plugin.effective.size()) + " capabilities";
            }
            return head + ": " + plugin.status;
        }

        std::string joined(const std::vector<std::string>& values) {
            std::string text;
            for (const std::string& value : values) {
                if (!text.empty()) text += ", ";
                text += value;
            }
            return text.empty() ? std::string("nothing") : text;
        }

    } // namespace

    using namespace internal;

    PluginHost& PluginHost::instance() {
        static PluginHost host;
        return host;
    }

    void PluginHost::set_chat_sink(std::function<bool(std::int32_t, std::string_view)> sink) {
        chat_sink() = std::move(sink);
    }

    void PluginHost::set_world_write(WorldWrite sink) {
        world_write() = std::move(sink);
    }

    void PluginHost::set_world_source(WorldSource source) {
        world_source() = std::move(source);
    }

    void PluginHost::set_player_source(PlayerSource source) {
        player_source() = std::move(source);
    }

    std::vector<std::string> PluginHost::commands() const {
        // Only what a running plugin registered: an entry whose plugin is not enabled any more
        // names a command nothing would answer.
        std::vector<std::string> names;
        for (const auto& entry : registered_commands()) {
            const bool live = std::any_of(plugins_.begin(), plugins_.end(),
                [&entry](const Plugin& plugin) {
                    return plugin.enabled && plugin.manifest.id == entry.first;
                });
            if (!live) continue;
            if (std::find(names.begin(), names.end(), entry.second) == names.end()) {
                names.push_back(entry.second);
            }
        }
        return names;
    }

    void PluginHost::set_gui_sinks(GuiOpen open, GuiSet set, GuiClose close) {
        gui_open_sink() = std::move(open);
        gui_set_sink() = std::move(set);
        gui_close_sink() = std::move(close);
    }

    void PluginHost::set_player_kick(PlayerKick sink) {
        kick_sink() = std::move(sink);
    }

    void PluginHost::set_player_teleport(PlayerTeleport sink) {
        teleport_sink() = std::move(sink);
    }

    void PluginHost::release(std::string_view id) {
#if defined(TERILA_HAVE_WASMTIME)
        const auto found = slots().find(std::string(id));
        if (found != slots().end()) {
            close_store(found->second.store);
            slots().erase(found);
        }
#endif
        auto& registry = registered_commands();
        registry.erase(std::remove_if(registry.begin(), registry.end(),
                           [id](const auto& entry) { return entry.first == id; }),
            registry.end());
        auto& windows = open_guis();
        for (auto it = windows.begin(); it != windows.end();) {
            if (it->second.plugin == id) {
                it = windows.erase(it);
            }
            else {
                ++it;
            }
        }
        packet_watches().erase(std::string(id));
        packet_vetoes().erase(std::string(id));
        plugin_timers().erase(std::string(id));
        // The store goes with the instance: a plugin that is released mid-run still keeps
        // what it wrote before it trapped out, and a reload reads it back from the file.
        close_storage(id);
    }

    void PluginHost::disable(std::string_view id, std::int32_t traps) {
        release(id);
        for (Plugin& plugin : plugins_) {
            if (plugin.manifest.id != id) continue;
            plugin.enabled = false;
            plugin.status = "disabled: it trapped " + std::to_string(traps) + " times";
        }
        LOG_WARN(Plugin, "{} was disabled after {} traps", id, traps);
    }

    bool PluginHost::reload(std::string_view id) {
        const auto found = std::find_if(plugins_.begin(), plugins_.end(),
            [id](const Plugin& plugin) { return plugin.manifest.id == id; });
        if (found == plugins_.end()) {
            return false;
        }

        // The directory is the package's own: it is where the manifest, the request and the
        // module are read from again, so a reload never guesses a path.
        const auto directory = found->directory;
        release(id);
        plugins_.erase(found);
        // Asking for a package by id is the operator saying they want it back, which is also
        // the answer the next start reads.
        forget_stopped(id);
        load_one(directory, grants_);
        LOG_INFO(Plugin, "{} was read again from {}", id, directory.string());
        return true;
    }

    bool PluginHost::reload_all() {
        if (packs_.empty()) {
            return false;
        }
        load_all(packs_, grants_, data_);
        LOG_INFO(Plugin, "every package was read again from {}", packs_.string());
        return true;
    }

    bool PluginHost::stop(std::string_view id) {
        const auto found = std::find_if(plugins_.begin(), plugins_.end(),
            [id](const Plugin& plugin) { return plugin.manifest.id == id; });
        if (found == plugins_.end()) {
            return false;
        }

        // Releasing first means nothing of the stopped plugin is called again: its instance,
        // its windows, its commands and its timers are gone before the status says so.
        release(id);
        found->enabled = false;
        found->status = kStoppedStatus;
        remember_stopped(id);
        LOG_WARN(Plugin, "{} was stopped by an operator", id);
        return true;
    }

    bool PluginHost::is_stopped(std::string_view id) const {
        const std::string wanted(id);
        return std::find(stopped_.begin(), stopped_.end(), wanted) != stopped_.end();
    }

    void PluginHost::read_stopped() {
        stopped_.clear();
        if (state_.empty()) return;
        std::error_code ec;
        // No file is the ordinary case: nothing was ever stopped on this server.
        if (!std::filesystem::is_regular_file(state_, ec)) return;

        nlohmann::json document;
        std::string error;
        if (!read_json(state_, document, error)) {
            // A file an operator broke does not bring every package back: the server starts
            // with nothing stopped and says so, rather than reading a half-list.
            LOG_WARN(Plugin, "the stopped list {} {}", state_.string(), error);
            return;
        }
        const auto list = document.find("stopped");
        if (list == document.end() || !list->is_array()) return;
        for (const auto& entry : *list) {
            if (!entry.is_string()) continue;
            const std::string id = entry.get<std::string>();
            if (!id.empty()) stopped_.push_back(id);
        }
    }

    void PluginHost::write_stopped() const {
        if (state_.empty()) return;

        nlohmann::json document;
        document["schema"] = 1;
        document["stopped"] = stopped_;

        std::error_code ec;
        if (!state_.parent_path().empty()) {
            std::filesystem::create_directories(state_.parent_path(), ec);
        }
        // Written beside the real file and moved over it, so a server that stops between the
        // two keeps the list it had instead of a half-written one.
        const auto temporary = state_.string() + ".tmp";
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            if (!out) {
                LOG_WARN(Plugin, "the stopped list could not be written to {}",
                    state_.string());
                return;
            }
            out << document.dump(2) << '\n';
        }
        std::filesystem::rename(temporary, state_, ec);
        if (ec) {
            LOG_WARN(Plugin, "the stopped list could not be moved over {}", state_.string());
        }
    }

    void PluginHost::remember_stopped(std::string_view id) {
        if (is_stopped(id)) return;
        stopped_.emplace_back(id);
        write_stopped();
    }

    void PluginHost::forget_stopped(std::string_view id) {
        const auto found = std::find(stopped_.begin(), stopped_.end(), std::string(id));
        if (found == stopped_.end()) return;
        stopped_.erase(found);
        write_stopped();
    }

    std::vector<std::string> PluginHost::report() const {
        std::vector<std::string> lines;
        lines.reserve(plugins_.size());
        for (const Plugin& plugin : plugins_) {
            lines.push_back(headline(plugin));
        }
        return lines;
    }

    std::vector<std::string> PluginHost::describe(std::string_view id) const {
        const auto found = std::find_if(plugins_.begin(), plugins_.end(),
            [id](const Plugin& plugin) { return plugin.manifest.id == id; });
        if (found == plugins_.end()) {
            return {};
        }
        const Plugin& plugin = *found;

        std::vector<std::string> lines;
        lines.push_back(headline(plugin));
        lines.push_back("directory: " + plugin.directory.string());
        if (!plugin.manifest.name.empty()) {
            lines.push_back("name: " + plugin.manifest.name + " (module " +
                plugin.manifest.module + ")");
        }

        // Three lists, not one: what the plugin asked for is its own claim, what the grant
        // allowed is the operator's decision, and the effective set is what actually runs.
        if (!plugin.requested.empty()) {
            lines.push_back("requested: " + joined(plugin.requested));
        }
        // A package with no grant has nothing to show but its request: printing an empty
        // granted set next to it would read as a decision nobody made.
        if (!plugin.granted.empty()) {
            lines.push_back("granted: " + joined(plugin.granted));
            lines.push_back("effective: " + joined(plugin.effective) + " (" +
                std::to_string(plugin.effective.size()) + " of " +
                std::to_string(plugin.requested.size()) + " requested)");
            lines.push_back("limits: " + std::to_string(plugin.fuel_per_call) +
                " fuel per call, " + std::to_string(plugin.events_per_second) +
                " events per second");
        }

        // Only what is live is listed as live: a disabled package holding nothing reads as
        // exactly that, rather than as zeros that look like a failure.
        if (plugin.enabled) {
            std::vector<std::string> commands;
            for (const auto& entry : registered_commands()) {
                if (entry.first != plugin.manifest.id) continue;
                commands.push_back("/" + entry.second);
            }
            if (!commands.empty()) {
                lines.push_back("commands: " + joined(commands));
            }
            const auto timers = plugin_timers().find(plugin.manifest.id);
            const auto windows = std::count_if(open_guis().begin(), open_guis().end(),
                [id](const auto& entry) { return entry.second.plugin == id; });
            lines.push_back("live: " +
                std::to_string(timers == plugin_timers().end() ? 0 : timers->second.size()) +
                " timer(s), " + std::to_string(windows) + " window(s)");
        }

        const auto store = storage_stores().find(plugin.manifest.id);
        if (store != storage_stores().end()) {
            lines.push_back("store: " + std::to_string(store->second.entries.size()) +
                " key(s) at " + store->second.path.string());
        }
        return lines;
    }

    void PluginHost::unload_all() {
#if defined(TERILA_HAVE_WASMTIME)
        for (auto& entry : slots()) {
            close_store(entry.second.store);
        }
        slots().clear();
        if (engine_ != nullptr) {
            wasm().engine_delete(static_cast<wasm_engine_t*>(engine_));
            engine_ = nullptr;
        }
#endif
        // Every store is written before its plugin stops existing, so nothing a plugin did
        // during this run is lost with the instance.
        for (auto& entry : storage_stores()) {
            flush_storage(entry.second, entry.first);
        }
        storage_stores().clear();
        plugins_.clear();
        registered_commands().clear();
        packet_watches().clear();
        packet_vetoes().clear();
        plugin_timers().clear();
        open_guis().clear();
    }

    void PluginHost::load_all(const std::filesystem::path& packs,
        const std::filesystem::path& grants, const std::filesystem::path& data) {
        unload_all();

        // A reload reads the same three directories a start did, so they are kept rather than
        // asked for a second time.
        packs_ = packs;
        grants_ = grants;
        data_ = data;
        state_ = packs.parent_path() / kStateFile;
        read_stopped();

        // The store root is decided before any package is read: an explicit directory wins,
        // and otherwise it sits next to the packs, where an operator already looks.
        storage_root() = data.empty() ? packs.parent_path() / "plugins-data" : data;

#if defined(TERILA_HAVE_WASMTIME)
        // Candidate list, in the same shape as the OpenCL loader: an environment override
        // first, then the names the runtime ships under on each platform.
        std::vector<std::string> candidates;
        if (const char* override_path = std::getenv("TERILA_WASM_RUNTIME")) {
            if (*override_path != '\0') candidates.emplace_back(override_path);
        }
#ifdef _WIN32
        candidates.insert(candidates.end(), { "wasmtime.dll", "wasmer.dll", "wasm3.dll" });
#else
        candidates.insert(candidates.end(), { "libwasmtime.so", "libwasmer.so", "libwasm3.so" });
#endif
        for (const std::string& candidate : candidates) {
#ifdef _WIN32
            void* library = static_cast<void*>(::LoadLibraryA(candidate.c_str()));
#else
            void* library = ::dlopen(candidate.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
            if (library == nullptr) continue;
            if (!wasm().resolve(library)) {
#ifdef _WIN32
                ::FreeLibrary(static_cast<HMODULE>(library));
#else
                ::dlclose(library);
#endif
                continue;
            }
            library_ = library;
            runtime_ = candidate;
            break;
        }

        if (library_ != nullptr) {
            wasm_config_t* config = wasm().config_new();
            wasm().consume_fuel_set(config, true);
            engine_ = wasm().engine_new_with_config(config);
            if (engine_ == nullptr) {
                runtime_.clear();
                library_ = nullptr;
            }
        }
#endif

        std::error_code ec;
        if (!std::filesystem::is_directory(packs, ec)) return;

        std::vector<std::filesystem::path> directories;
        for (const auto& entry : std::filesystem::directory_iterator(packs, ec)) {
            if (!entry.is_directory(ec)) continue;
            directories.push_back(entry.path());
        }
        std::sort(directories.begin(), directories.end());
        for (const auto& directory : directories) {
            load_one(directory, grants);
        }
    }

    void PluginHost::load_one(const std::filesystem::path& directory,
        const std::filesystem::path& grants) {
        std::error_code ec;
        const auto request_path = directory / kRequestFile;
        // Without a permission request the folder is not a plugin, so it is not listed at all.
        if (!std::filesystem::is_regular_file(request_path, ec)) return;

        Plugin plugin;
        plugin.directory = directory;

        // Every path below either enables the plugin or records one printable line saying why
        // it did not: a package is never silently dropped.
        const auto stop = [&](std::string status) {
            // A store opened for a package that then refuses to start leaves with it, so a
            // failed load never leaves a file behind that says it ran.
            storage_stores().erase(plugin.manifest.id);
            plugin.status = std::move(status);
            plugins_.push_back(std::move(plugin));
        };

        nlohmann::json manifest_json;
        std::string error;
        const auto manifest_path = directory / kManifestFile;
        if (!std::filesystem::is_regular_file(manifest_path, ec)) {
            stop("refused: plugin.json is missing");
            return;
        }
        if (!read_json(manifest_path, manifest_json, error)) {
            stop("refused: plugin.json " + error);
            return;
        }
        ManifestResult manifest = parse_manifest(manifest_json);
        if (!manifest) {
            stop(refused(*manifest.problem));
            return;
        }
        plugin.manifest = manifest.manifest;
        // The folder names the grant file and the log lines, so it must agree with the id.
        if (directory.filename().string() != plugin.manifest.id) {
            stop("refused: folder name does not match id '" + plugin.manifest.id + "'");
            return;
        }

        nlohmann::json request_json;
        if (!read_json(request_path, request_json, error)) {
            stop("refused: permissions.json " + error);
            return;
        }
        RequestResult request = parse_request(request_json);
        if (!request) {
            stop(refused(*request.problem));
            return;
        }
        if (request.id != plugin.manifest.id) {
            stop("refused: permissions.json id '" + request.id +
                "' does not match plugin.json id '" + plugin.manifest.id + "'");
            return;
        }
        plugin.requested = std::move(request.requested);

        // The grant is the operator's file, never the package's. A package cannot grant
        // itself anything.
        const auto grant_path = grants / (plugin.manifest.id + ".json");
        nlohmann::json grant_json;
        if (!std::filesystem::is_regular_file(grant_path, ec)) {
            plugin.accepted = true;
            stop("disabled: no grant file at " + grant_path.string());
            return;
        }
        if (!read_json(grant_path, grant_json, error)) {
            stop("disabled: grant " + error);
            return;
        }
        GrantResult grant = parse_grant(grant_json);
        if (!grant) {
            stop("disabled: grant " + grant.problem->text());
            return;
        }
        if (grant.id != plugin.manifest.id) {
            stop("disabled: the grant names '" + grant.id + "'");
            return;
        }
        plugin.granted = std::move(grant.granted);
        plugin.fuel_per_call = grant.limits.fuel_per_call;
        plugin.events_per_second = grant.limits.events_per_second;
        plugin.effective = effective_capabilities(plugin.requested, plugin.granted);
        plugin.accepted = true;
        if (plugin.effective.empty()) {
            stop("disabled: the grant allows none of the requested capabilities");
            return;
        }

        // An operator's stop is older than this process: the module is not even instantiated,
        // so a package that was stopped is never asked to run until someone reloads it by id.
        if (is_stopped(plugin.manifest.id)) {
            stop(kStoppedStatus);
            return;
        }

#if defined(TERILA_HAVE_WASMTIME)
        if (library_ == nullptr || engine_ == nullptr) {
            stop("disabled: no WebAssembly runtime was found");
            return;
        }

        // A plugin that asked for a store gets its own file before the entry point runs, so a
        // read from terila_main already sees what the previous run left there.
        if (std::find(plugin.effective.begin(), plugin.effective.end(),
                std::string("storage.kv")) != plugin.effective.end()) {
            StorageStore store;
            store.path = storage_root() / plugin.manifest.id / "kv.bin";
            read_storage(store, plugin.manifest.id);
            storage_stores()[plugin.manifest.id] = std::move(store);
        }

        const auto module_path = directory / plugin.manifest.module;
        std::ifstream module_file(module_path, std::ios::binary);
        if (!module_file) {
            stop("refused: module '" + plugin.manifest.module + "' is missing");
            return;
        }
        const std::vector<char> bytes{ std::istreambuf_iterator<char>(module_file),
            std::istreambuf_iterator<char>() };

        wasmtime_module_t* module = nullptr;
        if (wasmtime_error_t* failure = wasm().module_new(static_cast<wasm_engine_t*>(engine_),
                reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(), &module)) {
            const std::string detail = error_text(failure);
            wasm().error_delete(failure);
            // The runtime names the offset and the opcode, which is what an author needs.
            stop(detail.empty() ? "refused: the module is not valid WebAssembly"
                                : "refused: the module is not valid WebAssembly: " + detail);
            return;
        }

        // The store is opened once and closed on every failure below, so a plugin that cannot
        // start leaves no store behind.
        wasmtime_store_t* store = open_store(static_cast<wasm_engine_t*>(engine_));
        wasmtime_context_t* context = wasm().store_context(store);
        Slot slot;
        slot.store = store;
        slot.fuel = plugin.fuel_per_call;

        wasmtime_linker_t* linker = wasm().linker_new(static_cast<wasm_engine_t*>(engine_));
        std::string link_error;
        if (linker == nullptr || !define_host_functions(linker, plugin, slot.call, link_error)) {
            if (linker != nullptr) wasm().linker_delete(linker);
            wasm().module_delete(module);
            close_store(store);
            stop("refused: " + (link_error.empty() ? std::string("no import namespace")
                                                  : link_error));
            return;
        }

        wasm_trap_t* trap = nullptr;
        wasmtime_error_t* failure = wasm().linker_instantiate(linker, context, module,
            &slot.instance, &trap);
        wasm().linker_delete(linker);
        wasm().module_delete(module);
        if (failure != nullptr) {
            const std::string message = error_text(failure);
            wasm().error_delete(failure);
            if (trap != nullptr) wasm().trap_delete(trap);
            close_store(store);
            // The message names the import that was not granted, or the module's own fault.
            stop("refused: " + (message.empty() ? std::string("the module could not be linked")
                                                : message));
            return;
        }
        if (trap != nullptr) {
            wasm().trap_delete(trap);
            close_store(store);
            stop("refused: instantiation trapped");
            return;
        }

        // The directory goes in before the entry point runs, so a plugin reads its handles
        // exactly once and the host never has to tell it anything later.
        std::string directory_error;
        if (!write_directory(context, slot.instance, *slot.call, directory_error)) {
            close_store(store);
            stop("refused: " + directory_error);
            return;
        }

        // The entry point is optional: a plugin without one is still a plugin, it just never
        // gets its directory. It runs before the instance is registered, so a plugin that
        // refuses to start never becomes callable and holds no store.
        set_fuel(context, slot.fuel);
        std::int32_t result = 0;
        std::string hook_error;
        const bool entered = call_entry(context, slot.instance, result, hook_error);
        if (!entered && hook_error != std::string("no export named ") + kEntryPoint) {
            close_store(store);
            stop("refused: " + std::string(kEntryPoint) + " " + hook_error);
            return;
        }
        // The entry point's own answer is the plugin's status: zero keeps it, anything else is
        // the plugin saying it cannot run, and that code is what the operator sees.
        if (entered && result != 0) {
            close_store(store);
            stop("refused: " + std::string(kEntryPoint) + " returned " +
                std::to_string(result));
            return;
        }

        slots()[plugin.manifest.id] = std::move(slot);
        plugin.enabled = true;
        plugin.status = "enabled";
        plugins_.push_back(std::move(plugin));
#else
        stop("disabled: this build has no WebAssembly runtime support");
#endif
    }

    std::size_t PluginHost::live_stores() const noexcept {
#if defined(TERILA_HAVE_WASMTIME)
        return opened_stores;
#else
        return 0;
#endif
    }

    bool PluginHost::dispatch_chat(std::int32_t sender, std::string_view text) {
#if defined(TERILA_HAVE_WASMTIME)
        if (text.empty() || text.size() > kMaxEventText) return false;

        // The ids first: a plugin that traps is released mid-loop, and the list the host is
        // iterating is its own.
        std::vector<std::string> listeners;
        for (const Plugin& plugin : plugins_) {
            if (!plugin.enabled) continue;
            if (std::find(plugin.effective.begin(), plugin.effective.end(),
                    std::string("chat.receive")) != plugin.effective.end()) {
                listeners.push_back(plugin.manifest.id);
            }
        }

        for (const std::string& id : listeners) {
            const auto found = slots().find(id);
            if (found == slots().end()) continue;
            Slot& slot = found->second;
            wasmtime_context_t* context = wasm().store_context(slot.store);
            std::uint8_t* memory = nullptr;
            std::size_t size = 0;
            if (!guest_memory(context, slot.instance, memory, size)) continue;
            // The text is copied in, not passed as a host pointer, and the window is checked
            // against the module's memory before a byte is written.
            if (static_cast<std::size_t>(kEventText) + text.size() > size) continue;
            std::memcpy(memory + kEventText, text.data(), text.size());

            wasmtime_val_t args[3]{};
            args[0].kind = WASMTIME_I32;
            args[0].of.i32 = sender;
            args[1].kind = WASMTIME_I32;
            args[1].of.i32 = static_cast<std::int32_t>(kEventText);
            args[2].kind = WASMTIME_I32;
            args[2].of.i32 = static_cast<std::int32_t>(text.size());

            set_fuel(context, slot.fuel);
            std::int32_t result = 0;
            std::string error;
            if (!call_function(context, slot.instance, kChatHandler, args, 3, result, error)) {
                // A module without the export simply leaves the line alone; a trap counts, as
                // it does for any other host call.
                if (error == "trapped" && ++slot.traps >= kMaxTraps) disable(id, slot.traps);
                continue;
            }
            if (result != 0) return true;
        }
        return false;
#else
        (void)sender;
        (void)text;
        return false;
#endif
    }

    bool PluginHost::dispatch_packet(std::int32_t id, const std::uint8_t* data,
        std::size_t size) {
#if defined(TERILA_HAVE_WASMTIME)
        if (data == nullptr) return false;
        // A packet longer than the window still reaches its watchers, cut to the window,
        // because staying silent would look like the packet never arrived.
        if (size > kMaxPacketBytes) size = kMaxPacketBytes;

        // True when the plugin named this id in one of its two lists.
        const auto names = [id](const std::map<std::string, std::vector<std::int32_t>>& lists,
                                const std::string& plugin_id) {
            const auto found = lists.find(plugin_id);
            return found != lists.end() &&
                std::find(found->second.begin(), found->second.end(), id) != found->second.end();
        };

        struct Listener {
            std::string id;
            bool may_cancel = false;
        };

        // The ids first: a plugin that traps is released mid-loop, and the list the host is
        // iterating is its own. Naming an id to cancel is also naming it to see, so a plugin
        // appears once with the answer that counts.
        std::vector<Listener> listeners;
        for (const Plugin& plugin : plugins_) {
            if (!plugin.enabled) continue;
            const bool watching = names(packet_watches(), plugin.manifest.id);
            const bool cancelling = names(packet_vetoes(), plugin.manifest.id);
            if (watching || cancelling) {
                listeners.push_back(Listener{ plugin.manifest.id, cancelling });
            }
        }

        for (const Listener& listener : listeners) {
            const auto found = slots().find(listener.id);
            if (found == slots().end()) continue;
            Slot& slot = found->second;
            // The same per-plugin window every host call draws from, so a flood of packets
            // cannot turn one connection into unlimited calls.
            if (slot.call && !slot.call->take()) continue;
            wasmtime_context_t* context = wasm().store_context(slot.store);
            std::uint8_t* memory = nullptr;
            std::size_t memory_size = 0;
            if (!guest_memory(context, slot.instance, memory, memory_size)) continue;
            if (static_cast<std::size_t>(kPacketText) + size > memory_size) continue;
            if (size > 0) std::memcpy(memory + kPacketText, data, size);

            wasmtime_val_t args[3]{};
            args[0].kind = WASMTIME_I32;
            args[0].of.i32 = id;
            args[1].kind = WASMTIME_I32;
            args[1].of.i32 = static_cast<std::int32_t>(kPacketText);
            args[2].kind = WASMTIME_I32;
            args[2].of.i32 = static_cast<std::int32_t>(size);

            set_fuel(context, slot.fuel);
            std::int32_t result = 0;
            std::string error;
            if (!call_function(context, slot.instance, kPacketHandler, args, 3, result, error)) {
                // A plugin without the export simply does not handle the packet; a trap counts
                // as it does for any other call into the plugin.
                if (error == "trapped" && ++slot.traps >= kMaxTraps) disable(listener.id, slot.traps);
                continue;
            }
            // Only a plugin that named the id to cancel holds that answer. A watcher's return
            // value says nothing about the packet, so it can never drop one by accident.
            if (result != 0 && listener.may_cancel) {
                LOG_TRACE(Plugin, "{} cancelled client packet {}", listener.id, id);
                return true;
            }
        }
        return false;
#else
        (void)id;
        (void)data;
        (void)size;
        return false;
#endif
    }

    void PluginHost::tick() {
#if defined(TERILA_HAVE_WASMTIME)
        struct Due {
            std::string plugin;
            std::int32_t timer = 0;
            bool repeating = false;
        };

        // The countdowns move first, so a callback that cancels a repeating timer which was
        // already due still stops that call, and a timer started from a callback is not run in
        // the tick that started it.
        std::vector<Due> due;
        for (auto& [plugin_id, timers] : plugin_timers()) {
            for (auto it = timers.begin(); it != timers.end();) {
                if (it->remaining > 0) --it->remaining;
                if (it->remaining > 0) {
                    ++it;
                    continue;
                }
                due.push_back(Due{ plugin_id, it->id, it->interval > 0 });
                if (it->interval > 0) {
                    it->remaining += it->interval;
                    ++it;
                }
                else {
                    it = timers.erase(it);
                }
            }
        }

        for (const Due& entry : due) {
            const auto found = slots().find(entry.plugin);
            if (found == slots().end()) continue;
            if (entry.repeating) {
                const auto list = plugin_timers().find(entry.plugin);
                const bool live = list != plugin_timers().end() &&
                    std::any_of(list->second.begin(), list->second.end(),
                        [&entry](const Timer& timer) { return timer.id == entry.timer; });
                if (!live) continue;
            }
            Slot& slot = found->second;
            wasmtime_context_t* context = wasm().store_context(slot.store);

            wasmtime_val_t args[1]{};
            args[0].kind = WASMTIME_I32;
            args[0].of.i32 = entry.timer;

            set_fuel(context, slot.fuel);
            std::int32_t result = 0;
            std::string error;
            if (!call_function(context, slot.instance, kTimerHandler, args, 1, result, error)) {
                // A module without the export never asked to hear about timers; a trap counts
                // as it does for any other call into the plugin.
                if (error == "trapped" && ++slot.traps >= kMaxTraps) {
                    disable(entry.plugin, slot.traps);
                }
            }
        }
#endif
    }

    void PluginHost::dispatch_player_event(std::int32_t entity, bool joined) {
        // A player who left takes their windows with them, so a later player who happens to
        // receive the same entity id never inherits them.
        if (!joined) {
            auto& windows = open_guis();
            for (auto it = windows.begin(); it != windows.end();) {
                if (it->second.entity == entity) {
                    it = windows.erase(it);
                }
                else {
                    ++it;
                }
            }
        }
#if defined(TERILA_HAVE_WASMTIME)
        // News rather than a claim: every holder hears it, and there is nothing to answer. The
        // ids are collected first because a plugin that traps is released mid-loop.
        std::vector<std::string> listeners;
        for (const Plugin& plugin : plugins_) {
            if (!plugin.enabled) continue;
            if (std::find(plugin.effective.begin(), plugin.effective.end(),
                    std::string("player.events")) != plugin.effective.end()) {
                listeners.push_back(plugin.manifest.id);
            }
        }

        const char* handler = joined ? kJoinHandler : kLeaveHandler;
        for (const std::string& id : listeners) {
            const auto found = slots().find(id);
            if (found == slots().end()) continue;
            Slot& slot = found->second;
            wasmtime_context_t* context = wasm().store_context(slot.store);

            wasmtime_val_t args[1]{};
            args[0].kind = WASMTIME_I32;
            args[0].of.i32 = entity;

            set_fuel(context, slot.fuel);
            std::int32_t result = 0;
            std::string error;
            if (!call_function(context, slot.instance, handler, args, 1, result, error)) {
                // A plugin without the export does not care about this one; a trap counts, as
                // it does for any other call into the plugin.
                if (error == "trapped" && ++slot.traps >= kMaxTraps) disable(id, slot.traps);
            }
        }
#else
        (void)entity;
        (void)joined;
#endif
    }

    void PluginHost::dispatch_gui_click(std::int32_t entity, std::int32_t window,
        std::int32_t slot, std::int32_t button) {
#if defined(TERILA_HAVE_WASMTIME)
        // A click names a window by the connection's number, so it is matched against the
        // ids this host handed out rather than trusted on its own.
        std::vector<std::pair<std::int32_t, std::string>> matches;
        for (const auto& entry : open_guis()) {
            if (entry.second.entity != entity || entry.second.window != window) continue;
            if (slot < 0 || slot >= entry.second.slots) continue;
            matches.emplace_back(entry.first, entry.second.plugin);
        }

        for (const auto& [gui, id] : matches) {
            const auto plugin = std::find_if(plugins_.begin(), plugins_.end(),
                [&id](const Plugin& candidate) { return candidate.manifest.id == id; });
            if (plugin == plugins_.end() || !plugin->enabled) continue;
            if (std::find(plugin->effective.begin(), plugin->effective.end(),
                    std::string("gui.open")) == plugin->effective.end()) {
                continue;
            }
            const auto found = slots().find(id);
            if (found == slots().end()) continue;

            Slot& held = found->second;
            wasmtime_context_t* context = wasm().store_context(held.store);

            wasmtime_val_t args[3]{};
            args[0].kind = WASMTIME_I32;
            args[0].of.i32 = gui;
            args[1].kind = WASMTIME_I32;
            args[1].of.i32 = slot;
            args[2].kind = WASMTIME_I32;
            args[2].of.i32 = button;

            set_fuel(context, held.fuel);
            std::int32_t result = 0;
            std::string error;
            if (!call_function(context, held.instance, kGuiClickHandler, args, 3, result,
                    error)) {
                // A module without the export does not listen for clicks; a trap counts, as it
                // does for any other call into the plugin.
                if (error == "trapped" && ++held.traps >= kMaxTraps) disable(id, held.traps);
            }
        }
#else
        (void)entity;
        (void)window;
        (void)slot;
        (void)button;
#endif
    }

    bool PluginHost::call(std::string_view id, std::string_view function, std::int32_t first,
        std::int32_t second, std::int32_t& result, std::string& error) {
#if defined(TERILA_HAVE_WASMTIME)
        const auto found = slots().find(std::string(id));
        if (found == slots().end()) {
            error = "not loaded";
            return false;
        }
        Slot& slot = found->second;
        wasmtime_context_t* context = wasm().store_context(slot.store);
        set_fuel(context, slot.fuel);
        const bool ok = call_export(context, slot.instance, std::string(function).c_str(),
            first, second, result, error);
        // A trap drops the call and counts against the plugin; a plugin that keeps trapping is
        // released instead of being allowed to fail on every event for the rest of the run.
        if (!ok && error == "trapped" && ++slot.traps >= kMaxTraps) {
            disable(id, slot.traps);
        }
        return ok;
#else
        (void)id;
        (void)function;
        (void)first;
        (void)second;
        (void)result;
        error = "this build has no WebAssembly runtime support";
        return false;
#endif
    }

} // namespace terila::plugin

