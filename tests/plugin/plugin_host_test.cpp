// The plugin gate is what decides whether unknown code runs, so it is tested without a
// WebAssembly runtime: every case below is about documents and directories only.

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "data/json_dom.hpp"
#include "permissions/op_store.hpp"

#include "plugin/capability.hpp"
#include "plugin/manifest.hpp"
#include "plugin/plugin_host.hpp"
#include "plugin/plugin_report.hpp"

namespace fs = std::filesystem;
using terila::plugin::Plugin;
using terila::plugin::PluginHost;

namespace {

    class TempTree {
    public:
        TempTree() {
            const auto unique = fs::temp_directory_path() /
                ("terila-plugin-test-" + std::to_string(::testing::UnitTest::GetInstance()
                    ->current_test_info()->line()));
            std::error_code ec;
            fs::remove_all(unique, ec);
            fs::create_directories(unique, ec);
            root_ = unique;
        }

        ~TempTree() {
            std::error_code ec;
            fs::remove_all(root_, ec);
        }

        const fs::path& root() const { return root_; }

        void write(const fs::path& relative, const std::string& document) {
            const fs::path path = root_ / relative;
            fs::create_directories(path.parent_path());
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out << document;
        }

        void write_text(const fs::path& relative, const std::string& text) {
            const fs::path path = root_ / relative;
            fs::create_directories(path.parent_path());
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out << text;
        }

    private:
        fs::path root_;
    };

    // The gate reads text, so the fixtures build text: simdjson only reads, and a test
    // document is short enough to spell out.
    std::string quoted(const std::string& text) {
        return terila::data::json::quote(text);
    }

    std::string list_text(const std::vector<std::string>& items) {
        std::string text = "[";
        for (const std::string& item : items) {
            if (text.size() > 1) text.push_back(',');
            text += quoted(item);
        }
        text.push_back(']');
        return text;
    }

    std::string manifest_of(const std::string& id, const std::string& module = "plugin.wasm",
        int memory_pages = 0) {
        std::string text = "{\"schema\":1,\"api_version\":1,\"id\":" + quoted(id) +
            ",\"name\":\"Demo\",\"version\":\"0.1.0\",\"module\":" + quoted(module);
        if (memory_pages != 0) {
            text += ",\"memory_pages\":" + std::to_string(memory_pages);
        }
        text += "}";
        return text;
    }

    std::string request_of(const std::string& id, std::vector<std::string> requested) {
        return "{\"schema\":1,\"api_version\":1,\"id\":" + quoted(id) +
            ",\"requested\":" + list_text(requested) + "}";
    }

    std::string grant_of(const std::string& id, std::vector<std::string> granted) {
        return "{\"id\":" + quoted(id) + ",\"granted\":" + list_text(granted) + "}";
    }

    std::string grant_with_limits(const std::string& id, std::vector<std::string> granted,
        int fuel, int events) {
        std::string text = grant_of(id, std::move(granted));
        text.pop_back();  // The closing brace makes room for the limits.
        text += ",\"limits\":{\"fuel_per_call\":" + std::to_string(fuel) +
            ",\"events_per_second\":" + std::to_string(events) + "}}";
        return text;
    }

    // A value points into its document, so the documents stay for the whole run.
    terila::data::json::Value document_of(const std::string& text) {
        static std::vector<std::unique_ptr<terila::data::json::Document>> documents;
        auto document = std::make_unique<terila::data::json::Document>();
        std::string error;
        if (!document->load_text(text, error)) {
            return terila::data::json::Value{};
        }
        documents.push_back(std::move(document));
        return terila::data::json::Value{ documents.back()->root(), true };
    }

    const Plugin* find_plugin(const std::string& id) {
        for (const Plugin& plugin : PluginHost::instance().plugins()) {
            if (plugin.manifest.id == id) return &plugin;
        }
        return nullptr;
    }

    // A uuid with every byte the same, so a case can name a sender without spelling out
    // sixteen digits. The all-zero array is the one the hub gives a sender it does not know.
    std::array<std::uint8_t, 16> uuid_with(std::uint8_t fill) {
        std::array<std::uint8_t, 16> uuid{};
        uuid.fill(fill);
        return uuid;
    }

    // The bare 32-hex-digit spelling OpStore::set takes.
    std::string hex_of(const std::array<std::uint8_t, 16>& uuid) {
        constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        out.reserve(32);
        for (const std::uint8_t byte : uuid) {
            out.push_back(kHex[byte >> 4]);
            out.push_back(kHex[byte & 0xF]);
        }
        return out;
    }

    // Wires an OpStore into the host singleton for the duration of one case and unwires it
    // after, so a case that set one cannot leak a dangling pointer into the next, even when
    // an assertion ends the case early.
    class ScopedOpStore {
    public:
        explicit ScopedOpStore(terila::permissions::OpStore* store) {
            PluginHost::instance().set_op_store(store);
        }
        ~ScopedOpStore() {
            PluginHost::instance().set_op_store(nullptr);
        }
        ScopedOpStore(const ScopedOpStore&) = delete;
        ScopedOpStore& operator=(const ScopedOpStore&) = delete;
    };

} // namespace

TEST(PluginCapability, RejectsNamesTheRegistryDoesNotHave) {
    EXPECT_TRUE(terila::plugin::is_known_capability("world.read"));
    EXPECT_TRUE(terila::plugin::is_known_capability("block.events"));
    EXPECT_TRUE(terila::plugin::is_known_capability("items.read"));
    EXPECT_TRUE(terila::plugin::is_known_capability("items.write"));
    EXPECT_FALSE(terila::plugin::is_known_capability("world.write.everything"));
    EXPECT_FALSE(terila::plugin::is_known_capability("*"));
    EXPECT_EQ(terila::plugin::first_unknown_capability({ "log.write", "nope" }), "nope");
}

TEST(PluginCapability, EffectiveIsTheIntersection) {
    const std::vector<std::string> requested{ "log.write", "chat.send", "world.write" };
    const std::vector<std::string> granted{ "chat.send", "world.write", "player.kick" };
    const auto effective = terila::plugin::effective_capabilities(requested, granted);
    ASSERT_EQ(effective.size(), 2u);
    EXPECT_EQ(effective[0], "chat.send");
    EXPECT_EQ(effective[1], "world.write");
}

TEST(PluginCapability, IdsThatWouldEscapeThePackAreRejected) {
    EXPECT_TRUE(terila::plugin::is_valid_plugin_id("demo.plugin-1"));
    EXPECT_FALSE(terila::plugin::is_valid_plugin_id("Demo"));
    EXPECT_FALSE(terila::plugin::is_valid_plugin_id("../demo"));
    EXPECT_FALSE(terila::plugin::is_valid_plugin_id("demo..plugin"));
    EXPECT_FALSE(terila::plugin::is_valid_plugin_id("ab"));
}

TEST(PluginGrant, LimitsSetTheBudgetsAndAreChecked) {
    const auto result = terila::plugin::parse_grant(
        document_of(grant_with_limits("demo", { "log.write" }, 5000, 7)));
    ASSERT_TRUE(result);
    EXPECT_EQ(result.limits.fuel_per_call, 5000);
    EXPECT_EQ(result.limits.events_per_second, 7);

    const auto refused_fuel = terila::plugin::parse_grant(
        document_of(grant_with_limits("demo", { "log.write" }, 0, 7)));
    ASSERT_FALSE(refused_fuel);
    EXPECT_EQ(refused_fuel.problem->field, "limits.fuel_per_call");

    const auto refused_events = terila::plugin::parse_grant(
        document_of(grant_with_limits("demo", { "log.write" }, 5000, 0)));
    ASSERT_FALSE(refused_events);
    EXPECT_EQ(refused_events.problem->field, "limits.events_per_second");
}

TEST(PluginGrant, WithoutLimitsTheDefaultsApply) {
    const auto result =
        terila::plugin::parse_grant(document_of(grant_of("demo", { "log.write" })));
    ASSERT_TRUE(result);
    EXPECT_EQ(result.limits.fuel_per_call, terila::plugin::kDefaultFuelPerCall);
    EXPECT_EQ(result.limits.events_per_second, terila::plugin::kDefaultEventsPerSecond);
}

TEST(PluginManifest, UnknownCapabilityIsRefused) {
    const auto result = terila::plugin::parse_request(
        document_of(request_of("demo", { "world.nuke" })));
    ASSERT_FALSE(result);
    EXPECT_EQ(result.problem->field, "requested");
    EXPECT_NE(result.problem->text().find("world.nuke"), std::string::npos);
}

TEST(PluginManifest, DuplicatedCapabilityIsRefused) {
    const auto result = terila::plugin::parse_request(
        document_of(request_of("demo", { "log.write", "log.write" })));
    ASSERT_FALSE(result);
}

TEST(PluginManifest, ModuleCannotLeaveThePackage) {
    EXPECT_FALSE(terila::plugin::parse_manifest(
        document_of(manifest_of("demo", "../../etc/passwd"))));
    EXPECT_FALSE(terila::plugin::parse_manifest(
        document_of(manifest_of("demo", "C:/windows/system32/x.wasm"))));
    EXPECT_TRUE(terila::plugin::parse_manifest(
        document_of(manifest_of("demo", "nested/plugin.wasm"))));
}

TEST(PluginManifest, MemoryCeilingIsEnforced) {
    EXPECT_FALSE(terila::plugin::parse_manifest(
        document_of(manifest_of("demo", "plugin.wasm", 4096))));
    const auto result = terila::plugin::parse_manifest(
        document_of(manifest_of("demo", "plugin.wasm", 128)));
    ASSERT_TRUE(result);
    EXPECT_EQ(result.manifest.memory_pages, 128u);
}

TEST(PluginHost, FolderWithoutPermissionRequestIsNotAPlugin) {
    TempTree tree;
    tree.write("packs/notaplugin/plugin.json", manifest_of("notaplugin"));

    PluginHost::instance().load_all(tree.root() / "packs", tree.root() / "grants");
    EXPECT_EQ(find_plugin("notaplugin"), nullptr);
}

TEST(PluginHost, MissingGrantDisablesAnOtherwiseValidPackage) {
    TempTree tree;
    tree.write("packs/demo/plugin.json", manifest_of("demo"));
    tree.write("packs/demo/permissions.json", request_of("demo", { "log.write" }));

    PluginHost::instance().load_all(tree.root() / "packs", tree.root() / "grants");
    const Plugin* plugin = find_plugin("demo");
    ASSERT_NE(plugin, nullptr);
    EXPECT_TRUE(plugin->accepted);
    EXPECT_FALSE(plugin->enabled);
    EXPECT_NE(plugin->status.find("no grant file"), std::string::npos);
}

TEST(PluginHost, APluginCannotGrantItselfAnything) {
    TempTree tree;
    tree.write("packs/demo/plugin.json", manifest_of("demo"));
    tree.write("packs/demo/permissions.json", request_of("demo", { "world.write" }));

    PluginHost::instance().load_all(tree.root() / "packs", tree.root() / "grants");
    const Plugin* plugin = find_plugin("demo");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
    EXPECT_TRUE(plugin->effective.empty());
}

TEST(PluginHost, GrantNarrowsTheRequest) {
    TempTree tree;
    tree.write("packs/demo/plugin.json", manifest_of("demo"));
    tree.write("packs/demo/permissions.json",
        request_of("demo", { "log.write", "chat.send" }));
    tree.write("grants/demo.json", grant_of("demo", { "log.write", "player.kick" }));

    PluginHost::instance().load_all(tree.root() / "packs", tree.root() / "grants");
    const Plugin* plugin = find_plugin("demo");
    ASSERT_NE(plugin, nullptr);
    ASSERT_EQ(plugin->effective.size(), 1u);
    EXPECT_EQ(plugin->effective[0], "log.write");
}

TEST(PluginHost, FolderMustMatchTheId) {
    TempTree tree;
    tree.write("packs/other/plugin.json", manifest_of("demo"));
    tree.write("packs/other/permissions.json", request_of("demo", { "log.write" }));

    PluginHost::instance().load_all(tree.root() / "packs", tree.root() / "grants");
    const Plugin* plugin = find_plugin("demo");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->accepted);
    EXPECT_NE(plugin->status.find("folder name"), std::string::npos);
}

TEST(PluginHost, RequestMustNameTheManifestId) {
    TempTree tree;
    tree.write("packs/demo/plugin.json", manifest_of("demo"));
    tree.write("packs/demo/permissions.json", request_of("other", { "log.write" }));

    PluginHost::instance().load_all(tree.root() / "packs", tree.root() / "grants");
    const Plugin* plugin = find_plugin("demo");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->accepted);
}

TEST(PluginHost, MissingPacksDirectoryIsNotAnError) {
    TempTree tree;
    PluginHost::instance().load_all(tree.root() / "packs", tree.root() / "grants");
    EXPECT_TRUE(PluginHost::instance().plugins().empty());
}

#if defined(TERILA_HAVE_WASMTIME)

namespace {

    // The address the host writes the service directory to, and the handle field of its first
    // entry: sixteen header bytes and a four-byte entry prefix in.
    constexpr std::int32_t kDirectory = 0x0400;
    constexpr std::int32_t kFirstHandle = kDirectory + 20;

    terila::plugin::PlayerRow row_of(std::int32_t entity, const std::string& name,
        std::int32_t dimension, double x, double y, double z, std::int32_t mode) {
        terila::plugin::PlayerRow row;
        row.entity = entity;
        row.name = name;
        row.dimension = dimension;
        row.x = x;
        row.y = y;
        row.z = z;
        row.game_mode = mode;
        return row;
    }

    void section(std::string& out, unsigned char id, const std::string& payload) {
        out.push_back(static_cast<char>(id));
        out.push_back(static_cast<char>(payload.size()));
        out += payload;
    }

    std::string export_of(const std::string& name, unsigned char index) {
        std::string out(1, static_cast<char>(name.size()));
        out += name;
        out.push_back('\x00');
        out.push_back(static_cast<char>(index));
        return out;
    }

    std::string memory_export() {
        std::string out(1, static_cast<char>(6));
        out += "memory";
        out.push_back('\x02');
        out.push_back('\x00');
        return out;
    }

    // Signed LEB128, because a constant like 0x414 does not fit in one byte.
    std::string i32_const(std::int32_t value) {
        std::string out("\x41", 1);
        std::uint32_t rest = static_cast<std::uint32_t>(value);
        while (true) {
            const auto byte = static_cast<unsigned char>(rest & 0x7f);
            rest >>= 7;
            const bool done = (rest == 0 && (byte & 0x40) == 0) ||
                (rest == 0x1ffffffu && (byte & 0x40) != 0);
            out.push_back(static_cast<char>(done ? byte : (byte | 0x80)));
            if (done) return out;
        }
    }

