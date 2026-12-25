#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "support/eventually.h"
#include "support/test_database.h"
#include "taskforge/http_api.h"
#include "taskforge/log.h"
#include "taskforge/metrics.h"
#include "taskforge/monitoring.h"
#include "taskforge/worker.h"

namespace {

using namespace std::chrono_literals;
using taskforge::JobStatus;
using taskforge::Metrics;
using taskforge::testing::eventually;

// The value of one series, or -1 if it is not there.
double value(const std::string& text, const std::string& series) {
    const auto start = text.find("\ntaskforge_" + series + " ");
    if (start == std::string::npos) {
        return -1;
    }
    return std::stod(text.substr(text.find(' ', start + 1 + series.size())));
}

TEST(MetricsTest, CountsOutcomes) {
    Metrics metrics;
    metrics.failed("q", "t", JobStatus::Pending);
    metrics.failed("q", "t", JobStatus::Dead);
    metrics.lease_expired({.queue = "q", .type = "t", .status = JobStatus::Pending});

    const auto text = metrics.render();
    EXPECT_EQ(value(text, R"(job_failures_total{queue="q",type="t"})"), 2);
    EXPECT_EQ(value(text, R"(job_retries_total{queue="q"})"), 2);
    EXPECT_EQ(value(text, R"(jobs_dead_total{queue="q"})"), 1);
    EXPECT_EQ(value(text, R"(leases_expired_total{now="pending",queue="q"})"), 1);
}

TEST(MetricsTest, EmptiedQueueGoesToZero) {
    Metrics metrics;
    metrics.set_queue_stats(
        {{.queue = "a", .pending = 5, .oldest_due_seconds = 9}, {.queue = "b", .dead = 1}});
    metrics.set_queue_stats({{.queue = "b", .dead = 1}});

    const auto text = metrics.render();
    EXPECT_EQ(value(text, R"(queue_depth{queue="a",status="pending"})"), 0);
    EXPECT_EQ(value(text, R"(oldest_due_job_age_seconds{queue="a"})"), 0);
    EXPECT_EQ(value(text, R"(queue_depth{queue="b",status="dead"})"), 1);
}

// A worker recovers jobs of every queue, so it must be ready to count for them.
TEST(MetricsTest, RecoveryIsCountedFromZeroForEveryQueueSeen) {
    Metrics metrics;
    metrics.set_queue_stats({{.queue = "not-ours", .running = 1}});

    const auto text = metrics.render();
    EXPECT_EQ(value(text, R"(leases_expired_total{now="pending",queue="not-ours"})"), 0);
    EXPECT_EQ(value(text, R"(leases_expired_total{now="dead",queue="not-ours"})"), 0);
    EXPECT_EQ(value(text, R"(job_retries_total{queue="not-ours"})"), 0);
    EXPECT_EQ(value(text, R"(jobs_dead_total{queue="not-ours"})"), 0);
}

TEST(MetricsTest, MonitoringServerAnswers) {
    auto metrics = std::make_shared<Metrics>();
    metrics->set_worker_slots(3);
    taskforge::MonitoringServer server(metrics);
    httplib::Client client("127.0.0.1", server.start("127.0.0.1", 0));

    EXPECT_EQ(client.Get("/healthz")->status, 200);
    const auto page = client.Get("/metrics");
    EXPECT_EQ(page->status, 200);
    EXPECT_EQ(page->get_header_value("Content-Type"), "text/plain; version=0.0.4; charset=utf-8");
    EXPECT_EQ(value(page->body, "worker_slots"), 3);
}

TEST(LogTest, WritesOneJsonObjectPerLine) {
    taskforge::configure_logging("info");
    ::testing::internal::CaptureStderr();
    {
        taskforge::MonitoringServer server(std::make_shared<Metrics>());
        server.start("127.0.0.1", 0);
    }
    const std::string output = ::testing::internal::GetCapturedStderr();
    const auto first = nlohmann::json::parse(output.substr(0, output.find('\n')));
    EXPECT_EQ(first["event"], "http_listening");
    EXPECT_EQ(first["level"], "info");
    EXPECT_EQ(first["ts"].get<std::string>().back(), 'Z');
}

class MetricsDatabaseTest : public taskforge::testing::DatabaseTest {
protected:
    void execute(const std::string& sql) const {
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec(sql);
        tx.commit();
    }
};

TEST_F(MetricsDatabaseTest, RareEventsAreCountedFromZero) {
    taskforge::HandlerRegistry handlers;
    handlers.add("good", [](taskforge::JobContext&) -> taskforge::Result { return taskforge::Success{}; });
    auto metrics = std::make_shared<Metrics>();
    taskforge::WorkerPool pool({.database_url = connection_string(), .queue = "q", .workers = 1},
                               std::move(handlers), metrics);
    pool.start();

    const auto text = metrics->render();
    for (const std::string series :
         {R"(jobs_completed_total{queue="q",type="good"})", R"(job_failures_total{queue="q",type="good"})",
          R"(job_failures_total{queue="q",type="unknown"})", R"(job_retries_total{queue="q"})",
          R"(jobs_dead_total{queue="q"})", R"(leases_expired_total{now="pending",queue="q"})",
          R"(leases_expired_total{now="dead",queue="q"})", R"(results_discarded_total{queue="q"})"}) {
        EXPECT_EQ(value(text, series), 0) << series;
    }
}

TEST_F(MetricsDatabaseTest, WorkerReportsWhatHappened) {
    execute(R"(
        INSERT INTO jobs (type, max_attempts) VALUES ('good', 5), ('bad', 1), ('made-up-by-client', 1);
        INSERT INTO jobs (type, queue, run_at) VALUES ('t', 'other', now() - interval '1 minute'),
                                                      ('t', 'other', now() + interval '1 hour');
        INSERT INTO jobs (type, status, attempts, max_attempts, lease_owner, lease_until, heartbeat_at)
        VALUES ('good', 'running', 1, 1, 'gone', now(), now());
    )");
    taskforge::HandlerRegistry handlers;
    handlers.add("good", [](taskforge::JobContext&) -> taskforge::Result { return taskforge::Success{}; });
    handlers.add("bad", [](taskforge::JobContext&) -> taskforge::Result { return taskforge::Retry{"no"}; });
    auto metrics = std::make_shared<Metrics>();
    taskforge::WorkerPool pool(
        {.database_url = connection_string(), .workers = 2, .poll_interval = 20ms, .reap_interval = 50ms},
        std::move(handlers), metrics);
    pool.start();

    const auto has = [&](const std::string& series, double expected) {
        return eventually([&] { return value(metrics->render(), series) == expected; });
    };
    EXPECT_TRUE(has(R"(jobs_completed_total{queue="default",type="good"})", 1));
    EXPECT_TRUE(has(R"(job_failures_total{queue="default",type="bad"})", 1));
    EXPECT_TRUE(has(R"(job_failures_total{queue="default",type="unknown"})", 1));
    EXPECT_TRUE(has(R"(jobs_dead_total{queue="default"})", 3));
    EXPECT_TRUE(has(R"(leases_expired_total{now="dead",queue="default"})", 1));
    EXPECT_TRUE(has(R"(enqueue_to_start_seconds_count{queue="default"})", 3));
    EXPECT_TRUE(has(R"(worker_slots_busy)", 0));
    // Measured after the reaper's first pass, so it can arrive last.
    EXPECT_TRUE(has(R"(queue_depth{queue="other",status="pending"})", 2));

    const auto text = metrics->render();
    EXPECT_EQ(value(text, "worker_slots"), 2);
    EXPECT_GE(value(text, R"(oldest_due_job_age_seconds{queue="other"})"), 60);
    EXPECT_LT(value(text, R"(oldest_due_job_age_seconds{queue="other"})"), 120);
    EXPECT_EQ(text.find("made-up-by-client"), std::string::npos);
}

TEST_F(MetricsDatabaseTest, ApiCountsNewJobsAndDuplicates) {
    taskforge::ConnectionPool pool({.database_url = connection_string()});
    taskforge::JobService service(pool);
    taskforge::HttpApi api(service, 4);
    httplib::Client client("127.0.0.1", api.start("127.0.0.1", 0));
    for (int i = 0; i < 3; ++i) {
        client.Post("/v1/jobs", R"({"type":"t","queue":"q","idempotency_key":"k"})", "application/json");
    }

    const auto text = client.Get("/metrics")->body;
    EXPECT_EQ(value(text, R"(jobs_enqueued_total{queue="q",result="created"})"), 1);
    EXPECT_EQ(value(text, R"(jobs_enqueued_total{queue="q",result="duplicate"})"), 2);
    client.stop();
}

}  // namespace
