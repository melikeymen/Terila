#include <gtest/gtest.h>

#include "network/player_session.hpp"
#include "world/player_data.hpp"

#include <filesystem>
#include <string>
#include <unordered_map>

namespace {

    namespace players = terila::world::players;

    // A profile that touches every field the file carries, including the components of a
    // stack and a slot that is left empty.
    players::Profile sample_profile() {
        players::Profile profile;
        profile.valid = true;
        profile.dimension = 2;
        profile.x = 1234.5;
        profile.y = 71.25;
        profile.z = -987.75;
        profile.yaw = 91.5f;
        profile.pitch = -12.25f;
        profile.health = 13.5f;
        profile.food = 17;
        profile.saturation = 2.5f;
        profile.experience_points = 431;
        profile.experience_level = 12;
        profile.gamemode = 0;
        profile.spawn_x = -32;
        profile.spawn_y = 64;
        profile.spawn_z = 48;
        profile.spawn_exact = true;
        profile.spawn_yaw = 45.0f;
        profile.spawn_pitch = -5.0f;
        profile.carried_slot = 3;
        profile.effects.push_back({ "minecraft:speed", 400, 1, false, true, false });
        profile.effects.push_back({ "minecraft:night_vision", -1, 0, false, false, true });

        players::Stack& sword = profile.slots[9];
        sword.item = "minecraft:diamond_sword";
        sword.count = 1;
        sword.has_components = true;
        sword.components.enchantments.push_back({ "minecraft:sharpness", 5 });
        sword.components.enchantments_present = true;
        sword.components.custom_name = "Oathkeeper";
        sword.components.damage = 12;
        sword.components.unbreakable = true;

        players::Stack& blocks = profile.slots[20];
        blocks.item = "minecraft:stone";
        blocks.count = 64;

        players::Stack& hotbar = profile.slots[30];
        hotbar.item = "minecraft:bread";
        hotbar.count = 5;
        return profile;
    }

} // namespace

TEST(PlayerDataTest, AProfileSurvivesAWriteAndRead) {
    const auto file = std::filesystem::temp_directory_path() / "terila_player_data_test.dat";
    std::error_code ignored;
    std::filesystem::remove(file, ignored);

    const players::Profile written = sample_profile();
    ASSERT_TRUE(players::write_profile(file, written));
    ASSERT_TRUE(std::filesystem::exists(file));

    const auto read = players::read_profile(file);
    ASSERT_TRUE(read.has_value());
    EXPECT_TRUE(read->valid);
    EXPECT_EQ(read->dimension, written.dimension);
    EXPECT_DOUBLE_EQ(read->x, written.x);
    EXPECT_DOUBLE_EQ(read->y, written.y);
    EXPECT_DOUBLE_EQ(read->z, written.z);
    EXPECT_FLOAT_EQ(read->yaw, written.yaw);
    EXPECT_FLOAT_EQ(read->pitch, written.pitch);
    EXPECT_FLOAT_EQ(read->health, written.health);
    EXPECT_EQ(read->food, written.food);
    EXPECT_FLOAT_EQ(read->saturation, written.saturation);
    EXPECT_EQ(read->experience_points, written.experience_points);
    EXPECT_EQ(read->experience_level, written.experience_level);
    EXPECT_EQ(read->gamemode, written.gamemode);
    EXPECT_EQ(read->spawn_x, written.spawn_x);
    EXPECT_EQ(read->spawn_y, written.spawn_y);
    EXPECT_EQ(read->spawn_z, written.spawn_z);
    EXPECT_EQ(read->spawn_exact, written.spawn_exact);
    EXPECT_FLOAT_EQ(read->spawn_yaw, written.spawn_yaw);
    EXPECT_FLOAT_EQ(read->spawn_pitch, written.spawn_pitch);
    EXPECT_EQ(read->carried_slot, written.carried_slot);
    ASSERT_EQ(read->effects.size(), 2u);
    EXPECT_EQ(read->effects[0].effect, "minecraft:speed");
    EXPECT_EQ(read->effects[0].duration_ticks, 400);
    EXPECT_EQ(read->effects[0].amplifier, 1);
    EXPECT_FALSE(read->effects[0].ambient);
    EXPECT_TRUE(read->effects[0].particles);
    EXPECT_FALSE(read->effects[0].icon);
    EXPECT_EQ(read->effects[1].effect, "minecraft:night_vision");
    EXPECT_EQ(read->effects[1].duration_ticks, -1);
    EXPECT_FALSE(read->effects[1].particles);
    EXPECT_TRUE(read->effects[1].icon);

    const auto& sword = read->slots[9];
    EXPECT_EQ(sword.item, "minecraft:diamond_sword");
    EXPECT_EQ(sword.count, 1);
    EXPECT_TRUE(sword.has_components);
    ASSERT_EQ(sword.components.enchantments.size(), 1u);
    EXPECT_EQ(sword.components.enchantments[0].id, "minecraft:sharpness");
    EXPECT_EQ(sword.components.enchantments[0].level, 5);
    EXPECT_TRUE(sword.components.enchantments_present);
    EXPECT_EQ(sword.components.custom_name, "Oathkeeper");
    ASSERT_TRUE(sword.components.damage.has_value());
    EXPECT_EQ(*sword.components.damage, 12);
    EXPECT_TRUE(sword.components.unbreakable);

    EXPECT_EQ(read->slots[20].item, "minecraft:stone");
    EXPECT_EQ(read->slots[20].count, 64);
    EXPECT_FALSE(read->slots[20].has_components);
    EXPECT_EQ(read->slots[30].item, "minecraft:bread");
    EXPECT_EQ(read->slots[30].count, 5);
    // A slot the profile left empty stays empty.
    EXPECT_TRUE(read->slots[0].item.empty());
    EXPECT_EQ(read->slots[0].count, 0);

    std::filesystem::remove(file, ignored);
}

