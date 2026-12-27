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
        31,     // frame length: id + 30 payload bytes
        71,     // player_info_update
        0x9D, 0x01,   // ADD_PLAYER | GAME_MODE | LISTED | LATENCY | HAT (two-byte varint)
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
    EXPECT_EQ(out[0], 57);    // frame length
    EXPECT_EQ(out[1], 71);    // packet id
    EXPECT_EQ(out[2], 0x9D);  // actions once for the whole packet
    EXPECT_EQ(out[3], 0x01);  // second varint byte of the action set
    EXPECT_EQ(out[4], 2);     // entry count
    EXPECT_EQ(out[5 + 16], 4);   // "Alex"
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
        21,     // frame length: id + 20 payload bytes
        71,     // player_info_update
        0x80, 0x01,   // UPDATE_HAT only (two-byte varint)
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