    // The smallest module with both halves of the lifecycle: an entry point the host calls with
    // the directory address, and a two-argument export, so a test can prove a loaded instance
    // is callable. `code` is what the entry point returns; `traps` makes it refuse to start.
    std::string module_with_entry(bool traps, std::int32_t code) {
        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x02", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x02\x7f\x7f\x01\x7f", 6));
        section(bytes, 3, std::string("\x02\x00\x01", 3));
        section(bytes, 5, std::string("\x01\x00\x01", 3));
        std::string exports(std::string("\x03", 1));
        exports += memory_export();
        exports += export_of("terila_main", 0);
        exports += export_of("hook", 1);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        if (traps) {
            entry += std::string("\x00\x0b", 2);
        } else {
            entry += i32_const(code);
            entry += std::string("\x0b", 1);
        }
        std::string hook(std::string("\x00", 1));
        hook += i32_const(7);
        hook += std::string("\x0b", 1);

        std::string code_section(std::string("\x02", 1));
        for (const std::string* body : { &entry, &hook }) {
            code_section.push_back(static_cast<char>(body->size()));
            code_section += *body;
        }
        section(bytes, 10, code_section);
        return bytes;
    }

    // A module that can be handed a chat line: the entry point, plus an export with the chat
    // handler's signature that answers `takes`. One means the plugin owns the line.
    std::string module_with_chat(std::int32_t takes) {
        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x02", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x03\x7f\x7f\x7f\x01\x7f", 7));
        section(bytes, 3, std::string("\x02\x00\x01", 3));
        section(bytes, 5, std::string("\x01\x00\x01", 3));
        std::string exports(std::string("\x03", 1));
        exports += memory_export();
        exports += export_of("terila_main", 0);
        exports += export_of("terila_chat", 1);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += std::string("\x41\x00\x0b", 3);
        std::string chat(std::string("\x00", 1));
        chat += i32_const(takes);
        chat += std::string("\x0b", 1);

        std::string code_section(std::string("\x02", 1));
        for (const std::string* body : { &entry, &chat }) {
            code_section.push_back(static_cast<char>(body->size()));
            code_section += *body;
        }
        section(bytes, 10, code_section);
        return bytes;
    }

    // A module that reaches one host function through the handle the host handed out: it loads
    // that handle out of the directory instead of naming a number itself. The entry point makes
    // `calls` calls and answers zero; `again` repeats one call and hands back its status, so a
    // test observes the host's answers one at a time. `bump` calls through a handle one past
    // the real one.
    std::string module_using(const std::string& function, int calls, int arguments,
        std::int32_t target, bool bump) {
        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x04", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x03\x7f\x7f\x7f\x01\x7f", 7) +
            std::string("\x60\x04\x7f\x7f\x7f\x7f\x01\x7f", 8) +
            std::string("\x60\x02\x7f\x7f\x01\x7f", 6));

        std::string import(std::string("\x01\x06terila", 8));
        import.push_back(static_cast<char>(function.size()));
        import += function;
        import.push_back('\x00');
        import.push_back(arguments == 4 ? '\x02' : '\x01');
        section(bytes, 2, import);

        section(bytes, 3, std::string("\x02\x00\x03", 3));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x03", 1));
        exports += memory_export();
        exports += export_of("terila_main", 1);
        exports += export_of("again", 2);
        section(bytes, 7, exports);

        const auto call_body = [&]() {
            std::string body = i32_const(kFirstHandle);
            body += std::string("\x28\x02\x00", 3);           // i32.load: the handle
            if (bump) body += std::string("\x41\x01\x6a", 3);  // handle + 1
            if (arguments == 4) body += i32_const(target);
            body += i32_const(16);
            body += i32_const(16);
            body += std::string("\x10\x00", 2);                // call the import
            return body;
        };

        std::string entry(std::string("\x00", 1));
        for (int i = 0; i < calls; ++i) {
            entry += call_body();
            entry += std::string("\x1a", 1);  // the entry point answers zero
        }
        entry += std::string("\x41\x00\x0b", 3);

        std::string again(std::string("\x00", 1));
        again += call_body();
        again += std::string("\x0b", 1);

        std::string code(std::string("\x02", 1));
        for (const std::string* body : { &entry, &again }) {
            code.push_back(static_cast<char>(body->size()));
            code += *body;
        }
        section(bytes, 10, code);

        std::string data(std::string("\x01\x00\x41\x10\x0b\x10", 6));
        data += "hello from wasm\n";
        section(bytes, 11, data);
        return bytes;
    }

    // An entry point that starts and one function that always traps, so the trap policy can be
    // driven without a real event.
    std::string module_with_a_trap() {
        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x02", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x02\x7f\x7f\x01\x7f", 6));
        section(bytes, 3, std::string("\x02\x00\x01", 3));
        section(bytes, 5, std::string("\x01\x00\x01", 3));
        std::string exports(std::string("\x03", 1));
        exports += memory_export();
        exports += export_of("terila_main", 0);
        exports += export_of("boom", 1);
        section(bytes, 7, exports);
        section(bytes, 10, std::string("\x02", 1) +
            std::string("\x04\x00\x41\x00\x0b", 5) +
            std::string("\x03\x00\x00\x0b", 4));
        return bytes;
    }

    // A module that reads the player list through the handle it was given. `attempt` takes the
    // index and the buffer address as arguments, so a test drives the host one call at a time,
    // and the two readers answer fields the host wrote.
    std::string module_reading_players() {
        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x03", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x02\x7f\x7f\x01\x7f", 6) +
            std::string("\x60\x03\x7f\x7f\x7f\x01\x7f", 7));

        const std::string read = "terila_players_read";
        std::string import(std::string("\x01\x06terila", 8));
        import.push_back(static_cast<char>(read.size()));
        import += read;
        import += std::string("\x00\x02", 2);
        section(bytes, 2, import);

        section(bytes, 3, std::string("\x04\x00\x01\x01\x01", 5));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x05", 1));
        exports += memory_export();
        exports += export_of("terila_main", 1);
        exports += export_of("attempt", 2);
        exports += export_of("read_entity", 3);
        exports += export_of("read_game_mode", 4);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += std::string("\x41\x00\x0b", 3);

        std::string attempt(std::string("\x00", 1));
        attempt += i32_const(kFirstHandle);
        attempt += std::string("\x28\x02\x00", 3);
        attempt += std::string("\x20\x00", 2);  // local 0: the index
        attempt += std::string("\x20\x01", 2);  // local 1: the buffer address
        attempt += std::string("\x10\x00\x0b", 3);

        std::string entity(std::string("\x00", 1));
        entity += i32_const(16);
        entity += std::string("\x28\x02\x00\x0b", 4);

        std::string mode(std::string("\x00", 1));
        mode += i32_const(112);  // 16 + the record's game_mode offset
        mode += std::string("\x28\x02\x00\x0b", 4);

        std::string code(std::string("\x04", 1));
        for (const std::string* body : { &entry, &attempt, &entity, &mode }) {
            code.push_back(static_cast<char>(body->size()));
            code += *body;
        }
        section(bytes, 10, code);
        return bytes;
    }

    // A module that reads the directory itself: the magic, the entry count, and the first
    // entry's api id and handle. This is how a test sees exactly what the host wrote before the
    // entry point ran.
    std::string module_inspecting_directory() {
        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x02", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x02\x7f\x7f\x01\x7f", 6));
        section(bytes, 3, std::string("\x05\x00\x01\x01\x01\x01", 6));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x06", 1));
        exports += memory_export();
        exports += export_of("terila_main", 0);
        exports += export_of("read_magic", 1);
        exports += export_of("read_count", 2);
        exports += export_of("read_api", 3);
        exports += export_of("read_handle", 4);
        section(bytes, 7, exports);

        const std::string load32 = std::string("\x28\x02\x00", 3);
        const std::string load16 = std::string("\x2f\x01\x00", 3);  // i32.load16_u
        const auto reader = [](std::int32_t address, const std::string& opcode) {
            std::string body(std::string("\x00", 1));
            body += i32_const(address);
            body += opcode;
            body += std::string("\x0b", 1);
            return body;
        };

        std::string entry(std::string("\x00", 1));
        entry += std::string("\x41\x00\x0b", 3);
        const std::vector<std::string> bodies{
            entry,
            reader(kDirectory, load32),
            reader(kDirectory + 12, load32),
            reader(kDirectory + 16, load16),
            reader(kFirstHandle, load32),
        };

        std::string code(1, static_cast<char>(bodies.size()));
        for (const std::string& body : bodies) {
            code.push_back(static_cast<char>(body.size()));
            code += body;
        }
        section(bytes, 10, code);
        return bytes;
    }

    // A module that registers one command from its entry point: the name sits in its own data
    // segment and the handle is loaded out of the directory, so the registration is not a
    // number the host handed to the test.
    std::string module_registering(const std::string& name) {
        constexpr std::int32_t kName = 64;
        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x02", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x04\x7f\x7f\x7f\x7f\x01\x7f", 8));

        std::string import(std::string("\x01\x06terila", 8));
        import.push_back(static_cast<char>(23));  // "terila_command_register"
        import += "terila_command_register";
        import.push_back('\x00');
        import.push_back('\x01');
        section(bytes, 2, import);

        section(bytes, 3, std::string("\x01\x00", 2));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x02", 1));
        exports += memory_export();
        exports += export_of("terila_main", 1);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += i32_const(kFirstHandle);
        entry += std::string("\x28\x02\x00", 3);  // i32.load: the handle the host wrote
        entry += i32_const(kName);
        entry += i32_const(static_cast<std::int32_t>(name.size()));
        entry += i32_const(0);                    // the level: every player may run it
        entry += std::string("\x10\x00", 2);      // call the import
        entry += std::string("\x1a", 1);          // its status is not this test's concern
        entry += std::string("\x41\x00\x0b", 3);

        std::string code(std::string("\x01", 1));
        code.push_back(static_cast<char>(entry.size()));
        code += entry;
        section(bytes, 10, code);

        // The data segment comes after the code: the format fixes the order of the sections.
        std::string data(std::string("\x01", 1));
        data += std::string("\x00", 1);
        data += i32_const(kName);
        data += std::string("\x0b", 1);
        data.push_back(static_cast<char>(name.size()));
        data += name;
        section(bytes, 11, data);
        return bytes;
    }

} // namespace

// The context the SDK reads: the host writes the header and one entry per granted service
// before the entry point runs, with handles it can then re-validate.
TEST(PluginHostRuntime, DirectoryIsWrittenBeforeTheEntryPointRuns) {
    TempTree tree;
    tree.write("packs/dir/plugin.json", manifest_of("dir"));
    tree.write("packs/dir/permissions.json",
        request_of("dir", { "log.write", "chat.send", "player.read" }));
    tree.write("grants/dir.json",
        grant_of("dir", { "log.write", "chat.send", "player.read" }));
    tree.write_text("packs/dir/plugin.wasm", module_inspecting_directory());

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("dir");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t value = 0;
    std::string error;
    EXPECT_TRUE(host.call("dir", "read_magic", 1, 0, value, error)) << error;
    EXPECT_EQ(static_cast<std::uint32_t>(value), 0x54435458u);
    EXPECT_TRUE(host.call("dir", "read_count", 1, 0, value, error)) << error;
    EXPECT_EQ(value, 3);
    EXPECT_TRUE(host.call("dir", "read_api", 1, 0, value, error)) << error;
    EXPECT_EQ(value, 1);  // log sorts first
    EXPECT_TRUE(host.call("dir", "read_handle", 1, 0, value, error)) << error;
    EXPECT_EQ(value, 1);  // handles start at one, so zero means "not granted"
}

// A registered command is what puts the word in the tree the server sends, so the client lists
// and completes it while the player types.
TEST(PluginHostRuntime, ARegisteredCommandIsOfferedToTheClient) {
    TempTree tree;
    tree.write("packs/hello/plugin.json", manifest_of("hello"));
    tree.write("packs/hello/permissions.json", request_of("hello", { "command.register" }));
    tree.write("grants/hello.json", grant_of("hello", { "command.register" }));
    tree.write_text("packs/hello/plugin.wasm", module_registering("hello"));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("hello");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;
    EXPECT_EQ(host.commands(), std::vector<std::string>{ "hello" });

    // The name leaves with the plugin: nothing would answer the line afterwards.
    host.unload_all();
    EXPECT_TRUE(host.commands().empty());
}

// Without the grant the import is never defined, so the module fails to link instead of
// registering a word nothing checked against.
TEST(PluginHostRuntime, ACommandWithoutTheGrantNeverLinks) {
    TempTree tree;
    tree.write("packs/quiet/plugin.json", manifest_of("quiet"));
    tree.write("packs/quiet/permissions.json",
        request_of("quiet", { "log.write", "command.register" }));
    tree.write("grants/quiet.json", grant_of("quiet", { "log.write" }));
    tree.write_text("packs/quiet/plugin.wasm", module_registering("quiet"));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("quiet");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
    EXPECT_FALSE(plugin->status.empty());
    EXPECT_TRUE(host.commands().empty());
}

// A service the grant left out is not in the directory at all, which is what the SDK reads as
// "not granted" and answers without entering the host.
TEST(PluginHostRuntime, TheDirectoryHoldsOnlyTheGrantedServices) {
    TempTree tree;
    tree.write("packs/quiet/plugin.json", manifest_of("quiet"));
    tree.write("packs/quiet/permissions.json",
        request_of("quiet", { "log.write", "chat.send" }));
    tree.write("grants/quiet.json", grant_of("quiet", { "chat.send" }));
    tree.write_text("packs/quiet/plugin.wasm", module_inspecting_directory());

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("quiet");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t value = 0;
    std::string error;
    EXPECT_TRUE(host.call("quiet", "read_count", 1, 0, value, error)) << error;
    EXPECT_EQ(value, 1);
    EXPECT_TRUE(host.call("quiet", "read_api", 1, 0, value, error)) << error;
    EXPECT_EQ(value, 2);  // chat, the only service this plugin holds
}

// The import layer is the security boundary: a granted function is linked in, the handle the
// host wrote is read out of guest memory, and the call crosses it correctly.
TEST(PluginHostRuntime, LogWriteImportIsLinkedAndCallable) {
    TempTree tree;
    tree.write("packs/logging/plugin.json", manifest_of("logging"));
    tree.write("packs/logging/permissions.json", request_of("logging", { "log.write" }));
    tree.write("grants/logging.json", grant_of("logging", { "log.write" }));
    tree.write_text("packs/logging/plugin.wasm",
        module_using("terila_log_write", 1, 3, 0, false));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("logging");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;
    EXPECT_EQ(host.live_stores(), 1u);

    std::int32_t result = -1;
    std::string error;
    EXPECT_TRUE(host.call("logging", "again", 1, 0, result, error)) << error;
    EXPECT_EQ(result, 0);
}

// A handle the host never handed out is refused: the number is not authority, the table is.
TEST(PluginHostRuntime, AHandleThePluginWasNotGivenReachesNothing) {
    TempTree tree;
    tree.write("packs/guessing/plugin.json", manifest_of("guessing"));
    tree.write("packs/guessing/permissions.json", request_of("guessing", { "log.write" }));
    tree.write("grants/guessing.json", grant_of("guessing", { "log.write" }));
    tree.write_text("packs/guessing/plugin.wasm",
        module_using("terila_log_write", 1, 3, 0, true));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("guessing");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = 0;
    std::string error;
    EXPECT_TRUE(host.call("guessing", "again", 1, 0, result, error)) << error;
    EXPECT_EQ(result, -6);
}

