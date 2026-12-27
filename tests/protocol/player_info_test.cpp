#include <gtest/gtest.h>

#include "protocol/player_info.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace {

    // A frame the client can parse: varint length, varint packet id, then the
    // action bit field, the entry count and the entries in ordinal order.
    std::array<std::uint8_t, 16> sample_uuid() {
        std::array<std::uint8_t, 16> uuid{};
        uuid[0] = 0x11;
        uuid[15] = 0x22;
        return uuid;
    }

}

TEST(PlayerInfoTest, AddEntryMatchesExpectedLayout) {
    terila::protocol::packet_ids().play_player_info_update = 71;

    const auto uuid = sample_uuid();
    const terila::protocol::PlayerListEntry entry{ uuid, "Steve", 1, 0, true, {}, true };

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_player_info_add(out, { entry }));

    std::vector<std::uint8_t> expected = {
        30,     // frame length: id + 29 payload bytes
        71,     // player_info_update
        0x9D,   // ADD_PLAYER | GAME_MODE | LISTED | LATENCY | HAT (one fixed byte)
        1       // one entry
    };
    expected.insert(expected.end(), uuid.begin(), uuid.end());
    expected.push_back(5);
    expected.insert(expected.end(), { 'S', 't', 'e', 'v', 'e' });
    expected.push_back(0);   // no profile properties
    expected.push_back(1);   // gamemode: creative
    expected.push_back(1);   // listed
    expected.push_back(0);   // latency
    expected.push_back(1);   // hat layer shown

    EXPECT_EQ(out, expected);
}

TEST(PlayerInfoTest, AddOfTwoEntriesUsesOneActionHeader) {
    terila::protocol::packet_ids().play_player_info_update = 71;

    const auto uuid = sample_uuid();
    const std::vector<terila::protocol::PlayerListEntry> entries{
        { uuid, "Alex", 0, 0, true },
        { uuid, "Steve", 0, 0, true }
    };

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_player_info_add(out, entries));

    // 1 id + 1 actions + 1 count offset + entries with their names, properties,
    // gamemode, listed, latency and hat flag.
    ASSERT_FALSE(out.empty());
    EXPECT_EQ(out[0], 56);    // frame length
    EXPECT_EQ(out[1], 71);    // packet id
    EXPECT_EQ(out[2], 0x9D);  // actions once for the whole packet
    EXPECT_EQ(out[3], 2);     // entry count
    EXPECT_EQ(out[4 + 16], 4);   // "Alex"
}

TEST(PlayerInfoTest, RemoveListsRawUuids) {
    terila::protocol::packet_ids().play_player_info_remove = 70;

    const auto uuid = sample_uuid();
    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_player_info_remove(out, { uuid }));

    std::vector<std::uint8_t> expected = { 18, 70, 1 };   // length, id, count
    expected.insert(expected.end(), uuid.begin(), uuid.end());

    EXPECT_EQ(out, expected);
}

TEST(PlayerInfoTest, HatUpdateCarriesTheActionAndTheFlag) {
    terila::protocol::packet_ids().play_player_info_update = 71;

    const auto uuid = sample_uuid();
    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_player_info_hat(out, uuid, true));

    std::vector<std::uint8_t> expected = {
        20,     // frame length: id + 19 payload bytes
        71,     // player_info_update
        0x80,   // UPDATE_HAT only (one fixed byte)
        1       // one entry
    };
    expected.insert(expected.end(), uuid.begin(), uuid.end());
    expected.push_back(1);
    EXPECT_EQ(out, expected);

    out.clear();
    ASSERT_TRUE(terila::protocol::write_player_info_hat(out, uuid, false));
    EXPECT_EQ(out.back(), 0);
}

TEST(PlayerInfoTest, EmptyInputWritesNothing) {
    terila::protocol::packet_ids().play_player_info_update = 71;

    std::vector<std::uint8_t> out;
    EXPECT_TRUE(terila::protocol::write_player_info_add(out, {}));
    EXPECT_TRUE(terila::protocol::write_player_info_remove(out, {}));
    EXPECT_TRUE(out.empty());
}

