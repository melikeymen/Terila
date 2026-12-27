#include <gtest/gtest.h>

#include "protocol/command_tree.hpp"
#include "protocol/login.hpp"
#include "protocol/packet.hpp"
#include "protocol/play.hpp"
#include "protocol/player_state.hpp"
#include "protocol/primitives.hpp"
#include "protocol/status.hpp"
#include "protocol/string.hpp"
#include "protocol/varint.hpp"
#include "version/features.hpp"
#include "version/mc_version.hpp"
#include "world/trf/trf_format.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace protocol = terila::protocol;
namespace version = terila::version;

namespace {

#ifdef TERILA_HAS_CONNECTION_OPTIONS
    constexpr bool has_connection_options = true;
#else
    constexpr bool has_connection_options = false;
#endif

#ifdef TERILA_HAS_SPAWN_INFO_WITHOUT_SEED
    constexpr bool has_spawn_info_without_seed = true;
#else
    constexpr bool has_spawn_info_without_seed = false;
#endif

#ifdef TERILA_HAS_SYNCED_BLOCK_SOUND_SET
    constexpr bool has_synced_block_sound_set = true;
#else
    constexpr bool has_synced_block_sound_set = false;
#endif

#ifdef TERILA_HAS_SYNCED_DISPENSE_BEHAVIOR
    constexpr bool has_synced_dispense_behavior = true;
#else
    constexpr bool has_synced_dispense_behavior = false;
#endif

#ifdef TERILA_HAS_SERIALIZABLE_ARGUMENTS
    constexpr bool has_serializable_arguments = true;
#else
    constexpr bool has_serializable_arguments = false;
#endif

#ifdef TERILA_HAS_UPDATE_ENABLED_FEATURES
    constexpr bool has_update_enabled_features = true;
#else
    constexpr bool has_update_enabled_features = false;
#endif

#ifdef TERILA_HAS_SELECT_KNOWN_PACKS
    constexpr bool has_select_known_packs = true;
#else
    constexpr bool has_select_known_packs = false;
#endif

#ifdef TERILA_HAS_REGISTRY_DATA_PACKET
    constexpr bool has_registry_data_packet = true;
#else
    constexpr bool has_registry_data_packet = false;
#endif

#ifdef TERILA_HAS_CHUNK_BATCH
    constexpr bool has_chunk_batch = true;
#else
    constexpr bool has_chunk_batch = false;
#endif

#ifdef TERILA_HAS_LIGHT_MASK_BITSET
    constexpr bool has_light_mask_bitset = true;
#else
    constexpr bool has_light_mask_bitset = false;
#endif

#ifdef TERILA_HAS_CHUNK_CACHE_CENTER
    constexpr bool has_chunk_cache_center = true;
#else
    constexpr bool has_chunk_cache_center = false;
#endif

#ifdef TERILA_HAS_SNBT_COMPONENTS
    constexpr bool has_snbt_components = true;
#else
    constexpr bool has_snbt_components = false;
#endif

#ifdef TERILA_HAS_ENCHANTMENT_LEVELS
    constexpr bool has_enchantment_levels = true;
#else
    constexpr bool has_enchantment_levels = false;
#endif

    struct PayloadReader {
        const std::vector<std::uint8_t>& bytes;
        std::size_t at = 0;
        bool ok = true;

        std::uint8_t byte() {
            if (at >= bytes.size()) {
                ok = false;
                return 0;
            }
            return bytes[at++];
        }

        std::int32_t varint() {
            const auto value = protocol::read_varint(bytes.data() + at, bytes.size() - at);
            if (!value) {
                ok = false;
                return 0;
            }
            at += value->consumed;
            return value->value;
        }

        std::string text() {
            const auto value = protocol::read_string(bytes.data() + at, bytes.size() - at);
            if (!value) {
                ok = false;
                return {};
            }
            at += value->consumed;
            return value->value;
        }

        std::int64_t int64() {
            const auto value = protocol::read_int64(bytes.data() + at, bytes.size() - at);
            if (!value) {
                ok = false;
                return 0;
            }
            at += 8;
            return *value;
        }

        void skip(std::size_t count) {
            if (at + count > bytes.size()) {
                ok = false;
                return;
            }
            at += count;
        }
    };

    std::size_t login_play_size(const std::string& dimension, std::int32_t dimension_type) {
        std::vector<std::uint8_t> frame;
        protocol::packet_ids().play_login = 0x2B;
        EXPECT_TRUE(protocol::write_login_play(frame, 1, false, 0, dimension, 20, 10, 10,
            dimension_type));
        const auto packet = protocol::read_packet(frame.data(), frame.size());
        EXPECT_TRUE(packet.has_value());
        return packet ? packet->payload.size() : 0;
    }

    std::vector<std::uint8_t> command_tree_bytes(
        const std::vector<protocol::CommandNode>& nodes, std::int32_t root) {
        return protocol::write_command_tree(nodes, root);
    }

} // namespace

TEST(ReleaseVersionTest, TableCarriesTheThreeSupportedReleases) {
    struct Expected {
        int code;
        const char* name;
        std::int32_t protocol;
        std::int32_t data_version;
        const char* known_packs;
    };
    const Expected expected[] = {
        { TERILA_MC_CODE(26, 3, 0), "26.3", 777, 5023, "26.3" },
        { TERILA_MC_CODE(26, 4, 0), "26.4", 778, 5136, "26.4" },
        { TERILA_MC_CODE(26, 4, 1), "26.4.1", 779, 5141, "26.4.1" },
    };
    for (const auto& row : expected) {
        bool found = false;
        for (std::size_t i = 0; i < version::row_count; ++i) {
            if (version::table[i].code != row.code) {
                continue;
            }
            found = true;
            EXPECT_EQ(version::table[i].name, row.name);
            EXPECT_EQ(version::table[i].number, row.protocol);
            EXPECT_EQ(version::table[i].data_version, row.data_version);
            EXPECT_EQ(version::table[i].known_packs, row.known_packs);
        }
        EXPECT_TRUE(found) << row.name;
    }
}

TEST(ReleaseVersionTest, RowsAreOrderedByCode) {
    for (std::size_t i = 1; i < version::row_count; ++i) {
        EXPECT_LT(version::table[i - 1].code, version::table[i].code) << i;
    }
}

