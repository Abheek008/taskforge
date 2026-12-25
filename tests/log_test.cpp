#include <gtest/gtest.h>

#include <algorithm>
#include <string>

#include <spdlog/spdlog.h>
#include <nlohmann/json.hpp>

#include "log_event.h"
#include "taskforge/log.h"

namespace {

using nlohmann::ordered_json;

std::string logged(const std::string& format, spdlog::level::level_enum level, const std::string& event,
                   const ordered_json& fields) {
    taskforge::configure_logging("info", format);
    ::testing::internal::CaptureStderr();
    taskforge::log_event(level, event, fields);
    std::string output = ::testing::internal::GetCapturedStderr();
    taskforge::configure_logging("info");
    return output;
}

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

TEST(LogTest, TextFormatTellsWhatHappenedToAJob) {
    const auto line = logged(
        "text", spdlog::level::warn, "job_failed",
        {{"job_id", 7}, {"attempt", 2}, {"status", "pending"}, {"error", "timeout"}, {"retry_in_ms", 1540}});
    EXPECT_TRUE(contains(line, "Job 7 failed on attempt 2: timeout. Next try in 1.5 s.")) << line;

    const auto last = logged("text", spdlog::level::warn, "job_failed",
                             {{"job_id", 7}, {"attempt", 3}, {"status", "dead"}, {"error", "timeout"}});
    EXPECT_TRUE(contains(last, "It is now dead")) << last;
}

TEST(LogTest, TextFormatKeepsEveryFieldOfOtherEvents) {
    const auto line = logged("text", spdlog::level::err, "something_new", {{"a", 1}, {"b", "two"}});
    EXPECT_TRUE(contains(line, "ERROR  something_new a=1 b=two")) << line;
}

// An error text must not be able to fake a second line or control the terminal.
TEST(LogTest, TextFormatIsAlwaysOneSafeLine) {
    const auto line = logged("text", spdlog::level::warn, "job_failed",
                             {{"job_id", 1}, {"error", "a\n12:00:00  Job 2 done\x1b[2J"}});
    EXPECT_EQ(std::count(line.begin(), line.end(), '\n'), 1) << line;
    EXPECT_FALSE(contains(line, "\x1b"));
}

TEST(LogTest, AutoFormatIsJsonOutsideATerminal) {
    const auto line = logged("auto", spdlog::level::info, "job_done", {{"job_id", 7}});
    EXPECT_EQ(ordered_json::parse(line)["job_id"], 7);
}

}  // namespace
