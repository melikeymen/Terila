#include <gtest/gtest.h>
#include "world/chunk.hpp"
#include "world/chunk_encoder.hpp"
#include "world/chunk_decoder.hpp"
#include "world/flat_generator.hpp"
#include "world/worldgen/chunk_sections.hpp"
#include "version/mc_version.hpp"

#include <cstdint>
#include <optional>
#include <string_view>
#include <tuple>
#include <vector>

using namespace terila::world;

// Deliberately non-sequential IDs to catch accidental hardcoding in the generator.
static std::optional<std::int32_t> mock_block(std::string_view name) {
    if (name == "minecraft:air")         return 0;
    if (name == "minecraft:bedrock")     return 7;
    if (name == "minecraft:dirt")        return 13;
    if (name == "minecraft:grass_block") return 42;
    return std::nullopt;
}

static std::optional<std::int32_t> mock_biome(std::string_view name) {
    if (name == "minecraft:plains") return 999;
    return std::nullopt;
}

static Chunk build_flat(std::int32_t cx, std::int32_t cz) {
    flat::FlatSpec spec;
    auto opt = flat::generate(cx, cz, spec, mock_block, mock_biome);
    if (!opt) throw std::runtime_error("flat::generate failed in test");
    return *opt;
}

TEST(ChunkDecoderTest, FlatChunkRoundTrip) {
    auto chunk = build_flat(0, 0);
    auto wire1 = encode::encode(chunk);

    auto decoded = decode::decode(wire1.data(), wire1.size(), 24);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->x, 0);
    EXPECT_EQ(decoded->z, 0);
    EXPECT_EQ(decoded->sections.size(), chunk.sections.size());
    EXPECT_EQ(decoded->heightmaps.size(), chunk.heightmaps.size());

    auto wire2 = encode::encode(*decoded);
    EXPECT_EQ(wire1, wire2);
}

TEST(ChunkDecoderTest, FlatChunkBottomSection) {
    auto chunk = build_flat(5, 7);
    auto wire = encode::encode(chunk);
    auto decoded = decode::decode(wire.data(), wire.size(), 24);

    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->x, 5);
    EXPECT_EQ(decoded->z, 7);
    ASSERT_FALSE(decoded->sections.empty());

    const auto& bottom = decoded->sections[0];
    // palette indices: 0=air, 1=bedrock, 2=dirt, 3=grass (matches mock)
    EXPECT_EQ(bottom.block_states[0 * 256 + 0 * 16 + 0], 1);  // y=0 bedrock
    EXPECT_EQ(bottom.block_states[1 * 256 + 0 * 16 + 0], 2);  // y=1 dirt
    EXPECT_EQ(bottom.block_states[3 * 256 + 0 * 16 + 0], 2);  // y=3 dirt
    EXPECT_EQ(bottom.block_states[4 * 256 + 0 * 16 + 0], 3);  // y=4 grass
    EXPECT_EQ(bottom.block_states[5 * 256 + 0 * 16 + 0], 0);  // y=5 air

    // palette preserves real IDs (7=bedrock, 13=dirt, 42=grass)
    ASSERT_EQ(bottom.block_palette.size(), 4u);
    EXPECT_EQ(bottom.block_palette[0], 0);   // air
    EXPECT_EQ(bottom.block_palette[1], 7);   // bedrock
    EXPECT_EQ(bottom.block_palette[2], 13);  // dirt
    EXPECT_EQ(bottom.block_palette[3], 42);  // grass
}

TEST(ChunkDecoderTest, BiomeIdFlowsThrough) {
    auto chunk = build_flat(0, 0);
    auto wire = encode::encode(chunk);
    auto decoded = decode::decode(wire.data(), wire.size(), 24);

    ASSERT_TRUE(decoded.has_value());
    for (const auto& sec : decoded->sections) {
        ASSERT_EQ(sec.biome_palette.size(), 1u);
        EXPECT_EQ(sec.biome_palette[0], 999);  // mock plains id
    }
}

