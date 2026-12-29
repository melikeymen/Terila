#include <gtest/gtest.h>

#include "network/player_hub.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace {

    struct Delivered {
        int count = 0;
        std::vector<std::int32_t> who;
    };

    std::int32_t frame_id(const std::vector<std::uint8_t>& frame) {
        const auto length =
            terila::protocol::read_varint(frame.data(), frame.size());
        if (!length) {
            return -1;
        }
        const auto id = terila::protocol::read_varint(frame.data() + length->consumed,
            frame.size() - length->consumed);
        return id ? id->value : -1;
    }

    std::vector<std::uint8_t> frame_payload(const std::vector<std::uint8_t>& frame) {
        const auto length =
            terila::protocol::read_varint(frame.data(), frame.size());
        if (!length) {
            return {};
        }
        const auto id = terila::protocol::read_varint(frame.data() + length->consumed,
            frame.size() - length->consumed);
        if (!id) {
            return {};
        }
        const std::size_t start = length->consumed + id->consumed;
        return std::vector<std::uint8_t>(frame.begin() + start, frame.end());
    }

    std::vector<std::vector<std::uint8_t>> frames_with_id(
        const std::vector<std::vector<std::uint8_t>>& frames, std::int32_t id) {
        std::vector<std::vector<std::uint8_t>> out;
        for (const auto& frame : frames) {
            if (frame_id(frame) == id) {
                out.push_back(frame_payload(frame));
            }
        }
        return out;
    }

    std::int32_t count_frames(const std::vector<std::vector<std::uint8_t>>& frames,
        std::int32_t id) {
        return static_cast<std::int32_t>(frames_with_id(frames, id).size());
    }

    bool has_frame(const std::vector<std::vector<std::uint8_t>>& frames, std::int32_t id,
        const std::vector<std::uint8_t>& payload) {
        for (const auto& candidate : frames_with_id(frames, id)) {
            if (candidate == payload) {
                return true;
            }
        }
        return false;
    }

    std::vector<std::uint8_t> player_data_payload(std::int32_t entity_id,
        std::uint8_t model_customisation, std::int32_t main_hand) {
        std::vector<std::uint8_t> out;
        terila::protocol::write_varint(out, entity_id);
        out.push_back(15);
        terila::protocol::write_varint(out, 42);
        terila::protocol::write_varint(out, main_hand);
        out.push_back(16);
        terila::protocol::write_varint(out, 0);
        out.push_back(model_customisation);
        out.push_back(0xFF);
        return out;
    }

    std::vector<std::uint8_t> hat_payload(const std::array<std::uint8_t, 16>& uuid,
        bool show_hat) {
        std::vector<std::uint8_t> out;
        out.push_back(0x80);
        terila::protocol::write_varint(out, 1);
        out.insert(out.end(), uuid.begin(), uuid.end());
        out.push_back(show_hat ? 1 : 0);
        return out;
    }

    // The hat flags of one player list add packet, in entry order.
    std::optional<std::vector<bool>> hats_in_add_payload(
        const std::vector<std::uint8_t>& payload) {
        std::vector<bool> hats;
        if (payload.empty() || payload[0] != 0x9D) {
            return std::nullopt;
        }
        std::size_t offset = 1;
        const auto count = terila::protocol::read_varint(payload.data() + offset,
            payload.size() - offset);
        if (!count || count->value < 0) {
            return std::nullopt;
        }
        offset += count->consumed;
        for (std::int32_t index = 0; index < count->value; ++index) {
            if (payload.size() - offset < 17) {
                return std::nullopt;
            }
            offset += 16;
            const auto name = terila::protocol::read_string(
                payload.data() + offset, payload.size() - offset);
            if (!name) {
                return std::nullopt;
            }
            offset += name->consumed;
            const auto props = terila::protocol::read_varint(
                payload.data() + offset, payload.size() - offset);
            if (!props || props->value < 0) {
                return std::nullopt;
            }
            offset += props->consumed;
            for (std::int32_t p = 0; p < props->value; ++p) {
                const auto key = terila::protocol::read_string(
                    payload.data() + offset, payload.size() - offset);
                if (!key) return std::nullopt;
                offset += key->consumed;
                const auto value = terila::protocol::read_string(
                    payload.data() + offset, payload.size() - offset);
                if (!value) return std::nullopt;
                offset += value->consumed;
                if (offset >= payload.size()) return std::nullopt;
                const bool signed_value = payload[offset++] != 0;
                if (signed_value) {
                    const auto signature = terila::protocol::read_string(
                        payload.data() + offset, payload.size() - offset);
                    if (!signature) return std::nullopt;
                    offset += signature->consumed;
                }
            }
            const auto gamemode = terila::protocol::read_varint(
                payload.data() + offset, payload.size() - offset);
            if (!gamemode) return std::nullopt;
            offset += gamemode->consumed;
            if (payload.size() - offset < 2) return std::nullopt;
            ++offset;   // listed
            const auto latency = terila::protocol::read_varint(
                payload.data() + offset, payload.size() - offset);
            if (!latency) return std::nullopt;
            offset += latency->consumed;
            if (offset >= payload.size()) return std::nullopt;
            hats.push_back(payload[offset++] != 0);
        }
        return hats;
    }

    void join(terila::network::PlayerHub& hub, std::int32_t entity_id, double x, double z,
        Delivered& delivered) {
        hub.join(entity_id, {}, "player" + std::to_string(entity_id), 0, {},
            terila::network::PlayerHub::Position{ x, 0.0, z, 0.0f, 0.0f },
            [](const std::vector<std::uint8_t>&) {});
        hub.set_giver(entity_id,
            [&delivered, entity_id](std::int32_t, std::int32_t,
                const terila::item::ComponentsPtr&) {
                ++delivered.count;
                delivered.who.push_back(entity_id);
                return true;
            });
    }

} // namespace