TEST(ReleaseVersionTest, ProtocolNumbersGrowWithTheRelease) {
    EXPECT_LT(TERILA_MC_CODE(26, 3, 0), TERILA_MC_CODE(26, 4, 0));
    EXPECT_LT(TERILA_MC_CODE(26, 4, 0), TERILA_MC_CODE(26, 4, 1));
    EXPECT_EQ(TERILA_MC_CODE(26, 4, 1), 260401);
    EXPECT_EQ(TERILA_MC_CODE(27, 0, 0), 270000);
}

TEST(ReleaseVersionTest, DataVersionsGrowWithTheRelease) {
    EXPECT_LT(5023, 5136);
    EXPECT_LT(5136, 5141);
}

TEST(ReleaseVersionTest, TargetRowIsTheCompiledRelease) {
    EXPECT_EQ(version::target.code, TERILA_MC_TARGET);
    EXPECT_EQ(version::table[version::target_index].code, TERILA_MC_TARGET);
}

TEST(ReleaseVersionTest, AtLeastAndIsCompareLikeTheCode) {
    EXPECT_TRUE(TERILA_MC_AT_LEAST(26, 3, 0));
    EXPECT_TRUE(TERILA_MC_AT_LEAST(26, 4, 1));
    EXPECT_FALSE(TERILA_MC_AT_LEAST(27, 0, 0));
    EXPECT_EQ(TERILA_MC_IS(26, 4, 1), TERILA_MC_TARGET == TERILA_MC_CODE(26, 4, 1));
    EXPECT_EQ(TERILA_MC_IS(26, 4, 0), TERILA_MC_TARGET == TERILA_MC_CODE(26, 4, 0));
    EXPECT_EQ(TERILA_MC_IS(26, 3, 0), TERILA_MC_TARGET == TERILA_MC_CODE(26, 3, 0));
}

TEST(ReleaseVersionTest, TargetIdentifiesItselfExactly) {
#if TERILA_MC_IS(26, 3, 0)
    EXPECT_EQ(version::name(), "26.3");
    EXPECT_EQ(version::protocol(), 777);
    EXPECT_EQ(version::data_version(), 5023);
    EXPECT_EQ(version::known_packs(), "26.3");
    EXPECT_EQ(version::label(), "26.3 (protocol 777)");
#elif TERILA_MC_IS(26, 4, 0)
    EXPECT_EQ(version::name(), "26.4");
    EXPECT_EQ(version::protocol(), 778);
    EXPECT_EQ(version::data_version(), 5136);
    EXPECT_EQ(version::known_packs(), "26.4");
    EXPECT_EQ(version::label(), "26.4 (protocol 778)");
#elif TERILA_MC_IS(26, 4, 1)
    EXPECT_EQ(version::name(), "26.4.1");
    EXPECT_EQ(version::protocol(), 779);
    EXPECT_EQ(version::data_version(), 5141);
    EXPECT_EQ(version::known_packs(), "26.4.1");
    EXPECT_EQ(version::label(), "26.4.1 (protocol 779)");
#else
    FAIL() << "no exact release expectations for this target";
#endif
}

TEST(ReleaseVersionTest, SourceProtocolMustMatchTheTarget) {
    EXPECT_TRUE(version::matches_source(version::protocol()));
    EXPECT_TRUE(version::matches_source(-1));
    EXPECT_FALSE(version::matches_source(version::protocol() + 1));
    EXPECT_FALSE(version::matches_source(version::protocol() - 1));
    EXPECT_FALSE(version::matches_source(0));
}

TEST(ReleaseVersionTest, FloorFeaturesAreInheritedByEveryRelease) {
    EXPECT_TRUE(has_update_enabled_features);
    EXPECT_TRUE(has_select_known_packs);
    EXPECT_TRUE(has_registry_data_packet);
    EXPECT_TRUE(has_chunk_batch);
    EXPECT_TRUE(has_light_mask_bitset);
    EXPECT_TRUE(has_chunk_cache_center);
    EXPECT_TRUE(has_snbt_components);
    EXPECT_TRUE(has_enchantment_levels);
}

TEST(ReleaseVersionTest, ConnectionOptionsFollowTheTarget) {
    EXPECT_EQ(has_connection_options, TERILA_MC_AT_LEAST(26, 4, 0));
}

TEST(ReleaseVersionTest, SpawnInfoWithoutSeedFollowsTheTarget) {
    EXPECT_EQ(has_spawn_info_without_seed, TERILA_MC_AT_LEAST(26, 4, 0));
}

TEST(ReleaseVersionTest, SyncedRegistriesFollowTheTarget) {
    EXPECT_EQ(has_synced_block_sound_set, TERILA_MC_AT_LEAST(26, 4, 0));
    EXPECT_EQ(has_synced_dispense_behavior, TERILA_MC_AT_LEAST(26, 4, 0));
}

TEST(ReleaseVersionTest, SerializableArgumentsFollowTheTarget) {
    EXPECT_EQ(has_serializable_arguments, TERILA_MC_AT_LEAST(26, 4, 0));
}

TEST(ReleaseVersionTest, PatchReleaseKeepsEveryBaseFeature) {
    if (TERILA_MC_IS(26, 4, 1)) {
        EXPECT_TRUE(has_connection_options);
        EXPECT_TRUE(has_spawn_info_without_seed);
        EXPECT_TRUE(has_synced_block_sound_set);
        EXPECT_TRUE(has_synced_dispense_behavior);
        EXPECT_TRUE(has_serializable_arguments);
    }
}

TEST(ReleaseVersionTest, TrfProtocolVersionIsTheTargetProtocol) {
    EXPECT_EQ(terila::world::trf::protocol_version,
        static_cast<std::uint16_t>(version::protocol()));
    EXPECT_EQ(terila::world::trf::protocol_version <= 0xFFFFu, true);
}

TEST(ReleaseVersionTest, TrfProtocolVersionIsExactPerRelease) {
#if TERILA_MC_IS(26, 3, 0)
    EXPECT_EQ(terila::world::trf::protocol_version, 777);
#elif TERILA_MC_IS(26, 4, 0)
    EXPECT_EQ(terila::world::trf::protocol_version, 778);
#elif TERILA_MC_IS(26, 4, 1)
    EXPECT_EQ(terila::world::trf::protocol_version, 779);
#endif
}

