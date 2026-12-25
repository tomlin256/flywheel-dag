// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// log_capture.hpp — records what the library logs, for a test to assert on.

#pragma once

#include <spdlog/sinks/base_sink.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// Records every line logged through spdlog's default logger while it lives,
/// each with its level, then puts the previous default logger back. The capture
/// records from `trace` up, whatever level the previous logger has.
///
/// The default logger is the process's: hold one capture at a time, and log
/// from no other thread while it lives.
class LogCapture {
public:
    using Level = spdlog::level::level_enum;

    struct Record {
        Level       level;
        std::string message;
    };
    using Records = std::vector<Record>;

    LogCapture() : sink_(std::make_shared<Sink>()), previous_(spdlog::default_logger()) {
        auto logger = std::make_shared<spdlog::logger>("capture", sink_);
        logger->set_level(spdlog::level::trace);
        spdlog::set_default_logger(std::move(logger));
    }
    ~LogCapture() { spdlog::set_default_logger(previous_); }

    LogCapture(const LogCapture&)            = delete;
    LogCapture& operator=(const LogCapture&) = delete;
    LogCapture(LogCapture&&)                 = delete;
    LogCapture& operator=(LogCapture&&)      = delete;

    /// Every line so far, in the order logged.
    Records records() const { return sink_->records(); }

    /// How many lines were logged at exactly this level.
    std::size_t count(const Level level) const { return count(level, {}); }

    /// How many lines at exactly this level hold `substring`.
    std::size_t count(const Level level, const std::string_view substring) const {
        const auto all = records();
        return static_cast<std::size_t>(std::ranges::count_if(all, [&](const Record& record) {
            return record.level == level && record.message.find(substring) != std::string::npos;
        }));
    }

    /// How many lines were logged at this level or above.
    std::size_t countFrom(const Level level) const {
        const auto all = records();
        return static_cast<std::size_t>(
            std::ranges::count_if(all, [&](const Record& record) { return record.level >= level; }));
    }

    /// One `[level] message` line per record, with spdlog's level names.
    std::string text() const {
        std::string result;
        for (const auto& record : records()) {
            const auto name = spdlog::level::to_string_view(record.level);
            result.append("[").append(name.data(), name.size()).append("] ");
            result.append(record.message).append("\n");
        }
        return result;
    }

private:
    class Sink final : public spdlog::sinks::base_sink<std::mutex> {
    public:
        Records records() {
            const std::lock_guard<std::mutex> lock(mutex_);
            return records_;
        }

    private:
        void sink_it_(const spdlog::details::log_msg& msg) override {
            records_.push_back({msg.level, std::string(msg.payload.data(), msg.payload.size())});
        }
        void flush_() override {}

        Records records_;
    };

    std::shared_ptr<Sink>           sink_;
    std::shared_ptr<spdlog::logger> previous_;
};
