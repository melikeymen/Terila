#include <gtest/gtest.h>

#include "protocol/entity.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <vector>

namespace {

    // A vanilla 26.3 Add Entity capture: zombie (type 154) with movement and rotation.
    const std::uint8_t kVanillaUuid[16] = {
        0xC9, 0x2E, 0x07, 0x37, 0xE3, 0xC4, 0x40, 0xD3,
        0x97, 0x33, 0xF7, 0xD1, 0x44, 0x4E, 0x20, 0xFE
    };

    std::vector<std::uint8_t> vanilla_add_entity_frame() {
        return {
            0x36, 0x01, 0x36,                                     // length, packet id, entity id
            0xC9, 0x2E, 0x07, 0x37, 0xE3, 0xC4, 0x40, 0xD3,
            0x97, 0x33, 0xF7, 0xD1, 0x44, 0x4E, 0x20, 0xFE,       // uuid
            0x9A, 0x01,                                           // type 154 (zombie)
            0x40, 0x2F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,       // x 15.5
            0xC0, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,       // y -28.0
            0xC0, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,       // z -2.5
            0xF9, 0xFF, 0x7F, 0xFE, 0xEB, 0xED,                   // movement
            0x00, 0x76, 0x76,                                     // pitch, yaw, head yaw
            0x00                                                  // data
        };
    }

}

TEST(EntityTest, AddEntityMatchesVanillaCapture) {
    terila::protocol::packet_ids().play_add_entity = 0x01;

    std::array<std::uint8_t, 16> uuid{};
    std::copy(std::begin(kVanillaUuid), std::end(kVanillaUuid), uuid.begin());

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_add_entity(out, 54, uuid, 154,
        15.5, -28.0, -2.5,
        165.9375f, 0.0f, 165.9375f,
        -1537, 32766, -5139));

    EXPECT_EQ(out, vanilla_add_entity_frame());
}

// A vanilla capture of a stationary cow: the movement field collapses to one 0x00 byte.
TEST(EntityTest, AddEntitySendsZeroMovementAsSingleByte) {
    terila::protocol::packet_ids().play_add_entity = 0x01;

    std::array<std::uint8_t, 16> uuid{};
    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_add_entity(out, 1, uuid, 30,
        28.0, 63.0, 61.0, 0.0f, 0.0f, 0.0f));

    const std::vector<std::uint8_t> expected = {
        0x30, 0x01, 0x01,                                     // length, packet id, entity id
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,       // uuid
        0x1E,                                                 // type 30 (cow)
        0x40, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,       // x 28.0
        0x40, 0x4F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00,       // y 63.0
        0x40, 0x4E, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00,       // z 61.0
        0x00,                                                 // zero movement
        0x00, 0x00, 0x00,                                     // pitch, yaw, head yaw
        0x00                                                  // data
    };

    EXPECT_EQ(out, expected);
}

TEST(EntityTest, AddEntityIsFiftyFiveBytesForHighEntityId) {
    terila::protocol::packet_ids().play_add_entity = 0x01;

    std::array<std::uint8_t, 16> uuid{};
    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_add_entity(out, 1000, uuid, 154,
        1.0, 2.0, 3.0, 0.0f, 0.0f, 0.0f));

    // 1 length + 1 id + 2 entity id + 16 uuid + 2 type + 24 position
    // + 1 zero movement + 3 angles + 1 data
    EXPECT_EQ(out.size(), 51u);
}

TEST(EntityTest, PlayerEntityDataCarriesMainHandAndModelCustomisation) {
    terila::protocol::packet_ids().play_set_entity_data = 101;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_player_entity_data(out, 7, 0x7F, 0));

    const std::vector<std::uint8_t> expected = {
        9, 101,             // length, packet id
        7,                  // entity id
        15, 42, 0,          // main hand: HumanoidArm LEFT
        16, 0, 0x7F,        // model customisation: every layer shown
        0xFF                // end of metadata
    };
    EXPECT_EQ(out, expected);
}

// Vanilla capture: 0x36 0x31 0x01 0x00 0x00 0x00 0x00 0x00 0x00
// properties 0x01 is onGround with step count 0, selecting the linear variant.
TEST(EntityTest, MoveEntityPosMatchesVanillaCapture) {
    terila::protocol::packet_ids().play_move_entity_pos = 0x36;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_move_entity_pos(out, 0x31, 0, 0, 0, true));

    const std::vector<std::uint8_t> expected = {
        0x09, 0x36, 0x31,       // length, packet id, entity id
        0x01,                   // properties: onGround, zero steps
        0x00, 0x00,             // dx
        0x00, 0x00,             // dy
        0x00, 0x00              // dz
    };

    EXPECT_EQ(out, expected);
}

// Linear VecDelta keeps the rotation bytes directly after the delta, no trailer.
TEST(EntityTest, MoveEntityPosRotUsesLinearVecDelta) {
    terila::protocol::packet_ids().play_move_entity_pos_rot = 0x37;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_move_entity_pos_rot(out, 26,
        0x0304, static_cast<std::int16_t>(0xC6FA), 0x42FD, 123.75f, -106.875f, true));

    const std::vector<std::uint8_t> expected = {
        0x0B, 0x37, 0x1A,       // length, packet id, entity id
        0x01,                   // properties: onGround, zero steps
        0x03, 0x04,             // dx
        0xC6, 0xFA,             // dy
        0x42, 0xFD,             // dz
        0x58,                   // yaw
        0xB4                    // pitch
    };

    EXPECT_EQ(out, expected);
}