TEST(ChunkDecoderTest, HeightmapsPreserved) {
    auto chunk = build_flat(0, 0);
    auto wire = encode::encode(chunk);
    auto decoded = decode::decode(wire.data(), wire.size(), 24);

    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->heightmaps.size(), 3u);
    EXPECT_EQ(decoded->heightmaps[0].type_id, 1);
    // 256 columns x 9 bits = 2304 bits = 36 longs.
    EXPECT_EQ(decoded->heightmaps[0].longs.size(), 36u);
    // Every column stores the first air block above the grass, relative to min_y.
    const std::uint64_t first_column =
        static_cast<std::uint64_t>(decoded->heightmaps[0].longs[0]) & 0x1FFu;
    EXPECT_EQ(first_column, 5u);
    EXPECT_EQ(decoded->heightmaps[1].type_id, 4);
    EXPECT_EQ(decoded->heightmaps[2].type_id, 5);
}

TEST(ChunkDecoderTest, TruncatedDataDoesNotCrash) {
    auto chunk = build_flat(0, 0);
    auto wire = encode::encode(chunk);
    auto decoded = decode::decode(wire.data(), wire.size() / 2, 24);
    (void)decoded;  // may fail — that's fine, just must not crash
}
TEST(ChunkDecoderTest, ValidatesTheWireLayout) {
    auto chunk = build_flat(0, 0);
    auto wire = encode::encode(chunk);
    EXPECT_TRUE(decode::validates_wire(wire.data(), wire.size(), 24));
    EXPECT_FALSE(decode::validates_wire(wire.data(), wire.size() / 2, 24));
}

TEST(ChunkDecoderTest, MultiBiomeSectionRoundTrips) {
    // The biome container is 16x16x16 on 26.4 and 4x4x4 on 26.3; the wire has to
    // carry whichever cell count the target packs.
    constexpr int cells = TERILA_MC_AT_LEAST(26, 4, 0) ? 4096 : 64;
    Chunk c;
    c.x = 0;
    c.z = 0;
    c.section_count = 1;
    c.sections.resize(1);
    ChunkSection& sec = c.sections[0];
    sec.block_bits = 0;
    sec.block_palette = { 0 };
    sec.block_states.assign(4096, 0);
    sec.biome_bits = 2;
    sec.biome_palette = { 10, 20, 30 };
    sec.biome_states.resize(static_cast<std::size_t>(cells));
    for (int i = 0; i < cells; ++i) {
        sec.biome_states[static_cast<std::size_t>(i)] = i % 3;
    }

    auto wire = encode::encode(c);
    auto decoded = decode::decode(wire.data(), wire.size(), 1);

    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->sections.size(), 1u);
    const ChunkSection& back = decoded->sections[0];
    EXPECT_EQ(back.biome_bits, 2);
    ASSERT_EQ(back.biome_palette, (std::vector<std::int32_t>{ 10, 20, 30 }));
    ASSERT_EQ(back.biome_states.size(), static_cast<std::size_t>(cells));
    for (int i = 0; i < cells; ++i) {
        EXPECT_EQ(back.biome_states[static_cast<std::size_t>(i)], i % 3);
    }
}

namespace {

    std::vector<std::uint8_t> pack_long_be(std::uint64_t value) {
        std::vector<std::uint8_t> out;
        for (int b = 7; b >= 0; --b) {
            out.push_back(static_cast<std::uint8_t>((value >> (b * 8)) & 0xFF));
        }
        return out;
    }

    std::vector<std::uint8_t> direct_container(std::uint8_t marker, int bits,
        int entry_count, const std::vector<std::int32_t>& values) {
        std::vector<std::uint8_t> out{ marker };
        const int per_long = 64 / bits;
        const int long_count = (entry_count + per_long - 1) / per_long;
        const std::uint64_t mask = (1ull << bits) - 1;
        for (int li = 0; li < long_count; ++li) {
            std::uint64_t word = 0;
            for (int slot = 0; slot < per_long; ++slot) {
                const int index = li * per_long + slot;
                if (index >= entry_count) {
                    break;
                }
                const auto value = static_cast<std::uint64_t>(
                    index < static_cast<int>(values.size()) ? values[static_cast<std::size_t>(index)] : 0);
                word |= (value & mask) << (slot * bits);
            }
            const auto bytes = pack_long_be(word);
            out.insert(out.end(), bytes.begin(), bytes.end());
        }
        return out;
    }

} // namespace