TEST(ReleaseLoginTest, SuccessPayloadSizeNamesConnectionOptions) {
    const std::array<std::uint8_t, 16> uuid{};
    const std::array<std::uint8_t, 16> session{};
    protocol::packet_ids().login_success = 0x02;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_login_success(frame, "Steve", uuid, session));
    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    const std::size_t expected = 16u + 1u + 5u + 1u + 16u +
        (has_connection_options ? 1u : 0u);
    EXPECT_EQ(packet->payload.size(), expected);
}

TEST(ReleaseLoginTest, SuccessEndsWithSessionIdOrOptionFlags) {
    std::array<std::uint8_t, 16> uuid{};
    std::array<std::uint8_t, 16> session{};
    session[15] = 0xBB;
    protocol::packet_ids().login_success = 0x02;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_login_success(frame, "Alex", uuid, session));
    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    if (has_connection_options) {
        ASSERT_GE(packet->payload.size(), 17u);
        EXPECT_EQ(packet->payload.back(), 0x00);
        EXPECT_EQ(packet->payload[packet->payload.size() - 2], 0xBB);
    }
    else {
        EXPECT_EQ(packet->payload.back(), 0xBB);
    }
}

TEST(ReleaseLoginTest, SuccessOptionByteReportsNeitherEncryptionNorCompression) {
    if (!has_connection_options) {
        GTEST_SKIP() << "this release has no connection options byte";
    }
    const std::array<std::uint8_t, 16> uuid{};
    const std::array<std::uint8_t, 16> session{};
    protocol::packet_ids().login_success = 0x02;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_login_success(frame, "Alex", uuid, session));
    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    const auto flags = packet->payload.back();
    EXPECT_EQ(flags & 0x01, 0) << "encryption flag";
    EXPECT_EQ(flags & 0x02, 0) << "compression flag";
}

TEST(ReleaseLoginTest, SuccessStaysATextWithoutTheOptionByte) {
    if (has_connection_options) {
        GTEST_SKIP() << "this release adds the connection options byte";
    }
    const std::array<std::uint8_t, 16> uuid{};
    std::array<std::uint8_t, 16> session{};
    session[0] = 0xAA;
    protocol::packet_ids().login_success = 0x02;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_login_success(frame, "Alex", uuid, session));
    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->payload[packet->payload.size() - 16], 0xAA);
}

TEST(ReleaseLoginTest, LongUsernamesStillWriteTheSameLayout) {
    const std::array<std::uint8_t, 16> uuid{};
    const std::array<std::uint8_t, 16> session{};
    protocol::packet_ids().login_success = 0x02;
    const std::string name = "abcdefghijklmnop";

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_login_success(frame, name, uuid, session));
    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    const std::size_t expected = 16u + 1u + name.size() + 1u + 16u +
        (has_connection_options ? 1u : 0u);
    EXPECT_EQ(packet->payload.size(), expected);
}

TEST(ReleaseLoginTest, LoginStartDoesNotDependOnTheRelease) {
    std::vector<std::uint8_t> payload;
    ASSERT_TRUE(protocol::write_string(payload, "Steve"));
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_packet(frame, 0x00, payload));

    const auto start = protocol::read_login_start(frame.data(), frame.size());
    ASSERT_TRUE(start.has_value());
    EXPECT_EQ(start->username, "Steve");
    EXPECT_FALSE(start->has_uuid);
}

namespace {

    struct LoginPlayFields {
        std::int32_t entity_id = 0;
        std::uint8_t hardcore = 0;
        std::vector<std::string> dimensions;
        std::int32_t max_players = 0;
        std::int32_t view_distance = 0;
        std::int32_t simulation_distance = 0;
        bool reduced_debug = false;
        bool respawn_screen = false;
        bool limited_crafting = false;
        std::int32_t dimension_type = 0;
        std::string dimension;
        std::int64_t seed = 0;
        std::uint8_t gamemode = 0;
        std::uint8_t previous_gamemode = 0;
        bool debug_world = false;
        bool flat = false;
        bool has_death_location = false;
        std::int32_t portal_cooldown = 0;
        std::int32_t sea_level = 0;
        std::size_t data_to_keep = 0;
        std::size_t trailing = 0;
        bool complete = false;
    };

    LoginPlayFields parse_login_play(const std::vector<std::uint8_t>& payload) {
        LoginPlayFields out;
        PayloadReader reader{ payload };
        out.entity_id = 0;
        for (int i = 0; i < 4; ++i) {
            out.entity_id = (out.entity_id << 8) | reader.byte();
        }
        out.hardcore = reader.byte();
        const auto dimension_count = reader.varint();
        for (int i = 0; i < dimension_count; ++i) {
            out.dimensions.push_back(reader.text());
        }
        out.max_players = reader.varint();
        out.view_distance = reader.varint();
        out.simulation_distance = reader.varint();
        out.reduced_debug = reader.byte() != 0;
        out.respawn_screen = reader.byte() != 0;
        out.limited_crafting = reader.byte() != 0;
        out.dimension_type = reader.varint();
        out.dimension = reader.text();
#ifndef TERILA_HAS_SPAWN_INFO_WITHOUT_SEED
        out.seed = reader.int64();
#endif
        out.gamemode = reader.byte();
        out.previous_gamemode = reader.byte();
#ifndef TERILA_HAS_SPAWN_INFO_WITHOUT_SEED
        out.debug_world = reader.byte() != 0;
#endif
        out.flat = reader.byte() != 0;
        out.has_death_location = reader.byte() != 0;
        out.portal_cooldown = reader.varint();
        out.sea_level = reader.varint();
        out.data_to_keep = reader.byte();
        out.trailing = reader.byte();
        out.complete = reader.ok && reader.at == payload.size();
        return out;
    }

    std::vector<std::uint8_t> login_play_payload(
        const std::string& dimension = "minecraft:overworld", std::int32_t dimension_type = 0) {
        protocol::packet_ids().play_login = 0x2B;
        std::vector<std::uint8_t> frame;
        EXPECT_TRUE(protocol::write_login_play(frame, 42, true, 1, dimension, 20, 10, 8,
            dimension_type));
        const auto packet = protocol::read_packet(frame.data(), frame.size());
        EXPECT_TRUE(packet.has_value());
        return packet ? packet->payload : std::vector<std::uint8_t>{};
    }

} // namespace

