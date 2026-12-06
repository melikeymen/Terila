#include "log/logger.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace tlog = terila::log;

namespace {

    const std::filesystem::path kLogPath =
        std::filesystem::temp_directory_path() / "terila-logger-test.log";

    std::vector<std::string> read_lines() {
        std::vector<std::string> lines;
        std::ifstream file(kLogPath);
        std::string line;
        while (std::getline(file, line)) {
            lines.push_back(line);
        }
        return lines;
    }

    tlog::Config async_config(std::size_t capacity = 1024) {
        tlog::Config cfg;
        cfg.min_level = tlog::Level::Debug;
        cfg.timestamp = tlog::TimestampFormat::None;
        cfg.color_enabled = false;
        cfg.exit_enabled = false;
        cfg.file_path = kLogPath.string();
        cfg.queue_capacity = capacity;
        return cfg;
    }

    class LoggerTest : public ::testing::Test {
    protected:
        void SetUp() override {
            std::error_code ignored;
            std::filesystem::remove(kLogPath, ignored);
        }

        void TearDown() override {
            tlog::detail::set_writer_paused(false);
            tlog::shutdown();
            // The suite runs with the log switched off, so the next case finds it that way.
            tlog::set_level(tlog::Level::Off);
            std::error_code ignored;
            std::filesystem::remove(kLogPath, ignored);
        }
    };

} // namespace

TEST_F(LoggerTest, QueuesOnTheCallerAndDrainsOnShutdown) {
    tlog::init(async_config());
    tlog::detail::set_writer_paused(true);

    LOG_DEBUG(Main, "first line");
    LOG_INFO(Main, "second line");
    LOG_WARN(Main, "third line");

    // The caller has already returned with the three lines still queued, so nothing has
    // reached the file yet.
    EXPECT_EQ(tlog::detail::pending_entries(), 3u);
    EXPECT_TRUE(read_lines().empty());

    tlog::shutdown();

    const auto lines = read_lines();
    ASSERT_EQ(lines.size(), 3u);
    EXPECT_NE(lines[0].find("first line"), std::string::npos);
    EXPECT_NE(lines[1].find("second line"), std::string::npos);
    EXPECT_NE(lines[2].find("third line"), std::string::npos);
    EXPECT_EQ(tlog::detail::pending_entries(), 0u);
}

TEST_F(LoggerTest, WriterDrainsWithoutShutdown) {
    tlog::init(async_config());

    LOG_INFO(Main, "written by the writer");

    bool found = false;
    for (int attempt = 0; attempt < 200 && !found; ++attempt) {
        const auto lines = read_lines();
        found = !lines.empty() &&
            lines.front().find("written by the writer") != std::string::npos;
        if (!found) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    EXPECT_TRUE(found);
}

TEST_F(LoggerTest, DropsTheOldestLinesWhenTheQueueIsFull) {
    tlog::init(async_config(4));
    tlog::detail::set_writer_paused(true);

    for (int i = 1; i <= 6; ++i) {
        LOG_INFO(Main, "line {}", i);
    }

    EXPECT_EQ(tlog::detail::pending_entries(), 4u);
    EXPECT_EQ(tlog::detail::dropped_entries(), 2u);

    tlog::shutdown();

    const auto lines = read_lines();
    ASSERT_EQ(lines.size(), 4u);
    EXPECT_NE(lines[0].find("line 3"), std::string::npos);
    EXPECT_NE(lines[3].find("line 6"), std::string::npos);
}

TEST_F(LoggerTest, WritesCriticalBeforeItReturns) {
    tlog::init(async_config());
    tlog::detail::set_writer_paused(true);

    LOG_CRITICAL(Main, "sync line");

    EXPECT_EQ(tlog::detail::pending_entries(), 0u);
    const auto lines = read_lines();
    ASSERT_EQ(lines.size(), 1u);
    EXPECT_NE(lines[0].find("sync line"), std::string::npos);
}
