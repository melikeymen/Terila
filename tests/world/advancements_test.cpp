#include "commands/suggestions.hpp"
#include "nbt/nbt_codec.hpp"
#include "nbt/nbt_value.hpp"
#include "protocol/advancements.hpp"
#include "protocol/packet.hpp"
#include "protocol/packet_ids.hpp"
#include "world/advancements.hpp"
#include "world/player_data.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

    using terila::world::advancements::InventoryItem;
    using terila::world::advancements::Progress;
    using terila::world::advancements::Tree;

    const char* kPack = R"({
      "data": [
        {
          "id": "minecraft:story/root",
          "value": {
            "criteria": {
              "crafting_table": {
                "conditions": { "items": [ { "items": "minecraft:crafting_table" } ] },
                "trigger": "minecraft:inventory_changed"
              }
            },
            "display": {
              "background": "minecraft:gui/advancements/backgrounds/stone",
              "description": { "translate": "advancements.story.root.description" },
              "icon": { "id": "minecraft:crafting_table" },
              "show_toast": false,
              "title": { "translate": "advancements.story.root.title" }
            }
          }
        },
        {
          "id": "minecraft:story/mine_stone",
          "value": {
            "criteria": {
              "get_stone": {
                "conditions": { "items": [ { "items": "#minecraft:stone_tool_materials" } ] },
                "trigger": "minecraft:inventory_changed"
              },
              "more": {
                "conditions": { "items": [ { "items": "minecraft:stone", "count": { "min": 20 } } ] },
                "trigger": "minecraft:inventory_changed"
              }
            },
            "display": {
              "description": { "translate": "advancements.story.mine_stone.description" },
              "frame": "goal",
              "icon": { "id": "minecraft:wooden_pickaxe" },
              "title": { "translate": "advancements.story.mine_stone.title" }
            },
            "parent": "minecraft:story/root",
            "requirements": [ [ "get_stone" ], [ "more" ] ]
          }
        },
        {
          "id": "minecraft:story/smelt_iron",
          "value": {
            "criteria": {
              "iron": {
                "conditions": { "items": [ { "items": "minecraft:iron_ingot" } ] },
                "trigger": "minecraft:inventory_changed"
              }
            },
            "display": {
              "description": { "translate": "advancements.story.smelt_iron.description" },
              "icon": { "id": "minecraft:iron_ingot" },
              "title": { "translate": "advancements.story.smelt_iron.title" }
            },
            "parent": "minecraft:story/root"
          }
        }
      ]
    })";

    const char* kItemTags = R"({
      "data": [
        { "id": "minecraft:stone_tool_materials",
          "values": [ "minecraft:cobblestone", "#minecraft:ignored" ] },
        { "id": "minecraft:ignored", "values": [ "minecraft:blackstone" ] }
      ]
    })";

    std::unordered_map<std::string, std::int32_t> item_ids() {
        return {
            { "minecraft:crafting_table", 5 },
            { "minecraft:wooden_pickaxe", 6 },
            { "minecraft:iron_ingot", 7 },
        };
    }

    Tree make_tree() {
        return Tree::load(kPack, kItemTags, item_ids());
    }

    // The words /advancement offers at its last one: the ids the pack holds, then the
    // criteria of the id that was named.
    TEST(AdvancementSuggestions, OffersTheIdsThatFitTheTypedPrefix) {
        const auto tree = make_tree();
        const auto done = terila::commands::suggest_advancement(tree,
            "advancement grant @a only minecraft:story/m");

        EXPECT_EQ(done.start, 26u);
        EXPECT_EQ(done.length, std::string_view("minecraft:story/m").size());
        ASSERT_EQ(done.values.size(), 1u);
        EXPECT_EQ(done.values[0], "minecraft:story/mine_stone");

        const auto every = terila::commands::suggest_advancement(tree,
            "advancement grant @a only minecraft:story");
        EXPECT_GT(every.values.size(), 1u);
        for (const auto& value : every.values) {
            EXPECT_EQ(value.rfind("minecraft:story", 0), 0u) << value;
        }
    }

    TEST(AdvancementSuggestions, OffersTheCriteriaOfTheNamedAdvancement) {
        const auto tree = make_tree();
        const auto done = terila::commands::suggest_advancement(tree,
            "/advancement revoke @s only minecraft:story/mine_stone ");

        EXPECT_EQ(done.length, 0u);
        ASSERT_EQ(done.values.size(), 2u);
        EXPECT_EQ(done.values[0], "get_stone");
        EXPECT_EQ(done.values[1], "more");
    }

    TEST(AdvancementSuggestions, OffersNothingForAnotherCommandOrAWordItCannotKnow) {
        const auto tree = make_tree();
        EXPECT_TRUE(terila::commands::suggest_advancement(tree, "give @a").values.empty());
        EXPECT_TRUE(terila::commands::suggest_advancement(tree,
            "advancement grant @a only minecraft:nope ").values.empty());
        // The openings are literals of the tree, so the client completes those itself.
        EXPECT_TRUE(terila::commands::suggest_advancement(tree,
            "advancement grant @a everything").values.empty());
        EXPECT_TRUE(terila::commands::suggest_advancement(tree,
            "advancement grant @a ").values.empty());
    }

    // What the command walks for each opening: the chain up, the chain down, or both ends.
    TEST(AdvancementLines, WalkTheChainTheOpeningNames) {
        const auto tree = make_tree();
        const auto* root = tree.find("minecraft:story/root");
        const auto* stone = tree.find("minecraft:story/mine_stone");
        ASSERT_NE(root, nullptr);
        ASSERT_NE(stone, nullptr);

        const auto only = tree.line_of(*stone, false, false);
        ASSERT_EQ(only.size(), 1u);
        EXPECT_EQ(only[0]->id, "minecraft:story/mine_stone");

        const auto until = tree.line_of(*stone, true, false);
        ASSERT_EQ(until.size(), 2u);
        EXPECT_EQ(until[0]->id, "minecraft:story/root");
        EXPECT_EQ(until[1]->id, "minecraft:story/mine_stone");

        const auto from = tree.line_of(*root, false, true);
        ASSERT_EQ(from.size(), 3u);
        EXPECT_EQ(from[0]->id, "minecraft:story/root");
        EXPECT_EQ(from[1]->id, "minecraft:story/mine_stone");
        EXPECT_EQ(from[2]->id, "minecraft:story/smelt_iron");

        const auto through = tree.line_of(*stone, true, true);
        ASSERT_EQ(through.size(), 2u);
        EXPECT_EQ(through[0]->id, "minecraft:story/root");
        EXPECT_EQ(through[1]->id, "minecraft:story/mine_stone");
    }

    struct Cursor {
        const std::vector<std::uint8_t>& bytes;
        std::size_t at = 0;

        std::uint8_t byte() { return bytes.at(at++); }
        std::int32_t varint() {
            const auto value = terila::protocol::read_varint(bytes.data() + at, bytes.size() - at);
            at += value->consumed;
            return value->value;
        }
        std::string string() {
            const auto value = terila::protocol::read_string(bytes.data() + at, bytes.size() - at);
            at += value->consumed;
            return value->value;
        }
        std::int64_t long64() {
            const auto value = terila::protocol::read_int64(bytes.data() + at, bytes.size() - at);
            at += 8;
            return *value;
        }
    };

} // namespace

