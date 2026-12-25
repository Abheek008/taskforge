#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <regex>
#include <string>
#include <thread>

#include "support/cutting_proxy.h"
#include "support/eventually.h"
#include "support/test_database.h"
#include "taskforge/job_repository.h"
#include "taskforge/metrics.h"
#include "taskforge/worker.h"

namespace {

using namespace std::chrono_literals;
using taskforge::CancelReason;
using taskforge::HeartbeatManager;
using taskforge::Job;
using taskforge::JobContext;
using taskforge::JobStatus;
using taskforge::Result;
using taskforge::testing::eventually;
using Clock = taskforge::Cancellation::Clock;

class HeartbeatTest : public taskforge::testing::DatabaseTest {
protected:
    void execute(const std::string& sql) const {
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec(sql);
        tx.commit();
    }

    Job add_and_claim(std::chrono::milliseconds lease) const {
        execute("INSERT INTO jobs (type) VALUES ('test')");
        auto connection = connect();
        pqxx::work tx(connection);
        auto job = taskforge::JobRepository(tx).claim({.worker_id = "w", .lease = lease}).at(0);
        tx.commit();
        return job;
    }

    Job find(std::int64_t id) const {
        auto connection = connect();
        pqxx::work tx(connection);
        return taskforge::JobRepository(tx).find(id).value();
    }

    taskforge::HeartbeatOptions options(std::chrono::milliseconds lease) const {
        return {
            .database_url = connection_string(), .worker_id = "w", .lease = lease, .interval = lease / 10};
    }
};

TEST_F(HeartbeatTest, KeepsLeaseAliveUntilReleased) {
    const auto claimed_at = Clock::now();
    const Job job = add_and_claim(2s);
    HeartbeatManager heartbeats(options(2s));
    heartbeats.start();
    {
        auto hold = heartbeats.hold(job, claimed_at);
        std::this_thread::sleep_for(4500ms);
        EXPECT_EQ(hold.cancellation().reason(), CancelReason::None);
        EXPECT_GT(find(job.id).lease_until.value() - job.lease_until.value(), 2s);
    }
    // One renewal may already be on its way, so wait for them to stop. The
    // interval is 200 ms, so a whole second without one means they have.
    EXPECT_TRUE(eventually([&] {
        const auto before = find(job.id).heartbeat_at;
        std::this_thread::sleep_for(1s);
        return find(job.id).heartbeat_at == before;
    }));
}

TEST_F(HeartbeatTest, CancelsJobTakenByAnotherWorker) {
    const Job job = add_and_claim(1min);
    auto quick = options(1min);
    quick.interval = 20ms;
    HeartbeatManager heartbeats(quick);
    heartbeats.start();
    auto hold = heartbeats.hold(job, Clock::now());

    execute("UPDATE jobs SET lease_owner = 'thief', attempts = attempts + 1");
    const auto when_stolen = find(job.id).heartbeat_at;

    EXPECT_FALSE(hold.cancellation().sleep_for(45s));
    EXPECT_EQ(hold.cancellation().reason(), CancelReason::LeaseLost);
    EXPECT_EQ(find(job.id).heartbeat_at, when_stolen) << "the new owner's lease was touched";
}

TEST_F(HeartbeatTest, StopsRenewingAfterMaximumRuntime) {
    const Job job = add_and_claim(5s);
    auto limited = options(5s);
    limited.max_runtime = 200ms;
    HeartbeatManager heartbeats(limited);
    heartbeats.start();
    auto hold = heartbeats.hold(job, Clock::now());

    EXPECT_FALSE(hold.cancellation().sleep_for(45s));
    EXPECT_EQ(hold.cancellation().reason(), CancelReason::TooSlow);
    EXPECT_TRUE(eventually([&] { return hold.cancellation().reason() == CancelReason::LeaseLost; }));
}

TEST_F(HeartbeatTest, KeepsLeaseThroughShortOutage) {
    const auto claimed_at = Clock::now();
    const Job job = add_and_claim(3s);
    HeartbeatManager heartbeats(options(3s));
    heartbeats.start();
    auto hold = heartbeats.hold(job, claimed_at);

    database().begin_outage();
    std::this_thread::sleep_for(1s);
    database().end_outage();
    std::this_thread::sleep_for(3s);  // longer than what was left of the lease

    EXPECT_EQ(hold.cancellation().reason(), CancelReason::None);
}

TEST_F(HeartbeatTest, GivesUpWhenOutageOutlastsLease) {
    const auto claimed_at = Clock::now();
    const Job job = add_and_claim(1s);
    HeartbeatManager heartbeats(options(1s));
    heartbeats.start();
    auto hold = heartbeats.hold(job, claimed_at);

    database().begin_outage();
    EXPECT_FALSE(hold.cancellation().sleep_for(45s));
    EXPECT_EQ(hold.cancellation().reason(), CancelReason::LeaseLost);
    EXPECT_LT(Clock::now() - claimed_at, 5s);
    database().end_outage();
}

class LeasedWorkerTest : public HeartbeatTest {
protected:
    // Reads name=value or name='value' from a libpq connection string.
    static std::string option(const std::string& settings, const std::string& name,
                              const std::string& fallback) {
        std::smatch match;
        const std::regex pattern("(?:^| )" + name + "='?([^ ']+)");
        return std::regex_search(settings, match, pattern) ? match[1].str() : fallback;
    }

