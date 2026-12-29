#include <gtest/gtest.h>

#include "commands/registry.hpp"
#include "protocol/advancements.hpp"
#include "protocol/command_tree.hpp"
#include "protocol/string.hpp"
#include "protocol/suggestions.hpp"
#include "protocol/varint.hpp"
#include "version/features.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace protocol = terila::protocol;

namespace {

#ifdef TERILA_HAS_SERIALIZABLE_ARGUMENTS
    // 26.4 names each argument by its entry in minecraft:command_argument_type, so the
    // fixture carries those names and the ids the real registry gives them.
    constexpr std::int32_t kGreedy = 20;
    constexpr std::int32_t kInteger = 24;
    constexpr std::int32_t kDouble = 11;
    constexpr std::int32_t kEntity = 12;
    constexpr std::int32_t kVec3 = 61;
#else
    constexpr std::int32_t kGreedy = 5;
    constexpr std::int32_t kInteger = 3;
    constexpr std::int32_t kDouble = 2;
    constexpr std::int32_t kEntity = 6;
    constexpr std::int32_t kVec3 = 15;
#endif

    terila::data::RegistryData command_data() {
        terila::data::RegistryData data;
#ifndef TERILA_HAS_SERIALIZABLE_ARGUMENTS
        data.command_argument_types = {
            { "brigadier:bool", 0 },
            { "brigadier:double", 2 },
            { "brigadier:integer", 3 },
            { "brigadier:string", 5 },
            { "minecraft:block_state", 12 },
            { "minecraft:entity", 6 },
            { "minecraft:item_stack", 14 },
            { "minecraft:vec3", 15 },
            { "minecraft:rotation", 16 },
            { "minecraft:gamemode", 17 },
            { "minecraft:message", 20 },
            { "minecraft:resource_location", 21 },
        };
#else
        // The release keeps no brigadier: entry, so a name that is not translated here
        // leaves the argument out of the tree the client is sent.
        data.command_argument_types = {
            { "minecraft:bool", 4 },
            { "minecraft:double", 11 },
            { "minecraft:integer", 24 },
            { "minecraft:word", 62 },
            { "minecraft:quoted_string", 42 },
            { "minecraft:greedy_string", 20 },
            { "minecraft:block_state", 3 },
            { "minecraft:entity", 12 },
            { "minecraft:item_stack", 28 },
            { "minecraft:vec3", 61 },
            { "minecraft:rotation", 47 },
            { "minecraft:gamemode", 19 },
            { "minecraft:message", 33 },
            { "minecraft:resource_location", 44 },
        };
#endif
        data.command_suggestion_types = { { "minecraft:ask_server", 0 } };
        data.item_ids = { { "minecraft:stone", 1 } };
        return data;
    }

    terila::commands::Registry make_registry(const terila::data::RegistryData& data,
        const terila::item::ComponentIds& components) {
        terila::commands::Registry registry(data, components);
        registry.install_all();
        return registry;
    }

    const protocol::CommandNode* find_child(const std::vector<protocol::CommandNode>& nodes,
        const protocol::CommandNode& parent, const std::string& name) {
        for (const auto child : parent.children) {
            if (nodes[static_cast<std::size_t>(child)].name == name) {
                return &nodes[static_cast<std::size_t>(child)];
            }
        }
        return nullptr;
    }

    // Every leaf below `node` must be a greedy phrase the client is allowed to send:
    // a branch that stops at a literal or at an argument the client cannot close is a
    // line it refuses to build.
    bool ends_in_a_greedy_phrase(const std::vector<protocol::CommandNode>& nodes,
        const protocol::CommandNode& node) {
        if (node.children.empty()) {
            const bool greedy = node.parser == kGreedy;
#ifdef TERILA_HAS_SERIALIZABLE_ARGUMENTS
            return node.executable && node.kind == protocol::CommandNode::Argument && greedy &&
                node.properties.empty();
#else
            return node.executable && node.kind == protocol::CommandNode::Argument && greedy &&
                node.properties == std::vector<std::uint8_t>{ 2 };
#endif
        }
        for (const auto child : node.children) {
            if (!ends_in_a_greedy_phrase(nodes, nodes[static_cast<std::size_t>(child)])) {
                return false;
            }
        }
        return true;
    }

    // Reads a payload the way ClientboundCommandsPacket.readNode does. The walk only
    // succeeds when every byte is consumed, so one property written with the wrong width
    // shows up here instead of on a client's screen.
    struct WireReader {
        const std::vector<std::uint8_t>& bytes;
        std::size_t at = 0;
        bool failed = false;