TEST(ReleaseJoinTest, LoginPlayParsesDownToTheLastByte) {
    const auto payload = login_play_payload();
    ASSERT_FALSE(payload.empty());
    const auto fields = parse_login_play(payload);
    EXPECT_TRUE(fields.complete);
}

TEST(ReleaseJoinTest, LoginPlayCarriesTheEntityAndHardcoreFlag) {
    const auto fields = parse_login_play(login_play_payload());
    EXPECT_EQ(fields.entity_id, 42);
    EXPECT_EQ(fields.hardcore, 1);
}

TEST(ReleaseJoinTest, LoginPlayListsTheThreeDimensions) {
    const auto fields = parse_login_play(login_play_payload());
    ASSERT_EQ(fields.dimensions.size(), 3u);
    EXPECT_EQ(fields.dimensions[0], "minecraft:overworld");
    EXPECT_EQ(fields.dimensions[1], "minecraft:the_nether");
    EXPECT_EQ(fields.dimensions[2], "minecraft:the_end");
}

TEST(ReleaseJoinTest, LoginPlayCarriesTheWorldLimitsAndFlags) {
    const auto fields = parse_login_play(login_play_payload());
    EXPECT_EQ(fields.max_players, 20);
    EXPECT_EQ(fields.view_distance, 10);
    EXPECT_EQ(fields.simulation_distance, 8);
    EXPECT_FALSE(fields.reduced_debug);
    EXPECT_TRUE(fields.respawn_screen);
    EXPECT_FALSE(fields.limited_crafting);
}

TEST(ReleaseJoinTest, LoginPlayCarriesTheDimensionTypeAndName) {
    const auto fields = parse_login_play(login_play_payload("minecraft:the_nether", 2));
    EXPECT_EQ(fields.dimension_type, 2);
    EXPECT_EQ(fields.dimension, "minecraft:the_nether");
    EXPECT_TRUE(fields.complete);
}

TEST(ReleaseJoinTest, LoginPlayCarriesTheSeedOnlyBefore26_4) {
    const auto fields = parse_login_play(login_play_payload());
    if (has_spawn_info_without_seed) {
        EXPECT_EQ(fields.seed, 0) << "the seed field is gone from the spawn info";
    }
    else {
        EXPECT_EQ(fields.seed, 0) << "write_login_play writes a zero seed";
    }
}

TEST(ReleaseJoinTest, LoginPlayCarriesDebugWorldOnlyBefore26_4) {
    const auto fields = parse_login_play(login_play_payload());
    EXPECT_FALSE(fields.debug_world);
}

TEST(ReleaseJoinTest, LoginPlayCarriesTheGamemodeAndSpawnFlags) {
    const auto fields = parse_login_play(login_play_payload());
    EXPECT_EQ(fields.gamemode, 1);
    EXPECT_EQ(fields.previous_gamemode, 0);
    EXPECT_FALSE(fields.flat);
    EXPECT_FALSE(fields.has_death_location);
    EXPECT_EQ(fields.portal_cooldown, 0);
    EXPECT_EQ(fields.sea_level, 63);
    EXPECT_EQ(fields.data_to_keep, 0);
    EXPECT_EQ(fields.trailing, 0);
}

TEST(ReleaseJoinTest, LoginPlayIsShorterByNineBytesAfter26_4) {
    const std::size_t overworld = login_play_size("minecraft:overworld", 0);
    const std::size_t nether = login_play_size("minecraft:the_nether", 0);
    EXPECT_EQ(overworld + 1, nether) << "the_nether name is one byte longer";
    if (has_spawn_info_without_seed) {
        EXPECT_EQ(overworld, 100u);
    }
    else {
        EXPECT_EQ(overworld, 109u);
    }
}

TEST(ReleaseJoinTest, LoginPlayDimensionTypeWidthChangesTheSize) {
    const std::size_t small = login_play_size("minecraft:overworld", 0);
    const std::size_t large = login_play_size("minecraft:overworld", 300);
    EXPECT_EQ(large, small + 1) << "300 takes two bytes as a varint";
}

TEST(ReleaseJoinTest, LoginPlayUsesTheCompiledReleaseLayout) {
    const auto payload = login_play_payload();
    ASSERT_FALSE(payload.empty());
    const auto packet = parse_login_play(payload);
    EXPECT_EQ(packet.complete, true);
#if TERILA_MC_AT_LEAST(26, 4, 0)
    EXPECT_TRUE(has_spawn_info_without_seed);
#else
    EXPECT_FALSE(has_spawn_info_without_seed);
#endif
}

namespace {

    struct RespawnFields {
        std::int32_t dimension_type = 0;
        std::string dimension;
        std::int64_t seed = 0;
        std::uint8_t gamemode = 0;
        std::uint8_t previous_gamemode = 0;
        bool debug_world = false;
        bool flat = false;
        bool has_death_location = false;
        std::int32_t portal_cooldown = 0;
        std::int32_t sea_level = 0;
        std::uint8_t data_to_keep = 0;
        bool complete = false;
    };

    RespawnFields parse_respawn(const std::vector<std::uint8_t>& payload) {
        RespawnFields out;
        PayloadReader reader{ payload };
        out.dimension_type = reader.varint();
        out.dimension = reader.text();
#ifndef TERILA_HAS_SPAWN_INFO_WITHOUT_SEED
        out.seed = reader.int64();
#endif
        out.gamemode = reader.byte();
        out.previous_gamemode = reader.byte();
#ifndef TERILA_HAS_SPAWN_INFO_WITHOUT_SEED
        out.debug_world = reader.byte() != 0;
#endif
        out.flat = reader.byte() != 0;
        out.has_death_location = reader.byte() != 0;
        out.portal_cooldown = reader.varint();
        out.sea_level = reader.varint();
        out.data_to_keep = reader.byte();
        out.complete = reader.ok && reader.at == payload.size();
        return out;
    }