TEST(PlayerHubTest, GiveToAllReachesEveryMember) {
    terila::network::PlayerHub hub;
    Delivered first;
    Delivered second;
    join(hub, 11, 0.0, 0.0, first);
    join(hub, 22, 40.0, 0.0, second);

    EXPECT_EQ(hub.give_to_all(1050, 1, nullptr), 2u);
    EXPECT_EQ(first.count, 1);
    EXPECT_EQ(second.count, 1);
}

TEST(PlayerHubTest, GiveToOneLeavesTheOthersAlone) {
    terila::network::PlayerHub hub;
    Delivered first;
    Delivered second;
    join(hub, 11, 0.0, 0.0, first);
    join(hub, 22, 40.0, 0.0, second);

    EXPECT_TRUE(hub.give_to(22, 1050, 1, nullptr));
    EXPECT_EQ(first.count, 0);
    EXPECT_EQ(second.count, 1);
    EXPECT_FALSE(hub.give_to(99, 1050, 1, nullptr));
}

TEST(PlayerHubTest, NearestIsTheClosestColumn) {
    terila::network::PlayerHub hub;
    Delivered close_by;
    Delivered far_away;
    join(hub, 11, 3.0, 4.0, close_by);
    join(hub, 22, 80.0, 0.0, far_away);

    EXPECT_EQ(hub.nearest_to(0.0, 0.0), 11);
    EXPECT_EQ(hub.nearest_to(70.0, 0.0), 22);
    EXPECT_EQ(hub.nearest_to(-5.0, -5.0), 11);
}

TEST(PlayerHubTest, ABlockWriteReachesTheOtherPlayersInTheDimension) {
    terila::network::PlayerHub hub;
    std::vector<std::uint8_t> first_packet;
    std::vector<std::uint8_t> second_packet;
    std::int32_t applied_by = -1;
    std::int32_t applied_state = -1;

    hub.join(11, {}, "one", 0, {},
        terila::network::PlayerHub::Position{ 0.0, 0.0, 0.0, 0.0f, 0.0f },
        [&first_packet](const std::vector<std::uint8_t>& packet) {
            first_packet = packet;
        });
    hub.set_block_setter(11, [&](std::int32_t, std::int32_t, std::int32_t, std::int32_t state) {
        applied_by = 11;
        applied_state = state;
        return true;
    });
    hub.join(22, {}, "two", 0, {},
        terila::network::PlayerHub::Position{ 0.0, 0.0, 0.0, 0.0f, 0.0f },
        [&second_packet](const std::vector<std::uint8_t>& packet) {
            second_packet = packet;
        });
    hub.set_block_setter(22, [&](std::int32_t, std::int32_t, std::int32_t, std::int32_t state) {
        applied_by = 22;
        applied_state = state;
        return true;
    });

    first_packet.clear();
    second_packet.clear();
    EXPECT_TRUE(hub.set_block(terila::world::DimensionKind::Overworld, 1, 64, 1, 5));
    EXPECT_EQ(applied_state, 5);
    EXPECT_TRUE(applied_by == 11 || applied_by == 22);
    const bool other_told = applied_by == 11 ? !second_packet.empty() : !first_packet.empty();
    EXPECT_TRUE(other_told);

    // A dimension nobody stands in has no connection to apply the edit.
    EXPECT_FALSE(hub.set_block(terila::world::DimensionKind::Nether, 1, 64, 1, 5));
}

TEST(PlayerHubTest, LeavingRemovesTheGiver) {
    terila::network::PlayerHub hub;
    Delivered first;
    join(hub, 11, 0.0, 0.0, first);
    hub.leave(11);

    EXPECT_EQ(hub.give_to_all(1050, 1, nullptr), 0u);
    EXPECT_EQ(first.count, 0);
    EXPECT_EQ(hub.random_member(), -1);
}