        std::uint8_t byte() {
            if (at >= bytes.size()) {
                failed = true;
                return 0;
            }
            return bytes[at++];
        }

        std::int32_t varint() {
            std::int32_t value = 0;
            for (int shift = 0; shift < 35; shift += 7) {
                const auto current = byte();
                value |= static_cast<std::int32_t>(current & 0x7F) << shift;
                if ((current & 0x80) == 0) {
                    return value;
                }
            }
            failed = true;
            return 0;
        }

        void skip(std::int32_t count) {
            if (count < 0 || at + static_cast<std::size_t>(count) > bytes.size()) {
                failed = true;
                return;
            }
            at += static_cast<std::size_t>(count);
        }
    };

    // brigadier:integer, brigadier:double and minecraft:entity carry bounds or flags in both
    // releases; 26.4 adds the centre flag of vec3 and drops the string reading mode.
    bool walk_tree(const std::vector<std::uint8_t>& bytes) {
        WireReader reader{ bytes };
        const auto count = reader.varint();
        for (std::int32_t i = 0; i < count && !reader.failed; ++i) {
            const auto flags = reader.byte();
            const auto children = reader.varint();
            for (std::int32_t child = 0; child < children; ++child) {
                (void)reader.varint();
            }
            if ((flags & 0x08) != 0) {
                (void)reader.varint();
            }

            const int type = flags & 0x03;
            if (type == 1 || type == 2) {
                reader.skip(reader.varint());   // the literal or argument name
            }
            if (type == 2) {
                const auto parser = reader.varint();
                if (parser == kInteger) {
                    const auto bounds = reader.byte();
                    reader.skip((bounds & 0x01) != 0 ? 4 : 0);
                    reader.skip((bounds & 0x02) != 0 ? 4 : 0);
                }
                else if (parser == kDouble) {
                    const auto bounds = reader.byte();
                    reader.skip((bounds & 0x01) != 0 ? 8 : 0);
                    reader.skip((bounds & 0x02) != 0 ? 8 : 0);
                }
                else if (parser == kEntity) {
                    (void)reader.byte();        // single / players only
                }
                else if (parser == kGreedy) {
#ifndef TERILA_HAS_SERIALIZABLE_ARGUMENTS
                    (void)reader.varint();  // the reading mode
#endif
                }
#ifdef TERILA_HAS_SERIALIZABLE_ARGUMENTS
                else if (parser == kVec3) {
                    (void)reader.byte();        // the centre flag
                }
#endif
                if ((flags & 0x10) != 0) {
#ifdef TERILA_HAS_SERIALIZABLE_ARGUMENTS
                    (void)reader.varint();  // the suggestion entry
#else
                    reader.skip(reader.varint());   // the suggestion identifier
#endif
                }
            }
        }

        (void)reader.varint();   // the root index
        return !reader.failed && reader.at == bytes.size();
    }

} // namespace

TEST(CommandTreeTest, EncodesCountRootIndexAndGreedyArguments) {
    std::vector<protocol::CommandNode> nodes(3);
    nodes[0].kind = protocol::CommandNode::Root;
    nodes[0].children = { 1 };

    nodes[1].kind = protocol::CommandNode::Literal;
    nodes[1].name = "give";
    nodes[1].children = { 2 };

    nodes[2].kind = protocol::CommandNode::Argument;
    nodes[2].name = "item";
    nodes[2].parser = kGreedy;
#ifndef TERILA_HAS_SERIALIZABLE_ARGUMENTS
    nodes[2].properties = protocol::greedy_string_properties();
#endif
    nodes[2].executable = true;

    const auto bytes = protocol::write_command_tree(nodes, 0);
    ASSERT_GT(bytes.size(), 6u);

    // varint node count, then the root index as a trailing varint.
    EXPECT_EQ(bytes.front(), 3);
    EXPECT_EQ(bytes.back(), 0);

#ifdef TERILA_HAS_SERIALIZABLE_ARGUMENTS
    // The argument node closes the payload: its entry id, then the root index.
    ASSERT_GE(bytes.size(), 2u);
    EXPECT_EQ(bytes[bytes.size() - 2], kGreedy);
#else
    // The argument node closes the payload: parser id, then the greedy property
    // (varint 2), then the root index.
    ASSERT_GE(bytes.size(), 3u);
    EXPECT_EQ(bytes[bytes.size() - 3], kGreedy);
    EXPECT_EQ(bytes[bytes.size() - 2], 2);   // greedy phrase
#endif
}

