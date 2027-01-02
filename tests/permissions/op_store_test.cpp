#include <gtest/gtest.h>

#include "permissions/op_store.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace {

    namespace fs = std::filesystem;
    namespace permissions = terila::permissions;

    using terila::commands::Capability;

    // The uuids the cases below share, in the spellings level_for accepts.
    constexpr std::string_view kAlphaDashed = "aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa";
    constexpr std::string_view kAlphaBare = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    constexpr std::string_view kAlphaUpper = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    constexpr std::string_view kBetaDashed = "bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb";
    constexpr std::string_view kBetaBare = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    constexpr std::string_view kGammaDashed = "cccccccc-cccc-cccc-cccc-cccccccccccc";
    constexpr std::string_view kGammaBare = "cccccccccccccccccccccccccccccccc";
    constexpr std::string_view kUnknownDashed = "dddddddd-dddd-dddd-dddd-dddddddddddd";

    void write_text(const fs::path& file, std::string_view text) {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << text;
    }

    std::string read_text(const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)),
            std::istreambuf_iterator<char>());
    }

    class OpStoreTest : public ::testing::Test {
    public:
        void SetUp() override {
            static std::atomic<std::uint64_t> counter{ 0 };
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            dir_ = fs::temp_directory_path() / ("terila_opstore_test_" + std::to_string(stamp) +
                "_" + std::to_string(counter++));
            fs::create_directories(dir_);
        }

        void TearDown() override {
            std::error_code ec;
            fs::remove_all(dir_, ec);
        }

        const fs::path& dir() const { return dir_; }
        fs::path ops_file() const { return dir_ / "ops.json"; }

    private:
        fs::path dir_;
    };

    TEST_F(OpStoreTest, missing_file_loads_empty) {
        const auto store = permissions::OpStore::load(ops_file());
        EXPECT_TRUE(store.entries().empty());
        EXPECT_EQ(store.level_for(kAlphaDashed), Capability::Everyone);
        EXPECT_EQ(store.path(), ops_file());
    }

    TEST_F(OpStoreTest, malformed_file_fails_closed_but_stays_usable) {
        write_text(ops_file(), "[{\"uuid\": ");
        auto store = permissions::OpStore::load(ops_file());
        EXPECT_TRUE(store.entries().empty());
        EXPECT_EQ(store.level_for(kAlphaBare), Capability::Everyone);

        EXPECT_TRUE(store.set(kAlphaDashed, "alice", Capability::Operator));
        EXPECT_EQ(store.level_for(kAlphaDashed), Capability::Operator);

        const auto reloaded = permissions::OpStore::load(ops_file());
        EXPECT_EQ(reloaded.entries().size(), 1u);
        EXPECT_EQ(reloaded.level_for(kAlphaBare), Capability::Operator);
    }

    TEST_F(OpStoreTest, root_that_is_not_a_list_fails_closed) {
        write_text(ops_file(), "{\"uuid\": \"aaaa\", \"level\": 2}");
        const auto store = permissions::OpStore::load(ops_file());
        EXPECT_TRUE(store.entries().empty());
        EXPECT_EQ(store.level_for(kAlphaDashed), Capability::Everyone);
    }

    TEST_F(OpStoreTest, valid_file_loads_in_file_order) {
        write_text(ops_file(),
            "[\n"
            "  {\"uuid\": \"" + std::string(kGammaDashed) + "\", \"name\": \"carol\", \"level\": 3},\n"
            "  {\"uuid\": \"" + std::string(kBetaBare) + "\", \"level\": 1},\n"
            "  {\"uuid\": \"" + std::string(kAlphaDashed) + "\", \"name\": \"alice\", \"level\": 2}\n"
            "]\n");
        const auto store = permissions::OpStore::load(ops_file());

        const auto entries = store.entries();
        ASSERT_EQ(entries.size(), 3u);
        EXPECT_EQ(entries[0].uuid, std::string(kGammaDashed));
        EXPECT_EQ(entries[0].name, "carol");
        EXPECT_EQ(entries[0].level, Capability::Owner);
        EXPECT_EQ(entries[1].uuid, std::string(kBetaDashed));
        EXPECT_EQ(entries[1].name, "");
        EXPECT_EQ(entries[1].level, Capability::Helper);
        EXPECT_EQ(entries[2].uuid, std::string(kAlphaDashed));
        EXPECT_EQ(entries[2].name, "alice");
        EXPECT_EQ(entries[2].level, Capability::Operator);

        EXPECT_EQ(store.level_for(kGammaDashed), Capability::Owner);
        EXPECT_EQ(store.level_for(kGammaBare), Capability::Owner);
        EXPECT_EQ(store.level_for("CCCCCCCC-CCCC-CCCC-CCCC-CCCCCCCCCCCC"), Capability::Owner);
        EXPECT_EQ(store.level_for(kBetaBare), Capability::Helper);
        EXPECT_EQ(store.level_for(kAlphaBare), Capability::Operator);
        EXPECT_EQ(store.level_for(kAlphaUpper), Capability::Operator);
        EXPECT_EQ(store.level_for(kUnknownDashed), Capability::Everyone);
    }

    TEST_F(OpStoreTest, bad_levels_are_rejected_and_the_rest_still_load) {
        write_text(ops_file(),
            "[\n"
            "  {\"uuid\": \"" + std::string(kAlphaDashed) + "\", \"name\": \"ok\", \"level\": 2},\n"
            "  {\"uuid\": \"" + std::string(kBetaDashed) + "\", \"name\": \"four\", \"level\": 4},\n"
            "  {\"uuid\": \"" + std::string(kGammaDashed) + "\", \"name\": \"neg\", \"level\": -1},\n"
            "  {\"uuid\": \"dddddddddddddddddddddddddddddddd\", \"name\": \"str\", \"level\": \"2\"},\n"
            "  {\"uuid\": \"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee\", \"name\": \"float\", \"level\": 2.0},\n"
            "  {\"uuid\": \"ffffffffffffffffffffffffffffffff\", \"name\": \"none\"}\n"
            "]\n");
        const auto store = permissions::OpStore::load(ops_file());

        const auto entries = store.entries();
        ASSERT_EQ(entries.size(), 1u);
        EXPECT_EQ(entries[0].uuid, std::string(kAlphaDashed));
        EXPECT_EQ(entries[0].level, Capability::Operator);
        EXPECT_EQ(store.level_for(kBetaDashed), Capability::Everyone);
        EXPECT_EQ(store.level_for(kGammaDashed), Capability::Everyone);
    }

    TEST_F(OpStoreTest, duplicate_uuid_keeps_the_first) {
        write_text(ops_file(),
            "[\n"
            "  {\"uuid\": \"" + std::string(kAlphaDashed) + "\", \"name\": \"first\", \"level\": 2},\n"
            "  {\"uuid\": \"" + std::string(kAlphaUpper) + "\", \"name\": \"second\", \"level\": 3}\n"
            "]\n");
        const auto store = permissions::OpStore::load(ops_file());

        const auto entries = store.entries();
        ASSERT_EQ(entries.size(), 1u);
        EXPECT_EQ(entries[0].name, "first");
        EXPECT_EQ(entries[0].level, Capability::Operator);
    }

    TEST_F(OpStoreTest, invalid_uuids_are_rejected) {
        write_text(ops_file(),
            "[\n"
            "  {\"name\": \"no-uuid\", \"level\": 2},\n"
            "  {\"uuid\": \"not-a-uuid\", \"name\": \"hex\", \"level\": 2},\n"
            "  {\"uuid\": \"" + std::string(4, 'a') + "\", \"name\": \"short\", \"level\": 2},\n"
            "  {\"uuid\": \"" + std::string(31, 'a') + "\", \"name\": \"thirty-one\", \"level\": 2},\n"
            "  {\"uuid\": \"" + std::string(33, 'b') + "\", \"name\": \"thirty-three\", \"level\": 2},\n"
            "  {\"uuid\": 12345, \"name\": \"number\", \"level\": 2},\n"
            "  {\"uuid\": \"" + std::string(kAlphaDashed) + "\", \"name\": \"good\", \"level\": 1}\n"
            "]\n");
        const auto store = permissions::OpStore::load(ops_file());

        const auto entries = store.entries();
        ASSERT_EQ(entries.size(), 1u);
        EXPECT_EQ(entries[0].name, "good");
        EXPECT_EQ(entries[0].level, Capability::Helper);
    }

    TEST_F(OpStoreTest, set_and_remove_round_trip_through_the_file) {
        write_text(ops_file(),
            "[\n"
            "  {\"uuid\": \"" + std::string(kBetaDashed) + "\", \"name\": \"bob\", \"level\": 1},\n"
            "  {\"uuid\": \"" + std::string(kAlphaDashed) + "\", \"name\": \"alice\", \"level\": 2}\n"
            "]\n");
        auto store = permissions::OpStore::load(ops_file());

        EXPECT_TRUE(store.set(kGammaDashed, "carol", Capability::Owner));
        EXPECT_TRUE(store.set(kAlphaBare, "alice II", Capability::Helper));
        EXPECT_EQ(store.entries().size(), 3u);

        const auto reloaded = permissions::OpStore::load(ops_file());
        const auto entries = reloaded.entries();
        ASSERT_EQ(entries.size(), 3u);
        EXPECT_EQ(entries[0].uuid, std::string(kBetaDashed));
        EXPECT_EQ(entries[1].uuid, std::string(kAlphaDashed));
        EXPECT_EQ(entries[1].name, "alice II");
        EXPECT_EQ(entries[1].level, Capability::Helper);
        EXPECT_EQ(entries[2].uuid, std::string(kGammaDashed));
        EXPECT_EQ(entries[2].name, "carol");
        EXPECT_EQ(entries[2].level, Capability::Owner);
        EXPECT_EQ(reloaded.level_for(kGammaBare), Capability::Owner);

        const std::string saved = read_text(ops_file());
        EXPECT_EQ(saved.front(), '[');
        EXPECT_EQ(saved.back(), '\n');

        EXPECT_TRUE(store.remove(kAlphaDashed));
        const auto after_remove = permissions::OpStore::load(ops_file());
        const auto remaining = after_remove.entries();
        ASSERT_EQ(remaining.size(), 2u);
        EXPECT_EQ(remaining[0].uuid, std::string(kBetaDashed));
        EXPECT_EQ(remaining[1].uuid, std::string(kGammaDashed));
        EXPECT_EQ(after_remove.level_for(kAlphaDashed), Capability::Everyone);
        EXPECT_EQ(after_remove.level_for(kBetaDashed), Capability::Helper);
        EXPECT_EQ(after_remove.level_for(kGammaDashed), Capability::Owner);

        // Gone already: false, and nothing is written for it.
        EXPECT_FALSE(store.remove(kAlphaDashed));
        EXPECT_EQ(store.entries().size(), 2u);
    }

    TEST_F(OpStoreTest, atomic_save_leaves_no_temporary_behind) {
        auto store = permissions::OpStore::load(ops_file());
        EXPECT_TRUE(store.set(kAlphaDashed, "alice", Capability::Operator));
        EXPECT_TRUE(store.set(kBetaDashed, "bob", Capability::Helper));
        EXPECT_TRUE(store.remove(kAlphaDashed));
        EXPECT_TRUE(store.set(kGammaDashed, "carol", Capability::Owner));

        std::size_t files = 0;
        for (const auto& item : fs::directory_iterator(dir())) {
            ++files;
            EXPECT_EQ(item.path().filename().string().find(".tmp-"), std::string::npos)
                << "leftover temporary: " << item.path().string();
        }
        EXPECT_EQ(files, 1u);
    }

    TEST_F(OpStoreTest, reload_picks_up_external_edits_and_deletes) {
        write_text(ops_file(),
            "[\n  {\"uuid\": \"" + std::string(kAlphaDashed) + "\", \"name\": \"alice\", \"level\": 1}\n]\n");
        auto store = permissions::OpStore::load(ops_file());
        ASSERT_EQ(store.entries().size(), 1u);

        write_text(ops_file(),
            "[\n  {\"uuid\": \"" + std::string(kBetaDashed) + "\", \"name\": \"bob\", \"level\": 3}\n]\n");
        // The edit can land inside the filesystem's write-time granularity, so the file's
        // mtime moves forward on purpose and the reload has something to see.
        std::error_code ec;
        const auto bumped = fs::last_write_time(ops_file(), ec) + std::chrono::seconds(5);
        ASSERT_FALSE(ec);
        fs::last_write_time(ops_file(), bumped, ec);
        ASSERT_FALSE(ec);

        store.reload_if_changed();
        EXPECT_EQ(store.entries().size(), 1u);
        EXPECT_EQ(store.entries()[0].uuid, std::string(kBetaDashed));
        EXPECT_EQ(store.level_for(kBetaDashed), Capability::Owner);
        EXPECT_EQ(store.level_for(kAlphaDashed), Capability::Everyone);

        fs::remove(ops_file());
        store.reload_if_changed();
        EXPECT_TRUE(store.entries().empty());
        EXPECT_EQ(store.level_for(kBetaDashed), Capability::Everyone);

        // The file stays gone: a second reload is quiet and still empty.
        store.reload_if_changed();
        EXPECT_TRUE(store.entries().empty());

        // And the file coming back is read again.
        write_text(ops_file(),
            "[\n  {\"uuid\": \"" + std::string(kGammaDashed) + "\", \"name\": \"carol\", \"level\": 2}\n]\n");
        store.reload_if_changed();
        EXPECT_EQ(store.entries().size(), 1u);
        EXPECT_EQ(store.level_for(kGammaBare), Capability::Operator);
    }

    TEST_F(OpStoreTest, level_for_reads_the_byte_form) {
        write_text(ops_file(),
            "[\n  {\"uuid\": \"" + std::string(kAlphaDashed) + "\", \"name\": \"alice\", \"level\": 2}\n]\n");
        const auto store = permissions::OpStore::load(ops_file());

        const std::array<std::uint8_t, 16> alpha = {
            0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa,
            0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa
        };
        EXPECT_EQ(store.level_for(alpha), Capability::Operator);

        const std::array<std::uint8_t, 16> unknown{};
        EXPECT_EQ(store.level_for(unknown), Capability::Everyone);
    }

    TEST_F(OpStoreTest, set_creates_the_directory_it_needs) {
        const auto nested = dir() / "world" / "ops.json";
        auto store = permissions::OpStore::load(nested);
        EXPECT_TRUE(store.entries().empty());
        EXPECT_EQ(store.level_for(kAlphaDashed), Capability::Everyone);

        EXPECT_TRUE(store.set(kAlphaDashed, "alice", Capability::Operator));
        EXPECT_TRUE(fs::exists(nested));

        const auto reloaded = permissions::OpStore::load(nested);
        EXPECT_EQ(reloaded.level_for(kAlphaDashed), Capability::Operator);
    }

    TEST_F(OpStoreTest, set_refuses_a_uuid_that_is_not_one) {
        auto store = permissions::OpStore::load(ops_file());
        EXPECT_FALSE(store.set("not-a-uuid", "alice", Capability::Operator));
        EXPECT_FALSE(store.set(std::string(31, 'a'), "alice", Capability::Operator));
        EXPECT_TRUE(store.entries().empty());
    }

    TEST_F(OpStoreTest, an_empty_store_saves_as_an_empty_list) {
        auto store = permissions::OpStore::load(ops_file());
        EXPECT_TRUE(store.save());
        EXPECT_EQ(read_text(ops_file()), "[]\n");
    }

} // namespace