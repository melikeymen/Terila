#include <gtest/gtest.h>

#include "world/player_data.hpp"

#include <filesystem>
#include <string>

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