TEST(CommandTreeTest, RootCarriesEveryBuiltInCommand) {
    const auto data = command_data();
    const terila::item::ComponentIds components;
    const auto registry = make_registry(data, components);

    const auto nodes = registry.wire_tree();
    ASSERT_FALSE(nodes.empty());
    EXPECT_EQ(nodes.front().kind, protocol::CommandNode::Root);

    for (const char* name : { "give", "time", "execute", "gamemode", "teleport", "tp",
             "summon", "msg", "tell", "w" }) {
        EXPECT_NE(find_child(nodes, nodes.front(), name), nullptr) << name;
    }
}

TEST(CommandTreeTest, EveryChildIndexIsInRangeAndUsedOnce) {
    const auto data = command_data();
    const terila::item::ComponentIds components;
    const auto registry = make_registry(data, components);
    const auto nodes = registry.wire_tree();

    std::vector<int> parents(nodes.size(), 0);
    for (const auto& node : nodes) {
        for (const auto child : node.children) {
            ASSERT_GE(child, 0);
            ASSERT_LT(static_cast<std::size_t>(child), nodes.size());
            ++parents[static_cast<std::size_t>(child)];
        }
    }
    // A Brigadier node has exactly one parent, so every node but the root is entered once.
    EXPECT_EQ(parents[0], 0);
    for (std::size_t i = 1; i < parents.size(); ++i) {
        EXPECT_EQ(parents[i], 1) << "node " << i;
    }
}

TEST(CommandTreeTest, TeleportCarriesItsPositionAndRotationArguments) {
    const auto data = command_data();
    const terila::item::ComponentIds components;
    const auto registry = make_registry(data, components);
    const auto nodes = registry.wire_tree();

    const auto* teleport = find_child(nodes, nodes.front(), "teleport");
    ASSERT_NE(teleport, nullptr);

    const auto* location = find_child(nodes, *teleport, "location");
    ASSERT_NE(location, nullptr);
    EXPECT_EQ(location->kind, protocol::CommandNode::Argument);
    EXPECT_EQ(location->parser, kVec3);
    EXPECT_TRUE(location->executable);
#ifdef TERILA_HAS_SERIALIZABLE_ARGUMENTS
    ASSERT_EQ(location->properties.size(), 1u);
    EXPECT_EQ(location->properties[0], 0x01);   // a bare coordinate lands on the centre
#else
    EXPECT_TRUE(location->properties.empty());
#endif

    const auto* targets = find_child(nodes, *teleport, "targets");
    ASSERT_NE(targets, nullptr);
    ASSERT_EQ(targets->properties.size(), 1u);
    EXPECT_EQ(targets->properties[0], 0x02);   // players only

    const auto* rotation = find_child(nodes, *location, "rotation");
    EXPECT_EQ(rotation, nullptr);   // rotation hangs off the targets branch

    const auto* targets_location = find_child(nodes, *targets, "location");
    ASSERT_NE(targets_location, nullptr);
    EXPECT_NE(find_child(nodes, *targets_location, "rotation"), nullptr);

    const auto* tp = find_child(nodes, nodes.front(), "tp");
    ASSERT_NE(tp, nullptr);
    EXPECT_NE(find_child(nodes, *tp, "location"), nullptr);
}

TEST(CommandTreeTest, IntegerPropertiesCarryTheMinimum) {
    const auto properties = protocol::integer_properties(1, false, 0);
    ASSERT_EQ(properties.size(), 5u);
    EXPECT_EQ(properties[0], 0x01);   // minimum only
    EXPECT_EQ(properties[1], 0x00);
    EXPECT_EQ(properties[2], 0x00);
    EXPECT_EQ(properties[3], 0x00);
    EXPECT_EQ(properties[4], 0x01);
}

TEST(CommandTreeTest, DoublePropertiesCarryEightByteBounds) {
    const auto properties = protocol::double_properties(0.0, true, 16.0);
    ASSERT_EQ(properties.size(), 17u);
    EXPECT_EQ(properties[0], 0x03);   // minimum and maximum

    const auto min = protocol::read_double(properties.data(), properties.size(), 1);
    const auto max = protocol::read_double(properties.data(), properties.size(), 9);
    ASSERT_TRUE(min.has_value());
    ASSERT_TRUE(max.has_value());
    EXPECT_DOUBLE_EQ(*min, 0.0);
    EXPECT_DOUBLE_EQ(*max, 16.0);
}

TEST(CommandTreeTest, TheWholeTreeDecodesWithoutALeftoverByte) {
    const auto data = command_data();
    const terila::item::ComponentIds components;
    const auto registry = make_registry(data, components);
    const auto nodes = registry.wire_tree();
    ASSERT_FALSE(nodes.empty());

    const auto bytes = protocol::write_command_tree(nodes, 0);
    ASSERT_FALSE(bytes.empty());
    EXPECT_TRUE(walk_tree(bytes));
}