TEST(AdvancementsTest, ComponentIsWrittenAsTheTagTreeTheClientDecodes) {
    const auto bytes = terila::world::advancements::component_nbt(
        R"({"translate":"advancements.story.root.title"})");

    terila::nbt::NbtCompound expected;
    expected.insert_or_assign("translate",
        terila::nbt::NbtValue(std::string("advancements.story.root.title")));
    EXPECT_EQ(bytes, terila::nbt::encode_nbt(terila::nbt::NbtValue(expected)));

    terila::nbt::NbtReader reader(bytes);
    const auto read_back = reader.root_map();
    ASSERT_TRUE(read_back.has_value());
    ASSERT_EQ(read_back->count("translate"), 1u);
    const auto* translated = read_back->at("translate").get_if<std::string>();
    ASSERT_NE(translated, nullptr);
    EXPECT_EQ(*translated, "advancements.story.root.title");
}

TEST(AdvancementsTest, TreeKeepsThePacksCriteriaAndNamesItsIcons) {
    const auto tree = make_tree();
    ASSERT_EQ(tree.all().size(), 3u);

    const auto* root = tree.find("minecraft:story/root");
    ASSERT_NE(root, nullptr);
    EXPECT_TRUE(root->parent.empty());
    ASSERT_TRUE(root->display.has_value());
    EXPECT_EQ(root->display->icon_item, 5);
    EXPECT_FALSE(root->display->toast);
    EXPECT_EQ(root->display->background, "minecraft:gui/advancements/backgrounds/stone");

    // Without a requirements list every criterion is needed, one group each.
    ASSERT_EQ(root->requirements.size(), 1u);
    EXPECT_EQ(root->requirements.front().front(), "crafting_table");

    const auto* stone = tree.find("minecraft:story/mine_stone");
    ASSERT_NE(stone, nullptr);
    EXPECT_EQ(stone->parent, "minecraft:story/root");
    ASSERT_TRUE(stone->display.has_value());
    EXPECT_EQ(stone->display->frame, 2);
    ASSERT_EQ(stone->requirements.size(), 2u);
}