// Entity event: int32 entity id (not a varint) followed by the event byte.
TEST(EntityTest, EntityEventUsesIntEntityId) {
    terila::protocol::packet_ids().play_entity_event = 0x22;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_entity_event(out, 0x01020304, 2));

    const std::vector<std::uint8_t> expected = {
        0x06, 0x22,             // length, packet id
        0x01, 0x02, 0x03, 0x04, // entity id
        0x02                    // event: hurt
    };

    EXPECT_EQ(out, expected);
}

// Hurt animation: varint entity id (unlike entity event) followed by a float yaw.
TEST(EntityTest, HurtAnimationCarriesFloatYaw) {
    terila::protocol::packet_ids().play_hurt_animation = 0x2B;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_hurt_animation(out, 7, 90.0f));

    const std::vector<std::uint8_t> expected = {
        0x06, 0x2B,             // length, packet id
        0x07,                   // entity id
        0x42, 0xB4, 0x00, 0x00  // yaw 90.0f
    };

    EXPECT_EQ(out, expected);
}

TEST(EntityTest, AngleToByteCoversTheCircleAndRejectsNonFinite) {
    EXPECT_EQ(terila::protocol::angle_to_byte(0.0f), 0x00);
    EXPECT_EQ(terila::protocol::angle_to_byte(45.0f), 0x20);
    EXPECT_EQ(terila::protocol::angle_to_byte(90.0f), 0x40);
    EXPECT_EQ(terila::protocol::angle_to_byte(180.0f), 0x80);
    EXPECT_EQ(terila::protocol::angle_to_byte(-90.0f), 0xC0);
    EXPECT_EQ(terila::protocol::angle_to_byte(std::nanf("")), 0x00);
    EXPECT_EQ(terila::protocol::angle_to_byte(std::numeric_limits<float>::infinity()), 0x00);
}

TEST(EntityTest, RemoveEntitiesListsTheIds) {
    terila::protocol::packet_ids().play_remove_entities = 0x44;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_remove_entities(out, { 5, 300 }));

    const std::vector<std::uint8_t> expected = {
        0x05, 0x44,         // length, packet id
        0x02,               // two entities
        0x05, 0xAC, 0x02    // 5, 300
    };
    EXPECT_EQ(out, expected);

    out.clear();
    ASSERT_TRUE(terila::protocol::write_remove_entity(out, 7));
    EXPECT_EQ(out, (std::vector<std::uint8_t>{ 0x03, 0x44, 0x01, 0x07 }));
}

TEST(EntityTest, RotateHeadWritesTheAngleByte) {
    terila::protocol::packet_ids().play_rotate_head = 0x46;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_rotate_head(out, 7, 90.0f));

    EXPECT_EQ(out, (std::vector<std::uint8_t>{ 0x03, 0x46, 0x07, 0x40 }));
}

TEST(EntityTest, MoveEntityRotWritesIdGroundAndAngles) {
    terila::protocol::packet_ids().play_move_entity_rot = 0x3A;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_move_entity_rot(out, 7, 90.0f, -90.0f, false));

    EXPECT_EQ(out, (std::vector<std::uint8_t>{ 0x05, 0x3A, 0x07, 0x00, 0x40, 0xC0 }));
}

TEST(EntityTest, PlayerEntityDataNormalisesTheMainHand) {
    terila::protocol::packet_ids().play_set_entity_data = 101;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_player_entity_data(out, 7, 0x40, 5));

    const std::vector<std::uint8_t> expected = {
        9, 101, 7,
        15, 42, 1,          // any nonzero main hand is right
        16, 0, 0x40,
        0xFF
    };
    EXPECT_EQ(out, expected);

    out.clear();
    ASSERT_TRUE(terila::protocol::write_player_entity_data(out, 7, 0, 0));
    EXPECT_EQ(out[5], 0) << "main hand left";
}

TEST(EntityTest, MoveVehicleCarriesPositionAndAngles) {
    terila::protocol::packet_ids().play_move_vehicle_clientbound = 0x52;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_move_vehicle(out, 1.0, 2.0, 3.0, 90.0f, 45.0f));

    const auto packet = terila::protocol::read_packet(out.data(), out.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->id, 0x52);
    ASSERT_EQ(packet->payload.size(), 32u);
    const auto x = terila::protocol::read_double(packet->payload.data(), packet->payload.size(), 0);
    const auto y = terila::protocol::read_double(packet->payload.data(), packet->payload.size(), 8);
    const auto z = terila::protocol::read_double(packet->payload.data(), packet->payload.size(), 16);
    const auto yaw = terila::protocol::read_float(packet->payload.data(), packet->payload.size(), 24);
    const auto pitch = terila::protocol::read_float(packet->payload.data(), packet->payload.size(), 28);
    ASSERT_TRUE(x && y && z && yaw && pitch);
    EXPECT_DOUBLE_EQ(*x, 1.0);
    EXPECT_DOUBLE_EQ(*y, 2.0);
    EXPECT_DOUBLE_EQ(*z, 3.0);
    EXPECT_FLOAT_EQ(*yaw, 90.0f);
    EXPECT_FLOAT_EQ(*pitch, 45.0f);
}

TEST(EntityTest, SetPassengersListsTheRiders) {
    terila::protocol::packet_ids().play_set_passengers = 0x5A;

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_set_passengers(out, 7, { 11, 12 }));

    EXPECT_EQ(out, (std::vector<std::uint8_t>{ 0x05, 0x5A, 0x07, 0x02, 0x0B, 0x0C }));

    out.clear();
    ASSERT_TRUE(terila::protocol::write_set_passengers(out, 7, {}));
    EXPECT_EQ(out, (std::vector<std::uint8_t>{ 0x03, 0x5A, 0x07, 0x00 }));
}