TEST(PlayerHubTest, AppearanceIsPairedWithTheListAndTheEntity) {
    auto& ids = terila::protocol::packet_ids();
    ids.play_player_info_update = 71;
    ids.play_add_entity = 1;
    ids.play_set_entity_data = 101;

    terila::network::PlayerHub hub;
    std::array<std::uint8_t, 16> first_uuid{};
    first_uuid[0] = 0x11;
    std::array<std::uint8_t, 16> second_uuid{};
    second_uuid[0] = 0x22;
    std::vector<std::vector<std::uint8_t>> to_first;
    std::vector<std::vector<std::uint8_t>> to_second;
    hub.join(11, first_uuid, "one", 0, {},
        terila::network::PlayerHub::Position{ 0.0, 0.0, 0.0, 0.0f, 0.0f },
        [&to_first](const std::vector<std::uint8_t>& packet) { to_first.push_back(packet); },
        0x7F, 0);
    hub.join(22, second_uuid, "two", 0, {},
        terila::network::PlayerHub::Position{ 0.0, 0.0, 0.0, 0.0f, 0.0f },
        [&to_second](const std::vector<std::uint8_t>& packet) { to_second.push_back(packet); },
        0x40, 1);

    // The first player's list gains the second player with the hat layer bit.
    bool saw_second_entry = false;
    for (const auto& payload : frames_with_id(to_first, 71)) {
        const auto hats = hats_in_add_payload(payload);
        if (hats && hats->size() == 1) {
            EXPECT_TRUE(hats->front());
            saw_second_entry = true;
        }
    }
    EXPECT_TRUE(saw_second_entry);

    // The newcomer sees both entries with their hat flags: 0x7F and 0x40 both show the hat.
    bool saw_newcomer_list = false;
    for (const auto& payload : frames_with_id(to_second, 71)) {
        const auto hats = hats_in_add_payload(payload);
        if (hats && hats->size() == 2) {
            EXPECT_TRUE(hats->at(0));
            EXPECT_TRUE(hats->at(1));
            saw_newcomer_list = true;
        }
    }
    EXPECT_TRUE(saw_newcomer_list);

    // The entity data carries the model parts and main hand right after the entity appears,
    // and the player also receives his own data so the local cape and outer layers show.
    EXPECT_TRUE(has_frame(to_first, 101, player_data_payload(11, 0x7F, 0)));
    EXPECT_TRUE(has_frame(to_second, 101, player_data_payload(11, 0x7F, 0)));
    EXPECT_TRUE(has_frame(to_first, 101, player_data_payload(22, 0x40, 1)));
}

TEST(PlayerHubTest, AppearanceChangeReachesViewersAndTogglesTheHat) {
    auto& ids = terila::protocol::packet_ids();
    ids.play_player_info_update = 71;
    ids.play_add_entity = 1;
    ids.play_set_entity_data = 101;

    terila::network::PlayerHub hub;
    std::array<std::uint8_t, 16> first_uuid{};
    first_uuid[0] = 0x11;
    std::array<std::uint8_t, 16> second_uuid{};
    second_uuid[0] = 0x22;
    std::vector<std::vector<std::uint8_t>> to_first;
    std::vector<std::vector<std::uint8_t>> to_second;
    hub.join(11, first_uuid, "one", 0, {},
        terila::network::PlayerHub::Position{ 0.0, 0.0, 0.0, 0.0f, 0.0f },
        [&to_first](const std::vector<std::uint8_t>& packet) { to_first.push_back(packet); });
    hub.join(22, second_uuid, "two", 0, {},
        terila::network::PlayerHub::Position{ 0.0, 0.0, 0.0, 0.0f, 0.0f },
        [&to_second](const std::vector<std::uint8_t>& packet) { to_second.push_back(packet); });
    to_first.clear();
    to_second.clear();

    // Turning every layer on (cape, jacket, sleeves, pants and hat) reaches the owner and
    // the viewer, and the hat change also goes out as the player list update.
    EXPECT_TRUE(hub.update_appearance(11, 0x7F, 0));
    EXPECT_TRUE(has_frame(to_first, 101, player_data_payload(11, 0x7F, 0)));
    EXPECT_TRUE(has_frame(to_second, 101, player_data_payload(11, 0x7F, 0)));
    EXPECT_TRUE(has_frame(to_first, 71, hat_payload(first_uuid, true)));
    EXPECT_TRUE(has_frame(to_second, 71, hat_payload(first_uuid, true)));

    // The same options again are not news.
    to_first.clear();
    to_second.clear();
    EXPECT_FALSE(hub.update_appearance(11, 0x7F, 0));
    EXPECT_TRUE(to_first.empty());
    EXPECT_TRUE(to_second.empty());

    // Hiding the cape changes the entity data only; the hat stays shown.
    EXPECT_TRUE(hub.update_appearance(11, 0x7E, 0));
    EXPECT_TRUE(has_frame(to_second, 101, player_data_payload(11, 0x7E, 0)));
    EXPECT_EQ(count_frames(to_second, 71), 0);

    // Hiding the hat also sends the player list update with the flag cleared.
    to_second.clear();
    EXPECT_TRUE(hub.update_appearance(11, 0x3E, 0));
    EXPECT_TRUE(has_frame(to_second, 101, player_data_payload(11, 0x3E, 0)));
    EXPECT_TRUE(has_frame(to_second, 71, hat_payload(first_uuid, false)));
}