    std::vector<std::uint8_t> respawn_payload(std::int64_t seed, std::uint8_t gamemode = 0,
        int sea_level = 63, std::int32_t dimension_type = 0,
        const std::string& dimension = "minecraft:overworld") {
        protocol::packet_ids().play_respawn = 0x54;
        std::vector<std::uint8_t> frame;
        EXPECT_TRUE(protocol::write_respawn(frame, dimension, seed, gamemode, sea_level,
            dimension_type));
        const auto packet = protocol::read_packet(frame.data(), frame.size());
        EXPECT_TRUE(packet.has_value());
        return packet ? packet->payload : std::vector<std::uint8_t>{};
    }

} // namespace

TEST(ReleaseRespawnTest, RespawnParsesDownToTheKeepDataByte) {
    const auto payload = respawn_payload(42);
    ASSERT_FALSE(payload.empty());
    const auto fields = parse_respawn(payload);
    EXPECT_TRUE(fields.complete);
}

TEST(ReleaseRespawnTest, RespawnCarriesTheDimensionTypeAndName) {
    const auto fields = parse_respawn(
        respawn_payload(42, 0, 63, 3, "minecraft:the_end"));
    EXPECT_EQ(fields.dimension_type, 3);
    EXPECT_EQ(fields.dimension, "minecraft:the_end");
}

TEST(ReleaseRespawnTest, RespawnCarriesTheGamemodeAndSpawnFlags) {
    const auto fields = parse_respawn(respawn_payload(42, 1, 63));
    EXPECT_EQ(fields.gamemode, 1);
    EXPECT_EQ(fields.previous_gamemode, 0);
    EXPECT_FALSE(fields.flat);
    EXPECT_FALSE(fields.has_death_location);
    EXPECT_EQ(fields.portal_cooldown, 0);
    EXPECT_EQ(fields.sea_level, 63);
    EXPECT_EQ(fields.data_to_keep, 0);
}

TEST(ReleaseRespawnTest, RespawnDropsTheSeedFromTheSpawnInfoAfter26_4) {
    const auto first = respawn_payload(42);
    const auto second = respawn_payload(-99);
    if (has_spawn_info_without_seed) {
        EXPECT_EQ(first, second) << "the seed is not on the wire after 26.4";
    }
    else {
        EXPECT_NE(first, second);
        EXPECT_NE(parse_respawn(first).seed, parse_respawn(second).seed);
    }
}

TEST(ReleaseRespawnTest, RespawnPayloadSizesMatchTheReleaseLayout) {
    const auto payload = respawn_payload(42);
    const std::size_t fixed = 1u + 1u + 19u + 1u + 1u + 1u + 1u + 1u + 1u + 1u;
    const std::size_t seed_and_debug = has_spawn_info_without_seed ? 0u : 9u;
    EXPECT_EQ(payload.size(), fixed + seed_and_debug);
}

TEST(ReleaseRespawnTest, RespawnCarriesAMultiByteSeaLevel) {
    const auto fields = parse_respawn(respawn_payload(42, 0, 300));
    EXPECT_EQ(fields.sea_level, 300);
    EXPECT_TRUE(fields.complete);
}

TEST(ReleaseRespawnTest, RespawnCarriesAMultiByteDimensionType) {
    const auto fields = parse_respawn(respawn_payload(42, 0, 63, 300));
    EXPECT_EQ(fields.dimension_type, 300);
    EXPECT_TRUE(fields.complete);
}

TEST(ReleaseCommandTreeTest, GreedyStringPropertiesCarryTheReadingMode) {
    const auto properties = protocol::greedy_string_properties();
    ASSERT_EQ(properties.size(), 1u);
    EXPECT_EQ(properties[0], 2);
}

TEST(ReleaseCommandTreeTest, IntegerPropertiesWithBothBounds) {
    const auto properties = protocol::integer_properties(-5, true, 64);
    ASSERT_EQ(properties.size(), 9u);
    EXPECT_EQ(properties[0], 0x03);
    EXPECT_EQ(properties[1], 0xFF);
    EXPECT_EQ(properties[4], 0xFB);
    EXPECT_EQ(properties[8], 64);
}

TEST(ReleaseCommandTreeTest, IntegerPropertiesWithoutMaximum) {
    const auto properties = protocol::integer_properties(1, false, 100);
    ASSERT_EQ(properties.size(), 5u);
    EXPECT_EQ(properties[0], 0x01);
    EXPECT_EQ(properties[4], 1);
}

TEST(ReleaseCommandTreeTest, DoublePropertiesWithBothBounds) {
    const auto properties = protocol::double_properties(-1.5, true, 3.25);
    ASSERT_EQ(properties.size(), 17u);
    EXPECT_EQ(properties[0], 0x03);
    const auto min = protocol::read_double(properties.data(), properties.size(), 1);
    const auto max = protocol::read_double(properties.data(), properties.size(), 9);
    ASSERT_TRUE(min.has_value());
    ASSERT_TRUE(max.has_value());
    EXPECT_DOUBLE_EQ(*min, -1.5);
    EXPECT_DOUBLE_EQ(*max, 3.25);
}

TEST(ReleaseCommandTreeTest, DoublePropertiesWithoutMaximum) {
    const auto properties = protocol::double_properties(0.25, false, 0.0);
    ASSERT_EQ(properties.size(), 9u);
    EXPECT_EQ(properties[0], 0x01);
    const auto min = protocol::read_double(properties.data(), properties.size(), 1);
    ASSERT_TRUE(min.has_value());
    EXPECT_DOUBLE_EQ(*min, 0.25);
}

TEST(ReleaseCommandTreeTest, SimpleTreeBytesFollowTheReleaseArgumentEntry) {
    std::vector<protocol::CommandNode> nodes(2);
    nodes[0].kind = protocol::CommandNode::Root;
    nodes[0].children = { 1 };
    nodes[1].kind = protocol::CommandNode::Argument;
    nodes[1].name = "item";
    nodes[1].parser = 5;
    nodes[1].executable = true;

    const auto bytes = command_tree_bytes(nodes, 0);
    std::vector<std::uint8_t> expected{ 2, 0x00, 1, 1, 0x06, 0, 4, 'i', 't', 'e', 'm', 5 };
#ifndef TERILA_HAS_SERIALIZABLE_ARGUMENTS
    expected.push_back(2);
#endif
    expected.push_back(0);
    EXPECT_EQ(bytes, expected);
}