// A capability the plugin does not hold is not linked, so the module cannot start at all and
// the refusal names the import.
TEST(PluginHostRuntime, AnImportThatWasNotGrantedIsRefusedBeforeItRuns) {
    TempTree tree;
    tree.write("packs/asking/plugin.json", manifest_of("asking"));
    tree.write("packs/asking/permissions.json", request_of("asking", { "chat.send" }));
    tree.write("grants/asking.json", grant_of("asking", { "chat.send" }));
    tree.write_text("packs/asking/plugin.wasm",
        module_using("terila_log_write", 1, 3, 0, false));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("asking");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
    EXPECT_NE(plugin->status.find("terila_log_write"), std::string::npos) << plugin->status;
    EXPECT_EQ(host.live_stores(), 0u);
}

// chat.send leaves through the host's sink with a folded line, and the sink is what the server
// points at the player hub.
TEST(PluginHostRuntime, ChatSendReachesTheHostSink) {
    TempTree tree;
    tree.write("packs/talker/plugin.json", manifest_of("talker"));
    tree.write("packs/talker/permissions.json", request_of("talker", { "chat.send" }));
    tree.write("grants/talker.json", grant_of("talker", { "chat.send" }));
    tree.write_text("packs/talker/plugin.wasm",
        module_using("terila_chat_send", 1, 4, 0, false));

    PluginHost& host = PluginHost::instance();
    std::string heard;
    std::int32_t heard_target = -1;
    host.set_chat_sink([&](std::int32_t target, std::string_view text) {
        heard = std::string(text);
        heard_target = target;
        return true;
    });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        host.set_chat_sink(nullptr);
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("talker");
    ASSERT_NE(plugin, nullptr);
    EXPECT_TRUE(plugin->enabled) << plugin->status;
    EXPECT_EQ(heard, "hello from wasm");
    EXPECT_EQ(heard_target, 0);  // target 0 means every player

    // Without a sink the call reports that the host cannot serve it, and nothing crashes.
    host.set_chat_sink(nullptr);
    std::int32_t result = 0;
    std::string error;
    EXPECT_TRUE(host.call("talker", "again", 1, 0, result, error)) << error;
    EXPECT_EQ(result, -3);
}

// A target that names no online player is a bad argument, not a delivery: the sink refuses it
// and the guest gets -1.
TEST(PluginHostRuntime, ChatSendRejectsATargetThatIsNotOnline) {
    TempTree tree;
    tree.write("packs/whisper/plugin.json", manifest_of("whisper"));
    tree.write("packs/whisper/permissions.json", request_of("whisper", { "chat.send" }));
    tree.write("grants/whisper.json", grant_of("whisper", { "chat.send" }));
    tree.write_text("packs/whisper/plugin.wasm",
        module_using("terila_chat_send", 1, 4, 7, false));

    PluginHost& host = PluginHost::instance();
    std::string heard;
    std::int32_t heard_target = -1;
    host.set_chat_sink([&](std::int32_t target, std::string_view text) {
        if (target != 0 && target != 3) return false;  // only player 3 is online
        heard = std::string(text);
        heard_target = target;
        return true;
    });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        host.set_chat_sink(nullptr);
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("whisper");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;
    EXPECT_TRUE(heard.empty());
    EXPECT_EQ(heard_target, -1);

    std::int32_t result = 0;
    std::string error;
    EXPECT_TRUE(host.call("whisper", "again", 1, 0, result, error)) << error;
    EXPECT_EQ(result, -1);
    host.set_chat_sink(nullptr);
}

// The record crosses in one fixed-size write: the guest sees the entity id and the game mode
// where the SDK's PlayerView puts them.
TEST(PluginHostRuntime, PlayerReadWritesTheRecordIntoGuestMemory) {
    TempTree tree;
    tree.write("packs/reader/plugin.json", manifest_of("reader"));
    tree.write("packs/reader/permissions.json", request_of("reader", { "player.read" }));
    tree.write("grants/reader.json", grant_of("reader", { "player.read" }));
    tree.write_text("packs/reader/plugin.wasm", module_reading_players());

    PluginHost& host = PluginHost::instance();
    std::vector<terila::plugin::PlayerRow> online{
        row_of(9, "Steve", 1, 10.5, 64.0, -2.0, 1),
        row_of(5, "Alex", 0, 1.5, 65.25, 3.5, 0),
    };
    host.set_player_source({ [&online] { return online.size(); },
        [&online](std::size_t index, terila::plugin::PlayerRow& row) {
            if (index >= online.size()) return false;
            row = online[index];
            return true;
        } });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        host.set_player_source({});
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("reader");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = 0;
    std::string error;
    EXPECT_TRUE(host.call("reader", "attempt", 0, 16, result, error)) << error;
    EXPECT_EQ(result, terila::plugin::kPlayerRecordSize);
    EXPECT_TRUE(host.call("reader", "read_entity", 1, 0, result, error)) << error;
    EXPECT_EQ(result, 9);
    EXPECT_TRUE(host.call("reader", "read_game_mode", 1, 0, result, error)) << error;
    EXPECT_EQ(result, 1);

    host.set_player_source({});
}

// An index the source does not have is a bad argument, not a player.
TEST(PluginHostRuntime, PlayerReadRejectsAnIndexThatIsNotOnline) {
    TempTree tree;
    tree.write("packs/late/plugin.json", manifest_of("late"));
    tree.write("packs/late/permissions.json", request_of("late", { "player.read" }));
    tree.write("grants/late.json", grant_of("late", { "player.read" }));
    tree.write_text("packs/late/plugin.wasm", module_reading_players());

    PluginHost& host = PluginHost::instance();
    host.set_player_source({ [] { return std::size_t{ 1 }; },
        [](std::size_t index, terila::plugin::PlayerRow& row) {
            if (index != 0) return false;
            row = row_of(5, "Alex", 0, 0.0, 0.0, 0.0, 0);
            return true;
        } });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        host.set_player_source({});
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("late");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = 0;
    std::string error;
    EXPECT_TRUE(host.call("late", "attempt", 3, 16, result, error)) << error;
    EXPECT_EQ(result, -1);

    host.set_player_source({});
}

// A buffer that is not entirely inside the guest's memory is refused before the host reads
// anything.
TEST(PluginHostRuntime, PlayerReadRefusesABufferOutsideGuestMemory) {
    TempTree tree;
    tree.write("packs/tiny/plugin.json", manifest_of("tiny"));
    tree.write("packs/tiny/permissions.json", request_of("tiny", { "player.read" }));
    tree.write("grants/tiny.json", grant_of("tiny", { "player.read" }));
    tree.write_text("packs/tiny/plugin.wasm", module_reading_players());

    PluginHost& host = PluginHost::instance();
    host.set_player_source({ [] { return std::size_t{ 1 }; },
        [](std::size_t, terila::plugin::PlayerRow& row) {
            row = row_of(5, "Alex", 0, 0.0, 0.0, 0.0, 0);
            return true;
        } });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        host.set_player_source({});
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("tiny");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = 0;
    std::string error;
    EXPECT_TRUE(host.call("tiny", "attempt", 0, 0x7ffffff0, result, error)) << error;
    EXPECT_EQ(result, -5);

    host.set_player_source({});
}

// A plugin that keeps trapping is released: the call is dropped, the count is kept, and once
// it reaches kMaxTraps the instance is gone instead of failing on every event.
TEST(PluginHostRuntime, RepeatedTrapsDisableThePlugin) {
    TempTree tree;
    tree.write("packs/boomy/plugin.json", manifest_of("boomy"));
    tree.write("packs/boomy/permissions.json", request_of("boomy", { "log.write" }));
    tree.write("grants/boomy.json", grant_of("boomy", { "log.write" }));
    tree.write_text("packs/boomy/plugin.wasm", module_with_a_trap());

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("boomy");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;
    EXPECT_EQ(host.live_stores(), 1u);

    std::int32_t result = 0;
    std::string error;
    for (std::int32_t i = 0; i < terila::plugin::kMaxTraps; ++i) {
        ASSERT_FALSE(host.call("boomy", "boom", 1, 0, result, error));
        ASSERT_EQ(error, "trapped");
    }

    EXPECT_EQ(host.live_stores(), 0u);
    const Plugin* disabled = find_plugin("boomy");
    ASSERT_NE(disabled, nullptr);
    EXPECT_FALSE(disabled->enabled);
    EXPECT_EQ(disabled->status, "disabled: it trapped " +
        std::to_string(terila::plugin::kMaxTraps) + " times");

    EXPECT_FALSE(host.call("boomy", "boom", 1, 0, result, error));
    EXPECT_EQ(error, "not loaded");
}

// Fuel is the grant's number, not a constant in the host: one unit is not enough to run the
// entry point, and a hook that overruns is refused like any other trap.
TEST(PluginHostRuntime, FuelPerCallStopsARunawayEntryPoint) {
    TempTree tree;
    tree.write("packs/thrifty/plugin.json", manifest_of("thrifty"));
    tree.write("packs/thrifty/permissions.json", request_of("thrifty", { "log.write" }));
    tree.write("grants/thrifty.json", grant_with_limits("thrifty", { "log.write" }, 1, 100));
    tree.write_text("packs/thrifty/plugin.wasm",
        module_using("terila_log_write", 1, 3, 0, false));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("thrifty");
    ASSERT_NE(plugin, nullptr);
    EXPECT_EQ(plugin->fuel_per_call, 1);
    EXPECT_FALSE(plugin->enabled);
    EXPECT_EQ(plugin->status, "refused: terila_main trapped");
    EXPECT_EQ(host.live_stores(), 0u);
}

// The event budget is the grant's too: the second line inside one window is dropped with the
// documented -2 instead of being written.
TEST(PluginHostRuntime, LogBudgetDropsTheExtraLine) {
    TempTree tree;
    tree.write("packs/chatty/plugin.json", manifest_of("chatty"));
    tree.write("packs/chatty/permissions.json", request_of("chatty", { "log.write" }));
    tree.write("grants/chatty.json", grant_with_limits("chatty", { "log.write" },
        terila::plugin::kDefaultFuelPerCall, 1));
    tree.write_text("packs/chatty/plugin.wasm",
        module_using("terila_log_write", 1, 3, 0, false));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("chatty");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;
    EXPECT_EQ(plugin->events_per_second, 1);

    std::int32_t result = 0;
    std::string error;
    EXPECT_TRUE(host.call("chatty", "again", 1, 0, result, error)) << error;
    EXPECT_EQ(result, -2);
}

// The entry point's own answer is the plugin's status: a nonzero code keeps it off and the
// code is what the operator sees.
TEST(PluginHostRuntime, AnEntryPointThatReturnsACodeKeepsThePluginOff) {
    TempTree tree;
    tree.write("packs/declining/plugin.json", manifest_of("declining"));
    tree.write("packs/declining/permissions.json", request_of("declining", { "log.write" }));
    tree.write("grants/declining.json", grant_of("declining", { "log.write" }));
    tree.write_text("packs/declining/plugin.wasm", module_with_entry(false, -1));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("declining");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
    EXPECT_EQ(plugin->status, "refused: terila_main returned -1");
    EXPECT_EQ(host.live_stores(), 0u);
}

// The leak this guards against: an instance registered before the entry point ran stayed in
// the host after the hook was refused, so it kept its store and was still reachable.
TEST(PluginHostRuntime, RefusedEntryPointLeavesNoStoreOrInstance) {
    TempTree tree;
    tree.write("packs/refusing/plugin.json", manifest_of("refusing"));
    tree.write("packs/refusing/permissions.json", request_of("refusing", { "log.write" }));
    tree.write("grants/refusing.json", grant_of("refusing", { "log.write" }));
    tree.write_text("packs/refusing/plugin.wasm", module_with_entry(true, 0));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("refusing");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
    EXPECT_EQ(plugin->status, "refused: terila_main trapped");

    // Reachable would mean the refused instance is still alive in the host.
    std::int32_t result = 0;
    std::string error;
    EXPECT_FALSE(host.call("refusing", "hook", 1, 0, result, error));
    EXPECT_EQ(error, "not loaded");
    EXPECT_EQ(host.live_stores(), 0u);
}

// The other half of the proof: an accepted plugin really does hold one store, so a count of
// zero above is not the counter being blind.
TEST(PluginHostRuntime, EnabledPluginHoldsOneStoreUntilUnload) {
    TempTree tree;
    tree.write("packs/working/plugin.json", manifest_of("working"));
    tree.write("packs/working/permissions.json", request_of("working", { "log.write" }));
    tree.write("grants/working.json", grant_of("working", { "log.write" }));
    tree.write_text("packs/working/plugin.wasm", module_with_entry(false, 0));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("working");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;
    EXPECT_EQ(host.live_stores(), 1u);

    std::int32_t result = 0;
    std::string error;
    EXPECT_TRUE(host.call("working", "hook", 1, 0, result, error)) << error;
    EXPECT_EQ(result, 7);

    host.unload_all();
    EXPECT_EQ(host.live_stores(), 0u);
    EXPECT_TRUE(host.plugins().empty());
}

// A typed line reaches the plugin that holds chat.receive, and its answer decides whether the
// server's own command registry ever sees it.
TEST(PluginHostRuntime, AChatLineReachesThePluginThatHoldsChatReceive) {
    TempTree tree;
    tree.write("packs/owner/plugin.json", manifest_of("owner"));
    tree.write("packs/owner/permissions.json", request_of("owner", { "chat.receive" }));
    tree.write("grants/owner.json", grant_of("owner", { "chat.receive" }));
    tree.write_text("packs/owner/plugin.wasm", module_with_chat(1));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("owner");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;
    EXPECT_TRUE(host.dispatch_chat(7, uuid_with(7), "sender", "/selam"));
}

// The capability is the permission: a plugin that did not ask for chat.receive is never
// handed a line, whatever its module exports.
TEST(PluginHostRuntime, APluginWithoutTheChatReceiveGrantIsNeverHandedALine) {
    TempTree tree;
    tree.write("packs/mute/plugin.json", manifest_of("mute"));
    tree.write("packs/mute/permissions.json", request_of("mute", { "log.write" }));
    tree.write("grants/mute.json", grant_of("mute", { "log.write" }));
    tree.write_text("packs/mute/plugin.wasm", module_with_chat(1));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("mute");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;
    EXPECT_FALSE(host.dispatch_chat(7, uuid_with(7), "sender", "/selam"));
}

// A plugin that answers zero leaves the line alone, and so does one whose module has no chat
// handler at all: the server's own commands keep working in both cases.
TEST(PluginHostRuntime, AnUnansweredLineStaysTheServersOwnCommand) {
    TempTree tree;
    tree.write("packs/passing/plugin.json", manifest_of("passing"));
    tree.write("packs/passing/permissions.json", request_of("passing", { "chat.receive" }));
    tree.write("grants/passing.json", grant_of("passing", { "chat.receive" }));
    tree.write_text("packs/passing/plugin.wasm", module_with_chat(0));
    tree.write("packs/quiet2/plugin.json", manifest_of("quiet2"));
    tree.write("packs/quiet2/permissions.json", request_of("quiet2", { "chat.receive" }));
    tree.write("grants/quiet2.json", grant_of("quiet2", { "chat.receive" }));
    tree.write_text("packs/quiet2/plugin.wasm", module_with_entry(false, 0));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    ASSERT_TRUE(find_plugin("passing") != nullptr && find_plugin("passing")->enabled);
    ASSERT_TRUE(find_plugin("quiet2") != nullptr && find_plugin("quiet2")->enabled);
    EXPECT_FALSE(host.dispatch_chat(7, uuid_with(7), "sender", "/help"));
}