TEST(PlayerDataTest, AMissingOrForeignFileAnswersNothing) {
    const auto missing = std::filesystem::temp_directory_path() / "terila_no_such_player.dat";
    std::error_code ignored;
    std::filesystem::remove(missing, ignored);
    EXPECT_FALSE(players::read_profile(missing).has_value());

    const auto foreign = std::filesystem::temp_directory_path() / "terila_foreign_player.dat";
    {
        std::FILE* file = std::fopen(foreign.string().c_str(), "wb");
        ASSERT_NE(file, nullptr);
        const unsigned char junk[] = { 0x0a, 0x00, 0x00 };
        std::fwrite(junk, 1, sizeof(junk), file);
        std::fclose(file);
    }
    EXPECT_FALSE(players::read_profile(foreign).has_value());
    std::filesystem::remove(foreign, ignored);
}

// The registry the session is written against: one id per item, which is all the mapping
// needs to turn a stack into a name and back.
namespace {

    const terila::data::RegistryData::ItemIds& test_items() {
        static const terila::data::RegistryData::ItemIds items{
            { "minecraft:diamond_sword", 44 },
            { "minecraft:stone", 1 },
            { "minecraft:bread", 9 },
        };
        return items;
    }

    const terila::data::RegistryData::ComponentIds& test_effects() {
        static const terila::data::RegistryData::ComponentIds effects{
            { "minecraft:speed", 0 },
            { "minecraft:night_vision", 15 },
        };
        return effects;
    }

    // What the connection held when it wrote the file: every field a relog has to put back.
    terila::network::PlayerSession saved_session() {
        terila::network::PlayerSession session;
        session.dimension = 2;
        session.x = 1234.5;
        session.y = 71.25;
        session.z = -987.75;
        session.yaw = 91.5f;
        session.pitch = -12.25f;
        session.health = 13.5f;
        session.food = 17;
        session.saturation = 2.5f;
        session.experience_points = 431;
        session.experience_level = 12;
        session.gamemode = 1;
        session.spawn_x = -32;
        session.spawn_y = 64;
        session.spawn_z = 48;
        session.spawn_exact = true;
        session.spawn_yaw = 45.0f;
        session.spawn_pitch = -5.0f;
        session.carried_slot = 3;
        session.effects.push_back({ 0, 300, 2, false, true, true });
        session.effects.push_back({ 15, terila::world::kInfiniteEffectTicks, 0, false, false, false });

        auto& sword = session.slots[9];
        sword.item_id = 44;
        sword.count = 1;
        sword.has_components = true;
        sword.components.enchantments.push_back({ "minecraft:sharpness", 5 });
        sword.components.enchantments_present = true;
        sword.components.custom_name = "Oathkeeper";
        sword.components.damage = 12;

        session.slots[20].item_id = 1;
        session.slots[20].count = 64;

        session.slots[30].item_id = 9;
        session.slots[30].count = 5;
        return session;
    }

} // namespace