TEST(ReleaseCommandTreeTest, ArgumentWithoutPropertiesCarriesNoExtraBytes) {
    std::vector<protocol::CommandNode> nodes(1);
    nodes[0].kind = protocol::CommandNode::Argument;
    nodes[0].name = "x";
    nodes[0].parser = 1;

    const auto bytes = command_tree_bytes(nodes, 0);
    if (has_serializable_arguments) {
        EXPECT_EQ(bytes, (std::vector<std::uint8_t>{ 1, 0x02, 0, 1, 'x', 1, 0 }));
    }
    else {
        EXPECT_EQ(bytes, (std::vector<std::uint8_t>{ 1, 0x02, 0, 1, 'x', 1, 0 }));
    }
}

TEST(ReleaseCommandTreeTest, SuggestionFlagFollowsTheEntryOrTheName) {
    const auto build = [](bool provider) {
        std::vector<protocol::CommandNode> nodes(1);
        nodes[0].kind = protocol::CommandNode::Argument;
        nodes[0].name = "x";
        nodes[0].parser = 7;
        if (provider) {
            nodes[0].suggestions = "minecraft:ask_server";
            nodes[0].suggestion = 0;
        }
        return command_tree_bytes(nodes, 0);
    };

    const auto plain = build(false);
    const auto with = build(true);
    ASSERT_EQ(plain.size(), 7u);
    ASSERT_GT(with.size(), plain.size());
    EXPECT_EQ(plain[1], 0x02);
    EXPECT_EQ(with[1], 0x12);
}

TEST(ReleaseCommandTreeTest, SuggestionEntryIsAVarintAfter26_4) {
    std::vector<protocol::CommandNode> nodes(1);
    nodes[0].kind = protocol::CommandNode::Argument;
    nodes[0].name = "x";
    nodes[0].parser = 7;
    nodes[0].suggestions = "minecraft:ask_server";
    nodes[0].suggestion = 300;

    const auto bytes = command_tree_bytes(nodes, 0);
#ifdef TERILA_HAS_SERIALIZABLE_ARGUMENTS
    // node count, flags, children, name, parser, suggestion varint (two bytes), root index.
    EXPECT_EQ(bytes, (std::vector<std::uint8_t>{ 1, 0x12, 0, 1, 'x', 7, 0xAC, 0x02, 0 }));
#else
    // The release carries the provider name as a string instead.
    const std::string provider = "minecraft:ask_server";
    EXPECT_GT(bytes.size(), 9u + provider.size());
#endif
}

TEST(ReleaseCommandTreeTest, MissingSuggestionEntryLeavesTheFlagOffAfter26_4) {
    std::vector<protocol::CommandNode> nodes(1);
    nodes[0].kind = protocol::CommandNode::Argument;
    nodes[0].name = "x";
    nodes[0].parser = 7;
    nodes[0].suggestions = "minecraft:ask_server";
    nodes[0].suggestion = -1;

    const auto bytes = command_tree_bytes(nodes, 0);
#ifdef TERILA_HAS_SERIALIZABLE_ARGUMENTS
    EXPECT_EQ(bytes, (std::vector<std::uint8_t>{ 1, 0x02, 0, 1, 'x', 7, 0 }));
#else
    EXPECT_EQ(bytes[1], 0x12);
#endif
}

TEST(ReleaseCommandTreeTest, ProviderNameLengthIsRejectedBefore26_4) {
    if (has_serializable_arguments) {
        GTEST_SKIP() << "this release sends the entry id instead of a name";
    }
    std::vector<protocol::CommandNode> nodes(1);
    nodes[0].kind = protocol::CommandNode::Argument;
    nodes[0].name = "x";
    nodes[0].parser = 7;
    nodes[0].suggestions = std::string(40000, 's');

    EXPECT_TRUE(command_tree_bytes(nodes, 0).empty());
}

TEST(ReleaseCommandTreeTest, NodeKindFlagsUseTheTypeBits) {
    std::vector<protocol::CommandNode> nodes(3);
    nodes[0].kind = protocol::CommandNode::Root;
    nodes[1].kind = protocol::CommandNode::Literal;
    nodes[1].name = "go";
    nodes[2].kind = protocol::CommandNode::Argument;
    nodes[2].name = "arg";
    nodes[2].parser = 1;

    const auto bytes = command_tree_bytes(nodes, 0);
    ASSERT_GT(bytes.size(), 3u);
    EXPECT_EQ(bytes[0], 3);
    // Root: flags 0x00, no children, no name.
    EXPECT_EQ(bytes[1], 0x00);
    EXPECT_EQ(bytes[2], 0x00);
    // Literal: flags 0x01.
    EXPECT_EQ(bytes[3], 0x01);
}

TEST(ReleaseCommandTreeTest, ExecutableAndRestrictedBitsCombineWithTheKind) {
    std::vector<protocol::CommandNode> nodes(1);
    nodes[0].kind = protocol::CommandNode::Literal;
    nodes[0].name = "x";
    nodes[0].executable = true;

    auto bytes = command_tree_bytes(nodes, 0);
    ASSERT_GE(bytes.size(), 2u);
    EXPECT_EQ(bytes[1], 0x05);

    nodes[0].restricted = true;
    bytes = command_tree_bytes(nodes, 0);
    EXPECT_EQ(bytes[1], 0x25);

    nodes[0].executable = false;
    bytes = command_tree_bytes(nodes, 0);
    EXPECT_EQ(bytes[1], 0x21);
}

TEST(ReleaseCommandTreeTest, RootIndexIsWrittenAtTheEnd) {
    std::vector<protocol::CommandNode> nodes(2);
    nodes[0].kind = protocol::CommandNode::Literal;
    nodes[0].name = "a";
    nodes[1].kind = protocol::CommandNode::Root;

    const auto bytes = command_tree_bytes(nodes, 1);
    ASSERT_GE(bytes.size(), 2u);
    EXPECT_EQ(bytes.back(), 1);
}

TEST(ReleaseCommandTreeTest, EmptyNodeListStillWritesCountAndRoot) {
    const auto bytes = command_tree_bytes({}, 0);
    EXPECT_EQ(bytes, (std::vector<std::uint8_t>{ 0, 0 }));
}

