#include <gtest/gtest.h>

#include "protocol/block.hpp"
#include "protocol/entity.hpp"
#include "protocol/play.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace protocol = terila::protocol;

namespace {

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

    std::int32_t read_int32_at(const std::vector<std::uint8_t>& frame, std::size_t at) {
        return static_cast<std::int32_t>((static_cast<std::uint32_t>(frame[at]) << 24) |
            (static_cast<std::uint32_t>(frame[at + 1]) << 16) |
            (static_cast<std::uint32_t>(frame[at + 2]) << 8) |
            static_cast<std::uint32_t>(frame[at + 3]));
    }

    void append_float(std::vector<std::uint8_t>& out, float value) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        out.push_back(static_cast<std::uint8_t>((bits >> 24) & 0xFF));
        out.push_back(static_cast<std::uint8_t>((bits >> 16) & 0xFF));
        out.push_back(static_cast<std::uint8_t>((bits >> 8) & 0xFF));
        out.push_back(static_cast<std::uint8_t>(bits & 0xFF));
    }

} // namespace

// ServerboundUseItemPacket: hand, sequence, yaw, pitch. The angles are what let the server
// throw where the client already saw the bottle leave.
TEST(ExperienceTest, UseItemCarriesTheHandTheSequenceAndTheAngles) {
    std::vector<std::uint8_t> payload = { 0x00, 0x07 };
    append_float(payload, 90.0f);
    append_float(payload, -20.0f);

    const auto use = protocol::read_use_item(payload.data(), payload.size());
    ASSERT_TRUE(use.has_value());
    EXPECT_EQ(use->hand, 0);
    EXPECT_EQ(use->sequence, 7);
    EXPECT_FLOAT_EQ(use->yaw, 90.0f);
    EXPECT_FLOAT_EQ(use->pitch, -20.0f);

    EXPECT_FALSE(protocol::read_use_item(payload.data(), 6).has_value())
        << "a truncated packet has no angles";
}

TEST(ExperienceTest, LevelEventCarriesTheTypeThePositionAndTheData) {
    protocol::packet_ids().play_level_event = 0x47;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_level_event(frame, 2002, 4, 64, -7, -13083194, false));

    const auto start = header_size(frame);
    ASSERT_GT(start, 0u);
    EXPECT_EQ(frame[start], 0x47);
    EXPECT_EQ(read_int32_at(frame, start + 1), 2002);

    const auto pos = protocol::unpack_block_pos(frame.data() + start + 5, 8);
    EXPECT_EQ(pos.x, 4);
    EXPECT_EQ(pos.y, 64);
    EXPECT_EQ(pos.z, -7);

    EXPECT_EQ(read_int32_at(frame, start + 13), -13083194);
    EXPECT_EQ(frame[start + 17], 0) << "not a global event";
    EXPECT_EQ(frame.size(), start + 18);
}

// A direct sound holder starts with a zero, then the identifier and the optional fixed
// range. Nothing here depends on the server's sound registry numbering.
TEST(ExperienceTest, NamedSoundIsSentAsADirectHolder) {
    protocol::packet_ids().play_sound = 0x77;

    const std::string name = "minecraft:entity.experience_bottle.throw";
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_named_sound(frame, name, 6, 1.5, 64.25, -2.0, 0.5f, 1.0f, 42));

    const auto start = header_size(frame);
    ASSERT_GT(start, 0u);
    EXPECT_EQ(frame[start], 0x77);
    EXPECT_EQ(frame[start + 1], 0x00) << "direct holder";

    const auto name_length = static_cast<std::size_t>(frame[start + 2]);
    EXPECT_EQ(name_length, name.size());
    const std::string carried(reinterpret_cast<const char*>(frame.data() + start + 3),
        name_length);
    EXPECT_EQ(carried, name);

    const std::size_t after_name = start + 3 + name_length;
    EXPECT_EQ(frame[after_name], 0) << "no fixed range";
    EXPECT_EQ(frame[after_name + 1], 6) << "neutral source";

    EXPECT_EQ(read_int32_at(frame, after_name + 2), 12) << "x is stored in eighths";
    EXPECT_EQ(read_int32_at(frame, after_name + 6), 514) << "y is stored in eighths";
    EXPECT_EQ(read_int32_at(frame, after_name + 10), -16) << "z is stored in eighths";
    EXPECT_EQ(frame.size(), after_name + 14 + 8 + 8);
}

// The orb's value sits at the entity data index 8 and the client sizes it from it.
TEST(ExperienceTest, OrbDataCarriesTheValueAtIndexEight) {
    protocol::packet_ids().play_set_entity_data = 0x57;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_experience_orb_data(frame, 77, 11));

    const auto start = header_size(frame);
    ASSERT_GT(start, 0u);
    EXPECT_EQ(frame[start], 0x57);
    EXPECT_EQ(frame[start + 1], 77) << "entity id";
    EXPECT_EQ(frame[start + 2], 8) << "value index";
    EXPECT_EQ(frame[start + 3], 1) << "metadata type int";
    EXPECT_EQ(frame[start + 4], 11) << "value";
    EXPECT_EQ(frame[start + 5], 0xFF) << "end of metadata";
    EXPECT_EQ(frame.size(), start + 6);
}
