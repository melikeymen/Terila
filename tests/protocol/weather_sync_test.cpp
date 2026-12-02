#include <gtest/gtest.h>

#include "network/weather_sync.hpp"
#include "world/weather.hpp"

#include <cstdint>
#include <cstring>
#include <vector>

namespace protocol = terila::protocol;
namespace world = terila::world;

namespace {

    // A framed packet is a varint length, a varint packet id, then the payload.
    std::size_t varint_size(const std::vector<std::uint8_t>& frame, std::size_t offset) {
        for (std::size_t i = 0; i < 5 && offset + i < frame.size(); ++i) {
            if ((frame[offset + i] & 0x80) == 0) {
                return i + 1;
            }
        }
        return 0;
    }

    std::size_t payload_start(const std::vector<std::uint8_t>& frame) {
        const std::size_t length_size = varint_size(frame, 0);
        if (length_size == 0) {
            return 0;
        }
        const std::size_t id_size = varint_size(frame, length_size);
        if (id_size == 0) {
            return 0;
        }
        return length_size + id_size;
    }

    struct GameEvent {
        std::uint8_t id = 0;
        float value = 0.0f;
    };

    GameEvent read_event(const std::vector<std::uint8_t>& frame) {
        GameEvent event;
        const std::size_t start = payload_start(frame);
        if (start == 0 || frame.size() < start + 5) {
            return event;
        }
        event.id = frame[start];
        std::uint32_t bits = 0;
        for (int i = 0; i < 4; ++i) {
            bits = (bits << 8) | frame[start + 1 + static_cast<std::size_t>(i)];
        }
        std::memcpy(&event.value, &bits, sizeof(event.value));
        return event;
    }

    void expect_framed_as_game_event(const std::vector<std::vector<std::uint8_t>>& packets) {
        for (const auto& frame : packets) {
            const std::size_t length_size = varint_size(frame, 0);
            ASSERT_NE(length_size, 0u);
            EXPECT_EQ(frame[length_size], 0x20) << "the game event packet id";
            const std::size_t start = payload_start(frame);
            ASSERT_NE(start, 0u);
            EXPECT_EQ(frame.size(), start + 5) << "an event id and one float";
        }
    }

} // namespace

TEST(WeatherTest, RainCountsDownAndClearsOnItsLastTick) {
    world::Weather weather;
    EXPECT_FALSE(weather.raining());
    EXPECT_FLOAT_EQ(weather.rain_level(), 0.0f);

    weather.set(world::Weather::Rain, 3);
    EXPECT_TRUE(weather.raining());
    EXPECT_FALSE(weather.thundering());
    EXPECT_FLOAT_EQ(weather.rain_level(), 1.0f);
    EXPECT_EQ(weather.remaining(), 3);

    EXPECT_FALSE(weather.tick());
    EXPECT_FALSE(weather.tick());
    EXPECT_EQ(weather.remaining(), 1);

    EXPECT_TRUE(weather.tick()) << "the tick that runs out has to be reported";
    EXPECT_FALSE(weather.raining());
    EXPECT_EQ(weather.remaining(), 0);
    EXPECT_FALSE(weather.tick()) << "a clear sky has nothing left to run out";
}

TEST(WeatherTest, AClearSkyCarriesNoTimer) {
    world::Weather weather;
    weather.set(world::Weather::Rain, 20);
    weather.set(world::Weather::Clear, 100);
    EXPECT_FALSE(weather.raining());
    EXPECT_FALSE(weather.thundering());
    EXPECT_EQ(weather.remaining(), 0);
    EXPECT_FALSE(weather.tick());
}

TEST(WeatherTest, WeatherLastsAtLeastOneTick) {
    world::Weather weather;
    weather.set(world::Weather::Rain, 0);
    EXPECT_EQ(weather.remaining(), 1);
    EXPECT_TRUE(weather.tick());
    EXPECT_FALSE(weather.raining());
}

TEST(WeatherTest, SettingTheWeatherAgainReplacesTheTimer) {
    world::Weather weather;
    weather.set(world::Weather::Rain, 100);
    weather.set(world::Weather::Thunder, 2);

    EXPECT_TRUE(weather.raining());
    EXPECT_TRUE(weather.thundering());
    EXPECT_FLOAT_EQ(weather.rain_level(), 1.0f);
    EXPECT_FLOAT_EQ(weather.thunder_level(), 1.0f);
    EXPECT_EQ(weather.remaining(), 2);

    weather.set(world::Weather::Rain, 5);
    EXPECT_FALSE(weather.thundering()) << "the thunder does not outlive the storm it came with";
    EXPECT_FLOAT_EQ(weather.thunder_level(), 0.0f);
    EXPECT_EQ(weather.remaining(), 5);
}

TEST(WeatherSyncTest, ADrySkyStopsTheRainAndZerosBothLevels) {
    protocol::packet_ids().play_game_event = 0x20;

    world::Weather weather;
    const auto packets = terila::network::weather_packets(weather);
    ASSERT_EQ(packets.size(), 3u);
    expect_framed_as_game_event(packets);

    const std::uint8_t ids[] = { 2, 7, 8 };
    const float values[] = { 0.0f, 0.0f, 0.0f };
    for (std::size_t i = 0; i < packets.size(); ++i) {
        const auto event = read_event(packets[i]);
        EXPECT_EQ(event.id, ids[i]);
        EXPECT_FLOAT_EQ(event.value, values[i]);
    }
}

TEST(WeatherSyncTest, RainAnnouncesItsStartAndItsLevel) {
    protocol::packet_ids().play_game_event = 0x20;

    world::Weather weather;
    weather.set(world::Weather::Rain, 40);
    const auto packets = terila::network::weather_packets(weather);
    ASSERT_EQ(packets.size(), 3u);
    expect_framed_as_game_event(packets);

    const auto start = read_event(packets[0]);
    EXPECT_EQ(start.id, 1) << "start raining";
    EXPECT_FLOAT_EQ(start.value, 0.0f);

    const auto rain = read_event(packets[1]);
    EXPECT_EQ(rain.id, 7) << "rain level change";
    EXPECT_FLOAT_EQ(rain.value, 1.0f);

    const auto thunder = read_event(packets[2]);
    EXPECT_EQ(thunder.id, 8) << "thunder level change";
    EXPECT_FLOAT_EQ(thunder.value, 0.0f);
}

TEST(WeatherSyncTest, ThunderRidesOnRain) {
    protocol::packet_ids().play_game_event = 0x20;

    world::Weather weather;
    weather.set(world::Weather::Thunder, 40);
    const auto packets = terila::network::weather_packets(weather);
    ASSERT_EQ(packets.size(), 3u);
    expect_framed_as_game_event(packets);

    EXPECT_EQ(read_event(packets[0]).id, 1);
    EXPECT_FLOAT_EQ(read_event(packets[1]).value, 1.0f);
    const auto thunder = read_event(packets[2]);
    EXPECT_EQ(thunder.id, 8);
    EXPECT_FLOAT_EQ(thunder.value, 1.0f);
}
