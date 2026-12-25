#include <gtest/gtest.h>

#include "world/villages.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <random>

namespace world = terila::world;

namespace {

    // The scan only looks at block state ids, so a test needs no registries: three
    // invented ids stand in for a bed, a bell and a blast furnace.
    constexpr std::int32_t kAir = 0;
    constexpr std::int32_t kBed = 100;
    constexpr std::int32_t kBell = 101;
    constexpr std::int32_t kBlastFurnace = 102;

    void configure(terila::world::VillageBook& book) {
        book.clear();
        book.configure({ kBed }, { { kBlastFurnace, "minecraft:armorer" } }, { kBell });
    }

    // A chunk whose one section carries the given states at the given local indices.
    // The index layout is the wire one: x in bits 0-3, z in 4-7, y in 8-11.
    world::Chunk chunk_with(std::int32_t cx, std::int32_t cz,
        const std::vector<std::pair<int, std::int32_t>>& cells) {
        world::Chunk chunk;
        chunk.x = cx;
        chunk.z = cz;
        chunk.min_y = -64;
        chunk.section_count = 24;
        chunk.sections.resize(24);

        // Everything lives in section 4: local y 0-15 maps to world y 0-15.
        auto& section = chunk.sections[4];
        section.block_bits = 4;
        section.block_palette = { kAir, kBed, kBell, kBlastFurnace };
        section.block_states.assign(4096, 0);
        for (const auto& [index, state] : cells) {
            section.block_states[static_cast<std::size_t>(index)] =
                static_cast<std::int32_t>(
                    std::find(section.block_palette.begin(), section.block_palette.end(),
                        state) - section.block_palette.begin());
        }
        return chunk;
    }

    int index_of(int x, int y, int z) {
        return (y * 16 + z) * 16 + x;
    }

    std::array<std::uint8_t, 16> uuid_of(int seed) {
        std::array<std::uint8_t, 16> uuid{};
        for (int i = 0; i < 16; ++i) {
            uuid[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(seed + i);
        }
        return uuid;
    }

} // namespace

TEST(VillageBook, AChunkWithPoiBlocksFormsAVillageWithMeetingPointAndHomes) {
    auto& book = world::VillageBook::shared();
    configure(book);

    // Bed at (2, 4, 3), bell at (6, 4, 3), blast furnace at (10, 4, 3) — all inside
    // chunk (0, 0), local section 4.
    book.note_chunk(chunk_with(0, 0, {
        { index_of(2, 4, 3), kBed },
        { index_of(6, 4, 3), kBell },
        { index_of(10, 4, 3), kBlastFurnace },
    }));

    ASSERT_EQ(book.village_count(), 1u);
    const auto village = book.village_near(5.0, 3.0, 200.0);
    ASSERT_TRUE(village.has_value());
    EXPECT_TRUE(village->has_meeting_point);
    EXPECT_EQ(village->meeting.x, 6);
    EXPECT_EQ(village->meeting.y, 4);
    EXPECT_EQ(village->meeting.z, 3);
    EXPECT_EQ(village->beds.size(), 1u);
    EXPECT_EQ(village->beds.front().x, 2);
    EXPECT_EQ(village->beds.front().y, 4);
    EXPECT_EQ(village->beds.front().z, 3);
    ASSERT_EQ(village->job_sites.size(), 1u);
    EXPECT_EQ(village->job_sites.front().profession, "minecraft:armorer");
    EXPECT_FALSE(village->job_sites.front().claimed);
}

TEST(VillageBook, AClaimedJobSiteBlocksTheNextClaimant) {
    auto& book = world::VillageBook::shared();
    configure(book);

    book.note_chunk(chunk_with(0, 0, {
        { index_of(2, 4, 3), kBed },
        { index_of(10, 4, 3), kBlastFurnace },
    }));
    const auto village = book.village_near(5.0, 3.0, 200.0);
    ASSERT_TRUE(village.has_value());

    const auto first = book.claim_job_site(village->id, 2.0, 3.0, uuid_of(1));
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->profession, "minecraft:armorer");

    // The site is taken now: a second villager finds nothing to claim.
    EXPECT_FALSE(book.claim_job_site(village->id, 9.0, 3.0, uuid_of(2)).has_value());

    // The owner dying frees it again.
    book.release_claims(uuid_of(1));
    const auto again = book.claim_job_site(village->id, 9.0, 3.0, uuid_of(2));
    ASSERT_TRUE(again.has_value());
    EXPECT_EQ(again->profession, "minecraft:armorer");
}