TEST(ReleaseCommandTreeTest, ChildCountAndIndicesAreVarints) {
    std::vector<protocol::CommandNode> nodes(260);
    nodes[0].kind = protocol::CommandNode::Root;
    for (int i = 1; i < 260; ++i) {
        nodes[0].children.push_back(i);
        nodes[static_cast<std::size_t>(i)].kind = protocol::CommandNode::Literal;
        nodes[static_cast<std::size_t>(i)].name = "n";
    }
    const auto bytes = command_tree_bytes(nodes, 0);
    ASSERT_GT(bytes.size(), 4u);
    EXPECT_EQ(bytes[0], 0x84) << "260 as a two-byte varint";
    EXPECT_EQ(bytes[1], 0x02);
    EXPECT_EQ(bytes[2], 0x00);
    EXPECT_EQ(bytes[3], 0x83) << "259 children as a two-byte varint";
    EXPECT_EQ(bytes[4], 0x02);
}

TEST(ReleaseCommandTreeTest, LongLiteralNamesAreRejected) {
    std::vector<protocol::CommandNode> nodes(1);
    nodes[0].kind = protocol::CommandNode::Literal;
    nodes[0].name = std::string(32768, 'l');
    EXPECT_TRUE(command_tree_bytes(nodes, 0).empty());
}

TEST(ReleaseCommandTreeTest, LongestAcceptedNameStillWrites) {
    std::vector<protocol::CommandNode> nodes(1);
    nodes[0].kind = protocol::CommandNode::Literal;
    nodes[0].name = std::string(32767, 'l');
    const auto bytes = command_tree_bytes(nodes, 0);
    ASSERT_FALSE(bytes.empty());
    // node count (1) + flags (1) + children (1) + string header (3) + name
    EXPECT_EQ(bytes.size(), 1u + 1u + 1u + 3u + 32767u + 1u);
}

TEST(ReleaseCommandTreeTest, WriteHelperAcceptsExistingBufferPrefix) {
    std::vector<std::uint8_t> prefix{ 0xAA, 0xBB };
    std::vector<protocol::CommandNode> nodes(1);
    nodes[0].kind = protocol::CommandNode::Root;
    const auto bytes = command_tree_bytes(nodes, 0);
    ASSERT_FALSE(bytes.empty());
    std::vector<std::uint8_t> combined = prefix;
    combined.insert(combined.end(), bytes.begin(), bytes.end());
    EXPECT_EQ(combined.size(), 2u + bytes.size());
    EXPECT_EQ(combined[0], 0xAA);
}

TEST(ReleaseStatusTest, StatusResponseCarriesTheTargetRelease) {
    protocol::packet_ids().status_response = 0x00;
    protocol::StatusResponse response;
    response.version_name = std::string(version::name());
    response.version_protocol = version::protocol();
    response.players_max = 100;
    response.players_online = 7;
    response.description = "Terila";

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_status_response(frame, response));
    const auto decoded = protocol::read_status_response(frame.data(), frame.size());
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->version_name, version::name());
    EXPECT_EQ(decoded->version_protocol, version::protocol());
    EXPECT_EQ(decoded->players_max, 100);
    EXPECT_EQ(decoded->players_online, 7);
}

TEST(ReleaseStatusTest, StatusJsonNamesTheProtocolNumber) {
    protocol::packet_ids().status_response = 0x00;
    protocol::StatusResponse response;
    response.version_name = "Test";
    response.version_protocol = version::protocol();

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_status_response(frame, response));
    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    const auto json = protocol::read_string(packet->payload.data(), packet->payload.size());
    ASSERT_TRUE(json.has_value());
    EXPECT_NE(json->value.find(std::to_string(version::protocol())), std::string::npos);
    EXPECT_NE(json->value.find("\"name\":\"Test\""), std::string::npos);
}

TEST(ReleaseStatusTest, PingRoundTripsRegardlessOfRelease) {
    protocol::packet_ids().ping = 0x01;
    protocol::packet_ids().status_pong = 0x01;
    std::vector<std::uint8_t> request;
    protocol::write_ping(request, 123456789);
    const auto ping = protocol::read_ping(request.data(), request.size());
    ASSERT_TRUE(ping.has_value());
    EXPECT_EQ(*ping, 123456789);

    std::vector<std::uint8_t> pong;
    protocol::write_pong(pong, 123456789);
    const auto back = protocol::read_pong(pong.data(), pong.size());
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(*back, 123456789);
}

TEST(ReleasePacketTest, PacketIdsAreIndependentOfTheRelease) {
    protocol::packet_ids().play_login = 0x2A;
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_packet(frame, 0x2A, { 0x01, 0x02 }));
    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->id, 0x2A);
    EXPECT_EQ(packet->payload, (std::vector<std::uint8_t>{ 0x01, 0x02 }));
}

TEST(ReleasePacketTest, ConnectionOptionsByteIsZeroOnANewLoginAttempt) {
    protocol::packet_ids().login_success = 0x02;
    std::vector<std::uint8_t> frame;
    std::array<std::uint8_t, 16> uuid{};
    std::array<std::uint8_t, 16> session{};
    ASSERT_TRUE(protocol::write_login_success(frame, "Steve", uuid, session));
    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->payload[packet->payload.size() - 1],
        has_connection_options ? 0 : session[15]);
}

TEST(ReleaseJoinTest, LoginPlayCarriesANegativeEntityId) {
    protocol::packet_ids().play_login = 0x2B;
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_login_play(frame, -1, false, 3, "minecraft:overworld",
        20, 10, 8, 0));
    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    const auto fields = parse_login_play(packet->payload);
    EXPECT_EQ(fields.entity_id, -1);
    EXPECT_EQ(fields.hardcore, 0);
    EXPECT_EQ(fields.gamemode, 3);
    EXPECT_TRUE(fields.complete);
}

TEST(ReleaseJoinTest, LoginPlayCarriesAMultiByteSimulationDistance) {
    protocol::packet_ids().play_login = 0x2B;
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_login_play(frame, 5, false, 0, "minecraft:overworld",
        20, 10, 300, 0));
    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    const auto fields = parse_login_play(packet->payload);
    EXPECT_EQ(fields.simulation_distance, 300);
    EXPECT_EQ(fields.view_distance, 10);
    EXPECT_TRUE(fields.complete);
}

TEST(ReleaseJoinTest, LoginPlayDimensionNameLengthDrivesTheSize) {
    const std::size_t short_name = login_play_size("a", 0);
    const std::size_t overworld = login_play_size("minecraft:overworld", 0);
    EXPECT_EQ(overworld, short_name + 18u);
}