    taskforge::WorkerOptions worker(std::chrono::milliseconds lease) const {
        return {.database_url = connection_string(),
                .workers = 1,
                .poll_interval = 20ms,
                .lease = lease,
                .heartbeat = lease / 10,
                .backoff = {.base = 0ms}};
    }

    static taskforge::HandlerRegistry handling(taskforge::Handler handler) {
        taskforge::HandlerRegistry registry;
        registry.add("test", std::move(handler));
        return registry;
    }
};

TEST_F(LeasedWorkerTest, LongJobKeepsItsLeaseAndRunsOnce) {
    execute("INSERT INTO jobs (type) VALUES ('test')");
    std::atomic<int> runs{0};
    taskforge::WorkerPool pool(worker(2s), handling([&](JobContext& context) -> Result {
                                   ++runs;
                                   return context.sleep_for(5s) ? Result{taskforge::Success{}}
                                                                : Result{taskforge::Cancelled{}};
                               }));
    pool.start();

    EXPECT_TRUE(eventually([&] { return find(1).status == JobStatus::Done; }));
    EXPECT_EQ(runs, 1);
    EXPECT_EQ(find(1).attempts, 1);
}

TEST_F(LeasedWorkerTest, ResultIsSavedAfterShortOutage) {
    execute("INSERT INTO jobs (type) VALUES ('test')");
    std::atomic<int> runs{0};
    taskforge::WorkerPool pool(
        worker(10s), handling([&](JobContext&) -> Result {
            ++runs;
            database().begin_outage();  // the database goes away before the result is saved
            return taskforge::Success{};
        }));
    pool.start();
    ASSERT_TRUE(eventually([&] { return runs == 1; }));
    std::this_thread::sleep_for(1s);
    database().end_outage();

    EXPECT_TRUE(eventually([&] { return find(1).status == JobStatus::Done; }));
    EXPECT_EQ(runs, 1);
}

// The result is saved but the answer is lost. The worker must find out that the
// result was saved, and not report the job as lost.
TEST_F(LeasedWorkerTest, SavedResultIsRecognisedWhenReplyIsLost) {
    execute("INSERT INTO jobs (type) VALUES ('test')");
    std::string host;
    std::string port;
    {
        // Where the server really is, whatever form the setting has.
        const auto connection = connect();
        const std::string settings = connection.connection_string();
        host = option(settings, "host", "127.0.0.1");
        port = option(settings, "port", "5432");
    }
    taskforge::testing::CuttingProxy proxy(host, port);
    auto options = worker(30s);
    options.database_url += " host=127.0.0.1 hostaddr=127.0.0.1 port=" + std::to_string(proxy.port()) +
                            " sslmode=disable gssencmode=disable";
    options.reap_interval = 1h;
    std::atomic<int> runs{0};
    auto metrics = std::make_shared<taskforge::Metrics>();
    taskforge::WorkerPool pool(options, handling([&](JobContext& context) -> Result {
                                   ++runs;
                                   context.sleep_for(300ms);  // let the reaper's first look finish
                                   proxy.arm("SET status = 'done'");
                                   return taskforge::Success{};
                               }),
                               metrics);
    pool.start();

    EXPECT_TRUE(eventually([&] {
        return metrics->render().find("taskforge_jobs_completed_total{queue=\"default\",type=\"test\"} 1") !=
               std::string::npos;
    }));
    pool.stop();
    EXPECT_TRUE(proxy.has_cut());
    EXPECT_NE(metrics->render().find("results_discarded_total{queue=\"default\"} 0"), std::string::npos);
    EXPECT_EQ(find(1).status, JobStatus::Done);
    EXPECT_EQ(runs, 1);
}

// A job loses its lease and is claimed again by another thread of the same
// pool. When the first handler finally returns, the second must keep its lease.
TEST_F(LeasedWorkerTest, LateHandlerDoesNotStopRenewalForNewAttempt) {
    execute("INSERT INTO jobs (type) VALUES ('test')");
    std::atomic<bool> second_started{false};
    auto options = worker(2s);
    options.workers = 2;
    options.reap_interval = 20ms;
    taskforge::WorkerPool pool(
        options, handling([&](JobContext& context) -> Result {
            if (context.job().attempts == 1) {
                execute("UPDATE jobs SET lease_until = now() - interval '1 second'");
                eventually([&] { return second_started.load(); });
                return taskforge::Success{};  // late: this attempt no longer owns the job
            }
            second_started = true;
            return context.sleep_for(5s) ? Result{taskforge::Success{}} : Result{taskforge::Cancelled{}};
        }));
    pool.start();

    EXPECT_TRUE(eventually([&] { return find(1).status == JobStatus::Done; }));
    EXPECT_EQ(find(1).attempts, 2) << "the second attempt lost its lease";
}

}  // namespace
