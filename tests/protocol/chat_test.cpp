#include "protocol/chat.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

TEST(ChatTest, SystemChatEncodesTextComponent) {
    std::vector<std::uint8_t> out;
    terila::protocol::packet_ids().play_system_chat = 0x7C;
    ASSERT_TRUE(terila::protocol::write_system_chat(out, "Hello"));

    ASSERT_EQ(out.size(), 19u);
    EXPECT_EQ(out[2], 0x0A);
    EXPECT_EQ(out[3], 0x08);
    EXPECT_EQ(out[4], 0x00);
    EXPECT_EQ(out[5], 0x04);
    EXPECT_EQ(out[6], 't');
    EXPECT_EQ(out[7], 'e');
    EXPECT_EQ(out[8], 'x');
    EXPECT_EQ(out[9], 't');
    EXPECT_EQ(out[10], 0x00);
    EXPECT_EQ(out[11], 0x05);
    EXPECT_EQ(out[12], 'H');
    EXPECT_EQ(out[13], 'e');
    EXPECT_EQ(out[14], 'l');
    EXPECT_EQ(out[15], 'l');
    EXPECT_EQ(out[16], 'o');
    EXPECT_EQ(out[17], 0x00);
    EXPECT_EQ(out[18], 0x00);
}

TEST(ChatTest, ReadChatCommandReturnsTheLine) {
    std::vector<std::uint8_t> payload;
    terila::protocol::write_string(payload, "say hi");

    const auto command = terila::protocol::read_chat_command(payload);
    ASSERT_TRUE(command.has_value());
    EXPECT_EQ(*command, "say hi");
}

TEST(ChatTest, ReadChatCommandRejectsMalformedPackets) {
    EXPECT_FALSE(terila::protocol::read_chat_command({}).has_value());
    EXPECT_FALSE(terila::protocol::read_chat_command({ 0x05, 'a', 'b' }).has_value());
    EXPECT_FALSE(terila::protocol::read_chat_command({ 0xFF, 0xFF, 0xFF, 0xFF, 0x0F }).has_value());
}

TEST(ChatTest, SystemChatRejectsAMessageOverTheLimit) {
    terila::protocol::packet_ids().play_system_chat = 0x7C;
    std::vector<std::uint8_t> out;
    const std::string too_long(32768, 'a');
    EXPECT_FALSE(terila::protocol::write_system_chat(out, too_long));
    EXPECT_TRUE(out.empty());
}
