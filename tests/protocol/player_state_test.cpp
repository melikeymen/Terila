#include <gtest/gtest.h>

#include "protocol/effect.hpp"
#include "protocol/player_state.hpp"
#include "protocol/play.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace protocol = terila::protocol;

namespace {

    // A framed packet: varint length, then the id, then the payload.
    std::size_t header_size(const std::vector<std::uint8_t>& frame) {
        std::size_t length = 0;
        std::size_t shift = 0;
        for (std::size_t i = 0; i < frame.size() && i < 5; ++i) {
            length |= static_cast<std::size_t>(frame[i] & 0x7F) << shift;
            shift += 7;
            if ((frame[i] & 0x80) == 0) {
                return i + 1;
            }
        }
        return 0;
    }

} // namespace

TEST(PlayerStateTest, SetHealthCarriesHealthFoodAndSaturation) {
    protocol::packet_ids().play_set_health = 0x6A;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_set_health(frame, 14.5f, 18, 3.0f));

    const auto start = header_size(frame);
    ASSERT_GT(start, 0u);
    ASSERT_EQ(frame[start], 0x6A);

    // float health, varint food, float saturation.
    std::uint32_t bits = 0;
    for (int i = 0; i < 4; ++i) {
        bits = (bits << 8) | frame[start + 1 + static_cast<std::size_t>(i)];
    }
    float health = 0.0f;
    std::memcpy(&health, &bits, sizeof(health));
    EXPECT_FLOAT_EQ(health, 14.5f);
    EXPECT_EQ(frame[start + 5], 18);
    EXPECT_EQ(frame.size(), start + 1 + 4 + 1 + 4);
}

TEST(PlayerStateTest, SetExperienceCarriesTheBarTheLevelAndTheTotal) {
    protocol::packet_ids().play_set_experience = 0x69;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_set_experience(frame, 0.25f, 3, 30));

    const auto start = header_size(frame);
    ASSERT_GT(start, 0u);
    ASSERT_EQ(frame[start], 0x69);

    std::uint32_t bits = 0;
    for (int i = 0; i < 4; ++i) {
        bits = (bits << 8) | frame[start + 1 + static_cast<std::size_t>(i)];
    }
    float progress = 0.0f;
    std::memcpy(&progress, &bits, sizeof(progress));
    EXPECT_FLOAT_EQ(progress, 0.25f);
    EXPECT_EQ(frame[start + 5], 3) << "level";
    EXPECT_EQ(frame[start + 6], 30) << "total points";
    EXPECT_EQ(frame.size(), start + 1 + 4 + 1 + 1);
}

TEST(PlayerStateTest, SetTimeSendsTheOverworldClock) {
    protocol::packet_ids().play_set_time = 0x73;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_set_time(frame, 1200, 6000));

    const auto start = header_size(frame);
    ASSERT_GT(start, 0u);
    EXPECT_EQ(frame[start], 0x73);

    // game time (8 bytes, big endian), one clock, clock id 0, var-long ticks, two floats.
    std::int64_t game_time = 0;
    for (int i = 0; i < 8; ++i) {
        game_time = (game_time << 8) | frame[start + 1 + static_cast<std::size_t>(i)];
    }
    EXPECT_EQ(game_time, 1200);
    EXPECT_EQ(frame[start + 9], 1) << "one clock in the map";
    EXPECT_EQ(frame[start + 10], 0) << "minecraft:overworld is clock 0";

    // 6000 fits in a two byte var-long: (6000 & 0x7F) | 0x80 = 0xF0, then 6000 >> 7 = 0x2E.
    EXPECT_EQ(frame[start + 11], 0xF0);
    EXPECT_EQ(frame[start + 12], 0x2E);
    EXPECT_EQ(frame.size(), start + 13 + 8);
}

TEST(PlayerStateTest, RespawnStartsWithTheOverworldSpawnInfo) {
    protocol::packet_ids().play_respawn = 0x54;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_respawn(frame, "minecraft:overworld", 42, 0, 63));

    const auto start = header_size(frame);
    ASSERT_GT(start, 0u);
    EXPECT_EQ(frame[start], 0x54);
    EXPECT_EQ(frame[start + 1], 0) << "dimension type 0 (overworld)";

    const std::string name(reinterpret_cast<const char*>(&frame[start + 3]),
        frame[start + 2]);
    EXPECT_EQ(name, "minecraft:overworld");
    // The keep-data byte sits at the very end.
    EXPECT_EQ(frame.back(), 0);
}

