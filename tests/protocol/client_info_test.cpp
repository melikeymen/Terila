#include <gtest/gtest.h>

#include "protocol/client_info.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace {

    std::vector<std::uint8_t> client_info_payload(const std::string& language,
        std::int8_t view_distance, std::int32_t chat_visibility, bool chat_colors,
        std::uint8_t model_customisation, std::int32_t main_hand,
        bool text_filtering, bool allows_listing, std::int32_t particle_status) {
        std::vector<std::uint8_t> out;
        terila::protocol::write_string(out, language);
        out.push_back(static_cast<std::uint8_t>(view_distance));
        terila::protocol::write_varint(out, chat_visibility);
        out.push_back(chat_colors ? 1 : 0);
        out.push_back(model_customisation);
        terila::protocol::write_varint(out, main_hand);
        out.push_back(text_filtering ? 1 : 0);
        out.push_back(allows_listing ? 1 : 0);
        terila::protocol::write_varint(out, particle_status);
        return out;
    }

}

TEST(ClientInfoTest, ReadsTheOptionsInWireOrder) {
    const auto payload = client_info_payload("tr_tr", 12, 0, true, 0x7F, 0, false, true, 1);

    const auto info =
        terila::protocol::read_client_information(payload.data(), payload.size());

    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->language, "tr_tr");
    EXPECT_EQ(info->view_distance, 12);
    EXPECT_EQ(info->chat_visibility, 0);
    EXPECT_TRUE(info->chat_colors);
    EXPECT_EQ(info->model_customisation, 0x7F);
    EXPECT_EQ(info->main_hand, terila::protocol::kMainHandLeft);
    EXPECT_FALSE(info->text_filtering_enabled);
    EXPECT_TRUE(info->allows_listing);
    EXPECT_EQ(info->particle_status, 1);
}

TEST(ClientInfoTest, DefaultsMatchTheGame) {
    const terila::protocol::ClientInformation info;
    EXPECT_EQ(info.language, "en_us");
    EXPECT_EQ(info.view_distance, 2);
    EXPECT_EQ(info.chat_visibility, 0);
    EXPECT_TRUE(info.chat_colors);
    EXPECT_EQ(info.model_customisation, 0);
    EXPECT_EQ(info.main_hand, terila::protocol::kMainHandRight);
    EXPECT_FALSE(info.text_filtering_enabled);
    EXPECT_FALSE(info.allows_listing);
    EXPECT_EQ(info.particle_status, 0);
}

TEST(ClientInfoTest, KeepsSignedViewDistanceAndOtherChoices) {
    const auto payload =
        client_info_payload("en_us", -8, 2, false, 0x41, 1, true, false, 2);
    const auto info =
        terila::protocol::read_client_information(payload.data(), payload.size());
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->view_distance, -8);
    EXPECT_EQ(info->chat_visibility, 2);
    EXPECT_FALSE(info->chat_colors);
    EXPECT_EQ(info->model_customisation, 0x41);
    EXPECT_EQ(info->main_hand, terila::protocol::kMainHandRight);
    EXPECT_TRUE(info->text_filtering_enabled);
    EXPECT_FALSE(info->allows_listing);
    EXPECT_EQ(info->particle_status, 2);
}

TEST(ClientInfoTest, UnknownIdsWrapOrFallBackLikeTheGame) {
    const auto payload = client_info_payload("en_us", 2, 5, true, 0, 9, false, false, 4);
    const auto info =
        terila::protocol::read_client_information(payload.data(), payload.size());
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->chat_visibility, 2);
    // HumanoidArm resolves unknown ids to LEFT.
    EXPECT_EQ(info->main_hand, terila::protocol::kMainHandLeft);
    EXPECT_EQ(info->particle_status, 1);
}

TEST(ClientInfoTest, RejectsEveryPrefixAndAnOverlongLanguage) {
    const auto payload = client_info_payload("en_us", 2, 0, true, 0x7F, 1, false, false, 0);
    for (std::size_t size = 0; size < payload.size(); ++size) {
        EXPECT_FALSE(
            terila::protocol::read_client_information(payload.data(), size).has_value())
            << "prefix " << size;
    }
    EXPECT_FALSE(
        terila::protocol::read_client_information(nullptr, 0).has_value());

    const auto long_language =
        client_info_payload("abcdefghijklmnopq", 2, 0, true, 0, 1, false, false, 0);
    EXPECT_FALSE(
        terila::protocol::read_client_information(long_language.data(), long_language.size())
            .has_value());
}

TEST(ClientInfoTest, ModelPartsUseOneDistinctBitEach) {
    const std::uint8_t masks[] = {
        terila::protocol::kModelPartCapeMask,
        terila::protocol::kModelPartJacketMask,
        terila::protocol::kModelPartLeftSleeveMask,
        terila::protocol::kModelPartRightSleeveMask,
        terila::protocol::kModelPartLeftPantsMask,
        terila::protocol::kModelPartRightPantsMask,
        terila::protocol::kModelPartHatMask,
    };
    for (std::size_t i = 0; i < 7; ++i) {
        EXPECT_EQ(masks[i], 1u << i);
        for (std::size_t j = i + 1; j < 7; ++j) {
            EXPECT_EQ(masks[i] & masks[j], 0u);
        }
    }
    EXPECT_EQ(terila::protocol::kModelPartHatMask, 0x40);
    EXPECT_TRUE(terila::protocol::shows_model_part(0x7F, terila::protocol::kModelPartHatMask));
    EXPECT_TRUE(terila::protocol::shows_model_part(0x40, terila::protocol::kModelPartHatMask));
    EXPECT_FALSE(terila::protocol::shows_model_part(0x3F, terila::protocol::kModelPartHatMask));
    EXPECT_TRUE(terila::protocol::shows_model_part(0x01, terila::protocol::kModelPartCapeMask));
}

TEST(ClientInfoTest, TrailingBytesDoNotBreakTheRead) {
    auto payload = client_info_payload("en_us", 10, 1, true, 0x3F, 1, false, true, 2);
    payload.insert(payload.end(), { 0xAA, 0xBB });

    const auto info = terila::protocol::read_client_information(payload.data(), payload.size());
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->view_distance, 10);
    EXPECT_EQ(info->model_customisation, 0x3F);
    EXPECT_EQ(info->particle_status, 2);
}