TEST(AdvancementsTest, ChildrenSitOneColumnRightOfTheRootAndGetTheirOwnRow) {
    const auto tree = make_tree();
    const auto* root = tree.find("minecraft:story/root");
    const auto* stone = tree.find("minecraft:story/mine_stone");
    const auto* iron = tree.find("minecraft:story/smelt_iron");
    ASSERT_NE(root, nullptr);
    ASSERT_NE(stone, nullptr);
    ASSERT_NE(iron, nullptr);

    EXPECT_EQ(root->x, 0.0f);
    EXPECT_EQ(stone->x, 1.0f);
    EXPECT_EQ(iron->x, 1.0f);
    EXPECT_NE(stone->y, iron->y);
    // The root sits between its two children, not on top of one of them.
    EXPECT_GT(root->y, std::min(stone->y, iron->y));
    EXPECT_LT(root->y, std::max(stone->y, iron->y));
    EXPECT_EQ(tree.visible().size(), 3u);
}

TEST(AdvancementsTest, AnItemInTheInventoryFinishesACriterionOnce) {
    const auto tree = make_tree();
    std::int32_t granted = 0;
    Progress progress;

    const std::vector<InventoryItem> items = { { "minecraft:crafting_table", 1 } };
    const auto first = tree.observe_inventory(items, progress, 1000);
    ASSERT_EQ(first.size(), 1u);
    EXPECT_EQ(first.front().first, "minecraft:story/root");
    EXPECT_EQ(first.front().second, "crafting_table");
    granted += static_cast<std::int32_t>(first.size());

    EXPECT_TRUE(progress.done("minecraft:story/root", "crafting_table"));
    EXPECT_EQ(progress.of("minecraft:story/root").at("crafting_table"), 1000);

    // The same inventory, a second later: nothing is handed out again.
    EXPECT_TRUE(tree.observe_inventory(items, progress, 2000).empty());
    EXPECT_EQ(granted, 1);

    const auto* root = tree.find("minecraft:story/root");
    ASSERT_NE(root, nullptr);
    EXPECT_TRUE(tree.requirements_met(*root, progress));
}

TEST(AdvancementsTest, ATagTestFollowsTheTagIncludingTheOnesItNames) {
    const auto tree = make_tree();
    Progress progress;

    const auto granted = tree.observe_inventory({ { "minecraft:blackstone", 4 } }, progress, 5);
    ASSERT_EQ(granted.size(), 1u);
    EXPECT_EQ(granted.front().second, "get_stone");

    // A count the predicate asks for is part of the test.
    Progress fresh;
    EXPECT_TRUE(tree.observe_inventory({ { "minecraft:stone", 3 } }, fresh, 1).empty());
    EXPECT_EQ(tree.observe_inventory({ { "minecraft:stone", 20 } }, fresh, 1).size(), 1u);
}

TEST(AdvancementsTest, EveryRequirementGroupHasToBeFinished) {
    const auto tree = make_tree();
    const auto* stone = tree.find("minecraft:story/mine_stone");
    ASSERT_NE(stone, nullptr);

    Progress progress;
    progress.grant(stone->id, "get_stone", 1);
    EXPECT_FALSE(tree.requirements_met(*stone, progress));

    progress.grant(stone->id, "more", 2);
    EXPECT_TRUE(tree.requirements_met(*stone, progress));

    progress.revoke(stone->id, "get_stone");
    EXPECT_FALSE(tree.requirements_met(*stone, progress));
}

