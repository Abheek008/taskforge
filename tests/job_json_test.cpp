#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <random>
#include <string>

#include "taskforge/job_json.h"

namespace {

using nlohmann::json;
using taskforge::Timestamp;

std::string rejected_field(const json& body) {
    try {
        taskforge::new_job_from_json(body);
    } catch (const taskforge::InvalidJob& error) {
        return error.field();
    }
    return "";
}

TEST(JobJsonTest, ReadsEveryField) {
    const auto job = taskforge::new_job_from_json(json::parse(R"({
        "queue": "email", "type": "order_confirmation", "payload": {"order_id": 42},
        "priority": 7, "delay_ms": 1500, "max_attempts": 3, "idempotency_key": "k"
    })"));

    EXPECT_EQ(job.queue, "email");
    EXPECT_EQ(job.type, "order_confirmation");
    EXPECT_EQ(job.payload, (json{{"order_id", 42}}));
    EXPECT_EQ(job.priority, 7);
    EXPECT_EQ(job.delay, std::chrono::milliseconds{1500});
    EXPECT_EQ(job.max_attempts, 3);
    EXPECT_EQ(job.idempotency_key, "k");
}

TEST(JobJsonTest, UsesDefaultsForMissingFields) {
    const auto job = taskforge::new_job_from_json({{"type", "t"}});

    EXPECT_EQ(job.queue, "default");
    EXPECT_EQ(job.payload, json::object());
    EXPECT_EQ(job.max_attempts, 5);
    EXPECT_FALSE(job.idempotency_key);
}

TEST(JobJsonTest, RejectsBadRequests) {
    EXPECT_EQ(rejected_field(json::array()), "body");
    EXPECT_EQ(rejected_field(json::object()), "type");
    EXPECT_EQ(rejected_field({{"type", 1}}), "type");
    EXPECT_EQ(rejected_field({{"type", "t"}, {"priority", "1"}}), "priority");
    EXPECT_EQ(rejected_field({{"type", "t"}, {"priority", 1.5}}), "priority");
    EXPECT_EQ(rejected_field({{"type", "t"}, {"idempotency_key", nullptr}}), "idempotency_key");
}

TEST(JobJsonTest, RejectsNumbersThatWouldWrap) {
    // 4294967301 is 2^32 + 5, which becomes 5 if cut down to 32 bits.
    EXPECT_EQ(rejected_field({{"type", "t"}, {"max_attempts", 4294967301}}), "max_attempts");
    EXPECT_EQ(rejected_field({{"type", "t"}, {"priority", -4294967296}}), "priority");
    EXPECT_EQ(rejected_field({{"type", "t"}, {"delay_ms", 18446744073709551615ULL}}), "delay_ms");
}

TEST(JobJsonTest, RejectsUnknownField) {
    EXPECT_THROW(taskforge::new_job_from_json({{"type", "t"}, {"idempotencykey", "k"}}),
                 taskforge::UnknownField);
}

TEST(JobJsonTest, WritesEveryFieldWithNulls) {
    taskforge::Job job;
    job.id = 9;
    job.queue = "q";
    job.type = "t";
    job.payload = {{"a", 1}};
    job.status = taskforge::JobStatus::Dead;
    job.last_error = "boom";

    const json out = taskforge::job_to_json(job);

    EXPECT_EQ(out.size(), 18U);  // one per column
    EXPECT_EQ(out["id"], 9);
    EXPECT_EQ(out["status"], "dead");
    EXPECT_EQ(out["payload"]["a"], 1);
    EXPECT_EQ(out["last_error"], "boom");
    EXPECT_TRUE(out["lease_owner"].is_null());
    EXPECT_TRUE(out["completed_at"].is_null());
}

TEST(JobJsonTest, ParsesOnlyRealUtcTimes) {
    using namespace std::chrono;
    const Timestamp expected = sys_days{year{2028} / 2 / 29} + 23h + 59min + 58s;
    EXPECT_EQ(taskforge::parse_timestamp("2028-02-29T23:59:58Z"), expected);
    EXPECT_EQ(taskforge::parse_timestamp("2028-02-29T23:59:58.25Z"), expected + 250ms);
    EXPECT_EQ(taskforge::parse_timestamp("2028-02-29T23:59:58.000001Z"), expected + 1us);
    for (const std::string bad : {"", "2028-02-29", "2027-02-29T00:00:00Z", "2028-13-01T00:00:00Z",
                                  "2028-01-01T24:00:00Z", "2028-01-01T00:60:00Z", "2028-01-01T00:00:00",
                                  "2028-01-01T00:00:00+05:30", "2028-01-01T00:00:00.1234567Z",
                                  " 2028-01-01T00:00:00Z", "2028-01-01 00:00:00Z"}) {
        EXPECT_FALSE(taskforge::parse_timestamp(bad)) << bad;
    }
    EXPECT_EQ(rejected_field({{"type", "t"}, {"run_at", "tomorrow"}}), "run_at");
    EXPECT_EQ(rejected_field({{"type", "t"}, {"run_at", 1798279200}}), "run_at");
}

TEST(JobJsonTest, AnyTimeSurvivesFormattingAndParsing) {
    const unsigned seed = std::random_device{}();
    SCOPED_TRACE("seed " + std::to_string(seed));
    std::mt19937_64 random(seed);
    // Whole milliseconds, which is what the format keeps, from 1970 to 2100.
    std::uniform_int_distribution<std::int64_t> milliseconds(0, 4'102'444'800'000);
    for (int i = 0; i < 5000; ++i) {
        const Timestamp time{std::chrono::milliseconds{milliseconds(random)}};
        ASSERT_EQ(taskforge::parse_timestamp(taskforge::format_timestamp(time)), time);
    }
}

TEST(JobJsonTest, FormatsTimesAsUtc) {
    using namespace std::chrono;
    const Timestamp time = sys_days{year{2026} / 12 / 26} + 10h + 5min + 7s + 89'999us;
    EXPECT_EQ(taskforge::format_timestamp(time), "2026-12-26T10:05:07.089Z");
    EXPECT_EQ(taskforge::format_timestamp(Timestamp{-1us}), "1969-12-31T23:59:59.999Z");
}

}  // namespace