#endif // TERILA_HAVE_WASMTIME

#if defined(TERILA_HAVE_WASMTIME)

namespace {

    // A module that announces with chat.send whatever the host tells it about a player: the
    // handler sends the entity id it was given, so the test reads that id back out of the chat
    // sink. The export is named by the caller, so one builder covers join and leave.
    std::string module_announcing(const std::string& event) {
        constexpr std::int32_t kText = 64;
        const std::string text = "join";

        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x02", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x04\x7f\x7f\x7f\x7f\x01\x7f", 8));

        std::string import(std::string("\x01\x06terila", 8));
        import.push_back(static_cast<char>(16));  // "terila_chat_send"
        import += "terila_chat_send";
        import.push_back('\x00');
        import.push_back('\x01');
        section(bytes, 2, import);

        section(bytes, 3, std::string("\x02\x00\x00", 3));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x03", 1));
        exports += memory_export();
        exports += export_of("terila_main", 1);
        exports += export_of(event, 2);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += std::string("\x41\x00\x0b", 3);

        std::string announce(std::string("\x00", 1));
        announce += i32_const(kFirstHandle);
        announce += std::string("\x28\x02\x00", 3);  // i32.load: the chat handle
        announce += std::string("\x20\x00", 2);      // local 0: the entity id
        announce += i32_const(kText);
        announce += i32_const(static_cast<std::int32_t>(text.size()));
        announce += std::string("\x10\x00", 2);      // call the import
        announce += std::string("\x1a", 1);
        announce += std::string("\x41\x00\x0b", 3);

        std::string code(std::string("\x02", 1));
        for (const std::string* body : { &entry, &announce }) {
            code.push_back(static_cast<char>(body->size()));
            code += *body;
        }
        section(bytes, 10, code);

        std::string data(std::string("\x01", 1));
        data += std::string("\x00", 1);
        data += i32_const(kText);
        data += std::string("\x0b", 1);
        data.push_back(static_cast<char>(text.size()));
        data += text;
        section(bytes, 11, data);
        return bytes;
    }

} // namespace

// A join is news, not a claim: every plugin that holds player.events hears it, and the entity
// id it is told about is the one the players service reports.
TEST(PluginHostRuntime, APlayerJoinReachesThePluginThatHoldsPlayerEvents) {
    TempTree tree;
    tree.write("packs/greet/plugin.json", manifest_of("greet"));
    tree.write("packs/greet/permissions.json",
        request_of("greet", { "chat.send", "player.events" }));
    tree.write("grants/greet.json", grant_of("greet", { "chat.send", "player.events" }));
    tree.write_text("packs/greet/plugin.wasm", module_announcing("terila_join"));

    std::vector<std::pair<std::int32_t, std::string>> chat;
    PluginHost& host = PluginHost::instance();
    host.set_chat_sink([&chat](std::int32_t target, std::string_view line) {
        chat.emplace_back(target, std::string(line));
        return true;
    });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("greet");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    host.dispatch_player_event(7, true);
    ASSERT_EQ(chat.size(), 1u);
    EXPECT_EQ(chat[0].first, 7);
    EXPECT_EQ(chat[0].second, "join");

    // This module declares no leave handler, so a leave reaches nothing.
    host.dispatch_player_event(7, false);
    EXPECT_EQ(chat.size(), 1u);
}

// The capability is what decides, not the export: without the grant the host never calls it.
TEST(PluginHostRuntime, APluginWithoutThePlayerEventGrantIsNeverTold) {
    TempTree tree;
    tree.write("packs/quiet/plugin.json", manifest_of("quiet"));
    tree.write("packs/quiet/permissions.json",
        request_of("quiet", { "chat.send", "player.events" }));
    tree.write("grants/quiet.json", grant_of("quiet", { "chat.send" }));
    tree.write_text("packs/quiet/plugin.wasm", module_announcing("terila_join"));

    std::vector<std::pair<std::int32_t, std::string>> chat;
    PluginHost& host = PluginHost::instance();
    host.set_chat_sink([&chat](std::int32_t target, std::string_view line) {
        chat.emplace_back(target, std::string(line));
        return true;
    });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("quiet");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    host.dispatch_player_event(7, true);
    EXPECT_TRUE(chat.empty());
}

#if defined(TERILA_HAVE_WASMTIME)

namespace {

    // A module that asks the host to move player 7 to a position it carries in its own data
    // segment, so the bytes the host reads back are the bytes a plugin would have written.
    std::string module_teleporting() {
        constexpr std::int32_t kPosition = 128;
        constexpr std::int32_t kEntity = 7;

        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x02", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x03\x7f\x7f\x7f\x01\x7f", 7));

        std::string import(std::string("\x01\x06terila", 8));
        import.push_back(static_cast<char>(22));  // "terila_player_teleport"
        import += "terila_player_teleport";
        import.push_back('\x00');
        import.push_back('\x01');
        section(bytes, 2, import);

        section(bytes, 3, std::string("\x01\x00", 2));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x02", 1));
        exports += memory_export();
        exports += export_of("terila_main", 1);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += i32_const(kFirstHandle);
        entry += std::string("\x28\x02\x00", 3);  // i32.load: the players handle
        entry += i32_const(kEntity);
        entry += i32_const(kPosition);
        entry += std::string("\x10\x00", 2);      // call the import
        entry += std::string("\x1a", 1);
        entry += std::string("\x41\x00\x0b", 3);

        std::string code(std::string("\x01", 1));
        code.push_back(static_cast<char>(entry.size()));
        code += entry;
        section(bytes, 10, code);

        std::string data(std::string("\x01", 1));
        data += std::string("\x00", 1);
        data += i32_const(kPosition);
        data += std::string("\x0b", 1);
        data.push_back(static_cast<char>(40));
        data += std::string("\x00\x00\x00\x00\x00\x00\xf8\x3f\x00\x00\x00\x00\x00\x00\x50\x40\x00\x00\x00\x00\x00\x00\x0a\xc0\x00\x00\x00\x00\x00\x80\x56\x40\x00\x00\x00\x00\x00\x00\x2e\x40", 40);
        section(bytes, 11, data);
        return bytes;
    }

} // namespace

// player.teleport is the server's own move: the plugin writes a position, the host hands it to
// the connection that owns the player, and nothing about the destination is guessed here.
TEST(PluginHostRuntime, ATeleportFromAPluginReachesTheServer) {
    TempTree tree;
    tree.write("packs/port/plugin.json", manifest_of("port"));
    tree.write("packs/port/permissions.json", request_of("port", { "player.teleport" }));
    tree.write("grants/port.json", grant_of("port", { "player.teleport" }));
    tree.write_text("packs/port/plugin.wasm", module_teleporting());

    struct Move {
        std::int32_t entity = 0;
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        double yaw = 0.0;
        double pitch = 0.0;
    };
    std::vector<Move> moves;

    PluginHost& host = PluginHost::instance();
    host.set_player_teleport([&moves](std::int32_t entity, double x, double y, double z,
                                 double yaw, double pitch) {
        moves.push_back(Move{ entity, x, y, z, yaw, pitch });
        return true;
    });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("port");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    ASSERT_EQ(moves.size(), 1u);
    EXPECT_EQ(moves[0].entity, 7);
    EXPECT_DOUBLE_EQ(moves[0].x, 1.5);
    EXPECT_DOUBLE_EQ(moves[0].y, 64.0);
    EXPECT_DOUBLE_EQ(moves[0].z, -3.25);
    EXPECT_DOUBLE_EQ(moves[0].yaw, 90.0);
    EXPECT_DOUBLE_EQ(moves[0].pitch, 15.0);
}

// Without the grant the import is not defined, so a plugin cannot move anyone at all.
TEST(PluginHostRuntime, ATeleportWithoutTheGrantNeverLinks) {
    TempTree tree;
    tree.write("packs/quiet/plugin.json", manifest_of("quiet"));
    tree.write("packs/quiet/permissions.json",
        request_of("quiet", { "log.write", "player.teleport" }));
    tree.write("grants/quiet.json", grant_of("quiet", { "log.write" }));
    tree.write_text("packs/quiet/plugin.wasm", module_teleporting());

    std::vector<std::int32_t> moves;
    PluginHost& host = PluginHost::instance();
    host.set_player_teleport([&moves](std::int32_t entity, double, double, double, double,
                                 double) {
        moves.push_back(entity);
        return true;
    });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("quiet");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
    EXPECT_TRUE(moves.empty());
}

#endif

#if defined(TERILA_HAVE_WASMTIME)

namespace {

    // A module that asks the host to remove player 7, carrying the reason as the bytes of a
    // guest string rather than as a pointer the host could read on its own.
    std::string module_kicking(std::int32_t reason_length = 16) {
        constexpr std::int32_t kReason = 192;

        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x02", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x04\x7f\x7f\x7f\x7f\x01\x7f", 8));

        std::string import(std::string("\x01\x06terila", 8));
        import.push_back(static_cast<char>(18));  // "terila_player_kick"
        import += "terila_player_kick";
        import.push_back('\x00');
        import.push_back('\x01');
        section(bytes, 2, import);

        section(bytes, 3, std::string("\x01\x00", 2));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x02", 1));
        exports += memory_export();
        exports += export_of("terila_main", 1);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += i32_const(kFirstHandle);
        entry += std::string("\x28\x02\x00", 3);  // i32.load: the players handle
        entry += i32_const(7);
        entry += i32_const(kReason);
        entry += i32_const(reason_length);
        entry += std::string("\x10\x00", 2);      // call the import
        entry += std::string("\x1a", 1);
        entry += std::string("\x41\x00\x0b", 3);

        std::string code(std::string("\x01", 1));
        code.push_back(static_cast<char>(entry.size()));
        code += entry;
        section(bytes, 10, code);

        std::string data(std::string("\x01", 1));
        data += std::string("\x00", 1);
        data += i32_const(kReason);
        data += std::string("\x0b", 1);
        data.push_back(static_cast<char>(16));
        data += std::string("bye bye, player", 16);
        section(bytes, 11, data);
        return bytes;
    }

} // namespace

// The reason a plugin gives is the text the kicked client is shown, so it has to arrive whole.
TEST(PluginHostRuntime, AKickFromAPluginClosesThePlayerWithItsReason) {
    TempTree tree;
    tree.write("packs/out/plugin.json", manifest_of("out"));
    tree.write("packs/out/permissions.json", request_of("out", { "player.kick" }));
    tree.write("grants/out.json", grant_of("out", { "player.kick" }));
    tree.write_text("packs/out/plugin.wasm", module_kicking());

    struct Kick {
        std::int32_t entity = 0;
        std::string reason;
    };
    std::vector<Kick> kicks;

    PluginHost& host = PluginHost::instance();
    host.set_player_kick([&kicks](std::int32_t entity, std::string_view reason) {
        kicks.push_back(Kick{ entity, std::string(reason) });
        return true;
    });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("out");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    ASSERT_EQ(kicks.size(), 1u);
    EXPECT_EQ(kicks[0].entity, 7);
    EXPECT_EQ(kicks[0].reason, "bye bye, player");
}

// An empty reason still closes the player, but with a line of the host's own.
TEST(PluginHostRuntime, AnEmptyKickReasonIsReplacedByTheHost) {
    PluginHost& host = PluginHost::instance();
    std::vector<std::string> reasons;
    host.set_player_kick([&reasons](std::int32_t, std::string_view reason) {
        reasons.push_back(std::string(reason));
        return true;
    });

    TempTree tree;
    tree.write("packs/empty/plugin.json", manifest_of("empty"));
    tree.write("packs/empty/permissions.json", request_of("empty", { "player.kick" }));
    tree.write("grants/empty.json", grant_of("empty", { "player.kick" }));
    tree.write_text("packs/empty/plugin.wasm", module_kicking(0));
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    ASSERT_EQ(reasons.size(), 1u);
    EXPECT_FALSE(reasons[0].empty());
}

// Without the grant the import is not defined, so the module never reaches the server.
TEST(PluginHostRuntime, AKickWithoutTheGrantNeverLinks) {
    TempTree tree;
    tree.write("packs/mute/plugin.json", manifest_of("mute"));
    tree.write("packs/mute/permissions.json",
        request_of("mute", { "log.write", "player.kick" }));
    tree.write("grants/mute.json", grant_of("mute", { "log.write" }));
    tree.write_text("packs/mute/plugin.wasm", module_kicking());

    std::vector<std::int32_t> kicks;
    PluginHost& host = PluginHost::instance();
    host.set_player_kick([&kicks](std::int32_t entity, std::string_view) {
        kicks.push_back(entity);
        return true;
    });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("mute");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
    EXPECT_TRUE(kicks.empty());
}

#endif

#if defined(TERILA_HAVE_WASMTIME)

namespace {

    // A module that opens a two row window titled from its own data segment and answers a
    // click by writing back into a slot, so the test sees the click arrive rather than
    // trusting that the export ran.
    std::string module_windowed() {
        constexpr std::int32_t kTitle = 128;

        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x03", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x03\x7f\x7f\x7f\x01\x7f", 7) +
            std::string("\x60\x05\x7f\x7f\x7f\x7f\x7f\x01\x7f", 9));

        std::string imports(std::string("\x02", 1));
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(15));  // "terila_gui_open"
        imports += "terila_gui_open";
        imports.push_back('\x00');
        imports.push_back('\x02');
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(14));  // "terila_gui_set"
        imports += "terila_gui_set";
        imports.push_back('\x00');
        imports.push_back('\x02');
        section(bytes, 2, imports);

        section(bytes, 3, std::string("\x02\x00\x01", 3));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x03", 1));
        exports += memory_export();
        exports += export_of("terila_main", 2);
        exports += export_of("terila_gui_click", 3);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += i32_const(kFirstHandle);
        entry += std::string("\x28\x02\x00", 3);  // i32.load: the gui handle
        entry += i32_const(1);
        entry += i32_const(2);
        entry += i32_const(kTitle);
        entry += i32_const(4);
        entry += std::string("\x10\x00", 2);      // open
        entry += std::string("\x1a", 1);
        entry += std::string("\x41\x00\x0b", 3);

        std::string click_handler(std::string("\x00", 1));
        click_handler += i32_const(kFirstHandle);
        click_handler += std::string("\x28\x02\x00", 3);
        click_handler += std::string("\x20\x00", 2);  // the window id
        click_handler += std::string("\x20\x01", 2);  // the slot
        click_handler += i32_const(99);
        click_handler += std::string("\x20\x02", 2);  // the button, as the count
        click_handler += std::string("\x10\x01", 2);  // set
        click_handler += std::string("\x1a", 1);
        click_handler += std::string("\x41\x00\x0b", 3);

        std::string code(std::string("\x02", 1));
        code.push_back(static_cast<char>(entry.size()));
        code += entry;
        code.push_back(static_cast<char>(click_handler.size()));
        code += click_handler;
        section(bytes, 10, code);

        std::string data(std::string("\x01", 1));
        data += std::string("\x00", 1);
        data += i32_const(kTitle);
        data += std::string("\x0b", 1);
        data.push_back(static_cast<char>(4));
        data += std::string("shop", 4);
        section(bytes, 11, data);
        return bytes;
    }

} // namespace