TEST(CommandTreeTest, ExecuteOffersItsModifiersInsteadOfOnePlaceholder) {
    const auto data = command_data();
    const terila::item::ComponentIds components;
    const auto registry = make_registry(data, components);
    const auto nodes = registry.wire_tree();

    const auto* execute = find_child(nodes, nodes.front(), "execute");
    ASSERT_NE(execute, nullptr);

    for (const char* name : { "run", "as", "at", "in", "positioned", "rotated", "align" }) {
        EXPECT_NE(find_child(nodes, *execute, name), nullptr) << name;
    }

    const auto* positioned = find_child(nodes, *execute, "positioned");
    ASSERT_NE(positioned, nullptr);
    EXPECT_NE(find_child(nodes, *positioned, "as"), nullptr);
    EXPECT_NE(find_child(nodes, *positioned, "pos"), nullptr);

    EXPECT_TRUE(ends_in_a_greedy_phrase(nodes, *execute));
}

TEST(CommandTreeTest, RejectsAVeryLongArgumentName) {
    std::vector<protocol::CommandNode> nodes(2);
    nodes[1].kind = protocol::CommandNode::Literal;
    nodes[1].name = std::string(40000, 'x');

    EXPECT_TRUE(protocol::write_command_tree(nodes, 0).empty());
}

TEST(CommandTreeTest, AdvancementAsksTheServerForTheWordsOnlyItKnows) {
    const auto data = command_data();
    const terila::item::ComponentIds components;
    const auto registry = make_registry(data, components);
    const auto nodes = registry.wire_tree();

    const auto* advancement = find_child(nodes, nodes.front(), "advancement");
    ASSERT_NE(advancement, nullptr);
    const auto* grant = find_child(nodes, *advancement, "grant");
    ASSERT_NE(grant, nullptr);
    const auto* targets = find_child(nodes, *grant, "targets");
    ASSERT_NE(targets, nullptr);

    for (const char* opening : { "everything", "only", "from", "until", "through" }) {
        EXPECT_NE(find_child(nodes, *targets, opening), nullptr) << opening;
    }

    const auto* only = find_child(nodes, *targets, "only");
    ASSERT_NE(only, nullptr);
    const auto* id = find_child(nodes, *only, "advancement");
    ASSERT_NE(id, nullptr);

    EXPECT_EQ(id->suggestions, "minecraft:ask_server");
#ifdef TERILA_HAS_SERIALIZABLE_ARGUMENTS
    EXPECT_EQ(id->suggestion, 0);
#endif
    const auto* criterion = find_child(nodes, *id, "criterion");
    ASSERT_NE(criterion, nullptr);
    EXPECT_EQ(criterion->suggestions, "minecraft:ask_server");
}

TEST(CommandTreeTest, EffectAsksTheServerForTheEffectNames) {
    const auto data = command_data();
    const terila::item::ComponentIds components;
    const auto registry = make_registry(data, components);
    const auto nodes = registry.wire_tree();

    const auto* effect = find_child(nodes, nodes.front(), "effect");
    ASSERT_NE(effect, nullptr);
    const auto* give = find_child(nodes, *effect, "give");
    ASSERT_NE(give, nullptr);
    const auto* targets = find_child(nodes, *give, "targets");
    ASSERT_NE(targets, nullptr);
    const auto* spell = find_child(nodes, *targets, "effect");
    ASSERT_NE(spell, nullptr);
    EXPECT_EQ(spell->suggestions, "minecraft:ask_server");

    const auto* clear = find_child(nodes, *effect, "clear");
    ASSERT_NE(clear, nullptr);
    const auto* clear_targets = find_child(nodes, *clear, "targets");
    ASSERT_NE(clear_targets, nullptr);
    const auto* clear_spell = find_child(nodes, *clear_targets, "effect");
    ASSERT_NE(clear_spell, nullptr);
    EXPECT_EQ(clear_spell->suggestions, "minecraft:ask_server");
}