TEST(ChunkDecoderTest, SingleBiomeSectionMatchesTheReleaseCellCount) {
    Chunk c;
    c.section_count = 1;
    c.sections.resize(1);
    ChunkSection& sec = c.sections[0];
    sec.block_bits = 0;
    sec.block_palette = { 0 };
    sec.biome_bits = 0;
    sec.biome_palette = { 7 };

    const auto wire = encode::encode(c);
    const auto decoded = decode::decode(wire.data(), wire.size(), 1);
    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->sections.size(), 1u);
    const auto& back = decoded->sections[0];
    EXPECT_EQ(back.biome_bits, 0);
    ASSERT_EQ(back.biome_palette.size(), 1u);
    EXPECT_EQ(back.biome_palette[0], 7);
    const std::size_t cells = TERILA_MC_AT_LEAST(26, 4, 0) ? 4096u : 64u;
    EXPECT_EQ(back.biome_states.size(), cells);
}

TEST(ChunkDecoderTest, TwoBiomeSectionRoundTripsEveryCell) {
    const int cells = TERILA_MC_AT_LEAST(26, 4, 0) ? 4096 : 64;
    Chunk c;
    c.section_count = 1;
    c.sections.resize(1);
    ChunkSection& sec = c.sections[0];
    sec.block_bits = 0;
    sec.block_palette = { 0 };
    sec.biome_bits = 1;
    sec.biome_palette = { 5, 6 };
    sec.biome_states.resize(static_cast<std::size_t>(cells));
    for (int i = 0; i < cells; ++i) {
        sec.biome_states[static_cast<std::size_t>(i)] = i & 1;
    }

    const auto wire = encode::encode(c);
    const auto decoded = decode::decode(wire.data(), wire.size(), 1);
    ASSERT_TRUE(decoded.has_value());
    const auto& back = decoded->sections[0];
    EXPECT_EQ(back.biome_bits, 1);
    EXPECT_EQ(back.biome_palette, (std::vector<std::int32_t>{ 5, 6 }));
    ASSERT_EQ(back.biome_states.size(), static_cast<std::size_t>(cells));
    for (int i = 0; i < cells; ++i) {
        EXPECT_EQ(back.biome_states[static_cast<std::size_t>(i)], i & 1) << i;
    }
}

TEST(ChunkDecoderTest, DirectBlockPaletteMarkerIsSixteenBits) {
    std::vector<std::uint8_t> out;
    encode::detail::encode_palette_container(out, 9, {}, { 1, 2, 3, 4 }, 4, 9, 16);
    ASSERT_EQ(out.size(), 1u + 8u);
    EXPECT_EQ(out[0], 16);
    EXPECT_EQ(out[1], 0x00);
    EXPECT_EQ(out[2], 0x04);
    EXPECT_EQ(out[3], 0x00);
    EXPECT_EQ(out[4], 0x03);
    EXPECT_EQ(out[5], 0x00);
    EXPECT_EQ(out[6], 0x02);
    EXPECT_EQ(out[7], 0x00);
    EXPECT_EQ(out[8], 0x01);
}

TEST(ChunkDecoderTest, SingleEntryContainerWritesMarkerAndValue) {
    std::vector<std::uint8_t> out;
    encode::detail::encode_palette_container(out, 0, { 300 }, {}, 4096, 9, 16);
    EXPECT_EQ(out, (std::vector<std::uint8_t>{ 0, 0xAC, 0x02 }));

    out.clear();
    encode::detail::encode_palette_container(out, 0, {}, {}, 64, 4, 7);
    EXPECT_EQ(out, (std::vector<std::uint8_t>{ 0, 0x00 }));
}

TEST(ChunkDecoderTest, IndirectContainerWritesPaletteThenPackedLongs) {
    std::vector<std::uint8_t> out;
    std::vector<std::int32_t> states(4096, 0);
    encode::detail::encode_palette_container(out, 4, { 10, 20 }, states, 4096, 9, 16);
    // marker, palette size, two palette values, then 4096 / 16 = 256 longs.
    EXPECT_EQ(out.size(), 1u + 1u + 2u + 256u * 8u);
    EXPECT_EQ(out[0], 4);
    EXPECT_EQ(out[1], 2);
    EXPECT_EQ(out[2], 10);
    EXPECT_EQ(out[3], 20);
}