TEST(PlayerStateTest, RespawnAndCombatKillUseTheirIds) {
    protocol::packet_ids().play_player_combat_kill = 0x4C;
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_player_combat_kill(frame, 1000, "Player was slain by Zombie"));
    const auto start = header_size(frame);
    ASSERT_GT(start, 0u);
    EXPECT_EQ(frame[start], 0x4C);
    EXPECT_GT(frame.size(), start + 3u) << "the id and the message are both there";
}

TEST(PlayerStateTest, ClientCommandAndInteractAreRead) {
    // client_command: a single varint action.
    const std::vector<std::uint8_t> command = { 0x00 };
    const auto action = protocol::read_client_command(command);
    ASSERT_TRUE(action.has_value());
    EXPECT_EQ(*action, 0) << "0 is the respawn button";

    // interact: entity id, hand, three floats of click position, secondary flag.
    std::vector<std::uint8_t> interact = { 0x0A, 0x00 };
    interact.insert(interact.end(), 12, 0);
    interact.push_back(0x01);

    const auto parsed = protocol::read_interact(interact);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->entity_id, 10);
    EXPECT_EQ(parsed->hand, 0);
    EXPECT_TRUE(parsed->secondary);
}

TEST(PlayerStateTest, PlayerAbilitiesReadTheFlyingBit) {
    const auto flying = protocol::read_player_abilities({ 0x02 });
    ASSERT_TRUE(flying.has_value());
    EXPECT_TRUE(*flying);

    EXPECT_FALSE(*protocol::read_player_abilities({ 0x00 }));
    EXPECT_FALSE(*protocol::read_player_abilities({ 0x0D }));
    EXPECT_FALSE(protocol::read_player_abilities({}).has_value());
}

TEST(PlayerStateTest, SpectatorFliesAndCreativeKeepsTheClientsChoice) {
    EXPECT_EQ(protocol::player_ability_flags(3, false), 0x07);
    EXPECT_EQ(protocol::player_ability_flags(3, true), 0x07);
    EXPECT_EQ(protocol::player_ability_flags(1, false), 0x0D);
    EXPECT_EQ(protocol::player_ability_flags(1, true), 0x0F);
    EXPECT_EQ(protocol::player_ability_flags(0, true), 0x00);
}

TEST(PlayerStateTest, PlayerAbilitiesCarryTheSpeedThePlayerScrolledTo) {
    protocol::packet_ids().play_player_abilities = 0x30;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_player_abilities(frame, 0x07, 0.2f));

    const auto start = header_size(frame);
    ASSERT_GT(start, 0u);
    ASSERT_EQ(frame[start], 0x30);
    ASSERT_EQ(frame[start + 1], 0x07);

    std::uint32_t bits = 0;
    for (int i = 0; i < 4; ++i) {
        bits = (bits << 8) | frame[start + 2 + static_cast<std::size_t>(i)];
    }
    float speed = 0.0f;
    std::memcpy(&speed, &bits, sizeof(speed));
    EXPECT_FLOAT_EQ(speed, 0.2f);
}

TEST(PlayerStateTest, VarLongEncodesSmallAndNegativeValues) {
    std::vector<std::uint8_t> out;
    protocol::write_var_long(out, 0);
    EXPECT_EQ(out, (std::vector<std::uint8_t>{ 0x00 }));
    out.clear();
    protocol::write_var_long(out, 127);
    EXPECT_EQ(out, (std::vector<std::uint8_t>{ 0x7F }));
    out.clear();
    protocol::write_var_long(out, 128);
    EXPECT_EQ(out, (std::vector<std::uint8_t>{ 0x80, 0x01 }));
    out.clear();
    protocol::write_var_long(out, 300);
    EXPECT_EQ(out, (std::vector<std::uint8_t>{ 0xAC, 0x02 }));
}

TEST(PlayerStateTest, ClientCommandRejectsEmptyAndReadsMultiByte) {
    EXPECT_FALSE(protocol::read_client_command({}).has_value());
    const auto read = protocol::read_client_command({ 0x80, 0x01 });
    ASSERT_TRUE(read.has_value());
    EXPECT_EQ(*read, 128);
}

TEST(PlayerStateTest, InteractHandlesMissingTailAndRejectsBadShapes) {
    EXPECT_FALSE(protocol::read_interact({}).has_value());
    EXPECT_FALSE(protocol::read_interact({ 0x0A }).has_value());

    const auto parsed = protocol::read_interact({ 0x0A, 0x01 });
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->entity_id, 10);
    EXPECT_EQ(parsed->hand, 1);
    EXPECT_FALSE(parsed->secondary);
}