// The plugin hands the host a title and a height; the frame and the player's own slots are the
// host's, which is what makes the window look like any other container.
TEST(PluginHostRuntime, AGuiOpenFromAPluginReachesTheServer) {
    TempTree tree;
    tree.write("packs/shop/plugin.json", manifest_of("shop"));
    tree.write("packs/shop/permissions.json", request_of("shop", { "gui.open" }));
    tree.write("grants/shop.json", grant_of("shop", { "gui.open" }));
    tree.write_text("packs/shop/plugin.wasm", module_windowed());

    std::vector<std::string> titles;
    std::vector<std::int32_t> entities;
    std::vector<std::int32_t> rows;

    PluginHost& host = PluginHost::instance();
    host.set_gui_sinks(
        [&](std::int32_t entity, std::int32_t height, std::string_view title) {
            entities.push_back(entity);
            rows.push_back(height);
            titles.push_back(std::string(title));
            return 41;
        },
        [](std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t) {
            return true;
        },
        [](std::int32_t, std::int32_t) { return true; });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("shop");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    ASSERT_EQ(entities.size(), 1u);
    EXPECT_EQ(entities[0], 1);
    EXPECT_EQ(rows[0], 2);
    EXPECT_EQ(titles[0], "shop");
}

// A click names the window the plugin was given, the slot and the button; a window that moved
// to another player is not the same window.
TEST(PluginHostRuntime, AClickOnAPluginWindowReachesItsPlugin) {
    TempTree tree;
    tree.write("packs/till/plugin.json", manifest_of("till"));
    tree.write("packs/till/permissions.json", request_of("till", { "gui.open" }));
    tree.write("grants/till.json", grant_of("till", { "gui.open" }));
    tree.write_text("packs/till/plugin.wasm", module_windowed());

    std::vector<std::array<std::int32_t, 4>> writes;

    PluginHost& host = PluginHost::instance();
    host.set_gui_sinks(
        [](std::int32_t, std::int32_t, std::string_view) { return 77; },
        [&](std::int32_t entity, std::int32_t window, std::int32_t slot, std::int32_t item,
            std::int32_t count) {
            writes.push_back({ entity, slot, item, count });
            return true;
        },
        [](std::int32_t, std::int32_t) { return true; });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("till");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    // Another player's window with the same number is a different frame.
    host.dispatch_gui_click(9, 77, 5, 4);
    EXPECT_TRUE(writes.empty());

    host.dispatch_gui_click(1, 77, 5, 4);
    ASSERT_EQ(writes.size(), 1u);
    EXPECT_EQ(writes[0][0], 1);
    EXPECT_EQ(writes[0][1], 5);
    EXPECT_EQ(writes[0][2], 99);
    EXPECT_EQ(writes[0][3], 4);
}

// Without the grant the import is not defined, so no frame can appear at all.
TEST(PluginHostRuntime, AGuiWithoutTheGrantNeverLinks) {
    TempTree tree;
    tree.write("packs/shy/plugin.json", manifest_of("shy"));
    tree.write("packs/shy/permissions.json",
        request_of("shy", { "log.write", "gui.open" }));
    tree.write("grants/shy.json", grant_of("shy", { "log.write" }));
    tree.write_text("packs/shy/plugin.wasm", module_windowed());

    std::vector<std::int32_t> frames;
    PluginHost& host = PluginHost::instance();
    host.set_gui_sinks(
        [&](std::int32_t entity, std::int32_t, std::string_view) {
            frames.push_back(entity);
            return 3;
        },
        [](std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t) {
            return true;
        },
        [](std::int32_t, std::int32_t) { return true; });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("shy");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
    EXPECT_TRUE(frames.empty());
}

namespace {

    // A module that writes one record from its own data segment, so the bytes the host keeps
    // are the bytes a plugin would have written.
    std::string module_storage_writer() {
        constexpr std::int32_t kKey = 32;
        constexpr std::int32_t kValue = 40;

        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x03", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x02\x7f\x7f\x01\x7f", 6) +
            std::string("\x60\x05\x7f\x7f\x7f\x7f\x7f\x01\x7f", 9));

        std::string imports(std::string("\x01", 1));
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(18));  // "terila_storage_set"
        imports += "terila_storage_set";
        imports.push_back('\x00');
        imports.push_back('\x02');
        section(bytes, 2, imports);

        section(bytes, 3, std::string("\x02\x00\x01", 3));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x03", 1));
        exports += memory_export();
        exports += export_of("terila_main", 1);
        exports += export_of("write", 2);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += std::string("\x41\x00\x0b", 3);

        std::string write(std::string("\x00", 1));
        write += i32_const(kFirstHandle);
        write += std::string("\x28\x02\x00", 3);  // i32.load: the storage handle
        write += i32_const(kKey);
        write += i32_const(5);
        write += i32_const(kValue);
        write += i32_const(2);
        write += std::string("\x10\x00", 2);      // terila_storage_set
        write += std::string("\x0b", 1);

        std::string code(std::string("\x02", 1));
        for (const std::string* body : { &entry, &write }) {
            code.push_back(static_cast<char>(body->size()));
            code += *body;
        }
        section(bytes, 10, code);

        std::string data(std::string("\x02", 1));
        data += std::string("\x00", 1);
        data += i32_const(kKey);
        data += std::string("\x0b", 1);
        data.push_back('\x05');
        data += "level";
        data += std::string("\x00", 1);
        data += i32_const(kValue);
        data += std::string("\x0b", 1);
        data.push_back('\x02');
        data += "42";
        section(bytes, 11, data);
        return bytes;
    }

    // The other half: reads the key the writer stored into a fixed cell and answers its
    // length, with `first` handing back the first byte so a test can check the content too.
    // A module that asks the world service for one cell and one column's biome, so the
    // values the host answered are the bytes a plugin would have read.
    std::string module_world_reader() {
        constexpr std::int32_t kOut = 64;

        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x04", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x02\x7f\x7f\x01\x7f", 6) +
            std::string("\x60\x06\x7f\x7f\x7f\x7f\x7f\x7f\x01\x7f", 10) +
            std::string("\x60\x05\x7f\x7f\x7f\x7f\x7f\x01\x7f", 9));

        std::string imports(std::string("\x02", 1));
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(21));  // "terila_world_block_at"
        imports += "terila_world_block_at";
        imports.push_back('\x00');
        imports.push_back('\x02');
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(21));  // "terila_world_biome_at"
        imports += "terila_world_biome_at";
        imports.push_back('\x00');
        imports.push_back('\x03');
        section(bytes, 2, imports);

        section(bytes, 3, std::string("\x04\x00\x01\x01\x01", 5));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x05", 1));
        exports += memory_export();
        exports += export_of("terila_main", 2);
        exports += export_of("block", 3);
        exports += export_of("biome", 4);
        exports += export_of("value", 5);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += std::string("\x41\x00\x0b", 3);

        std::string block(std::string("\x00", 1));
        block += i32_const(kFirstHandle);
        block += std::string("\x28\x02\x00", 3);  // i32.load: the world handle
        block += i32_const(0);
        block += i32_const(5);
        block += i32_const(64);
        block += i32_const(7);
        block += i32_const(kOut);
        block += std::string("\x10\x00", 2);      // terila_world_block_at
        block += std::string("\x0b", 1);

        std::string biome(std::string("\x00", 1));
        biome += i32_const(kFirstHandle);
        biome += std::string("\x28\x02\x00", 3);
        biome += i32_const(1);
        biome += i32_const(5);
        biome += i32_const(7);
        biome += i32_const(kOut);
        biome += std::string("\x10\x01", 2);      // terila_world_biome_at
        biome += std::string("\x0b", 1);

        std::string value(std::string("\x00", 1));
        value += i32_const(kOut);
        value += std::string("\x28\x02\x00", 3);
        value += std::string("\x0b", 1);

        std::string code(std::string("\x04", 1));
        for (const std::string* body : { &entry, &block, &biome, &value }) {
            code.push_back(static_cast<char>(body->size()));
            code += *body;
        }
        section(bytes, 10, code);
        return bytes;
    }

    // A module that watches one packet id and keeps the last packet it was given in its own
    // memory, so the host's delivery can be read back through exports.
    std::string module_packet_watcher() {
        constexpr std::int32_t kId = 100;
        constexpr std::int32_t kLength = 104;
        constexpr std::int32_t kFirst = 108;
        constexpr std::int32_t kCount = 112;

        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x03", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x02\x7f\x7f\x01\x7f", 6) +
            std::string("\x60\x03\x7f\x7f\x7f\x01\x7f", 7));

        std::string imports(std::string("\x01", 1));
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(19));  // "terila_packet_watch"
        imports += "terila_packet_watch";
        imports.push_back('\x00');
        imports.push_back('\x01');
        section(bytes, 2, imports);

        section(bytes, 3, std::string("\x07\x00\x01\x01\x01\x01\x01\x02", 8));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x08", 1));
        exports += memory_export();
        exports += export_of("terila_main", 1);
        exports += export_of("watched", 2);
        exports += export_of("last_id", 3);
        exports += export_of("last_length", 4);
        exports += export_of("last_first", 5);
        exports += export_of("count", 6);
        exports += export_of("terila_packet", 7);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += std::string("\x41\x00\x0b", 3);

        std::string watched(std::string("\x00", 1));
        watched += i32_const(kFirstHandle);
        watched += std::string("\x28\x02\x00", 3);
        watched += i32_const(3);
        watched += std::string("\x10\x00", 2);      // terila_packet_watch
        watched += std::string("\x0b", 1);

        std::string packet(std::string("\x00", 1));
        packet += i32_const(kId);
        packet += std::string("\x20\x00", 2);      // local.get: the id
        packet += std::string("\x36\x02\x00", 3);  // i32.store
        packet += i32_const(kLength);
        packet += std::string("\x20\x02", 2);      // local.get: the length
        packet += std::string("\x36\x02\x00", 3);
        packet += i32_const(kFirst);
        packet += std::string("\x20\x01", 2);      // local.get: the payload
        packet += std::string("\x2d\x00\x00", 3);  // i32.load8_u
        packet += std::string("\x36\x02\x00", 3);
        packet += i32_const(kCount);
        packet += i32_const(kCount);
        packet += std::string("\x28\x02\x00", 3);
        packet += i32_const(1);
        packet += std::string("\x6a", 1);          // i32.add
        packet += std::string("\x36\x02\x00", 3);
        packet += i32_const(0);
        packet += std::string("\x0b", 1);

        std::vector<std::string> readers;
        for (const std::int32_t cell : { kId, kLength, kFirst, kCount }) {
            std::string read(std::string("\x00", 1));
            read += i32_const(cell);
            read += std::string("\x28\x02\x00", 3);
            read += std::string("\x0b", 1);
            readers.push_back(std::move(read));
        }

        std::string code(std::string("\x07", 1));
        const std::vector<std::string*> bodies{ &entry, &watched, &readers[0], &readers[1],
            &readers[2], &readers[3], &packet };
        for (const std::string* body : bodies) {
            code.push_back(static_cast<char>(body->size()));
            code += *body;
        }
        section(bytes, 10, code);
        return bytes;
    }

    // A module that names one packet id it may drop and answers every delivery with 1, so the
    // host's decision about the packet can be read back.
    std::string module_packet_vetoer() {
        constexpr std::int32_t kId = 3;

        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x03", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x02\x7f\x7f\x01\x7f", 6) +
            std::string("\x60\x03\x7f\x7f\x7f\x01\x7f", 7));

        std::string imports(std::string("\x01", 1));
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(20));  // "terila_packet_cancel"
        imports += "terila_packet_cancel";
        imports.push_back('\x00');
        imports.push_back('\x01');
        section(bytes, 2, imports);

        section(bytes, 3, std::string("\x03\x00\x01\x02", 4));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x04", 1));
        exports += memory_export();
        exports += export_of("terila_main", 1);
        exports += export_of("arm", 2);
        exports += export_of("terila_packet", 3);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += std::string("\x41\x00\x0b", 3);

        std::string arm(std::string("\x00", 1));
        arm += i32_const(kFirstHandle);
        arm += std::string("\x28\x02\x00", 3);  // i32.load: the packets handle
        arm += i32_const(kId);
        arm += std::string("\x10\x00", 2);      // terila_packet_cancel
        arm += std::string("\x0b", 1);

        std::string packet(std::string("\x00", 1));
        packet += i32_const(1);
        packet += std::string("\x0b", 1);

        std::string code(std::string("\x03", 1));
        for (const std::string* body : { &entry, &arm, &packet }) {
            code.push_back(static_cast<char>(body->size()));
            code += *body;
        }
        section(bytes, 10, code);
        return bytes;
    }

    // A module that starts one timer from its arguments and counts every tick it is given, so
    // the host's clock can be read back through exports.
    std::string module_timer_plugin() {
        constexpr std::int32_t kTimer = 100;
        constexpr std::int32_t kCount = 104;

        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x03", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x02\x7f\x7f\x01\x7f", 6) +
            std::string("\x60\x03\x7f\x7f\x7f\x01\x7f", 7));

        std::string imports(std::string("\x02", 1));
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(18));  // "terila_timer_start"
        imports += "terila_timer_start";
        imports.push_back('\x00');
        imports.push_back('\x02');
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(19));  // "terila_timer_cancel"
        imports += "terila_timer_cancel";
        imports.push_back('\x00');
        imports.push_back('\x01');
        section(bytes, 2, imports);

        section(bytes, 3, std::string("\x06\x00\x01\x00\x01\x01\x01", 7));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x07", 1));
        exports += memory_export();
        exports += export_of("terila_main", 2);
        exports += export_of("arm", 3);
        exports += export_of("terila_tick", 4);
        exports += export_of("count", 5);
        exports += export_of("timer", 6);
        exports += export_of("cancel", 7);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += std::string("\x41\x00\x0b", 3);

        std::string arm(std::string("\x00", 1));
        arm += i32_const(kTimer);
        arm += i32_const(kFirstHandle);
        arm += std::string("\x28\x02\x00", 3);  // i32.load: the scheduler handle
        arm += std::string("\x20\x00", 2);      // local 0: the ticks
        arm += std::string("\x20\x01", 2);      // local 1: the repeat flag
        arm += std::string("\x10\x00", 2);      // terila_timer_start
        arm += std::string("\x36\x02\x00", 3);  // i32.store: the timer id
        arm += i32_const(0);
        arm += std::string("\x0b", 1);

        std::string tick(std::string("\x00", 1));
        tick += i32_const(kCount);
        tick += i32_const(kCount);
        tick += std::string("\x28\x02\x00", 3);
        tick += i32_const(1);
        tick += std::string("\x6a", 1);          // i32.add
        tick += std::string("\x36\x02\x00", 3);
        tick += i32_const(0);
        tick += std::string("\x0b", 1);

        const auto reader = [](std::int32_t cell) {
            std::string body(std::string("\x00", 1));
            body += i32_const(cell);
            body += std::string("\x28\x02\x00", 3);
            body += std::string("\x0b", 1);
            return body;
        };
        std::string count = reader(kCount);
        std::string timer = reader(kTimer);

        std::string cancel(std::string("\x00", 1));
        cancel += i32_const(kFirstHandle);
        cancel += std::string("\x28\x02\x00", 3);  // i32.load: the scheduler handle
        cancel += i32_const(kTimer);
        cancel += std::string("\x28\x02\x00", 3);  // i32.load: the timer id
        cancel += std::string("\x10\x01", 2);      // terila_timer_cancel
        cancel += std::string("\x0b", 1);

        std::string code(std::string("\x06", 1));
        for (const std::string* body : { &entry, &arm, &tick, &count, &timer, &cancel }) {
            code.push_back(static_cast<char>(body->size()));
            code += *body;
        }
        section(bytes, 10, code);
        return bytes;
    }

    // A module that asks the world service to put one state at one cell.
    std::string module_world_writer() {
        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x03", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x02\x7f\x7f\x01\x7f", 6) +
            std::string("\x60\x06\x7f\x7f\x7f\x7f\x7f\x7f\x01\x7f", 10));

        std::string imports(std::string("\x01", 1));
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(22));  // "terila_world_set_block"
        imports += "terila_world_set_block";
        imports.push_back('\x00');
        imports.push_back('\x02');
        section(bytes, 2, imports);

        section(bytes, 3, std::string("\x02\x00\x01", 3));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x03", 1));
        exports += memory_export();
        exports += export_of("terila_main", 1);
        exports += export_of("write", 2);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += std::string("\x41\x00\x0b", 3);

        std::string write(std::string("\x00", 1));
        write += i32_const(kFirstHandle);
        write += std::string("\x28\x02\x00", 3);  // i32.load: the world handle
        write += i32_const(1);
        write += i32_const(5);
        write += i32_const(64);
        write += i32_const(7);
        write += i32_const(42);
        write += std::string("\x10\x00", 2);      // terila_world_set_block
        write += std::string("\x0b", 1);

        std::string code(std::string("\x02", 1));
        for (const std::string* body : { &entry, &write }) {
            code.push_back(static_cast<char>(body->size()));
            code += *body;
        }
        section(bytes, 10, code);
        return bytes;
    }

    std::string module_storage_reader() {
        constexpr std::int32_t kKey = 32;
        constexpr std::int32_t kOut = 64;

        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x03", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x02\x7f\x7f\x01\x7f", 6) +
            std::string("\x60\x06\x7f\x7f\x7f\x7f\x7f\x7f\x01\x7f", 10));

        std::string imports(std::string("\x01", 1));
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(18));  // "terila_storage_get"
        imports += "terila_storage_get";
        imports.push_back('\x00');
        imports.push_back('\x02');
        section(bytes, 2, imports);

        section(bytes, 3, std::string("\x03\x00\x01\x01", 4));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x04", 1));
        exports += memory_export();
        exports += export_of("terila_main", 1);
        exports += export_of("read", 2);
        exports += export_of("first", 3);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += std::string("\x41\x00\x0b", 3);

        std::string read(std::string("\x00", 1));
        read += i32_const(kFirstHandle);
        read += std::string("\x28\x02\x00", 3);  // i32.load: the storage handle
        read += i32_const(kKey);
        read += i32_const(5);
        read += i32_const(kOut);
        read += i32_const(32);
        read += i32_const(0);
        read += std::string("\x10\x00", 2);      // terila_storage_get
        read += std::string("\x0b", 1);

        std::string first(std::string("\x00", 1));
        first += i32_const(kOut);
        first += std::string("\x2d\x00\x00", 3);  // i32.load8_u
        first += std::string("\x0b", 1);

        std::string code(std::string("\x03", 1));
        for (const std::string* body : { &entry, &read, &first }) {
            code.push_back(static_cast<char>(body->size()));
            code += *body;
        }
        section(bytes, 10, code);

        std::string data(std::string("\x01", 1));
        data += std::string("\x00", 1);
        data += i32_const(kKey);
        data += std::string("\x0b", 1);
        data.push_back('\x05');
        data += "level";
        section(bytes, 11, data);
        return bytes;
    }

} // namespace

