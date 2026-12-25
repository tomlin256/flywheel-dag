// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#include <gtest/gtest.h>

#include "log_capture.hpp"

#include <spdlog/spdlog.h>

#include <memory>
#include <string>

namespace {
using Level = LogCapture::Level;
}

TEST(LogCaptureTests, RecordsEachLineWithItsLevelAndMessage) {
    const LogCapture log;
    spdlog::debug("first {}", 1);
    spdlog::info("second {}", 2);
    spdlog::warn("third {}", 3);

    const auto records = log.records();
    ASSERT_EQ(records.size(), 3U);
    EXPECT_EQ(records[0].level, Level::debug);
    EXPECT_EQ(records[0].message, "first 1");
    EXPECT_EQ(records[1].level, Level::info);
    EXPECT_EQ(records[1].message, "second 2");
    EXPECT_EQ(records[2].level, Level::warn);
    EXPECT_EQ(records[2].message, "third 3");
}

TEST(LogCaptureTests, RecordsBelowTheLevelOfTheLoggerItReplaces) {
    const auto previous = spdlog::default_logger();
    const auto level = previous->level();
    previous->set_level(Level::err);
    {
        const LogCapture log;
        spdlog::trace("quiet");
        EXPECT_EQ(log.count(Level::trace), 1U);
    }
    previous->set_level(level);
}

TEST(LogCaptureTests, CountsByLevelAndBySubstring) {
    const LogCapture log;
    spdlog::debug("node 'a' is cold");
    spdlog::debug("node 'b' is cold");
    spdlog::warn("2 nodes are cold");

    EXPECT_EQ(log.count(Level::debug), 2U);
    EXPECT_EQ(log.count(Level::info), 0U);
    EXPECT_EQ(log.count(Level::warn), 1U);
    EXPECT_EQ(log.count(Level::debug, "'a'"), 1U);
    EXPECT_EQ(log.count(Level::debug, "cold"), 2U);
    EXPECT_EQ(log.count(Level::warn, "'a'"), 0U);
    EXPECT_EQ(log.countFrom(Level::info), 1U);
    EXPECT_EQ(log.countFrom(Level::debug), 3U);
    EXPECT_EQ(log.countFrom(Level::err), 0U);
}

TEST(LogCaptureTests, TextHoldsOneLinePerRecordWithItsLevel) {
    const LogCapture log;
    spdlog::debug("one");
    spdlog::warn("two");
    EXPECT_EQ(log.text(), "[debug] one\n[warning] two\n");
}

TEST(LogCaptureTests, PutsThePreviousDefaultLoggerBackWithItsLevel) {
    const auto previous = spdlog::default_logger();
    const auto level = previous->level();
    {
        const LogCapture log;
        EXPECT_NE(spdlog::default_logger(), previous);
        EXPECT_EQ(spdlog::default_logger()->level(), Level::trace);
    }
    EXPECT_EQ(spdlog::default_logger(), previous);
    EXPECT_EQ(spdlog::default_logger()->level(), level);
}

TEST(LogCaptureTests, ACaptureStartsEmpty) {
    const LogCapture log;
    EXPECT_TRUE(log.records().empty());
    EXPECT_EQ(log.text(), "");
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