TEST(AdvancementsTest, TheFileKeepsEveryFinishedCriterionAndItsMoment) {
    const auto path = std::filesystem::temp_directory_path() /
        "terila-advancement-profile-test.dat";
    std::filesystem::remove(path);

    terila::world::players::Profile profile;
    profile.valid = true;
    profile.x = 8.5;
    profile.y = 64.0;
    profile.z = 8.5;
    profile.advancement_criteria.push_back(
        { "minecraft:story/root", "crafting_table", 1717000000000LL });
    profile.advancement_criteria.push_back(
        { "minecraft:story/mine_stone", "get_stone", 1717000001000LL });

    ASSERT_TRUE(terila::world::players::write_profile(path, profile));
    const auto read_back = terila::world::players::read_profile(path);
    std::filesystem::remove(path);
    ASSERT_TRUE(read_back.has_value());
    ASSERT_EQ(read_back->advancement_criteria.size(), 2u);
    EXPECT_EQ(read_back->advancement_criteria[0].advancement, "minecraft:story/root");
    EXPECT_EQ(read_back->advancement_criteria[0].criterion, "crafting_table");
    EXPECT_EQ(read_back->advancement_criteria[0].millis, 1717000000000LL);
    EXPECT_EQ(read_back->advancement_criteria[1].millis, 1717000001000LL);
}

TEST(AdvancementsTest, UpdatePacketCarriesTheTreeTheProgressAndTheFlag) {
    terila::protocol::packet_ids().play_update_advancements = 0x5A;

    terila::protocol::AdvancementWire advancement;
    advancement.id = "minecraft:story/root";
    advancement.parent = "";
    advancement.requirements = { { "crafting_table" } };
    advancement.telemetry = true;
    advancement.x = 3.5f;
    advancement.y = -2.0f;

    terila::protocol::AdvancementProgressWire done;
    done.id = "minecraft:story/root";
    done.criteria.emplace_back("crafting_table", 1717000000000LL);

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_update_advancements(out, true, { advancement }, {},
        { done }, true));

    const auto packet = terila::protocol::read_packet(out.data(), out.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->id, 0x5A);

    Cursor cursor{ packet->payload };
    EXPECT_EQ(cursor.byte(), 1);
    EXPECT_EQ(cursor.varint(), 1);
    EXPECT_EQ(cursor.string(), "minecraft:story/root");
    EXPECT_EQ(cursor.byte(), 0);              // no parent
    EXPECT_EQ(cursor.byte(), 0);              // no display
    EXPECT_EQ(cursor.varint(), 1);            // one requirement group
    EXPECT_EQ(cursor.varint(), 1);            // holding one criterion
    EXPECT_EQ(cursor.string(), "crafting_table");
    EXPECT_EQ(cursor.byte(), 1);              // telemetry
    EXPECT_FLOAT_EQ(terila::protocol::read_float(packet->payload.data(),
        packet->payload.size(), cursor.at).value_or(0.0f), 3.5f);
    cursor.at += 4;
    EXPECT_FLOAT_EQ(terila::protocol::read_float(packet->payload.data(),
        packet->payload.size(), cursor.at).value_or(0.0f), -2.0f);
    cursor.at += 4;

    EXPECT_EQ(cursor.varint(), 0);            // nothing removed
    EXPECT_EQ(cursor.varint(), 1);            // one advancement with progress
    EXPECT_EQ(cursor.string(), "minecraft:story/root");
    EXPECT_EQ(cursor.varint(), 1);
    EXPECT_EQ(cursor.string(), "crafting_table");
    EXPECT_EQ(cursor.byte(), 1);
    EXPECT_EQ(cursor.long64(), 1717000000000LL);
    EXPECT_EQ(cursor.byte(), 1);              // show advancements
    EXPECT_EQ(cursor.at, packet->payload.size());
}

