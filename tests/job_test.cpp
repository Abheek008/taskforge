#include <gtest/gtest.h>

#include <array>
#include <functional>
#include <limits>
#include <set>
#include <string>
#include <utility>

#include "taskforge/job.h"

namespace {

using taskforge::JobStatus;
using taskforge::NewJob;

constexpr std::array all_statuses{JobStatus::Pending, JobStatus::Running, JobStatus::Done, JobStatus::Dead};

TEST(JobStatusTest, TextRoundTrips) {
    for (const auto status : all_statuses) {
        EXPECT_EQ(taskforge::parse_job_status(taskforge::to_string(status)), status);
    }
    EXPECT_FALSE(taskforge::parse_job_status("Pending"));
    EXPECT_FALSE(taskforge::parse_job_status(""));
}

TEST(JobStatusTest, AllowsOnlyDesignedTransitions) {
    const std::set<std::pair<JobStatus, JobStatus>> allowed{
        {JobStatus::Pending, JobStatus::Running}, {JobStatus::Running, JobStatus::Pending},
        {JobStatus::Running, JobStatus::Done},    {JobStatus::Running, JobStatus::Dead},
        {JobStatus::Dead, JobStatus::Pending},
    };
    for (const auto from : all_statuses) {
        for (const auto to : all_statuses) {
            EXPECT_EQ(taskforge::can_transition(from, to), allowed.contains({from, to}))
                << taskforge::to_string(from) << " to " << taskforge::to_string(to);
        }
    }
}

// Returns the field that validation rejects after `change`, or "" if none.
std::string rejected_field(const std::function<void(NewJob&)>& change) {
    NewJob job;
    job.type = "email";
    change(job);
    try {
        taskforge::validate(job);
    } catch (const taskforge::InvalidJob& error) {
        return error.field();
    }
    return "";
}

TEST(NewJobTest, AcceptsDefaultsAndLimits) {
    EXPECT_EQ(rejected_field([](NewJob&) {}), "");
    EXPECT_EQ(rejected_field([](NewJob& job) {
                  job.queue = std::string(128, 'q');
                  job.type = std::string(128, 't');
                  job.idempotency_key = std::string(255, 'k');
                  job.priority = -1000;
                  job.max_attempts = 100;
                  job.delay = std::chrono::days{366};
              }),
              "");
}

TEST(NewJobTest, CountsCharactersNotBytes) {
    std::string text;
    for (int i = 0; i < 128; ++i) {
        text += "é";  // two bytes each
    }
    EXPECT_EQ(rejected_field([&](NewJob& job) { job.type = text; }), "");
    EXPECT_EQ(rejected_field([&](NewJob& job) { job.type = text + "é"; }), "type");
}

TEST(NewJobTest, RejectsBadText) {
    EXPECT_EQ(rejected_field([](NewJob& job) { job.type = ""; }), "type");
    EXPECT_EQ(rejected_field([](NewJob& job) { job.queue = ""; }), "queue");
    EXPECT_EQ(rejected_field([](NewJob& job) { job.queue = std::string(129, 'q'); }), "queue");
    EXPECT_EQ(rejected_field([](NewJob& job) { job.type = "\xff"; }), "type");
    EXPECT_EQ(rejected_field([](NewJob& job) { job.type = std::string("a\0b", 3); }), "type");
    EXPECT_EQ(rejected_field([](NewJob& job) { job.idempotency_key = ""; }), "idempotency_key");
    EXPECT_EQ(rejected_field([](NewJob& job) { job.idempotency_key = std::string(256, 'k'); }),
              "idempotency_key");
}

TEST(NewJobTest, RejectsBadPayload) {
    const std::string nul(1, '\0');
    EXPECT_EQ(rejected_field([](NewJob& job) { job.payload = nlohmann::json::array(); }), "payload");
    EXPECT_EQ(rejected_field([](NewJob& job) { job.payload = nullptr; }), "payload");
    EXPECT_EQ(rejected_field([](NewJob& job) { job.payload["a"] = "\xff"; }), "payload");
    EXPECT_EQ(rejected_field([&](NewJob& job) { job.payload["a"]["b"] = {1, nul}; }), "payload");
    EXPECT_EQ(rejected_field([&](NewJob& job) { job.payload[nul] = 1; }), "payload");
    // The six characters \u0000 as ordinary text are fine.
    EXPECT_EQ(rejected_field([](NewJob& job) { job.payload["a"] = "\\u0000"; }), "");
}

TEST(NewJobTest, LimitsPayloadDepth) {
    const auto nested = [](int levels) {
        return nlohmann::json::parse(std::string(static_cast<std::size_t>(levels - 1), '[') +
                                     std::string(static_cast<std::size_t>(levels - 1), ']'));
    };
    // The payload object itself is the first level.
    EXPECT_EQ(rejected_field([&](NewJob& job) { job.payload["a"] = nested(64); }), "");
    EXPECT_EQ(rejected_field([&](NewJob& job) { job.payload["a"] = nested(65); }), "payload");
    EXPECT_EQ(rejected_field([&](NewJob& job) { job.payload["a"] = nested(200'000); }), "payload");
}

TEST(NewJobTest, RejectsNumbersOutsideLimits) {
    using std::chrono::milliseconds;
    EXPECT_EQ(rejected_field([](NewJob& job) { job.priority = 1001; }), "priority");
    EXPECT_EQ(rejected_field([](NewJob& job) { job.priority = -1001; }), "priority");
    EXPECT_EQ(rejected_field([](NewJob& job) { job.max_attempts = 0; }), "max_attempts");
    EXPECT_EQ(rejected_field([](NewJob& job) { job.max_attempts = 101; }), "max_attempts");
    EXPECT_EQ(rejected_field([](NewJob& job) { job.delay = milliseconds{-1}; }), "delay_ms");
    EXPECT_EQ(rejected_field([](NewJob& job) { job.delay = std::chrono::days{366} + milliseconds{1}; }),
              "delay_ms");
}

TEST(NewJobTest, ChecksRunTime) {
    const auto now = std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
    EXPECT_EQ(rejected_field([&](NewJob& job) { job.run_at = now + std::chrono::days{365}; }), "");
    EXPECT_EQ(rejected_field([&](NewJob& job) { job.run_at = now - std::chrono::days{9999}; }), "");
    EXPECT_EQ(rejected_field([&](NewJob& job) { job.run_at = now + std::chrono::days{367}; }), "run_at");
    EXPECT_EQ(rejected_field([&](NewJob& job) {
                  job.run_at = now;
                  job.delay = std::chrono::milliseconds{1};
              }),
              "run_at");
}

}  // namespace