TEST(PlayerStateTest, PlayerInputReadsEachFlagBit) {
    const std::uint8_t bits[] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40 };
    for (std::size_t i = 0; i < 7; ++i) {
        const auto input = protocol::read_player_input({ bits[i] });
        ASSERT_TRUE(input.has_value()) << "bit " << i;
        EXPECT_EQ(input->forward, i == 0);
        EXPECT_EQ(input->backward, i == 1);
        EXPECT_EQ(input->left, i == 2);
        EXPECT_EQ(input->right, i == 3);
        EXPECT_EQ(input->jump, i == 4);
        EXPECT_EQ(input->sneak, i == 5);
        EXPECT_EQ(input->sprint, i == 6);
    }

    const auto none = protocol::read_player_input({ 0x80 });
    ASSERT_TRUE(none.has_value());
    EXPECT_FALSE(none->forward);
    EXPECT_FALSE(none->backward);
    EXPECT_FALSE(none->left);
    EXPECT_FALSE(none->right);
    EXPECT_FALSE(none->jump);
    EXPECT_FALSE(none->sneak);
    EXPECT_FALSE(none->sprint);
    EXPECT_FALSE(protocol::read_player_input({}).has_value());
}

TEST(PlayerStateTest, PlayerCommandReadsAfterAMultiByteEntity) {
    const auto action = protocol::read_player_command({ 0xAC, 0x02, 0x01 });
    ASSERT_TRUE(action.has_value());
    EXPECT_EQ(*action, 1);
}

TEST(PlayerStateTest, MoveVehicleReadsPositionAnglesAndGround) {
    std::vector<std::uint8_t> payload;
    protocol::write_double(payload, 1.5);
    protocol::write_double(payload, 64.25);
    protocol::write_double(payload, -3.75);
    protocol::write_float(payload, 90.0f);
    protocol::write_float(payload, -45.0f);
    payload.push_back(0x01);

    const auto vehicle = protocol::read_move_vehicle(payload);
    ASSERT_TRUE(vehicle.has_value());
    EXPECT_DOUBLE_EQ(vehicle->x, 1.5);
    EXPECT_DOUBLE_EQ(vehicle->y, 64.25);
    EXPECT_DOUBLE_EQ(vehicle->z, -3.75);
    EXPECT_FLOAT_EQ(vehicle->yaw, 90.0f);
    EXPECT_FLOAT_EQ(vehicle->pitch, -45.0f);
    EXPECT_TRUE(vehicle->on_ground);

    payload.pop_back();
    EXPECT_FALSE(protocol::read_move_vehicle(payload).has_value());
}

TEST(PlayerStateTest, ChangeDifficultyWritesDifficultyAndLock) {
    protocol::packet_ids().play_change_difficulty = 0x0D;
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_change_difficulty(frame, 2, true));
    const auto start = header_size(frame);
    ASSERT_GT(start, 0u);
    EXPECT_EQ(frame[start], 0x0D);
    EXPECT_EQ(frame[start + 1], 2);
    EXPECT_EQ(frame[start + 2], 1);
    EXPECT_EQ(frame.size(), start + 3);
}

TEST(PlayerStateTest, PlayerPositionCarriesTeleportAndCoordinates) {
    protocol::packet_ids().play_player_position = 0x41;
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_player_position(frame, 7,
        1.5, 64.0, -3.25, 0.0, 0.0, 0.0, 90.0f, 45.0f));

    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->id, 0x41);
    ASSERT_EQ(packet->payload.size(), 61u);
    EXPECT_EQ(packet->payload[0], 7);
    const auto x = protocol::read_double(packet->payload.data(), packet->payload.size(), 1);
    const auto y = protocol::read_double(packet->payload.data(), packet->payload.size(), 9);
    const auto z = protocol::read_double(packet->payload.data(), packet->payload.size(), 17);
    ASSERT_TRUE(x && y && z);
    EXPECT_DOUBLE_EQ(*x, 1.5);
    EXPECT_DOUBLE_EQ(*y, 64.0);
    EXPECT_DOUBLE_EQ(*z, -3.25);
    EXPECT_EQ(packet->payload[57], 0);
    EXPECT_EQ(packet->payload[58], 0);
    EXPECT_EQ(packet->payload[59], 0);
    EXPECT_EQ(packet->payload[60], 0);
}

TEST(PlayerStateTest, CenterChunkCarriesSignedCoordinates) {
    protocol::packet_ids().play_set_center_chunk = 0x50;
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_set_center_chunk(frame, -3, 4));

    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->payload.size(), 6u);
    const auto cx = protocol::read_varint(packet->payload.data(), packet->payload.size());
    ASSERT_TRUE(cx.has_value());
    EXPECT_EQ(cx->value, -3);
    const auto cz = protocol::read_varint(packet->payload.data() + cx->consumed,
        packet->payload.size() - cx->consumed);
    ASSERT_TRUE(cz.has_value());
    EXPECT_EQ(cz->value, 4);
}