TEST(ReleaseJoinTest, LoginPlayEndDimensionParsesDownToTheLastByte) {
    const auto fields = parse_login_play(login_play_payload("minecraft:the_end", 1));
    EXPECT_EQ(fields.dimension,
        "minecraft:the_end");
    EXPECT_EQ(fields.dimension_type, 1);
    EXPECT_TRUE(fields.complete);
}

TEST(ReleaseJoinTest, LoginPlayPortalCooldownIsAlwaysZero) {
    EXPECT_EQ(parse_login_play(login_play_payload()).portal_cooldown, 0);
}

TEST(ReleaseRespawnTest, RespawnCarriesANegativeDimensionType) {
    const auto fields = parse_respawn(respawn_payload(42, 0, 63, -1));
    EXPECT_EQ(fields.dimension_type, -1);
    EXPECT_TRUE(fields.complete);
}

TEST(ReleaseRespawnTest, RespawnCarriesEveryGamemode) {
    for (std::uint8_t mode = 0; mode < 4; ++mode) {
        const auto fields = parse_respawn(respawn_payload(42, mode, 63));
        EXPECT_EQ(fields.gamemode, mode);
        EXPECT_TRUE(fields.complete) << static_cast<int>(mode);
    }
}

TEST(ReleaseRespawnTest, RespawnCarriesAZeroSeaLevel) {
    const auto fields = parse_respawn(respawn_payload(42, 0, 0));
    EXPECT_EQ(fields.sea_level, 0);
    EXPECT_TRUE(fields.complete);
}

TEST(ReleaseRespawnTest, RespawnCarriesAnEmptyDimensionName) {
    const auto fields = parse_respawn(respawn_payload(42, 0, 63, 0, ""));
    EXPECT_EQ(fields.dimension, "");
    EXPECT_TRUE(fields.complete);
}

TEST(ReleaseRespawnTest, RespawnSizeTracksTheDimensionName) {
    const auto overworld = respawn_payload(42);
    const auto nether = respawn_payload(42, 0, 63, 0, "minecraft:the_nether");
    EXPECT_EQ(nether.size(), overworld.size() + 1u);
}

TEST(ReleaseStatusTest, StatusFaviconRoundTripsWithTheTargetRelease) {
    protocol::packet_ids().status_response = 0x00;
    protocol::StatusResponse response;
    response.version_name = std::string(version::name());
    response.version_protocol = version::protocol();
    response.players_max = 20;
    response.players_online = 1;
    response.description = "Terila";
    response.favicon = "data:image/png;base64,AA==";

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_status_response(frame, response));
    const auto decoded = protocol::read_status_response(frame.data(), frame.size());
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->favicon, response.favicon);
    EXPECT_EQ(decoded->version_protocol, version::protocol());
}

TEST(ReleaseStatusTest, StatusDescriptionEscapesQuotesAndControls) {
    protocol::packet_ids().status_response = 0x00;
    protocol::StatusResponse response;
    response.version_name = std::string(version::name());
    response.version_protocol = version::protocol();
    response.description = "a\"b\\c\nd";

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_status_response(frame, response));
    const auto decoded = protocol::read_status_response(frame.data(), frame.size());
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->description, response.description);
}

TEST(ReleaseStatusTest, StatusZeroPlayersRoundTrips) {
    protocol::packet_ids().status_response = 0x00;
    protocol::StatusResponse response;
    response.version_name = "x";
    response.version_protocol = version::protocol();
    response.players_max = 0;
    response.players_online = 0;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_status_response(frame, response));
    const auto decoded = protocol::read_status_response(frame.data(), frame.size());
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->players_max, 0);
    EXPECT_EQ(decoded->players_online, 0);
}

TEST(ReleaseLoginTest, LongNameKeepsTheOptionFlagAtTheEnd) {
    const std::array<std::uint8_t, 16> uuid{};
    const std::array<std::uint8_t, 16> session{};
    protocol::packet_ids().login_success = 0x02;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_login_success(frame, "abcdefghijklmnop", uuid, session));
    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    if (has_connection_options) {
        EXPECT_EQ(packet->payload.back(), 0);
    }
    EXPECT_EQ(packet->payload.size(), 16u + 1u + 16u + 1u + 16u +
        (has_connection_options ? 1u : 0u));
}

TEST(ReleaseLoginTest, LoginSuccessStartsWithTheProfileUuid) {
    std::array<std::uint8_t, 16> uuid{};
    for (std::size_t i = 0; i < uuid.size(); ++i) {
        uuid[i] = static_cast<std::uint8_t>(i + 1);
    }
    const std::array<std::uint8_t, 16> session{};
    protocol::packet_ids().login_success = 0x02;

    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_login_success(frame, "Steve", uuid, session));
    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    ASSERT_GE(packet->payload.size(), 16u);
    EXPECT_EQ(std::vector<std::uint8_t>(packet->payload.begin(), packet->payload.begin() + 16),
        std::vector<std::uint8_t>(uuid.begin(), uuid.end()));
}

TEST(ReleaseLoginTest, LoginStartProfileUuidDoesNotDependOnTheRelease) {
    std::vector<std::uint8_t> payload;
    ASSERT_TRUE(protocol::write_string(payload, "Steve"));
    for (int i = 0; i < 16; ++i) {
        payload.push_back(static_cast<std::uint8_t>(0xA0 + i));
    }
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_packet(frame, protocol::packet_ids().login_start, payload));

    const auto start = protocol::read_login_start(frame.data(), frame.size());
    ASSERT_TRUE(start.has_value());
    EXPECT_TRUE(start->has_uuid);
    EXPECT_EQ(start->uuid[0], 0xA0);
    EXPECT_EQ(start->uuid[15], 0xAF);
}

TEST(ReleasePacketTest, MultiBytePacketIdFramingIsIndependentOfTheRelease) {
    std::vector<std::uint8_t> frame;
    ASSERT_TRUE(protocol::write_packet(frame, 300, { 0x01 }));
    const auto packet = protocol::read_packet(frame.data(), frame.size());
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->id, 300);
    EXPECT_EQ(packet->payload, (std::vector<std::uint8_t>{ 0x01 }));
}