TEST(ChunkDecoderTest, DirectBlockPaletteRoundTripsThroughAFullChunk) {
    Chunk c;
    c.section_count = 1;
    c.sections.resize(1);
    ChunkSection& sec = c.sections[0];
    sec.block_bits = 9;
    sec.block_palette.clear();
    sec.block_states.resize(4096);
    for (int i = 0; i < 4096; ++i) {
        sec.block_states[static_cast<std::size_t>(i)] = (i * 7) % 1000;
    }
    sec.biome_bits = 0;
    sec.biome_palette = { 1 };

    const auto wire = encode::encode(c);
    const auto decoded = decode::decode(wire.data(), wire.size(), 1);
    ASSERT_TRUE(decoded.has_value());
    const auto& back = decoded->sections[0];
    EXPECT_EQ(back.block_bits, 16);
    EXPECT_TRUE(back.block_palette.empty());
    ASSERT_EQ(back.block_states.size(), 4096u);
    for (int i = 0; i < 4096; ++i) {
        EXPECT_EQ(back.block_states[static_cast<std::size_t>(i)], (i * 7) % 1000) << i;
    }
}

TEST(ChunkDecoderTest, PaletteOfNineBiomesRoundTripsOn26_4) {
    if (!TERILA_MC_AT_LEAST(26, 4, 0)) {
        GTEST_SKIP() << "26.3 keeps one biome per four-block cell";
    }
    Chunk c;
    c.section_count = 1;
    c.sections.resize(1);
    ChunkSection& sec = c.sections[0];
    sec.block_bits = 0;
    sec.block_palette = { 0 };
    sec.biome_bits = 4;
    sec.biome_palette = { 10, 11, 12, 13, 14, 15, 16, 17, 18 };
    sec.biome_states.resize(4096);
    for (int i = 0; i < 4096; ++i) {
        sec.biome_states[static_cast<std::size_t>(i)] = i % 9;
    }

    const auto wire = encode::encode(c);
    const auto decoded = decode::decode(wire.data(), wire.size(), 1);
    ASSERT_TRUE(decoded.has_value());
    const auto& back = decoded->sections[0];
    EXPECT_EQ(back.biome_bits, 4);
    EXPECT_EQ(back.biome_palette.size(), 9u);
    ASSERT_EQ(back.biome_states.size(), 4096u);
    for (int i = 0; i < 4096; ++i) {
        EXPECT_EQ(back.biome_states[static_cast<std::size_t>(i)], i % 9) << i;
    }
}

TEST(ChunkDecoderTest, FourBitBiomesAreDirectOn26_3) {
    if (TERILA_MC_AT_LEAST(26, 4, 0)) {
        GTEST_SKIP() << "26.4 reads a four bit biome palette as indirect";
    }
    Chunk c;
    c.section_count = 1;
    c.sections.resize(1);
    ChunkSection& sec = c.sections[0];
    sec.block_bits = 0;
    sec.block_palette = { 0 };
    sec.biome_bits = 4;
    sec.biome_palette.clear();
    sec.biome_states.resize(64);
    for (int i = 0; i < 64; ++i) {
        sec.biome_states[static_cast<std::size_t>(i)] = 20 + i;
    }

    const auto wire = encode::encode(c);
    const auto decoded = decode::decode(wire.data(), wire.size(), 1);
    ASSERT_TRUE(decoded.has_value());
    const auto& back = decoded->sections[0];
    EXPECT_EQ(back.biome_bits, 7) << "the encoder marks a direct biome container seven bits";
    EXPECT_TRUE(back.biome_palette.empty());
    ASSERT_EQ(back.biome_states.size(), 64u);
    for (int i = 0; i < 64; ++i) {
        EXPECT_EQ(back.biome_states[static_cast<std::size_t>(i)], 20 + i) << i;
    }
}

TEST(ChunkDecoderTest, DecoderReadsADirectBlockContainer) {
    std::vector<std::int32_t> values(4096);
    for (int i = 0; i < 4096; ++i) {
        values[static_cast<std::size_t>(i)] = (i * 13) % 512;
    }
    const auto container = direct_container(16, 16, 4096, values);
    // The test packs at 16 bits per entry, so the container has 1024 longs.
    std::size_t pos = 0;
    std::uint8_t bits = 0;
    std::vector<std::int32_t> palette;
    std::vector<std::int32_t> states;
    ASSERT_TRUE(decode::detail::decode_palette_container(container.data(), container.size(), pos,
        4096, 9, bits, palette, states));
    EXPECT_EQ(bits, 16);
    EXPECT_TRUE(palette.empty());
    ASSERT_EQ(states.size(), 4096u);
    for (int i = 0; i < 4096; ++i) {
        EXPECT_EQ(states[static_cast<std::size_t>(i)], values[static_cast<std::size_t>(i)]) << i;
    }
    EXPECT_EQ(pos, container.size());
}