// A key written in one run is there for the next one: the host owns the file, so the plugin
// only ever names a key and the host decides where the bytes live.
TEST(PluginHostRuntime, AStorageWriteSurvivesAReload) {
    TempTree tree;
    tree.write("packs/keeper/plugin.json", manifest_of("keeper"));
    tree.write("packs/keeper/permissions.json", request_of("keeper", { "storage.kv" }));
    tree.write("grants/keeper.json", grant_of("keeper", { "storage.kv" }));
    tree.write_text("packs/keeper/plugin.wasm", module_storage_writer());

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("keeper");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = 0;
    std::string error;
    ASSERT_TRUE(host.call("keeper", "write", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 0);

    // The next start reads the file the previous run wrote before its entry point runs.
    tree.write_text("packs/keeper/plugin.wasm", module_storage_reader());
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    ASSERT_TRUE(find_plugin("keeper") != nullptr && find_plugin("keeper")->enabled);

    ASSERT_TRUE(host.call("keeper", "read", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 2);
    ASSERT_TRUE(host.call("keeper", "first", 0, 0, result, error)) << error;
    EXPECT_EQ(result, '4');
    host.unload_all();
}

// A file the host cannot parse is set aside, never deleted, and the plugin starts empty
// instead of refusing to run.
TEST(PluginHostRuntime, AStoreTheHostCannotReadIsSetAside) {
    TempTree tree;
    tree.write("packs/keeper/plugin.json", manifest_of("keeper"));
    tree.write("packs/keeper/permissions.json", request_of("keeper", { "storage.kv" }));
    tree.write("grants/keeper.json", grant_of("keeper", { "storage.kv" }));
    tree.write_text("packs/keeper/plugin.wasm", module_storage_reader());
    tree.write_text("plugins-data/keeper/kv.bin", "not a store");

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("keeper");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = -1;
    std::string error;
    ASSERT_TRUE(host.call("keeper", "read", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 0);

    bool set_aside = false;
    for (const auto& entry : fs::directory_iterator(tree.root() / "plugins-data" / "keeper")) {
        if (entry.path().filename().string().rfind("kv.bin.corrupt-", 0) == 0) {
            set_aside = true;
        }
    }
    EXPECT_TRUE(set_aside);
    host.unload_all();
}

// Without the grant the import is not defined, so no store is opened and the module cannot
// link at all.
// The block read carries the position and answers the value the source gave; the biome read
// goes through the same service handle.
TEST(PluginHostRuntime, AWorldReadAnswersTheBlockAndTheBiome) {
    TempTree tree;
    tree.write("packs/seer/plugin.json", manifest_of("seer"));
    tree.write("packs/seer/permissions.json", request_of("seer", { "world.read" }));
    tree.write("grants/seer.json", grant_of("seer", { "world.read" }));
    tree.write_text("packs/seer/plugin.wasm", module_world_reader());

    std::int32_t asked_dimension = -1;
    std::int32_t asked_y = 0;
    PluginHost& host = PluginHost::instance();
    host.set_world_source(
        { [&asked_dimension, &asked_y](std::int32_t dimension, std::int32_t, std::int32_t y,
              std::int32_t, std::uint32_t& state) {
            asked_dimension = dimension;
            asked_y = y;
            state = 42;
            return true;
        },
            [](std::int32_t, std::int32_t, std::int32_t, std::uint32_t& biome) {
            biome = 7;
            return true;
        } });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("seer");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = -1;
    std::string error;
    ASSERT_TRUE(host.call("seer", "block", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 0);
    EXPECT_EQ(asked_dimension, 0);
    EXPECT_EQ(asked_y, 64);
    ASSERT_TRUE(host.call("seer", "value", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 42);

    ASSERT_TRUE(host.call("seer", "biome", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 0);
    ASSERT_TRUE(host.call("seer", "value", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 7);
    host.unload_all();
}

// A position the world does not hold is a refusal, never a zero that would read as air.
TEST(PluginHostRuntime, AWorldReadOutsideTheWorldAnswersNothing) {
    TempTree tree;
    tree.write("packs/seer/plugin.json", manifest_of("seer"));
    tree.write("packs/seer/permissions.json", request_of("seer", { "world.read" }));
    tree.write("grants/seer.json", grant_of("seer", { "world.read" }));
    tree.write_text("packs/seer/plugin.wasm", module_world_reader());

    PluginHost& host = PluginHost::instance();
    host.set_world_source(
        { [](std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::uint32_t&) {
            return false;
        },
            [](std::int32_t, std::int32_t, std::int32_t, std::uint32_t&) { return false; } });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("seer");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = 0;
    std::string error;
    ASSERT_TRUE(host.call("seer", "block", 0, 0, result, error)) << error;
    EXPECT_EQ(result, -1);
    ASSERT_TRUE(host.call("seer", "biome", 0, 0, result, error)) << error;
    EXPECT_EQ(result, -1);
    host.unload_all();
}

// Only the id the plugin named reaches it, and the payload arrives in the host's window.
TEST(PluginHostRuntime, APacketWatchReceivesOnlyTheWatchedId) {
    TempTree tree;
    tree.write("packs/peek/plugin.json", manifest_of("peek"));
    tree.write("packs/peek/permissions.json", request_of("peek", { "packet.read" }));
    tree.write("grants/peek.json", grant_of("peek", { "packet.read" }));
    tree.write_text("packs/peek/plugin.wasm", module_packet_watcher());

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("peek");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = -1;
    std::string error;
    ASSERT_TRUE(host.call("peek", "watched", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 0);

    const std::uint8_t payload[2] = { 0xAB, 0xCD };
    // Seeing a packet is not being allowed to drop it.
    EXPECT_FALSE(host.dispatch_packet(3, payload, 2));
    ASSERT_TRUE(host.call("peek", "last_id", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 3);
    ASSERT_TRUE(host.call("peek", "last_length", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 2);
    ASSERT_TRUE(host.call("peek", "last_first", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 0xAB);
    ASSERT_TRUE(host.call("peek", "count", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 1);

    // A packet the plugin did not name is not delivered at all.
    host.dispatch_packet(4, payload, 2);
    ASSERT_TRUE(host.call("peek", "count", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 1);

    // A play-sized packet arrives whole instead of cut to the chat window.
    const std::vector<std::uint8_t> large(700, 0x5A);
    host.dispatch_packet(3, large.data(), large.size());
    ASSERT_TRUE(host.call("peek", "last_length", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 700);
    host.unload_all();
}

// An id a plugin named to cancel stops at that plugin: the server never handles the packet.
TEST(PluginHostRuntime, APacketCancelKeepsTheServerFromHandlingIt) {
    TempTree tree;
    tree.write("packs/guard/plugin.json", manifest_of("guard"));
    tree.write("packs/guard/permissions.json",
        request_of("guard", { "packet.read", "packet.cancel" }));
    tree.write("grants/guard.json", grant_of("guard", { "packet.read", "packet.cancel" }));
    tree.write_text("packs/guard/plugin.wasm", module_packet_vetoer());

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("guard");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = -1;
    std::string error;
    ASSERT_TRUE(host.call("guard", "arm", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 0);

    const std::uint8_t payload[1] = { 0x7F };
    EXPECT_TRUE(host.dispatch_packet(3, payload, 1));

    // An id the plugin never named is not its to drop.
    EXPECT_FALSE(host.dispatch_packet(4, payload, 1));
    host.unload_all();
}

// Cancelling is its own grant: without it the import is not defined and the module cannot
// link, so a watch alone can never keep a packet from arriving.
TEST(PluginHostRuntime, APacketCancelWithoutTheGrantNeverLinks) {
    TempTree tree;
    tree.write("packs/guard/plugin.json", manifest_of("guard"));
    tree.write("packs/guard/permissions.json",
        request_of("guard", { "packet.read", "packet.cancel" }));
    tree.write("grants/guard.json", grant_of("guard", { "packet.read" }));
    tree.write_text("packs/guard/plugin.wasm", module_packet_vetoer());

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("guard");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
    host.unload_all();
}

// A timer started by a plugin fires on the tick it asked for, once, and is gone afterwards.
TEST(PluginHostRuntime, ATimerFiresOnTheTickItWasGiven) {
    TempTree tree;
    tree.write("packs/clock/plugin.json", manifest_of("clock"));
    tree.write("packs/clock/permissions.json", request_of("clock", { "scheduler.timer" }));
    tree.write("grants/clock.json", grant_of("clock", { "scheduler.timer" }));
    tree.write_text("packs/clock/plugin.wasm", module_timer_plugin());

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("clock");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = -1;
    std::string error;
    ASSERT_TRUE(host.call("clock", "arm", 20, 0, result, error)) << error;
    EXPECT_EQ(result, 0);
    ASSERT_TRUE(host.call("clock", "timer", 0, 0, result, error)) << error;
    EXPECT_GT(result, 0);

    for (int i = 0; i < 19; ++i) host.tick();
    ASSERT_TRUE(host.call("clock", "count", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 0);

    host.tick();
    ASSERT_TRUE(host.call("clock", "count", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 1);

    // A one-shot timer is done: later ticks do not call it again.
    for (int i = 0; i < 5; ++i) host.tick();
    ASSERT_TRUE(host.call("clock", "count", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 1);
    host.unload_all();
}

// A repeating timer keeps its interval until the plugin cancels it.
TEST(PluginHostRuntime, ARepeatingTimerRunsUntilItIsCancelled) {
    TempTree tree;
    tree.write("packs/clock/plugin.json", manifest_of("clock"));
    tree.write("packs/clock/permissions.json", request_of("clock", { "scheduler.timer" }));
    tree.write("grants/clock.json", grant_of("clock", { "scheduler.timer" }));
    tree.write_text("packs/clock/plugin.wasm", module_timer_plugin());

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("clock");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = -1;
    std::string error;
    ASSERT_TRUE(host.call("clock", "arm", 5, 1, result, error)) << error;

    for (int i = 0; i < 5; ++i) host.tick();
    ASSERT_TRUE(host.call("clock", "count", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 1);

    for (int i = 0; i < 5; ++i) host.tick();
    ASSERT_TRUE(host.call("clock", "count", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 2);

    ASSERT_TRUE(host.call("clock", "cancel", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 0);
    for (int i = 0; i < 10; ++i) host.tick();
    ASSERT_TRUE(host.call("clock", "count", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 2);
    host.unload_all();
}

// Without the grant the import is not defined, so the module cannot link at all.
TEST(PluginHostRuntime, ASchedulerWithoutTheGrantNeverLinks) {
    TempTree tree;
    tree.write("packs/clock/plugin.json", manifest_of("clock"));
    tree.write("packs/clock/permissions.json", request_of("clock", { "scheduler.timer" }));
    tree.write("grants/clock.json", grant_of("clock", {}));
    tree.write_text("packs/clock/plugin.wasm", module_timer_plugin());

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("clock");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
    host.unload_all();
}

// Without the grant the import is not defined, so the module cannot link at all.
TEST(PluginHostRuntime, APacketWatchWithoutTheGrantNeverLinks) {
    TempTree tree;
    tree.write("packs/peek/plugin.json", manifest_of("peek"));
    tree.write("packs/peek/permissions.json",
        request_of("peek", { "log.write", "packet.read" }));
    tree.write("grants/peek.json", grant_of("peek", { "log.write" }));
    tree.write_text("packs/peek/plugin.wasm", module_packet_watcher());

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("peek");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
}

// The write hands the server's sink the dimension, the cell and the state a state id names.
TEST(PluginHostRuntime, AWorldWriteHandsTheCellToTheServer) {
    TempTree tree;
    tree.write("packs/builder/plugin.json", manifest_of("builder"));
    tree.write("packs/builder/permissions.json", request_of("builder", { "world.write" }));
    tree.write("grants/builder.json", grant_of("builder", { "world.write" }));
    tree.write_text("packs/builder/plugin.wasm", module_world_writer());

    std::int32_t asked_dimension = -1;
    std::int32_t asked_x = 0;
    std::int32_t asked_state = -1;
    PluginHost& host = PluginHost::instance();
    host.set_world_write([&](std::int32_t dimension, std::int32_t x, std::int32_t,
                             std::int32_t, std::uint32_t state) {
        asked_dimension = dimension;
        asked_x = x;
        asked_state = static_cast<std::int32_t>(state);
        return true;
    });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("builder");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = -1;
    std::string error;
    ASSERT_TRUE(host.call("builder", "write", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 0);
    EXPECT_EQ(asked_dimension, 1);
    EXPECT_EQ(asked_x, 5);
    EXPECT_EQ(asked_state, 42);

    // A cell the server refuses is a failed status, not a silent success.
    host.set_world_write([](std::int32_t, std::int32_t, std::int32_t, std::int32_t,
                            std::uint32_t) { return false; });
    ASSERT_TRUE(host.call("builder", "write", 0, 0, result, error)) << error;
    EXPECT_EQ(result, -1);
    host.unload_all();
}

// Without the grant the imports are not defined, so the module cannot link at all.
TEST(PluginHostRuntime, AWorldReadWithoutTheGrantNeverLinks) {
    TempTree tree;
    tree.write("packs/shy/plugin.json", manifest_of("shy"));
    tree.write("packs/shy/permissions.json",
        request_of("shy", { "log.write", "world.read" }));
    tree.write("grants/shy.json", grant_of("shy", { "log.write" }));
    tree.write_text("packs/shy/plugin.wasm", module_world_reader());

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("shy");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
}

TEST(PluginHostRuntime, AStorageWithoutTheGrantNeverLinks) {
    TempTree tree;
    tree.write("packs/thrifty/plugin.json", manifest_of("thrifty"));
    tree.write("packs/thrifty/permissions.json",
        request_of("thrifty", { "log.write", "storage.kv" }));
    tree.write("grants/thrifty.json", grant_of("thrifty", { "log.write" }));
    tree.write_text("packs/thrifty/plugin.wasm", module_storage_writer());

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("thrifty");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
    EXPECT_EQ(host.live_stores(), 0u);
}

#endif

#endif

TEST(PluginHost, ReloadReadsThePackageFromDiskAgain) {
    TempTree tree;
    tree.write("packs/demo/plugin.json", manifest_of("demo"));
    tree.write("packs/demo/permissions.json", request_of("demo", { "log.write" }));
    tree.write("grants/demo.json", grant_of("demo", { "log.write" }));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    ASSERT_NE(find_plugin("demo"), nullptr);
    const std::string before = find_plugin("demo")->status;

    EXPECT_TRUE(host.reload("demo"));
    // Reading the same package again leaves exactly one entry and the same answer: the gate
    // does not accumulate a plugin per reload.
    ASSERT_NE(find_plugin("demo"), nullptr);
    EXPECT_EQ(host.plugins().size(), 1u);
    EXPECT_EQ(find_plugin("demo")->status, before);
    EXPECT_EQ(find_plugin("demo")->accepted, true);

    EXPECT_FALSE(host.reload("nope")) << "an id that was never loaded has nothing to read";
    host.unload_all();
}

TEST(PluginHost, ReloadPicksUpAGrantThatWentAway) {
    TempTree tree;
    tree.write("packs/demo/plugin.json", manifest_of("demo"));
    tree.write("packs/demo/permissions.json", request_of("demo", { "log.write" }));
    tree.write("grants/demo.json", grant_of("demo", { "log.write" }));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    ASSERT_NE(find_plugin("demo"), nullptr);

    std::error_code ec;
    fs::remove(tree.root() / "grants" / "demo.json", ec);
    ASSERT_TRUE(host.reload("demo"));

    const Plugin* plugin = find_plugin("demo");
    ASSERT_NE(plugin, nullptr);
    EXPECT_FALSE(plugin->enabled);
    EXPECT_NE(plugin->status.find("grant file"), std::string::npos)
        << "the operator sees the grant is what stopped it: " << plugin->status;
    host.unload_all();
}

TEST(PluginHost, ReportGivesOneLinePerPackage) {
    TempTree tree;
    tree.write("packs/demo/plugin.json", manifest_of("demo"));
    tree.write("packs/demo/permissions.json", request_of("demo", { "log.write" }));
    tree.write("grants/demo.json", grant_of("demo", { "log.write" }));
    // A folder without a permission request is not a plugin, so it is not a line either.
    tree.write("packs/notaplugin/plugin.json", manifest_of("notaplugin"));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");

    const std::vector<std::string> lines = host.report();
    ASSERT_EQ(lines.size(), 1u);
    EXPECT_EQ(lines.front().rfind("demo 0.1.0: ", 0), 0u)
        << "a line starts with the id and the version: " << lines.front();
    host.unload_all();
}

TEST(PluginHost, AnOperatorCanStopAPluginAndReloadStartsItAgain) {
    TempTree tree;
    tree.write("packs/demo/plugin.json", manifest_of("demo"));
    tree.write("packs/demo/permissions.json", request_of("demo", { "log.write" }));
    tree.write("grants/demo.json", grant_of("demo", { "log.write" }));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    ASSERT_NE(find_plugin("demo"), nullptr);

    EXPECT_TRUE(host.stop("demo"));
    const Plugin* stopped = find_plugin("demo");
    ASSERT_NE(stopped, nullptr) << "a stopped package keeps its line";
    EXPECT_FALSE(stopped->enabled);
    EXPECT_NE(stopped->status.find("operator"), std::string::npos) << stopped->status;
    EXPECT_EQ(host.live_stores(), 0u) << "the instance is gone, not just marked";
    EXPECT_FALSE(host.stop("nope"));

    // The files were never touched, so reading the package again is what starts it.
    EXPECT_TRUE(host.reload("demo"));
    ASSERT_NE(find_plugin("demo"), nullptr);
    EXPECT_EQ(host.plugins().size(), 1u);
    EXPECT_EQ(find_plugin("demo")->status.find("operator"), std::string::npos)
        << "the gate's own answer replaced the operator's: " << find_plugin("demo")->status;
    host.unload_all();
}

TEST(PluginHost, AStopIsWrittenDownAndOutlivesTheNextStart) {
    TempTree tree;
    tree.write("packs/demo/plugin.json", manifest_of("demo"));
    tree.write("packs/demo/permissions.json", request_of("demo", { "log.write" }));
    tree.write("grants/demo.json", grant_of("demo", { "log.write" }));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    ASSERT_NE(find_plugin("demo"), nullptr);
    ASSERT_TRUE(host.stop("demo"));

    // The list is the operator's file, and it sits next to the pack directory.
    const fs::path state = tree.root() / "plugins-state.json";
    ASSERT_TRUE(fs::is_regular_file(state)) << state.string();
    {
        std::ifstream in(state, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)),
            std::istreambuf_iterator<char>());
        ASSERT_NE(text.find("\"stopped\""), std::string::npos) << text;
        EXPECT_NE(text.find("\"demo\""), std::string::npos) << text;
    }

    // A start of the server reads the same answer instead of starting the package again.
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    const Plugin* restarted = find_plugin("demo");
    ASSERT_NE(restarted, nullptr);
    EXPECT_FALSE(restarted->enabled);
    EXPECT_NE(restarted->status.find("operator"), std::string::npos) << restarted->status;

    // Asking for the package by id is the operator wanting it back, and that answer lasts too.
    EXPECT_TRUE(host.reload("demo"));
    EXPECT_EQ(find_plugin("demo")->status.find("operator"), std::string::npos)
        << find_plugin("demo")->status;
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    EXPECT_EQ(find_plugin("demo")->status.find("operator"), std::string::npos)
        << "the stop was read again after a reload cleared it";
    host.unload_all();
}

TEST(PluginHost, AStoppedIdIsNotStartedAgainByReadingEveryPackage) {
    TempTree tree;
    tree.write("packs/demo/plugin.json", manifest_of("demo"));
    tree.write("packs/demo/permissions.json", request_of("demo", { "log.write" }));
    tree.write("grants/demo.json", grant_of("demo", { "log.write" }));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    ASSERT_TRUE(host.stop("demo"));

    EXPECT_TRUE(host.reload_all());
    const Plugin* after = find_plugin("demo");
    ASSERT_NE(after, nullptr);
    EXPECT_FALSE(after->enabled) << "reading every package is not asking for this one";
    EXPECT_NE(after->status.find("operator"), std::string::npos) << after->status;
    host.unload_all();
}

TEST(PluginHost, DescribeShowsWhatWasRequestedGrantedAndHeld) {
    TempTree tree;
    tree.write("packs/demo/plugin.json", manifest_of("demo"));
    tree.write("packs/demo/permissions.json",
        request_of("demo", { "chat.send", "log.write", "packet.read" }));
    tree.write("grants/demo.json", grant_of("demo", { "log.write", "storage.kv" }));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");

    const std::vector<std::string> lines = host.describe("demo");
    ASSERT_FALSE(lines.empty());
    const auto has = [&lines](std::string_view needle) {
        return std::any_of(lines.begin(), lines.end(), [needle](const std::string& line) {
            return line.find(needle) != std::string::npos;
        });
    };

    // The three sets stay apart: what the package claimed, what the operator allowed, and the
    // intersection that actually runs.
    EXPECT_TRUE(has("requested: chat.send, log.write, packet.read"));
    EXPECT_TRUE(has("granted: log.write, storage.kv"));
    EXPECT_TRUE(has("effective: log.write (1 of 3 requested)"));
    EXPECT_TRUE(has("limits: "));
    EXPECT_TRUE(has("directory: " + (tree.root() / "packs" / "demo").string()));

    EXPECT_TRUE(host.describe("ghost").empty());
    host.unload_all();
}

TEST(PluginHost, DescribeOfARefusedPackageSaysWhyAndWhatItAskedFor) {
    TempTree tree;
    tree.write("packs/demo/plugin.json", manifest_of("demo"));
    tree.write("packs/demo/permissions.json", request_of("demo", { "log.write" }));
    // No grant: the package is still listed, so its request has to be readable here.

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");

    const std::vector<std::string> lines = host.describe("demo");
    ASSERT_GE(lines.size(), 2u);
    EXPECT_NE(lines.front().find("no grant file"), std::string::npos) << lines.front();
    const auto requested = std::find_if(lines.begin(), lines.end(), [](const std::string& line) {
        return line.rfind("requested:", 0) == 0;
    });
    ASSERT_NE(requested, lines.end()) << "a package waiting for a grant must show its request";
    EXPECT_NE(requested->find("log.write"), std::string::npos);
    // Nothing was granted, so there is no effective set to print.
    EXPECT_EQ(std::count_if(lines.begin(), lines.end(), [](const std::string& line) {
        return line.rfind("effective:", 0) == 0; }), 0);
    host.unload_all();
}

TEST(PluginStopList, KeepsTheIdsAnOperatorStoppedOnDisk) {
    TempTree tree;
    terila::plugin::internal::StopList list;
    list.path = tree.root() / "plugins-state.json";
    list.read();
    EXPECT_TRUE(list.ids.empty()) << "a missing file is the ordinary empty list";

    list.add("demo");
    list.add("other");
    list.add("demo");
    EXPECT_TRUE(list.holds("demo"));

    // The list is a file, so a second reader sees exactly what the first one left.
    terila::plugin::internal::StopList reread;
    reread.path = list.path;
    reread.read();
    EXPECT_EQ(reread.ids, (std::vector<std::string>{ "demo", "other" }));

    list.remove("demo");
    list.remove("ghost");
    terila::plugin::internal::StopList again;
    again.path = list.path;
    again.read();
    EXPECT_EQ(again.ids, (std::vector<std::string>{ "other" }));
}

TEST(PluginReport, AHeadlineSaysWhatTheGateDecided) {
    Plugin plugin;
    plugin.manifest.id = "demo";
    plugin.manifest.version = "0.1.0";
    plugin.status = "disabled: no grant file";

    EXPECT_EQ(terila::plugin::headline(plugin), "demo 0.1.0: disabled: no grant file");

    plugin.enabled = true;
    plugin.effective = { "log.write", "chat.send" };
    EXPECT_EQ(terila::plugin::headline(plugin), "demo 0.1.0: enabled with 2 capabilities");
}

// The permission check is the host's own logic, so it is tested without a WebAssembly
// runtime: a build with no store wired refuses every level, because a level nobody can
// resolve is a level nobody reaches.
TEST(PluginHostPermissions, SenderPermitsWithoutAStoreIsRefused) {
    PluginHost& host = PluginHost::instance();
    host.set_op_store(nullptr);
    const auto sender = uuid_with(7);
    for (std::int32_t level = 0; level <= 3; ++level) {
        EXPECT_FALSE(host.sender_permits(level, sender));
    }
    host.set_op_store(nullptr);
}

// With a real store the answer is the store's: a sender reaches the level they are op'd at
// and no level above it.
TEST(PluginHostPermissions, SenderPermitsFollowsTheStoreLevel) {
    TempTree tree;
    terila::permissions::OpStore store =
        terila::permissions::OpStore::load(tree.root() / "ops.json");
    const auto owner = uuid_with(0x11);
    const auto plain = uuid_with(0x22);
    ASSERT_TRUE(store.set(hex_of(owner), "owner", terila::commands::Capability::Owner));
    ASSERT_TRUE(store.set(hex_of(plain), "plain", terila::commands::Capability::Everyone));

    PluginHost& host = PluginHost::instance();
    const ScopedOpStore wired(&store);
    EXPECT_TRUE(host.sender_permits(3, owner));
    EXPECT_FALSE(host.sender_permits(3, plain));
    EXPECT_TRUE(host.sender_permits(0, plain));
    EXPECT_TRUE(host.sender_permits(1, owner));
    host.set_op_store(nullptr);
}

// A sender the hub does not know — the zero uuid the hub gives an unknown sender — is
// refused at every level, even with a store wired: an unknown uuid is nobody's to grant.
TEST(PluginHostPermissions, UnknownSenderIsRefusedAtEveryLevel) {
    TempTree tree;
    terila::permissions::OpStore store =
        terila::permissions::OpStore::load(tree.root() / "ops.json");
    ASSERT_TRUE(
        store.set(hex_of(uuid_with(0x33)), "known", terila::commands::Capability::Owner));

    PluginHost& host = PluginHost::instance();
    const ScopedOpStore wired(&store);
    const std::array<std::uint8_t, 16> unknown{};
    for (std::int32_t level = 0; level <= 3; ++level) {
        EXPECT_FALSE(host.sender_permits(level, unknown));
    }
    host.set_op_store(nullptr);
}

#if defined(TERILA_HAVE_WASMTIME)

namespace {

    // A module that registers one command and then answers it: the export records how long the
    // name and the arguments were in two words of its own memory, so a test reads both windows
    // back through two small readers instead of trusting the host's own bookkeeping.
    std::string module_registering_command(const std::string& name, std::int32_t answer) {
        constexpr std::int32_t kNameAddress = 64;
        constexpr std::int32_t kArgsLength = 200;
        constexpr std::int32_t kNameLength = 204;

        std::string bytes("\0asm\1\0\0\0", 8);
        std::string types(std::string("\x04", 1));
        types += std::string("\x60\x01\x7f\x01\x7f", 5);           // the entry point
        types += std::string("\x60\x04\x7f\x7f\x7f\x7f\x01\x7f", 8);   // the import
        types += std::string("\x60\x05\x7f\x7f\x7f\x7f\x7f\x01\x7f", 9);
        types += std::string("\x60\x02\x7f\x7f\x01\x7f", 6);       // the readers
        section(bytes, 1, types);

        std::string import(std::string("\x01\x06terila", 8));
        import.push_back(static_cast<char>(23));
        import += "terila_command_register";
        import.push_back('\x00');
        import.push_back('\x01');
        section(bytes, 2, import);

        section(bytes, 3, std::string("\x04\x00\x02\x03\x03", 5));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x05", 1));
        exports += memory_export();
        exports += export_of("terila_main", 1);
        exports += export_of("terila_command", 2);
        exports += export_of("read_args", 3);
        exports += export_of("read_name", 4);
        section(bytes, 7, exports);

        const std::string load32("\x28\x02\x00", 3);
        const std::string store32("\x36\x02\x00", 3);

        std::string entry(std::string("\x00", 1));
        entry += i32_const(kFirstHandle);
        entry += load32;
        entry += i32_const(kNameAddress);
        entry += i32_const(static_cast<std::int32_t>(name.size()));
        entry += i32_const(0);  // the level: every player may run it
        entry += std::string("\x10\x00", 2);
        entry += std::string("\x1a", 1);
        entry += std::string("\x41\x00\x0b", 3);

        std::string command(std::string("\x00", 1));
        command += i32_const(kArgsLength);
        command += std::string("\x20\x04", 2);
        command += store32;
        command += i32_const(kNameLength);
        command += std::string("\x20\x02", 2);
        command += store32;
        command += i32_const(answer);
        command += std::string("\x0b", 1);

        const auto reader = [&load32](std::int32_t address) {
            std::string body(std::string("\x00", 1));
            body += i32_const(address);
            body += load32;
            body += std::string("\x0b", 1);
            return body;
        };
        const std::string args_reader = reader(kArgsLength);
        const std::string name_reader = reader(kNameLength);

        const std::string* bodies[] = { &entry, &command, &args_reader, &name_reader };
        std::string code(std::string("\x04", 1));
        for (const std::string* body : bodies) {
            code.push_back(static_cast<char>(body->size()));
            code += *body;
        }
        section(bytes, 10, code);

        std::string data(std::string("\x01", 1));
        data += std::string("\x00", 1);
        data += i32_const(kNameAddress);
        data += std::string("\x0b", 1);
        data.push_back(static_cast<char>(name.size()));
        data += name;
        section(bytes, 11, data);
        return bytes;
    }

} // namespace

// A command is delivered to the plugin that registered the word, with the arguments alone: the
// plugin never sees the whole sentence and never has to cut the name off it.
TEST(PluginHostRuntime, ACommandReachesThePluginThatRegisteredItWithItsArguments) {
    TempTree tree;
    tree.write("packs/greet/plugin.json", manifest_of("greet"));
    tree.write("packs/greet/permissions.json", request_of("greet", { "command.register" }));
    tree.write("grants/greet.json", grant_of("greet", { "command.register" }));
    tree.write_text("packs/greet/plugin.wasm", module_registering_command("greet", 1));

    // The word is registered at level 0, so the sender only needs a store that names them;
    // without one the check fails closed and the line never reaches the plugin. The check
    // itself is covered by the host-side cases below.
    const auto sender = uuid_with(0x42);
    terila::permissions::OpStore store =
        terila::permissions::OpStore::load(tree.root() / "ops.json");
    ASSERT_TRUE(store.set(hex_of(sender), "sender", terila::commands::Capability::Everyone));
    const ScopedOpStore wired(&store);

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("greet");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    EXPECT_TRUE(host.dispatch_chat(7, sender, "sender", "/greet hello world"));

    std::int32_t value = 0;
    std::string error;
    EXPECT_TRUE(host.call("greet", "read_args", 0, 0, value, error)) << error;
    EXPECT_EQ(value, 11);  // "hello world", without the word and without the space
    EXPECT_TRUE(host.call("greet", "read_name", 0, 0, value, error)) << error;
    EXPECT_EQ(value, 5);  // "greet"
}

// A word nobody claimed is not a command, whatever the module would answer for another one.
TEST(PluginHostRuntime, ACommandWordNobodyRegisteredStaysAChatLine) {
    TempTree tree;
    tree.write("packs/greet/plugin.json", manifest_of("greet"));
    tree.write("packs/greet/permissions.json", request_of("greet", { "command.register" }));
    tree.write("grants/greet.json", grant_of("greet", { "command.register" }));
    tree.write_text("packs/greet/plugin.wasm", module_registering_command("greet", 1));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    EXPECT_FALSE(host.dispatch_chat(7, uuid_with(7), "sender", "/hello there"));
}

// The claim is the name, not the answer: a module that registered a word but has no command
// export, or one that answers zero, leaves the line to the server exactly as before.
TEST(PluginHostRuntime, ACommandAnswerOfZeroLeavesTheLineToTheServer) {
    TempTree tree;
    tree.write("packs/passing2/plugin.json", manifest_of("passing2"));
    tree.write("packs/passing2/permissions.json", request_of("passing2", { "command.register" }));
    tree.write("grants/passing2.json", grant_of("passing2", { "command.register" }));
    tree.write_text("packs/passing2/plugin.wasm", module_registering_command("greet", 0));
    tree.write("packs/silent/plugin.json", manifest_of("silent"));
    tree.write("packs/silent/permissions.json", request_of("silent", { "command.register" }));
    tree.write("grants/silent.json", grant_of("silent", { "command.register" }));
    tree.write_text("packs/silent/plugin.wasm", module_registering("quietcmd"));

    // The gate would refuse the line without a store; the point of this case is the plugin
    // answering zero, so the sender is named in one and the plugin really is called.
    const auto sender = uuid_with(0x42);
    terila::permissions::OpStore store =
        terila::permissions::OpStore::load(tree.root() / "ops.json");
    ASSERT_TRUE(store.set(hex_of(sender), "sender", terila::commands::Capability::Everyone));
    const ScopedOpStore wired(&store);

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    ASSERT_TRUE(find_plugin("passing2") != nullptr && find_plugin("passing2")->enabled);
    ASSERT_TRUE(find_plugin("silent") != nullptr && find_plugin("silent")->enabled);
    EXPECT_FALSE(host.dispatch_chat(7, sender, "sender", "/greet hello"));
    EXPECT_FALSE(host.dispatch_chat(7, sender, "sender", "/quietcmd"));
}

// A module that declares a block event handler with the five i32 arguments and answers the
// constant the test chose, so cancellation and pass-through can both be driven.
namespace {

    std::string module_block_handler(const std::string& event, std::int32_t answer) {
        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x02", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x05\x7f\x7f\x7f\x7f\x7f\x01\x7f", 9));
        section(bytes, 3, std::string("\x02\x00\x01", 3));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x03", 1));
        exports += memory_export();
        exports += export_of("terila_main", 0);
        exports += export_of(event, 1);
        section(bytes, 7, exports);

        std::string entry(std::string("\x00", 1));
        entry += i32_const(0);
        entry += std::string("\x0b", 1);
        std::string handler(std::string("\x00", 1));
        handler += i32_const(answer);
        handler += std::string("\x0b", 1);

        std::string code(std::string("\x02", 1));
        for (const std::string* body : { &entry, &handler }) {
            code.push_back(static_cast<char>(body->size()));
            code += *body;
        }
        section(bytes, 10, code);
        return bytes;
    }

} // namespace

TEST(PluginHostRuntime, ABlockBreakReachesThePluginThatHoldsBlockEvents) {
    TempTree tree;
    tree.write("packs/guard/plugin.json", manifest_of("guard"));
    tree.write("packs/guard/permissions.json",
        request_of("guard", { "block.events" }));
    tree.write("grants/guard.json", grant_of("guard", { "block.events" }));
    tree.write_text("packs/guard/plugin.wasm",
        module_block_handler("terila_block_break", 1));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("guard");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    EXPECT_TRUE(host.dispatch_block_event(9, 1, 2, 3, 42, false));
    // The module declares no place export, so a placement is left alone.
    EXPECT_FALSE(host.dispatch_block_event(9, 1, 2, 3, 42, true));
}

TEST(PluginHostRuntime, AnAllowedBlockEventLeavesTheEditAlone) {
    TempTree tree;
    tree.write("packs/nice/plugin.json", manifest_of("nice"));
    tree.write("packs/nice/permissions.json",
        request_of("nice", { "block.events" }));
    tree.write("grants/nice.json", grant_of("nice", { "block.events" }));
    tree.write_text("packs/nice/plugin.wasm",
        module_block_handler("terila_block_place", 0));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("nice");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    EXPECT_FALSE(host.dispatch_block_event(9, 1, 2, 3, 42, true));
}

TEST(PluginHostRuntime, APluginWithoutTheBlockEventGrantIsNeverAsked) {
    TempTree tree;
    tree.write("packs/quiet/plugin.json", manifest_of("quiet"));
    tree.write("packs/quiet/permissions.json",
        request_of("quiet", { "block.events", "log.write" }));
    tree.write("grants/quiet.json", grant_of("quiet", { "log.write" }));
    tree.write_text("packs/quiet/plugin.wasm",
        module_block_handler("terila_block_break", 1));

    PluginHost& host = PluginHost::instance();
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("quiet");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    EXPECT_FALSE(host.dispatch_block_event(9, 1, 2, 3, 42, false));
}

// A module that drives all three items calls through the handle the host handed out and leaves
// the read record in its own memory so the test can inspect both fields.
namespace {

    std::string module_items() {
        constexpr std::int32_t kOut = 64;

        std::string bytes("\0asm\1\0\0\0", 8);
        section(bytes, 1, std::string("\x04", 1) +
            std::string("\x60\x01\x7f\x01\x7f", 5) +
            std::string("\x60\x02\x7f\x7f\x01\x7f", 6) +
            std::string("\x60\x04\x7f\x7f\x7f\x7f\x01\x7f", 8) +
            std::string("\x60\x05\x7f\x7f\x7f\x7f\x7f\x01\x7f", 9));

        std::string imports(std::string("\x03", 1));
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(17));  // "terila_items_read"
        imports += "terila_items_read";
        imports += std::string("\x00\x02", 2);
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(18));  // "terila_items_write"
        imports += "terila_items_write";
        imports += std::string("\x00\x03", 2);
        imports += std::string("\x06terila", 7);
        imports.push_back(static_cast<char>(17));  // "terila_items_give"
        imports += "terila_items_give";
        imports += std::string("\x00\x02", 2);
        section(bytes, 2, imports);

        section(bytes, 3, std::string("\x06\x00\x01\x01\x01\x01\x01", 7));
        section(bytes, 5, std::string("\x01\x00\x01", 3));

        std::string exports(std::string("\x07", 1));
        exports += memory_export();
        exports += export_of("terila_main", 3);
        exports += export_of("read", 4);
        exports += export_of("write", 5);
        exports += export_of("give", 6);
        exports += export_of("value", 7);
        exports += export_of("value2", 8);
        section(bytes, 7, exports);

        const auto handle = [] {
            std::string body = i32_const(kFirstHandle);
            body += std::string("\x28\x02\x00", 3);
            return body;
        };
        std::string entry(std::string("\x00", 1));
        entry += std::string("\x41\x00\x0b", 3);

        std::string read(std::string("\x00", 1));
        read += handle();
        read += i32_const(9);
        read += i32_const(3);
        read += i32_const(kOut);
        read += std::string("\x10\x00\x0b", 3);

        std::string write(std::string("\x00", 1));
        write += handle();
        write += i32_const(9);
        write += i32_const(3);
        write += i32_const(99);
        write += i32_const(5);
        write += std::string("\x10\x01\x0b", 3);

        std::string give(std::string("\x00", 1));
        give += handle();
        give += i32_const(9);
        give += i32_const(42);
        give += i32_const(2);
        give += std::string("\x10\x02\x0b", 3);

        std::string value(std::string("\x00", 1));
        value += i32_const(kOut);
        value += std::string("\x28\x02\x00\x0b", 4);
        std::string value2(std::string("\x00", 1));
        value2 += i32_const(kOut + 4);
        value2 += std::string("\x28\x02\x00\x0b", 4);

        std::string code(std::string("\x06", 1));
        for (const std::string* body : { &entry, &read, &write, &give, &value, &value2 }) {
            code.push_back(static_cast<char>(body->size()));
            code += *body;
        }
        section(bytes, 10, code);
        return bytes;
    }

} // namespace

TEST(PluginHostRuntime, AnItemsCallReachesTheServerAndReadsTheSlotBack) {
    TempTree tree;
    tree.write("packs/bag/plugin.json", manifest_of("bag"));
    tree.write("packs/bag/permissions.json",
        request_of("bag", { "items.read", "items.write" }));
    tree.write("grants/bag.json", grant_of("bag", { "items.read", "items.write" }));
    tree.write_text("packs/bag/plugin.wasm", module_items());

    std::int32_t read_entity = -1;
    std::int32_t read_index = -1;
    std::int32_t write_entity = -1;
    std::int32_t write_item = -1;
    std::int32_t give_entity = -1;
    std::int32_t give_item = -1;
    PluginHost& host = PluginHost::instance();
    host.set_item_access(terila::plugin::ItemAccess{
        [&read_entity, &read_index](std::int32_t entity, std::int32_t index,
            std::int32_t& item_id, std::int32_t& count) {
            read_entity = entity;
            read_index = index;
            item_id = 42;
            count = 7;
            return true;
        },
        [&write_entity, &write_item](std::int32_t entity, std::int32_t,
            std::int32_t item_id, std::int32_t count) {
            write_entity = entity;
            write_item = item_id * 100 + count;
            return true;
        },
        [&give_entity, &give_item](std::int32_t entity, std::int32_t item_id,
            std::int32_t count) {
            give_entity = entity;
            give_item = item_id * 100 + count;
            return true;
        } });
    host.load_all(tree.root() / "packs", tree.root() / "grants");
    if (!host.has_runtime()) {
        GTEST_SKIP() << "no WebAssembly runtime was found; set TERILA_WASM_RUNTIME";
    }

    const Plugin* plugin = find_plugin("bag");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->enabled) << plugin->status;

    std::int32_t result = -1;
    std::string error;
    ASSERT_TRUE(host.call("bag", "read", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 8);
    EXPECT_EQ(read_entity, 9);
    EXPECT_EQ(read_index, 3);
    ASSERT_TRUE(host.call("bag", "value", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 42);
    ASSERT_TRUE(host.call("bag", "value2", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 7);

    ASSERT_TRUE(host.call("bag", "write", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 0);
    EXPECT_EQ(write_entity, 9);
    EXPECT_EQ(write_item, 9905);

    ASSERT_TRUE(host.call("bag", "give", 0, 0, result, error)) << error;
    EXPECT_EQ(result, 0);
    EXPECT_EQ(give_entity, 9);
    EXPECT_EQ(give_item, 4202);
    host.unload_all();
}

#endif // TERILA_HAVE_WASMTIME