TEST(CommandTreeTest, AProviderRidesAlongWithTheNode) {
    const auto build = [](bool provider) {
        std::vector<protocol::CommandNode> nodes(2);
        nodes[0].kind = protocol::CommandNode::Root;
        nodes[0].children = { 1 };
        nodes[1].kind = protocol::CommandNode::Argument;
        nodes[1].name = "advancement";
        nodes[1].parser = 0;
        if (provider) {
            nodes[1].suggestions = "minecraft:ask_server";
            nodes[1].suggestion = 0;
        }
        return protocol::write_command_tree(nodes, 0);
    };

    const auto plain = build(false);
    const auto with = build(true);
    ASSERT_FALSE(plain.empty());
    ASSERT_FALSE(with.empty());

    // Root flags, child list and index first, so the argument's own flag is the fifth byte.
    EXPECT_EQ(plain[4], 0x02);
    EXPECT_EQ(with[4], 0x12);
#ifdef TERILA_HAS_SERIALIZABLE_ARGUMENTS
    // The payload ends with the suggestion entry, then the root index.
    ASSERT_GE(with.size(), 2u);
    EXPECT_EQ(with[with.size() - 2], 0);   // minecraft:ask_server
#else
    const std::string provider = "minecraft:ask_server";
    const std::vector<std::uint8_t> needle(provider.begin(), provider.end());
    EXPECT_TRUE(std::search(with.begin(), with.end(), needle.begin(), needle.end()) != with.end());
#endif
}

TEST(CommandSuggestionsTest, ReadsTheRequestAndLine) {
    std::vector<std::uint8_t> payload{ 0x2A };
    protocol::write_string(payload, "/give @p");

    const auto request = protocol::read_command_suggestion(payload);
    ASSERT_TRUE(request.has_value());
    EXPECT_EQ(request->request, 42);
    EXPECT_EQ(request->command, "/give @p");
}

TEST(CommandSuggestionsTest, RejectsEmptyOrIncomplete) {
    EXPECT_FALSE(protocol::read_command_suggestion({}).has_value());
    EXPECT_FALSE(protocol::read_command_suggestion({ 0x01 }).has_value());
    EXPECT_FALSE(protocol::read_command_suggestion({ 0x01, 0x05, 'a' }).has_value());
}

TEST(CommandSuggestionsTest, WritesTheRequestSpanAndWords) {
    protocol::packet_ids().play_command_suggestions = 0x0F;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(protocol::write_command_suggestions(out, 42, 1, 4, { "give", "gamemode" }));

    const auto packet = protocol::read_packet(out.data(), out.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->id, 0x0F);

    std::vector<std::uint8_t> expected = { 42, 1, 4, 2 };
    protocol::write_string(expected, "give");
    expected.push_back(0);
    protocol::write_string(expected, "gamemode");
    expected.push_back(0);
    EXPECT_EQ(packet->payload, expected);
}

TEST(AdvancementWireTest, SeenAdvancementsReadsActionAndTab) {
    std::vector<std::uint8_t> open{ 0x00 };
    protocol::write_string(open, "minecraft:story/root");

    const auto seen = protocol::read_seen_advancements(open);
    ASSERT_TRUE(seen.has_value());
    EXPECT_EQ(seen->action, 0);
    EXPECT_EQ(seen->tab, "minecraft:story/root");

    const auto closed = protocol::read_seen_advancements({ 0x01 });
    ASSERT_TRUE(closed.has_value());
    EXPECT_EQ(closed->action, 1);
    EXPECT_TRUE(closed->tab.empty());

    EXPECT_FALSE(protocol::read_seen_advancements({}).has_value());
    EXPECT_FALSE(protocol::read_seen_advancements({ 0x00 }).has_value());
    EXPECT_FALSE(protocol::read_seen_advancements({ 0x00, 0x05, 'a' }).has_value());
}

TEST(AdvancementWireTest, UpdateCarriesFlagsCountsAndProgress) {
    protocol::packet_ids().play_update_advancements = 0x72;

    protocol::AdvancementWire advancement;
    advancement.id = "minecraft:story/root";
    advancement.requirements = { { "a" } };
    advancement.telemetry = true;
    advancement.x = 1.0f;
    advancement.y = 2.0f;

    protocol::AdvancementProgressWire progress;
    progress.id = "minecraft:story/root";
    progress.criteria = { { "a", 1234 } };

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(protocol::write_update_advancements(out, true, { advancement }, { "old" },
        { progress }, true));

    const auto packet = protocol::read_packet(out.data(), out.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->id, 0x72);
    ASSERT_GE(packet->payload.size(), 3u);
    EXPECT_EQ(packet->payload[0], 1) << "reset";
    EXPECT_EQ(packet->payload[1], 1) << "one added advancement";
    const auto id = protocol::read_string(packet->payload.data() + 2,
        packet->payload.size() - 2);
    ASSERT_TRUE(id.has_value());
    EXPECT_EQ(id->value, "minecraft:story/root");
    EXPECT_EQ(packet->payload.back(), 1) << "show advancements";
}
