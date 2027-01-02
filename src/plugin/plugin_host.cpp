#include "plugin/guest_abi.hpp"
#include "plugin/host_state.hpp"
#include "plugin/plugin_host.hpp"
#include "plugin/plugin_report.hpp"
#include "plugin/plugin_state.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include <filesystem>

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

        // The document owns the buffer the value points into, so the caller keeps both.
        bool read_json(const std::filesystem::path& path, json::Document& document,
            json::Value& out, std::string& error) {
            std::ifstream in(path, std::ios::binary);
            if (!in) {
                error = "cannot be read";
                return false;
            }
            const std::string text((std::istreambuf_iterator<char>(in)),
                std::istreambuf_iterator<char>());
            if (!document.load_text(text, error)) {
                error = "is not valid JSON";
                return false;
            }
            out = json::Value{ document.root(), true };
            return true;
        }

        std::string refused(const Problem& problem) {
            return "refused: " + problem.text();
        }

        // The directory that contains the running executable, so the wasm runtime DLL can be
        // loaded from an explicit path instead of the process DLL search order (which would
        // allow a rogue wasmtime.dll next to the current working directory to be hijacked).
        std::filesystem::path executable_directory() {
#ifdef _WIN32
            wchar_t buffer[MAX_PATH] = {};
            const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
            if (length > 0 && length < MAX_PATH) {
                return std::filesystem::path(buffer).parent_path();
            }
#else
            std::error_code link_ec;
            const auto exe = std::filesystem::read_symlink("/proc/self/exe", link_ec);
            if (!link_ec) {
                return exe.parent_path();
            }
#endif
            return std::filesystem::current_path();
        }

        // Tries to load a shared library from an explicit directory first, falling back to a
        // bare name only when no directory is available. Returns nullptr on failure.
        void* load_library_safe(const std::filesystem::path& dir,
            const std::string& name) {
#ifdef _WIN32
            if (!dir.empty()) {
                const auto full = dir / name;
                if (std::filesystem::exists(full)) {
                    if (auto lib = ::LoadLibraryW(full.wstring().c_str()); lib != nullptr) {
                        return static_cast<void*>(lib);
                    }
                }
            }
            // Bare-name fallback: still risky, but only used when nothing else is configured.
            return static_cast<void*>(::LoadLibraryA(name.c_str()));
#else
            if (!dir.empty()) {
                const auto full = dir / name;
                if (std::filesystem::exists(full)) {
                    return ::dlopen(full.string().c_str(), RTLD_NOW | RTLD_LOCAL);
                }
            }
            return ::dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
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

    void PluginHost::set_item_access(ItemAccess access) {
        item_access() = std::move(access);
    }

    void PluginHost::set_op_store(permissions::OpStore* store) {
        op_store_ = store;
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
                    return plugin.enabled && plugin.manifest.id == entry.plugin;
                });
            if (!live) continue;
            if (std::find(names.begin(), names.end(), entry.name) == names.end()) {
                names.push_back(entry.name);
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
        const auto found = slots().find(id);
        if (found != slots().end()) {
            close_store(found->second.store);
            slots().erase(found);
        }
#endif
        auto& registry = registered_commands();
        registry.erase(std::remove_if(registry.begin(), registry.end(),
                           [id](const auto& entry) { return entry.plugin == id; }),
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
        stopped_.remove(id);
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
        stopped_.add(id);
        LOG_WARN(Plugin, "{} was stopped by an operator", id);
        return true;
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
        // The wording lives in its own module; the host only decides which package was named.
        const auto found = std::find_if(plugins_.begin(), plugins_.end(),
            [id](const Plugin& plugin) { return plugin.manifest.id == id; });
        if (found == plugins_.end()) {
            return {};
        }
        return describe_plugin(*found);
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
        stopped_.path = packs.parent_path() / kStateFile;
        stopped_.read();

        // The store root is decided before any package is read: an explicit directory wins,
        // and otherwise it sits next to the packs, where an operator already looks.
        storage_root() = data.empty() ? packs.parent_path() / "plugins-data" : data;

#if defined(TERILA_HAVE_WASMTIME)
        // Candidate list, in the same shape as the OpenCL loader. The runtime DLL is loaded
        // from an explicit directory (the executable's own directory, where the post-build
        // step already copies wasmtime.dll) instead of the process DLL search order, which
        // would let a rogue wasmtime.dll beside the current working directory be hijacked.
        // TERILA_WASM_RUNTIME is honoured only when it names an absolute path.
        std::filesystem::path runtime_dir = executable_directory();
        std::vector<std::string> candidates;
        if (const char* override_path = std::getenv("TERILA_WASM_RUNTIME")) {
            if (*override_path != '\0') {
                std::filesystem::path override(override_path);
                if (override.is_absolute()) {
                    candidates.emplace_back(override_path);
                }
                else {
                    LOG_WARN(Plugin, "TERILA_WASM_RUNTIME ignored: not an absolute path");
                }
            }
        }
#ifdef _WIN32
        candidates.insert(candidates.end(), { "wasmtime.dll", "wasmer.dll", "wasm3.dll" });
#else
        candidates.insert(candidates.end(), { "libwasmtime.so", "libwasmer.so", "libwasm3.so" });
#endif
        for (const std::string& candidate : candidates) {
            void* library = nullptr;
            if (std::filesystem::path(candidate).is_absolute()) {
#ifdef _WIN32
                library = static_cast<void*>(::LoadLibraryA(candidate.c_str()));
#else
                library = ::dlopen(candidate.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
            }
            else {
                library = load_library_safe(runtime_dir, candidate);
            }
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

        json::Document manifest_document;
        json::Value manifest_json;
        std::string error;
        const auto manifest_path = directory / kManifestFile;
        if (!std::filesystem::is_regular_file(manifest_path, ec)) {
            stop("refused: plugin.json is missing");
            return;
        }
        if (!read_json(manifest_path, manifest_document, manifest_json, error)) {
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

        json::Document request_document;
        json::Value request_json;
        if (!read_json(request_path, request_document, request_json, error)) {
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
        json::Document grant_document;
        json::Value grant_json;
        if (!std::filesystem::is_regular_file(grant_path, ec)) {
            plugin.accepted = true;
            stop("disabled: no grant file at " + grant_path.string());
            return;
        }
        if (!read_json(grant_path, grant_document, grant_json, error)) {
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
        if (stopped_.holds(plugin.manifest.id)) {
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
        if (std::find_if(plugin.effective.begin(), plugin.effective.end(),
                    [](const std::string& capability) { return capability == "storage.kv"; }) != plugin.effective.end()) {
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
        return internal::opened_stores();
#else
        return 0;
#endif
    }

    // The check fails closed on both halves: a build with no store wired cannot resolve a
    // level, and a sender the hub does not know — a zero uuid — is nobody's, so neither is
    // granted anything, not even the level every player may run.
    bool PluginHost::sender_permits(std::int32_t required_level,
        const std::array<std::uint8_t, 16>& sender_uuid) const {
        if (op_store_ == nullptr) return false;
        if (sender_uuid == std::array<std::uint8_t, 16>{}) return false;
        return static_cast<std::uint8_t>(op_store_->level_for(sender_uuid)) >=
            static_cast<std::uint8_t>(required_level);
    }

    bool PluginHost::run_command(std::int32_t sender,
        const std::array<std::uint8_t, 16>& sender_uuid, std::string_view sender_name,
        std::string_view line) {
#if defined(TERILA_HAVE_WASMTIME)
        // The word after the slash names the command; everything past the first space is its
        // arguments, and a bare word carries none.
        const auto space = line.find(' ');
        const std::string_view name = line.substr(1,
            space == std::string_view::npos ? std::string_view::npos : space - 1);
        if (name.empty() || name.size() > static_cast<std::size_t>(kMaxCommandName)) return false;
        const std::string_view args = space == std::string_view::npos ? std::string_view{}
                                                                    : line.substr(space + 1);

        // Only the plugin that registered the word is asked: a command is one plugin's own
        // name, so a listener that merely holds chat.receive cannot answer for it.
        const auto& registry = registered_commands();
        const auto owner = std::find_if(registry.begin(), registry.end(),
            [name](const RegisteredCommand& entry) {
                return entry.name == name;
            });
        if (owner == registry.end()) return false;

        const auto plugin = std::find_if(plugins_.begin(), plugins_.end(),
            [&owner](const Plugin& candidate) {
                return candidate.enabled && candidate.manifest.id == owner->plugin;
            });
        if (plugin == plugins_.end()) return false;
        const auto found = slots().find(owner->plugin);
        if (found == slots().end()) return false;

        // The level the word was registered with is the sender's to reach, and the check
        // happens before a byte of guest memory is written: a player below the level never
        // has the line, and it falls through dispatch_chat to the server's own registry,
        // which answers "unknown command" — the plugin never runs.
        if (!sender_permits(owner->level, sender_uuid)) {
            const std::string_view who = sender_name.empty()
                ? std::string_view("a sender the host does not know")
                : sender_name;
            LOG_DEBUG(Plugin, "refused the plugin command /{} from {} (entity {}): it was "
                "registered at level {}", name, who, sender, owner->level);
            return false;
        }

        Slot& slot = found->second;
        wasmtime_context_t* context = wasm().store_context(slot.store);
        std::uint8_t* memory = nullptr;
        std::size_t size = 0;
        if (!guest_memory(context, slot.instance, memory, size)) return false;
        // Both windows are checked against the module's own memory before a byte is written.
        if (static_cast<std::size_t>(kCommandText) + name.size() > size) return false;
        if (static_cast<std::size_t>(kEventText) + args.size() > size) return false;
        std::memcpy(memory + kCommandText, name.data(), name.size());
        if (!args.empty()) std::memcpy(memory + kEventText, args.data(), args.size());

        wasmtime_val_t values[5]{};
        values[0].kind = WASMTIME_I32;
        values[0].of.i32 = sender;
        values[1].kind = WASMTIME_I32;
        values[1].of.i32 = static_cast<std::int32_t>(kCommandText);
        values[2].kind = WASMTIME_I32;
        values[2].of.i32 = static_cast<std::int32_t>(name.size());
        values[3].kind = WASMTIME_I32;
        values[3].of.i32 = static_cast<std::int32_t>(kEventText);
        values[4].kind = WASMTIME_I32;
        values[4].of.i32 = static_cast<std::int32_t>(args.size());

        set_fuel(context, slot.fuel);
        std::int32_t result = 0;
        std::string error;
        if (!call_function(context, slot.instance, kCommandHandler, values, 5, result, error)) {
            // A module without the export leaves the line alone, exactly like a plugin that
            // never registered the word; a trap counts as it does for any other call.
            if (error == "trapped" && ++slot.traps >= kMaxTraps) disable(owner->plugin, slot.traps);
            return false;
        }
        return result != 0;
#else
        (void)sender;
        (void)sender_uuid;
        (void)sender_name;
        (void)line;
        return false;
#endif
    }

    bool PluginHost::dispatch_chat(std::int32_t sender,
        const std::array<std::uint8_t, 16>& sender_uuid, std::string_view sender_name,
        std::string_view text) {
#if defined(TERILA_HAVE_WASMTIME)
        if (text.empty() || text.size() > kMaxEventText) return false;

        // A line that names a command belongs to the plugin that registered that word, and it
        // is called before any chat listener sees it: the claim was made at registration, so
        // the plugin is handed its arguments rather than a whole sentence to cut apart.
        if (text.front() == '/' && run_command(sender, sender_uuid, sender_name, text)) return true;

        // The ids first: a plugin that traps is released mid-loop, and the list the host is
        // iterating is its own.
        std::vector<std::string> listeners;
        listeners.reserve(plugins_.size());
        for (const Plugin& plugin : plugins_) {
            if (!plugin.enabled) continue;
            if (std::find_if(plugin.effective.begin(), plugin.effective.end(),
                    [](const std::string& capability) { return capability == "chat.receive"; }) != plugin.effective.end()) {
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
        (void)sender_uuid;
        (void)sender_name;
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
        listeners.reserve(plugins_.size());
        for (const Plugin& plugin : plugins_) {
            if (!plugin.enabled) continue;
            if (std::find_if(plugin.effective.begin(), plugin.effective.end(),
                    [](const std::string& capability) { return capability == "player.events"; }) != plugin.effective.end()) {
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

    bool PluginHost::dispatch_block_event(std::int32_t entity, std::int32_t x, std::int32_t y,
        std::int32_t z, std::int32_t state, bool placed) {
#if defined(TERILA_HAVE_WASMTIME)
        std::vector<std::string> listeners;
        listeners.reserve(plugins_.size());
        for (const Plugin& plugin : plugins_) {
            if (!plugin.enabled) continue;
            if (std::find_if(plugin.effective.begin(), plugin.effective.end(),
                    [](const std::string& capability) { return capability == "block.events"; }) != plugin.effective.end()) {
                listeners.push_back(plugin.manifest.id);
            }
        }

        const char* handler = placed ? kBlockPlaceHandler : kBlockBreakHandler;
        for (const std::string& id : listeners) {
            const auto found = slots().find(id);
            if (found == slots().end()) continue;
            Slot& slot = found->second;
            wasmtime_context_t* context = wasm().store_context(slot.store);

            wasmtime_val_t args[5]{};
            args[0].kind = WASMTIME_I32;
            args[0].of.i32 = entity;
            args[1].kind = WASMTIME_I32;
            args[1].of.i32 = x;
            args[2].kind = WASMTIME_I32;
            args[2].of.i32 = y;
            args[3].kind = WASMTIME_I32;
            args[3].of.i32 = z;
            args[4].kind = WASMTIME_I32;
            args[4].of.i32 = state;

            set_fuel(context, slot.fuel);
            std::int32_t result = 0;
            std::string error;
            if (!call_function(context, slot.instance, handler, args, 5, result, error)) {
                // A plugin without the export leaves the edit alone; a trap counts, as it
                // does for any other host call into the plugin.
                if (error == "trapped" && ++slot.traps >= kMaxTraps) disable(id, slot.traps);
                continue;
            }
            if (result != 0) return true;
        }
        return false;
#else
        (void)entity;
        (void)x;
        (void)y;
        (void)z;
        (void)state;
        (void)placed;
        return false;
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
        const auto found = slots().find(id);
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