TEST(PlayerInfoTest, EntryCarriesUnsignedAndSignedProperties) {
    terila::protocol::packet_ids().play_player_info_update = 71;

    const auto uuid = sample_uuid();
    terila::protocol::PlayerListEntry entry{ uuid, "A", 0, 0, true, {}, false };
    entry.properties = {
        { "textures", "BASE", "SIG", true },
        { "other", "V", "", false }
    };

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_player_info_add(out, { entry }));

    std::vector<std::uint8_t> payload = { 0x9D, 1 };
    payload.insert(payload.end(), uuid.begin(), uuid.end());
    payload.insert(payload.end(), { 1, 'A', 2 });
    payload.insert(payload.end(), { 8, 't', 'e', 'x', 't', 'u', 'r', 'e', 's' });
    payload.insert(payload.end(), { 4, 'B', 'A', 'S', 'E' });
    payload.push_back(1);
    payload.insert(payload.end(), { 3, 'S', 'I', 'G' });
    payload.insert(payload.end(), { 5, 'o', 't', 'h', 'e', 'r' });
    payload.insert(payload.end(), { 1, 'V' });
    payload.push_back(0);
    payload.push_back(0);   // gamemode
    payload.push_back(1);   // listed
    payload.push_back(0);   // latency
    payload.push_back(0);   // hat

    std::vector<std::uint8_t> expected;
    ASSERT_TRUE(terila::protocol::write_packet(expected, 71, payload));
    EXPECT_EQ(out, expected);
}

TEST(PlayerInfoTest, AddEntryCarriesModeListedAndLatency) {
    terila::protocol::packet_ids().play_player_info_update = 71;

    const auto uuid = sample_uuid();
    const terila::protocol::PlayerListEntry entry{ uuid, "Bob", 3, 150, false, {}, false };

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_player_info_add(out, { entry }));

    std::vector<std::uint8_t> payload = { 0x9D, 1 };
    payload.insert(payload.end(), uuid.begin(), uuid.end());
    payload.insert(payload.end(), { 3, 'B', 'o', 'b' });
    payload.push_back(0);            // no properties
    payload.push_back(3);            // spectator
    payload.push_back(0);            // not listed
    payload.push_back(0x96);         // latency 150
    payload.push_back(0x01);
    payload.push_back(0);            // hat hidden

    std::vector<std::uint8_t> expected;
    ASSERT_TRUE(terila::protocol::write_packet(expected, 71, payload));
    EXPECT_EQ(out, expected);
}

TEST(PlayerInfoTest, RemoveListsEveryUuid) {
    terila::protocol::packet_ids().play_player_info_remove = 70;

    auto second = sample_uuid();
    second[0] = 0x33;
    second[15] = 0x44;
    const auto first = sample_uuid();

    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_player_info_remove(out, { first, second }));

    std::vector<std::uint8_t> payload = { 2 };
    payload.insert(payload.end(), first.begin(), first.end());
    payload.insert(payload.end(), second.begin(), second.end());

    std::vector<std::uint8_t> expected;
    ASSERT_TRUE(terila::protocol::write_packet(expected, 70, payload));
    EXPECT_EQ(out, expected);
}

TEST(PlayerInfoTest, HatUpdateKeepsTheFixedActionByte) {
    terila::protocol::packet_ids().play_player_info_update = 71;

    const auto uuid = sample_uuid();
    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_player_info_hat(out, uuid, false));

    ASSERT_GT(out.size(), 4u);
    EXPECT_EQ(out[2], 0x80) << "UPDATE_HAT is byte 7, so one fixed byte carries it";
    EXPECT_EQ(out[3], 1) << "one entry";
}

TEST(PlayerInfoTest, AddKeepsTheFixedActionByteWithNoProperties) {
    terila::protocol::packet_ids().play_player_info_update = 71;

    const auto uuid = sample_uuid();
    const terila::protocol::PlayerListEntry entry{ uuid, "A", 0, 0, true };
    std::vector<std::uint8_t> out;
    ASSERT_TRUE(terila::protocol::write_player_info_add(out, { entry }));

    // 0x9D has its top bit set; as a varint it would have spilled into a second byte.
    ASSERT_GT(out.size(), 3u);
    EXPECT_EQ(out[2], 0x9D);
    EXPECT_EQ(out[3], 1);
    EXPECT_EQ(out[4 + 16], 1) << "the name length follows the uuid directly";
}