TEST(PlayerStateTest, GameEventCarriesTheEventAndItsValue) {
    protocol::packet_ids().play_game_event = 0x20;
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_game_event(frame, 2, 1.0f));
    const auto start = header_size(frame);
    ASSERT_GT(start, 0u);
    EXPECT_EQ(frame[start], 0x20);
    EXPECT_EQ(frame[start + 1], 2);
    EXPECT_EQ(frame[start + 2], 0x3F);
    EXPECT_EQ(frame[start + 3], 0x80);
    EXPECT_EQ(frame[start + 5], 0x00);
    EXPECT_EQ(frame.size(), start + 6);
}

TEST(PlayerStateTest, ChunkBatchAndKeepAliveCarryTheirPayloads) {
    protocol::packet_ids().play_chunk_batch_start = 0x0C;
    protocol::packet_ids().play_chunk_batch_finished = 0x0B;
    protocol::packet_ids().play_keep_alive = 0x26;
    protocol::packet_ids().play_level_chunk = 0x27;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_chunk_batch_start(frame));
    EXPECT_EQ(frame, (std::vector<std::uint8_t>{ 0x01, 0x0C }));

    frame.clear();
    ASSERT_TRUE(protocol::write_chunk_batch_finished(frame, 3));
    EXPECT_EQ(frame, (std::vector<std::uint8_t>{ 0x02, 0x0B, 0x03 }));

    frame.clear();
    ASSERT_TRUE(protocol::write_keep_alive(frame, -1));
    ASSERT_EQ(frame.size(), 10u);
    EXPECT_EQ(frame[0], 0x09);
    EXPECT_EQ(frame[1], 0x26);
    for (std::size_t i = 2; i < frame.size(); ++i) {
        EXPECT_EQ(frame[i], 0xFF);
    }

    frame.clear();
    ASSERT_TRUE(protocol::write_chunk_data(frame, { 0xAA, 0xBB }));
    EXPECT_EQ(frame, (std::vector<std::uint8_t>{ 0x03, 0x27, 0xAA, 0xBB }));
}

TEST(PlayerStateTest, UpdateMobEffectCarriesEntityEffectAmplifierDurationAndFlags) {
    protocol::packet_ids().play_update_mob_effect = 0x7A;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_update_mob_effect(frame, 7, 18, 2, 600,
        protocol::effect_flags(true, true, false)));

    const auto start = header_size(frame);
    ASSERT_GT(start, 0u);
    ASSERT_LT(start + 1, frame.size());
    ASSERT_EQ(frame[start], 0x7A);

    const auto read_varint = [&frame](std::size_t& at) {
        std::uint32_t value = 0;
        int shift = 0;
        while (at < frame.size()) {
            const std::uint8_t byte = frame[at++];
            value |= static_cast<std::uint32_t>(byte & 0x7F) << shift;
            if ((byte & 0x80) == 0) {
                break;
            }
            shift += 7;
        }
        return value;
    };
    std::size_t at = start + 1;
    EXPECT_EQ(read_varint(at), 7u) << "entity id";
    EXPECT_EQ(read_varint(at), 18u) << "effect id";
    EXPECT_EQ(read_varint(at), 2u) << "amplifier";
    EXPECT_EQ(read_varint(at), 600u) << "duration";
    ASSERT_LT(at, frame.size());
    EXPECT_EQ(frame[at], 6u) << "visible and show icon";
    EXPECT_EQ(frame.size(), at + 1);
}

TEST(PlayerStateTest, RemoveMobEffectCarriesEntityAndEffectIds) {
    protocol::packet_ids().play_remove_mob_effect = 0x2B;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_remove_mob_effect(frame, 7, 18));

    const auto start = header_size(frame);
    ASSERT_GT(start, 0u);
    ASSERT_EQ(frame.size(), start + 3);
    EXPECT_EQ(frame[start], 0x2B);
    EXPECT_EQ(frame[start + 1], 7);
    EXPECT_EQ(frame[start + 2], 18);
}

TEST(PlayerStateTest, EffectFlagsCarryAmbientParticlesAndIconBits) {
    EXPECT_EQ(protocol::effect_flags(true, true, false), 6u);
    EXPECT_EQ(protocol::effect_flags(false, false, false), 0u);
    EXPECT_EQ(protocol::effect_flags(true, false, false), 2u);
    EXPECT_EQ(protocol::effect_flags(true, true, true), 7u);
}