// A relog is the file the old session wrote, read back into the state the new one joins with.
// This drives the same two functions the connection calls, so the mapping under test is the
// one that runs.
TEST(PlayerSessionTest, ARejoinRestoresTheSessionTheFileHeld) {
    const auto file = std::filesystem::temp_directory_path() / "terila_player_session.dat";
    std::error_code ignored;
    std::filesystem::remove(file, ignored);

    const auto before = saved_session();
    ASSERT_TRUE(players::write_profile(file,
        terila::network::profile_of(before, test_items(), &test_effects())));

    const auto profile = players::read_profile(file);
    ASSERT_TRUE(profile.has_value());
    const auto after = terila::network::session_of(*profile, test_items(), &test_effects());

    EXPECT_EQ(after.dimension, before.dimension);
    EXPECT_DOUBLE_EQ(after.x, before.x);
    EXPECT_DOUBLE_EQ(after.y, before.y);
    EXPECT_DOUBLE_EQ(after.z, before.z);
    EXPECT_FLOAT_EQ(after.yaw, before.yaw);
    EXPECT_FLOAT_EQ(after.pitch, before.pitch);
    EXPECT_FLOAT_EQ(after.health, before.health);
    EXPECT_EQ(after.food, before.food);
    EXPECT_FLOAT_EQ(after.saturation, before.saturation);
    EXPECT_EQ(after.experience_points, before.experience_points);
    EXPECT_EQ(after.experience_level, before.experience_level);
    EXPECT_EQ(after.gamemode, before.gamemode);
    EXPECT_EQ(after.spawn_x, before.spawn_x);
    EXPECT_EQ(after.spawn_y, before.spawn_y);
    EXPECT_EQ(after.spawn_z, before.spawn_z);
    EXPECT_EQ(after.spawn_exact, before.spawn_exact);
    EXPECT_FLOAT_EQ(after.spawn_yaw, before.spawn_yaw);
    EXPECT_FLOAT_EQ(after.spawn_pitch, before.spawn_pitch);
    EXPECT_EQ(after.carried_slot, before.carried_slot);

    ASSERT_EQ(after.effects.size(), 2u);
    EXPECT_EQ(after.effects[0].effect_id, 0);
    EXPECT_EQ(after.effects[0].duration_ticks, 300);
    EXPECT_EQ(after.effects[0].amplifier, 2);
    EXPECT_TRUE(after.effects[0].ambient);
    EXPECT_FALSE(after.effects[0].show_particles);
    EXPECT_TRUE(after.effects[0].show_icon);
    EXPECT_EQ(after.effects[1].effect_id, 15);
    EXPECT_EQ(after.effects[1].duration_ticks, terila::world::kInfiniteEffectTicks);
    EXPECT_FALSE(after.effects[1].show_icon);

    // The window comes back slot for slot, components included.
    EXPECT_EQ(after.slots[9].item_id, 44);
    EXPECT_EQ(after.slots[9].count, 1);
    ASSERT_TRUE(after.slots[9].has_components);
    ASSERT_EQ(after.slots[9].components.enchantments.size(), 1u);
    EXPECT_EQ(after.slots[9].components.enchantments[0].id, "minecraft:sharpness");
    EXPECT_EQ(after.slots[9].components.enchantments[0].level, 5);
    EXPECT_TRUE(after.slots[9].components.enchantments_present);
    EXPECT_EQ(after.slots[9].components.custom_name, "Oathkeeper");
    ASSERT_TRUE(after.slots[9].components.damage.has_value());
    EXPECT_EQ(*after.slots[9].components.damage, 12);

    EXPECT_EQ(after.slots[20].item_id, 1);
    EXPECT_EQ(after.slots[20].count, 64);
    EXPECT_FALSE(after.slots[20].has_components);
    EXPECT_EQ(after.slots[30].item_id, 9);
    EXPECT_EQ(after.slots[30].count, 5);
    // The slots the session left empty stay empty instead of coming back as a stale stack.
    EXPECT_EQ(after.slots[0].item_id, 0);
    EXPECT_EQ(after.slots[0].count, 0);

    std::filesystem::remove(file, ignored);
}

TEST(PlayerSessionTest, AnItemThisBuildCannotNameLeavesItsSlotEmpty) {
    auto session = saved_session();
    // An id the registry no longer carries has no name to write, and a name the registry does
    // not know has no id to restore; neither may put a stack nothing can render in the window.
    session.slots[5].item_id = 4242;
    session.slots[5].count = 3;

    auto profile = terila::network::profile_of(session, test_items());
    EXPECT_TRUE(profile.slots[5].item.empty());
    profile.slots[6].item = "minecraft:removed_mod_item";
    profile.slots[6].count = 1;

    const auto restored = terila::network::session_of(profile, test_items());
    EXPECT_EQ(restored.slots[5].item_id, 0);
    EXPECT_EQ(restored.slots[6].item_id, 0);
    // A stack larger than a slot is cut back instead of overflowing the window.
    profile.slots[7].item = "minecraft:stone";
    profile.slots[7].count = 999;
    EXPECT_EQ(terila::network::session_of(profile, test_items()).slots[7].count, 64);
    // A held slot outside the hotbar is pulled back into it.
    profile.carried_slot = 35;
    EXPECT_EQ(terila::network::session_of(profile, test_items()).carried_slot, 8);

    // An effect this build cannot name is dropped like a removed item, and a duration
    // that cannot run (zero) is not brought back.
    profile.effects.clear();
    profile.effects.push_back({ "minecraft:removed_effect", 20, 0, false, true, true });
    profile.effects.push_back({ "minecraft:speed", 0, 0, false, true, true });
    EXPECT_TRUE(terila::network::session_of(profile, test_items(), &test_effects())
        .effects.empty());
}
