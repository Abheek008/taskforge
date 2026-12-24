#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <stdexcept>
#include <string>
#include <thread>

#include "support/test_database.h"
#include "taskforge/client.h"
#include "taskforge/job_repository.h"
#include "taskforge/worker.h"

namespace {

using namespace std::chrono_literals;
using taskforge::Handler;
using taskforge::HandlerRegistry;
using taskforge::Job;
using taskforge::JobContext;
using taskforge::JobStatus;
using taskforge::Result;
using taskforge::WorkerOptions;
using taskforge::WorkerPool;

bool eventually(const std::function<bool()>& condition) {
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(5ms);
    }
    return condition();
}

HandlerRegistry with_handler(Handler handler) {
    HandlerRegistry registry;
    registry.add("test", std::move(handler));
    return registry;
}

class WorkerPoolTest : public taskforge::testing::DatabaseTest {
protected:
    WorkerOptions options(int workers) const {
        return {.database_url = connection_string(), .workers = workers,
                .poll_interval = 20ms, .retry_delay = 0ms};
    }

    std::int64_t add_job(const std::string& type = "test", int max_attempts = 5) const {
        auto connection = connect();
        pqxx::work tx(connection);
        const auto id = taskforge::enqueue(tx, {.type = type, .max_attempts = max_attempts}).id;
        tx.commit();
        return id;
    }

    Job find(std::int64_t id) const {
        auto connection = connect();
        pqxx::work tx(connection);
        return taskforge::JobRepository(tx).find(id).value();
    }

    int query(const std::string& sql) const {
        auto connection = connect();
        pqxx::nontransaction tx(connection);
        return tx.exec(sql).one_field().as<int>();
    }

    bool reaches(std::int64_t id, JobStatus status) const {
        return eventually([&] { return find(id).status == status; });
    }
};

TEST_F(WorkerPoolTest, RunsEveryJobOnce) {
    constexpr int jobs = 1000;
    auto connection = connect();
    {
        pqxx::work tx(connection);
        tx.exec("CREATE TABLE runs (job_id BIGINT)");
        tx.exec("INSERT INTO jobs (type) SELECT 'test' FROM generate_series(1, " +
                std::to_string(jobs) + ")");
        tx.commit();
    }
    std::atomic<int> runs{0};
    std::atomic<std::int64_t> id_sum{0};
    WorkerPool pool(options(4), with_handler([&](JobContext& context) -> Result {
        ++runs;
        id_sum += context.job().id;
        return taskforge::Success{};
    }));
    pool.start();

    EXPECT_TRUE(eventually([&] {
        return query("SELECT count(*) FROM jobs WHERE status = 'done' AND attempts = 1") == jobs;
    }));
    pool.stop();
    EXPECT_EQ(runs, jobs);
    EXPECT_EQ(id_sum, std::int64_t{jobs} * (jobs + 1) / 2);
}

TEST_F(WorkerPoolTest, RunsJobsAtTheSameTime) {
    constexpr int workers = 3;
    for (int i = 0; i < workers; ++i) {
        add_job();
    }
    // Each handler waits until all three are running, which one thread cannot do.
    std::atomic<int> running{0};
    std::atomic<int> met{0};
    WorkerPool pool(options(workers), with_handler([&](JobContext&) -> Result {
        ++running;
        met += eventually([&] { return running == workers; }) ? 1 : 0;
        return taskforge::Success{};
    }));
    pool.start();

    EXPECT_TRUE(eventually([&] { return met == workers; }));
}

TEST_F(WorkerPoolTest, RetriesUntilSuccess) {
    const auto id = add_job();
    WorkerPool pool(options(1), with_handler([](JobContext& context) -> Result {
        if (context.job().attempts < 3) {
            return taskforge::Retry{"not yet"};
        }
        return taskforge::Success{};
    }));
    pool.start();

    EXPECT_TRUE(reaches(id, JobStatus::Done));
    EXPECT_EQ(find(id).attempts, 3);
}

TEST_F(WorkerPoolTest, JobDiesWhenAttemptsRunOut) {
    const auto id = add_job("test", 3);
    std::atomic<int> runs{0};
    WorkerPool pool(options(2), with_handler([&](JobContext&) -> Result {
        ++runs;
        return taskforge::Retry{"always fails"};
    }));
    pool.start();

    EXPECT_TRUE(reaches(id, JobStatus::Dead));
    pool.stop();
    EXPECT_EQ(runs, 3);
    EXPECT_EQ(find(id).last_error, "always fails");
}

TEST_F(WorkerPoolTest, PermanentFailureIsNotRetried) {
    const auto id = add_job();
    WorkerPool pool(options(1), with_handler([](JobContext&) -> Result {
        return taskforge::Permanent{"bad payload"};
    }));
    pool.start();

    EXPECT_TRUE(reaches(id, JobStatus::Dead));
    EXPECT_EQ(find(id).attempts, 1);
}