TEST(ChunkDecoderTest, DecoderReadsADirectBiomeContainer) {
    std::vector<std::int32_t> values(16);
    for (int i = 0; i < 16; ++i) {
        values[static_cast<std::size_t>(i)] = i * 3;
    }
    const auto container = direct_container(9, 9, 16, values);
    std::size_t pos = 0;
    std::uint8_t bits = 0;
    std::vector<std::int32_t> palette;
    std::vector<std::int32_t> states;
    ASSERT_TRUE(decode::detail::decode_palette_container(container.data(), container.size(), pos,
        16, 9, bits, palette, states));
    EXPECT_EQ(bits, 9);
    EXPECT_TRUE(palette.empty());
    ASSERT_EQ(states.size(), 16u);
    for (int i = 0; i < 16; ++i) {
        EXPECT_EQ(states[static_cast<std::size_t>(i)], i * 3) << i;
    }
}

TEST(ChunkDecoderTest, DecoderRejectsAWidthAboveThirtyTwo) {
    std::vector<std::uint8_t> container{ 33, 0, 0, 0, 0, 0, 0, 0, 0 };
    std::size_t pos = 0;
    std::uint8_t bits = 0;
    std::vector<std::int32_t> palette;
    std::vector<std::int32_t> states;
    EXPECT_FALSE(decode::detail::decode_palette_container(container.data(), container.size(),
        pos, 4096, 9, bits, palette, states));
}

TEST(ChunkDecoderTest, DecoderRejectsAnEmptyContainer) {
    std::size_t pos = 0;
    std::uint8_t bits = 0;
    std::vector<std::int32_t> palette;
    std::vector<std::int32_t> states;
    EXPECT_FALSE(decode::detail::decode_palette_container(nullptr, 0, pos,
        4096, 9, bits, palette, states));

    const std::uint8_t empty[] = { 0x04 };
    EXPECT_FALSE(decode::detail::decode_palette_container(empty, sizeof(empty), pos,
        4096, 9, bits, palette, states));
}

TEST(ChunkDecoderTest, DecoderRejectsAPaletteLargerThanTheSection) {
    std::vector<std::uint8_t> container{ 4, 0xA0, 0x27 };   // varint 5024
    std::size_t pos = 0;
    std::uint8_t bits = 0;
    std::vector<std::int32_t> palette;
    std::vector<std::int32_t> states;
    EXPECT_FALSE(decode::detail::decode_palette_container(container.data(), container.size(),
        pos, 4096, 9, bits, palette, states));
}

TEST(ChunkDecoderTest, DecoderRejectsANegativePaletteCount) {
    std::vector<std::uint8_t> container{ 4, 0xFF, 0xFF, 0xFF, 0xFF, 0x0F };
    std::size_t pos = 0;
    std::uint8_t bits = 0;
    std::vector<std::int32_t> palette;
    std::vector<std::int32_t> states;
    EXPECT_FALSE(decode::detail::decode_palette_container(container.data(), container.size(),
        pos, 4096, 9, bits, palette, states));
}

TEST(ChunkDecoderTest, DecoderRejectsATruncatedDirectContainer) {
    auto container = direct_container(16, 16, 4096, {});
    container.pop_back();
    std::size_t pos = 0;
    std::uint8_t bits = 0;
    std::vector<std::int32_t> palette;
    std::vector<std::int32_t> states;
    EXPECT_FALSE(decode::detail::decode_palette_container(container.data(), container.size(),
        pos, 4096, 9, bits, palette, states));
}

TEST(ChunkDecoderTest, DecoderRejectsAnIndirectIndexOutsideThePalette) {
    // Marker 4, palette size 2 with values 10 and 20, then one long whose first index is 3.
    std::vector<std::uint8_t> container{ 4, 2, 10, 20 };
    const std::uint64_t word = 3;   // entry 0 reads as 3, but the palette has two entries
    const auto bytes = pack_long_be(word);
    container.insert(container.end(), bytes.begin(), bytes.end());
    std::size_t pos = 0;
    std::uint8_t bits = 0;
    std::vector<std::int32_t> palette;
    std::vector<std::int32_t> states;
    EXPECT_FALSE(decode::detail::decode_palette_container(container.data(), container.size(),
        pos, 16, 9, bits, palette, states));
}