TEST(AdvancementsTest, DisplayCarriesItsIconPatchAsTwoCounts) {
    terila::protocol::packet_ids().play_update_advancements = 0x5B;

    terila::protocol::AdvancementWire advancement;
    advancement.id = "minecraft:story/root";
    advancement.requirements = { { "crafting_table" } };
    advancement.telemetry = false;
    advancement.x = 1.0f;
    advancement.y = -1.0f;

    terila::protocol::AdvancementDisplayWire display;
    display.title = terila::world::advancements::component_nbt(R"({"text":"Minecraft"})");
    display.description = terila::world::advancements::component_nbt(
        R"({"text":"The heart and story of the game"})");
    display.icon_item = 405;
    display.icon_count = 1;
    display.frame = 0;
    display.toast = false;
    display.hidden = false;
    display.background = "minecraft:gui/advancements/backgrounds/stone";
    advancement.display = display;

    // A second advancement without a display follows, so the cursor has to land on its id
    // exactly: one byte too few or too many in the first one shows up here.
    terila::protocol::AdvancementWire child;
    child.id = "minecraft:story/mine_stone";
    child.parent = "minecraft:story/root";

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_update_advancements(out, true, { advancement, child },
        {}, {}, true));

    const auto packet = terila::protocol::read_packet(out.data(), out.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->id, 0x5B);

    Cursor cursor{ packet->payload };
    EXPECT_EQ(cursor.byte(), 1);
    EXPECT_EQ(cursor.varint(), 2);
    EXPECT_EQ(cursor.string(), "minecraft:story/root");
    EXPECT_EQ(cursor.byte(), 0);              // no parent
    EXPECT_EQ(cursor.byte(), 1);              // a display follows
    cursor.at += display.title.size();
    cursor.at += display.description.size();
    EXPECT_EQ(cursor.varint(), 405);          // the icon item
    EXPECT_EQ(cursor.varint(), 1);            // its count
    EXPECT_EQ(cursor.varint(), 0);            // components added
    EXPECT_EQ(cursor.varint(), 0);            // components removed
    EXPECT_EQ(cursor.varint(), 0);            // frame
    EXPECT_EQ(cursor.byte(), 0);              // flags, byte by byte
    EXPECT_EQ(cursor.byte(), 0);
    EXPECT_EQ(cursor.byte(), 0);
    EXPECT_EQ(cursor.byte(), 1);              // only the background is set
    EXPECT_EQ(cursor.string(), "minecraft:gui/advancements/backgrounds/stone");
    EXPECT_EQ(cursor.varint(), 1);            // one requirement group
    EXPECT_EQ(cursor.varint(), 1);
    EXPECT_EQ(cursor.string(), "crafting_table");
    EXPECT_EQ(cursor.byte(), 0);              // telemetry
    cursor.at += 8;                           // x and y

    EXPECT_EQ(cursor.string(), "minecraft:story/mine_stone");
    EXPECT_EQ(cursor.byte(), 1);              // it names a parent
    EXPECT_EQ(cursor.string(), "minecraft:story/root");
    EXPECT_EQ(cursor.byte(), 0);              // and carries no display
    EXPECT_EQ(cursor.varint(), 0);            // no requirements
    EXPECT_EQ(cursor.byte(), 0);              // telemetry
    cursor.at += 8;

    EXPECT_EQ(cursor.varint(), 0);            // nothing removed
    EXPECT_EQ(cursor.varint(), 0);            // no progress
    EXPECT_EQ(cursor.byte(), 1);              // show advancements
    EXPECT_EQ(cursor.at, packet->payload.size());
}

TEST(AdvancementsTest, SeenPacketNamesTheTabOnlyWhenOneWasOpened) {
    std::vector<std::uint8_t> opened;
    terila::protocol::write_varint(opened, 0);
    terila::protocol::write_string(opened, "minecraft:story/root");
    const auto seen = terila::protocol::read_seen_advancements(opened);
    ASSERT_TRUE(seen.has_value());
    EXPECT_EQ(seen->action, 0);
    EXPECT_EQ(seen->tab, "minecraft:story/root");

    std::vector<std::uint8_t> closed;
    terila::protocol::write_varint(closed, 1);
    const auto shut = terila::protocol::read_seen_advancements(closed);
    ASSERT_TRUE(shut.has_value());
    EXPECT_EQ(shut->action, 1);
    EXPECT_TRUE(shut->tab.empty());

    // The action alone is not enough for an opened tab: a client that says "opened" has to
    // say which one.
    std::vector<std::uint8_t> broken;
    terila::protocol::write_varint(broken, 0);
    EXPECT_FALSE(terila::protocol::read_seen_advancements(broken).has_value());
}