TEST_F(WorkerPoolTest, SurvivesExceptions) {
    const auto id = add_job();
    WorkerPool pool(options(1), with_handler([](JobContext& context) -> Result {
        switch (context.job().attempts) {
            case 1: throw std::runtime_error("boom");
            case 2: throw 42;  // NOLINT: deliberately not a std::exception
            default: return taskforge::Success{};
        }
    }));
    pool.start();

    EXPECT_TRUE(reaches(id, JobStatus::Done));
    EXPECT_EQ(find(id).attempts, 3);
    EXPECT_EQ(find(id).last_error, "handler threw something that is not a std::exception");
}

TEST_F(WorkerPoolTest, UnknownTypeIsRetriedThenDead) {
    const auto id = add_job("mystery", 2);
    WorkerPool pool(options(1), HandlerRegistry{});
    pool.start();

    EXPECT_TRUE(reaches(id, JobStatus::Dead));
    EXPECT_EQ(find(id).attempts, 2);
    EXPECT_EQ(find(id).last_error, "no handler is registered for type mystery");
}

TEST_F(WorkerPoolTest, FindsJobsAddedWhileIdle) {
    WorkerPool pool(options(2), with_handler([](JobContext&) -> Result {
        return taskforge::Success{};
    }));
    pool.start();
    std::this_thread::sleep_for(100ms);  // several empty polls

    EXPECT_TRUE(reaches(add_job(), JobStatus::Done));
}

TEST_F(WorkerPoolTest, HoldsNoTransactionWhileHandlerRuns) {
    const auto id = add_job();
    // Name the worker's connection, to tell it from the ones this test opens.
    auto named = options(1);
    named.database_url += " application_name=worker_under_test";
    std::atomic<int> idle_connections{-1};
    WorkerPool pool(named, with_handler([&](JobContext&) -> Result {
        // "idle", as opposed to "idle in transaction".
        idle_connections = query("SELECT count(*) FROM pg_stat_activity WHERE datname = "
                                 "current_database() AND state = 'idle' "
                                 "AND application_name = 'worker_under_test'");
        return taskforge::Success{};
    }));
    pool.start();

    EXPECT_TRUE(reaches(id, JobStatus::Done));
    EXPECT_EQ(idle_connections, 1);
}

TEST_F(WorkerPoolTest, StopWaitsForRunningJobAndClaimsNoMore) {
    const auto first = add_job();
    const auto second = add_job();
    std::promise<void> started;
    WorkerPool pool(options(1), with_handler([&](JobContext&) -> Result {
        started.set_value();
        std::this_thread::sleep_for(300ms);
        return taskforge::Success{};
    }));
    pool.start();
    started.get_future().wait();

    pool.stop();

    EXPECT_EQ(find(first).status, JobStatus::Done);
    EXPECT_EQ(find(second).status, JobStatus::Pending);
}

TEST_F(WorkerPoolTest, StopDoesNotWaitForPollInterval) {
    auto slow = options(4);
    slow.poll_interval = 1h;
    WorkerPool pool(slow, HandlerRegistry{});
    pool.start();
    std::this_thread::sleep_for(100ms);

    const auto before = std::chrono::steady_clock::now();
    pool.stop();
    EXPECT_LT(std::chrono::steady_clock::now() - before, 5s);
}

TEST_F(WorkerPoolTest, LateResultDoesNotOverwriteNewOwner) {
    const auto id = add_job();
    std::atomic<bool> finished{false};
    WorkerPool pool(options(1), with_handler([&](JobContext&) -> Result {
        // Another worker takes the job over while this handler runs.
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec("UPDATE jobs SET lease_owner = 'new owner', attempts = attempts + 1");
        tx.commit();
        finished = true;
        return taskforge::Success{};
    }));
    pool.start();
    EXPECT_TRUE(eventually([&] { return finished.load(); }));
    pool.stop();

    EXPECT_EQ(find(id).status, JobStatus::Running);
    EXPECT_EQ(find(id).lease_owner, "new owner");
}

TEST_F(WorkerPoolTest, ReconnectsAfterLosingConnections) {
    WorkerPool pool(options(2), with_handler([](JobContext&) -> Result {
        return taskforge::Success{};
    }));
    pool.start();
    EXPECT_EQ(query("SELECT count(pg_terminate_backend(pid)) FROM pg_stat_activity "
                    "WHERE datname = current_database() AND pid <> pg_backend_pid()"), 2);

    EXPECT_TRUE(reaches(add_job(), JobStatus::Done));
}

TEST_F(WorkerPoolTest, StartReportsUnreachableDatabase) {
    WorkerPool pool({.database_url = "host=127.0.0.1 port=1 connect_timeout=2"}, HandlerRegistry{});
    EXPECT_THROW(pool.start(), pqxx::broken_connection);
}

TEST(WorkerPoolOptionsTest, RejectsZeroWorkers) {
    EXPECT_THROW(WorkerPool({.workers = 0}, HandlerRegistry{}), std::invalid_argument);
}

}  // namespace