TEST(ChunkDecoderTest, DecoderReadsASingleValueContainer) {
    const std::uint8_t container[] = { 0, 0x85, 0x02 };   // marker 0, varint 261
    std::size_t pos = 0;
    std::uint8_t bits = 0;
    std::vector<std::int32_t> palette;
    std::vector<std::int32_t> states;
    ASSERT_TRUE(decode::detail::decode_palette_container(container, sizeof(container), pos,
        16, 9, bits, palette, states));
    EXPECT_EQ(bits, 0);
    EXPECT_EQ(palette, (std::vector<std::int32_t>{ 261 }));
    EXPECT_EQ(states, std::vector<std::int32_t>(16, 0));
    EXPECT_EQ(pos, sizeof(container));
}

TEST(ChunkDecoderTest, DirectReadsAnIndirectMarkerAsPaletteBelowTheDirectWidth) {
    // On 26.4 a four-bit biome container is indirect. The same bytes read as direct on 26.3.
    const std::vector<std::uint8_t> container = direct_container(4, 4, 4, { 1, 2, 3, 4 });
    std::size_t pos = 0;
    std::uint8_t bits = 0;
    std::vector<std::int32_t> palette;
    std::vector<std::int32_t> states;
    if (TERILA_MC_AT_LEAST(26, 4, 0)) {
        // Marker 4 is indirect: the next byte is read as a palette count, then four entries.
        EXPECT_FALSE(decode::detail::decode_palette_container(container.data(),
            container.size(), pos, 4, 9, bits, palette, states));
    }
    else {
        ASSERT_TRUE(decode::detail::decode_palette_container(container.data(),
            container.size(), pos, 4, 4, bits, palette, states));
        EXPECT_EQ(bits, 4);
        EXPECT_TRUE(palette.empty());
        EXPECT_EQ(states, (std::vector<std::int32_t>{ 1, 2, 3, 4 }));
    }
}

TEST(ChunkSectionsTargetTest, BiomeCellCountFollowsTheTarget) {
    EXPECT_EQ(worldgen::kPerBlockBiomes, TERILA_MC_AT_LEAST(26, 4, 0));
    EXPECT_EQ(worldgen::kBiomeAxis, TERILA_MC_AT_LEAST(26, 4, 0) ? 16 : 4);
    EXPECT_EQ(worldgen::kBiomeCells, TERILA_MC_AT_LEAST(26, 4, 0) ? 4096 : 64);
    EXPECT_EQ(worldgen::kBiomeCells, worldgen::kBiomeAxis * worldgen::kBiomeAxis *
        worldgen::kBiomeAxis);
}

TEST(ChunkSectionsTargetTest, EmptyColumnWritesNoSections) {
    Chunk chunk;
    int calls = 0;
    worldgen::write_sections(chunk, {}, 0, 0, -64, 0, 0, 1,
        [&](int, int, int) { ++calls; return 0; });
    EXPECT_TRUE(chunk.sections.empty());
    EXPECT_EQ(calls, 0);
}

TEST(ChunkSectionsTargetTest, BiomesAreSampledPerBlockOn26_4) {
    if (!TERILA_MC_AT_LEAST(26, 4, 0)) {
        GTEST_SKIP() << "26.3 samples one biome per four-block cell";
    }
    Chunk chunk;
    const std::vector<std::int32_t> blocks(4096, 0);
    int calls = 0;
    std::vector<std::tuple<int, int, int>> positions;
    worldgen::write_sections(chunk, blocks, 16, -32, -64, 1, 0, 1,
        [&](int x, int y, int z) {
            ++calls;
            positions.emplace_back(x, y, z);
            return 3;
        });
    ASSERT_EQ(chunk.sections.size(), 1u);
    EXPECT_EQ(calls, 4096);
    EXPECT_EQ(std::get<0>(positions.front()), 16);
    EXPECT_EQ(std::get<1>(positions.front()), -64);
    EXPECT_EQ(std::get<2>(positions.front()), -32);
    EXPECT_EQ(std::get<0>(positions.back()), 31);
    EXPECT_EQ(std::get<1>(positions.back()), -49);
    EXPECT_EQ(std::get<2>(positions.back()), -17);
    const auto& sec = chunk.sections[0];
    EXPECT_EQ(sec.biome_bits, 0);
    EXPECT_EQ(sec.biome_palette, (std::vector<std::int32_t>{ 3 }));
    EXPECT_TRUE(sec.biome_states.empty()) << "one biome needs no index array";
}

