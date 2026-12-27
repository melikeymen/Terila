#include "version/features.hpp"
#include "version/mc_version.hpp"

#include <gtest/gtest.h>

namespace {

    // Flags are macros, so the answer is read once here and asserted as a value.
#ifdef TERILA_HAS_CHUNK_BATCH
    constexpr bool has_chunk_batch = true;
#else
    constexpr bool has_chunk_batch = false;
#endif

#ifdef TERILA_HAS_REGISTRY_DATA_PACKET
    constexpr bool has_registry_data_packet = true;
#else
    constexpr bool has_registry_data_packet = false;
#endif

#ifdef TERILA_HAS_CONNECTION_OPTIONS
    constexpr bool has_connection_options = true;
#else
    constexpr bool has_connection_options = false;
#endif

}

TEST(Version, code_orders_like_a_version) {
    EXPECT_LT(TERILA_MC_CODE(26, 3, 0), TERILA_MC_CODE(26, 10, 0));
    EXPECT_LT(TERILA_MC_CODE(26, 10, 0), TERILA_MC_CODE(27, 0, 0));
    EXPECT_EQ(TERILA_MC_CODE(26, 3, 0), 260300);
    EXPECT_EQ(TERILA_MC_CODE(26, 4, 0), 260400);
    EXPECT_LT(TERILA_MC_CODE(26, 4, 0), TERILA_MC_CODE(26, 4, 1));
    EXPECT_LT(TERILA_MC_CODE(26, 4, 1), TERILA_MC_CODE(26, 4, 2));
    EXPECT_LT(TERILA_MC_CODE(26, 4, 1), TERILA_MC_CODE(26, 5, 0));
}

TEST(Version, floor_is_26_3) {
    EXPECT_EQ(TERILA_MC_FLOOR, TERILA_MC_CODE(26, 3, 0));
    EXPECT_GE(TERILA_MC_TARGET, TERILA_MC_FLOOR);
}

TEST(Version, table_starts_at_the_floor_and_is_sorted) {
    constexpr auto count = terila::version::row_count;
    ASSERT_GT(count, 0u);
    EXPECT_EQ(terila::version::table[0].code, TERILA_MC_FLOOR);

    for (std::size_t i = 1; i < count; ++i) {
        EXPECT_LT(terila::version::table[i - 1].code, terila::version::table[i].code)
            << "row " << i << " is not newer than the one before it";
    }
}

TEST(Version, table_has_the_26_4_1_patch_row) {
    bool found = false;
    for (std::size_t i = 0; i < terila::version::row_count; ++i) {
        const auto& row = terila::version::table[i];
        if (row.code != TERILA_MC_CODE(26, 4, 1)) {
            continue;
        }
        found = true;
        EXPECT_EQ(row.name, "26.4.1");
        EXPECT_EQ(row.number, 779);
        EXPECT_EQ(row.data_version, 5141);
        EXPECT_EQ(row.known_packs, "26.4.1");
    }
    EXPECT_TRUE(found);
}

TEST(Version, target_row_describes_the_compiled_protocol) {
    EXPECT_EQ(terila::version::target.code, TERILA_MC_TARGET);
    EXPECT_FALSE(terila::version::name().empty());
    EXPECT_FALSE(terila::version::known_packs().empty());
    EXPECT_GT(terila::version::protocol(), 0);
    EXPECT_GT(terila::version::data_version(), 0);
    EXPECT_NE(terila::version::label().find(terila::version::name()), std::string::npos);
}

TEST(Version, a_dump_from_another_protocol_is_a_mismatch) {
    EXPECT_TRUE(terila::version::matches_source(terila::version::protocol()));
    EXPECT_TRUE(terila::version::matches_source(-1));
    EXPECT_FALSE(terila::version::matches_source(terila::version::protocol() + 1));
}

TEST(Version, the_floor_keeps_its_features) {
    EXPECT_TRUE(has_chunk_batch);
    EXPECT_TRUE(has_registry_data_packet);
}

// 26.4 names the connection options in the login finished packet; the flag is set for it and
// stays set for every later release.
TEST(Version, connection_options_follow_the_target) {
    EXPECT_EQ(has_connection_options, TERILA_MC_AT_LEAST(26, 4, 0));
}

TEST(Version, every_row_has_a_unique_code) {
    for (std::size_t i = 0; i < terila::version::row_count; ++i) {
        for (std::size_t j = i + 1; j < terila::version::row_count; ++j) {
            EXPECT_NE(terila::version::table[i].code, terila::version::table[j].code);
        }
    }
}

TEST(Version, rows_name_themselves_and_their_known_packs) {
    for (std::size_t i = 0; i < terila::version::row_count; ++i) {
        const auto& row = terila::version::table[i];
        EXPECT_FALSE(row.name.empty());
        EXPECT_EQ(row.name, row.known_packs);
        EXPECT_GT(row.number, 0);
        EXPECT_GT(row.data_version, 0);
    }
}

TEST(Version, protocol_numbers_are_ordered_like_the_codes) {
    for (std::size_t i = 1; i < terila::version::row_count; ++i) {
        EXPECT_LT(terila::version::table[i - 1].number, terila::version::table[i].number);
        EXPECT_LT(terila::version::table[i - 1].data_version, terila::version::table[i].data_version);
    }
}

TEST(Version, target_matches_its_own_protocol_only) {
    EXPECT_TRUE(terila::version::matches_source(terila::version::protocol()));
    EXPECT_FALSE(terila::version::matches_source(terila::version::protocol() + 1));
    EXPECT_FALSE(terila::version::matches_source(terila::version::protocol() - 1));
}

TEST(Version, target_index_stays_inside_the_table) {
    EXPECT_LT(terila::version::target_index, terila::version::row_count);
    EXPECT_EQ(terila::version::table[terila::version::target_index].code, TERILA_MC_TARGET);
}

TEST(Version, at_least_and_is_agree_on_the_target) {
    EXPECT_TRUE(TERILA_MC_AT_LEAST(26, 3, 0));
    EXPECT_EQ(TERILA_MC_IS(26, 4, 1), TERILA_MC_TARGET == TERILA_MC_CODE(26, 4, 1));
    EXPECT_EQ(TERILA_MC_IS(26, 4, 0), TERILA_MC_TARGET == TERILA_MC_CODE(26, 4, 0));
    EXPECT_EQ(TERILA_MC_IS(26, 3, 0), TERILA_MC_TARGET == TERILA_MC_CODE(26, 3, 0));
}