TEST(VillageBook, BedsAreClaimedAsHomesAndFreedOnRelease) {
    auto& book = world::VillageBook::shared();
    configure(book);

    book.note_chunk(chunk_with(0, 0, {
        { index_of(2, 4, 3), kBed },
        { index_of(4, 4, 3), kBed },
        { index_of(6, 4, 3), kBell },
    }));
    const auto village = book.village_near(4.0, 3.0, 200.0);
    ASSERT_TRUE(village.has_value());
    EXPECT_EQ(village->beds.size(), 2u);

    // Two villagers each take a different bed; a third finds none left.
    const auto first = book.claim_bed(village->id, 0.0, 0.0, uuid_of(1));
    const auto second = book.claim_bed(village->id, 8.0, 8.0, uuid_of(2));
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->x, second->x);
    EXPECT_FALSE(book.claim_bed(village->id, 4.0, 3.0, uuid_of(3)).has_value());

    book.release_claims(uuid_of(1));
    EXPECT_TRUE(book.claim_bed(village->id, 4.0, 3.0, uuid_of(3)).has_value());
}

TEST(VillageBook, VillagesSaveAndLoadWithTheirPointsOfInterest) {
    auto& book = world::VillageBook::shared();
    configure(book);

    book.note_chunk(chunk_with(0, 0, {
        { index_of(2, 4, 3), kBed },
        { index_of(4, 4, 3), kBed },
        { index_of(6, 4, 3), kBell },
        { index_of(10, 4, 3), kBlastFurnace },
    }));
    const auto village = book.village_near(5.0, 3.0, 200.0);
    ASSERT_TRUE(village.has_value());
    ASSERT_TRUE(book.claim_job_site(village->id, 10.0, 3.0, uuid_of(7)).has_value());

    const auto file = std::filesystem::temp_directory_path() / "terila_village_book_test.nbt";
    ASSERT_TRUE(book.save(file));

    book.clear();
    book.load(file);
    std::filesystem::remove(file);

    const auto restored = book.village_near(5.0, 3.0, 200.0);
    ASSERT_TRUE(restored.has_value());
    EXPECT_EQ(restored->id, village->id);
    EXPECT_EQ(restored->beds.size(), 2u);
    EXPECT_TRUE(restored->has_meeting_point);
    ASSERT_EQ(restored->job_sites.size(), 1u);
    EXPECT_TRUE(restored->job_sites.front().claimed);

    // The claim survived the round trip: nobody else can take the furnace.
    EXPECT_FALSE(book.claim_job_site(restored->id, 1.0, 1.0, uuid_of(9)).has_value());
}

TEST(VillageBook, ReputationIsPerPlayerPerVillageAndSurvivesASave) {
    auto& book = world::VillageBook::shared();
    configure(book);

    book.note_chunk(chunk_with(0, 0, {
        { index_of(2, 4, 3), kBed },
        { index_of(6, 4, 3), kBell },
    }));
    const auto village = book.village_near(4.0, 3.0, 200.0);
    ASSERT_TRUE(village.has_value());

    // Nobody has a standing yet; trades move it per player.
    EXPECT_EQ(book.reputation(village->id, "steve"), 0);
    book.add_reputation(village->id, "steve", 30);
    book.add_reputation(village->id, "steve", -5);
    book.add_reputation(village->id, "alex", 12);
    EXPECT_EQ(book.reputation(village->id, "steve"), 25);
    EXPECT_EQ(book.reputation(village->id, "alex"), 12);

    // A village that does not exist keeps no standings.
    EXPECT_EQ(book.reputation(9999, "steve"), 0);
    book.add_reputation(9999, "steve", 10);
    EXPECT_EQ(book.reputation(9999, "steve"), 0);

    const auto file = std::filesystem::temp_directory_path() / "terila_village_rep_test.nbt";
    ASSERT_TRUE(book.save(file));
    book.clear();
    book.load(file);
    std::filesystem::remove(file);

    const auto restored = book.village_near(4.0, 3.0, 200.0);
    ASSERT_TRUE(restored.has_value());
    EXPECT_EQ(restored->id, village->id);
    EXPECT_EQ(book.reputation(restored->id, "steve"), 25);
    EXPECT_EQ(book.reputation(restored->id, "alex"), 12);
    EXPECT_EQ(book.reputation(restored->id, "carol"), 0);

    // Standing keeps moving after the reload.
    book.add_reputation(restored->id, "steve", 5);
    EXPECT_EQ(book.reputation(restored->id, "steve"), 30);
}

TEST(VillageBook, DistantPointsOfInterestFormSeparateVillages) {
    auto& book = world::VillageBook::shared();
    configure(book);

    // Chunk (0,0) holds a village around x=8; chunk (20,0) is 320 blocks east — far
    // beyond the link distance, so it must not merge.
    book.note_chunk(chunk_with(0, 0, {
        { index_of(8, 4, 3), kBed },
        { index_of(9, 4, 3), kBell },
    }));
    book.note_chunk(chunk_with(20, 0, {
        { index_of(8, 4, 3), kBed },
        { index_of(9, 4, 3), kBell },
    }));

    EXPECT_EQ(book.village_count(), 2u);
}