TEST(ChunkSectionsTargetTest, BiomesAreSampledAtCellCentresOn26_3) {
    if (TERILA_MC_AT_LEAST(26, 4, 0)) {
        GTEST_SKIP() << "26.4 samples every block cell";
    }
    Chunk chunk;
    const std::vector<std::int32_t> blocks(4096, 0);
    int calls = 0;
    std::vector<std::tuple<int, int, int>> positions;
    worldgen::write_sections(chunk, blocks, 16, -32, -64, 1, 0, 1,
        [&](int x, int y, int z) {
            ++calls;
            positions.emplace_back(x, y, z);
            return 3;
        });
    ASSERT_EQ(chunk.sections.size(), 1u);
    EXPECT_EQ(calls, 64);
    EXPECT_EQ(std::get<0>(positions.front()), 18);
    EXPECT_EQ(std::get<1>(positions.front()), -62);
    EXPECT_EQ(std::get<2>(positions.front()), -30);
    EXPECT_EQ(std::get<0>(positions.back()), 30);
    EXPECT_EQ(std::get<1>(positions.back()), -50);
    EXPECT_EQ(std::get<2>(positions.back()), -18);
    const auto& sec = chunk.sections[0];
    EXPECT_EQ(sec.biome_bits, 0);
    EXPECT_EQ(sec.biome_palette, (std::vector<std::int32_t>{ 3 }));
}

TEST(ChunkSectionsTargetTest, BiomeIndicesCoverEveryBlockCellOn26_4) {
    if (!TERILA_MC_AT_LEAST(26, 4, 0)) {
        GTEST_SKIP() << "26.3 packs four-block biome cells";
    }
    Chunk chunk;
    const std::vector<std::int32_t> blocks(4096, 0);
    worldgen::write_sections(chunk, blocks, 0, 0, -64, 1, 0, 1,
        [](int x, int y, int z) {
            return (x % 3) + 3 * (z % 3) + 9 * (y & 1);
        });
    const auto& sec = chunk.sections[0];
    EXPECT_EQ(sec.biome_palette.size(), 18u);
    EXPECT_EQ(sec.biome_bits, 5);
    ASSERT_EQ(sec.biome_states.size(), 4096u);
    for (int y = 0; y < 16; ++y) {
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                const int id = (x % 3) + 3 * (z % 3) + 9 * (y & 1);
                const int cell = (y * 16 + z) * 16 + x;
                EXPECT_EQ(sec.biome_palette[static_cast<std::size_t>(
                    sec.biome_states[static_cast<std::size_t>(cell)])], id)
                    << x << "," << y << "," << z;
            }
        }
    }
}

TEST(ChunkSectionsTargetTest, BiomeIndicesUseCellCentresOn26_3) {
    if (TERILA_MC_AT_LEAST(26, 4, 0)) {
        GTEST_SKIP() << "26.4 packs one biome per block";
    }
    Chunk chunk;
    const std::vector<std::int32_t> blocks(4096, 0);
    worldgen::write_sections(chunk, blocks, 0, 0, -64, 1, 0, 1,
        [](int x, int y, int z) {
            return (x % 3) + 3 * (z % 3) + 9 * (y & 1);
        });
    const auto& sec = chunk.sections[0];
    ASSERT_EQ(sec.biome_states.size(), 64u);
    EXPECT_EQ(sec.biome_bits, 4) << "nine biomes go direct on 26.3";
    EXPECT_TRUE(sec.biome_palette.empty());
    for (int cy = 0; cy < 4; ++cy) {
        for (int cz = 0; cz < 4; ++cz) {
            for (int cx = 0; cx < 4; ++cx) {
                const int x = cx * 4 + 2;
                const int y = -64 + cy * 4 + 2;
                const int z = cz * 4 + 2;
                const int id = (x % 3) + 3 * (z % 3) + 9 * ((y & 1));
                const int cell = (cy * 4 + cz) * 4 + cx;
                EXPECT_EQ(sec.biome_states[static_cast<std::size_t>(cell)], id);
            }
        }
    }
}

TEST(ChunkSectionsTargetTest, BlockPaletteAndCountsFollowTheStates) {
    Chunk chunk;
    std::vector<std::int32_t> blocks(4096, 0);
    blocks[0] = 2;
    blocks[1] = 1;
    blocks[2] = 2;
    blocks[3] = 1;
    worldgen::write_sections(chunk, blocks, 0, 0, -64, 1, 0, 1,
        [](int, int, int) { return 1; });
    const auto& sec = chunk.sections[0];
    EXPECT_EQ(sec.block_count, 4);
    EXPECT_EQ(sec.fluid_count, 2);
    EXPECT_EQ(sec.block_bits, 4);
    EXPECT_EQ(sec.block_palette, (std::vector<std::int32_t>{ 2, 1, 0 }));
    ASSERT_EQ(sec.block_states.size(), 4096u);
    EXPECT_EQ(sec.block_states[0], 0);
    EXPECT_EQ(sec.block_states[1], 1);
    EXPECT_EQ(sec.block_states[2], 0);
    EXPECT_EQ(sec.block_states[3], 1);
    EXPECT_EQ(sec.block_states[4], 2);
}

TEST(ChunkSectionsTargetTest, SingleBlockStateNeedsNoIndexArray) {
    Chunk chunk;
    const std::vector<std::int32_t> blocks(4096, 9);
    worldgen::write_sections(chunk, blocks, 0, 0, -64, 1, 0, 1,
        [](int, int, int) { return 1; });
    const auto& sec = chunk.sections[0];
    EXPECT_EQ(sec.block_count, 4096);
    EXPECT_EQ(sec.fluid_count, 0);
    EXPECT_EQ(sec.block_bits, 0);
    EXPECT_EQ(sec.block_palette, (std::vector<std::int32_t>{ 9 }));
    EXPECT_TRUE(sec.block_states.empty());
}

TEST(ChunkSectionsTargetTest, TwoHundredFiftySixStatesStayIndirect) {
    Chunk chunk;
    std::vector<std::int32_t> blocks(4096, 0);
    for (int i = 0; i < 256; ++i) {
        blocks[static_cast<std::size_t>(i)] = i;
    }
    worldgen::write_sections(chunk, blocks, 0, 0, -64, 1, 0, 1,
        [](int, int, int) { return 1; });
    const auto& sec = chunk.sections[0];
    EXPECT_EQ(sec.block_palette.size(), 256u);
    EXPECT_EQ(sec.block_bits, 8);
    ASSERT_EQ(sec.block_states.size(), 4096u);
    EXPECT_EQ(sec.block_states[255], 255);
    EXPECT_EQ(sec.block_states[256], 0);
}

TEST(ChunkSectionsTargetTest, MoreThanTwoHundredFiftySixStatesGoDirect) {
    Chunk chunk;
    std::vector<std::int32_t> blocks(4096, 0);
    for (int i = 0; i < 257; ++i) {
        blocks[static_cast<std::size_t>(i)] = i;
    }
    worldgen::write_sections(chunk, blocks, 0, 0, -64, 1, 0, 1,
        [](int, int, int) { return 1; });
    const auto& sec = chunk.sections[0];
    EXPECT_TRUE(sec.block_palette.empty());
    EXPECT_EQ(sec.block_bits, 9);
    ASSERT_EQ(sec.block_states.size(), 4096u);
    for (int i = 0; i < 257; ++i) {
        EXPECT_EQ(sec.block_states[static_cast<std::size_t>(i)], i) << i;
    }
}

TEST(ChunkSectionsTargetTest, SecondSectionSamplesItsOwnHeightBand) {
    Chunk chunk;
    const std::vector<std::int32_t> blocks(8192, 0);
    std::vector<int> ys;
    worldgen::write_sections(chunk, blocks, 0, 0, -64, 2, 0, 1,
        [&](int, int y, int) { ys.push_back(y); return 1; });
    ASSERT_EQ(chunk.sections.size(), 2u);
    ASSERT_FALSE(ys.empty());
    if (TERILA_MC_AT_LEAST(26, 4, 0)) {
        EXPECT_EQ(ys.size(), 8192u);
        EXPECT_EQ(ys.front(), -64);
        EXPECT_EQ(ys.back(), -33);
    }
    else {
        EXPECT_EQ(ys.size(), 128u);
        EXPECT_EQ(ys.front(), -62);
        EXPECT_EQ(ys.back(), -34);
    }
}
