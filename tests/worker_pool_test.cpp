#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <stdexcept>
#include <string>
#include <thread>

#include "support/eventually.h"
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
using taskforge::testing::eventually;

HandlerRegistry with_handler(Handler handler) {
    HandlerRegistry registry;
    registry.add("test", std::move(handler));
    return registry;
}

class WorkerPoolTest : public taskforge::testing::DatabaseTest {
protected:
    WorkerOptions options(int workers) const {
        return {.database_url = connection_string(),
                .workers = workers,
                .poll_interval = 20ms,
                .backoff = {.base = 0ms}};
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
        tx.exec("INSERT INTO jobs (type) SELECT 'test' FROM generate_series(1, " + std::to_string(jobs) +
                ")");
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

    EXPECT_TRUE(eventually(
        [&] { return query("SELECT count(*) FROM jobs WHERE status = 'done' AND attempts = 1") == jobs; }));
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

// More important work arrives as fast as it is done, so it never runs out.
TEST_F(WorkerPoolTest, LowPriorityIsNotStarvedUnderSustainedLoad) {
    const auto low_priority_done = [this](int fair_every) {
        auto connection = connect();
        pqxx::nontransaction(connection)
            .exec(
                "TRUNCATE jobs; "
                "INSERT INTO jobs (type, priority, run_at) SELECT 'test', 0, now() - interval '1 hour' "
                "FROM generate_series(1, 5); "
                "INSERT INTO jobs (type, priority) SELECT 'test', 1 FROM generate_series(1, 20)");
        std::atomic<int> high{0};
        std::atomic<int> low{0};
        auto fair = options(2);
        fair.fair_every = fair_every;
        WorkerPool pool(fair, with_handler([&](JobContext& context) -> Result {
                            if (context.job().priority == 0) {
                                ++low;
                                return taskforge::Success{};
                            }
                            ++high;
                            auto own = connect();
                            pqxx::work tx(own);
                            taskforge::enqueue(tx, {.type = "test", .priority = 1});
                            tx.commit();
                            return taskforge::Success{};
                        }));
        pool.start();
        EXPECT_TRUE(eventually([&] { return high >= 100; }));
        pool.stop();
        return low.load();
    };

    EXPECT_EQ(low_priority_done(0), 0) << "strict priority is expected to starve them";
    EXPECT_EQ(low_priority_done(10), 5);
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

TEST_F(WorkerPoolTest, RetryWaitsForBackoff) {
    const auto id = add_job();
    auto slow = options(1);
    slow.backoff = {.base = 1h, .cap = 1h};
    std::atomic<int> runs{0};
    WorkerPool pool(slow, with_handler([&](JobContext&) -> Result {
                        ++runs;
                        return taskforge::Retry{"service is down"};
                    }));
    pool.start();

    EXPECT_TRUE(eventually([&] { return find(id).last_error.has_value(); }));
    pool.stop();
    const auto job = find(id);
    EXPECT_EQ(job.status, JobStatus::Pending);
    EXPECT_LE(job.run_at - job.updated_at, 1h);
    EXPECT_GT(job.run_at, job.updated_at);  // a wait of exactly zero is a one in 3.6 million chance
    EXPECT_EQ(runs, 1);
}

TEST_F(WorkerPoolTest, PermanentFailureIsNotRetried) {
    const auto id = add_job();
    WorkerPool pool(options(1),
                    with_handler([](JobContext&) -> Result { return taskforge::Permanent{"bad payload"}; }));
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
    WorkerPool pool(options(2), with_handler([](JobContext&) -> Result { return taskforge::Success{}; }));
    pool.start();
    std::this_thread::sleep_for(100ms);  // several empty polls

    EXPECT_TRUE(reaches(add_job(), JobStatus::Done));
}

TEST_F(WorkerPoolTest, HoldsNoTransactionWhileHandlerRuns) {
    const auto id = add_job();
    // Name the worker's connection, to tell it from the ones this test opens.
    auto named = options(1);
    named.database_url += " application_name=worker_under_test";
    std::atomic<bool> none_open{false};
    WorkerPool pool(
        named, with_handler([&](JobContext&) -> Result {
            // The reaper may have a transaction open for a moment, so look again.
            none_open = eventually([&] {
                return query(
                           "SELECT count(*) FROM pg_stat_activity WHERE datname = current_database() "
                           "AND state LIKE 'idle in transaction%' "
                           "AND application_name = 'worker_under_test'") == 0;
            });
            return taskforge::Success{};
        }));
    pool.start();

    EXPECT_TRUE(reaches(id, JobStatus::Done));
    EXPECT_TRUE(none_open);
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

TEST_F(WorkerPoolTest, ShutdownGivesBackJobThatCooperates) {
    const auto id = add_job("test", 1);  // its only attempt
    std::promise<void> started;
    WorkerPool pool(options(1), with_handler([&](JobContext& context) -> Result {
                        started.set_value();
                        return context.sleep_for(1h) ? Result{taskforge::Success{}}
                                                     : Result{taskforge::Cancelled{}};
                    }));
    pool.start();
    started.get_future().wait();

    // Asked to stop after 4 seconds, which leaves 1 to save that.
    EXPECT_TRUE(pool.stop(5s));

    const Job job = find(id);
    EXPECT_EQ(job.status, JobStatus::Pending) << "a shutdown must not kill a job";
    EXPECT_EQ(job.attempts, 1);
    EXPECT_EQ(job.max_attempts, 2);

    WorkerPool next(options(1), with_handler([](JobContext&) -> Result { return taskforge::Success{}; }));
    next.start();
    EXPECT_TRUE(reaches(id, JobStatus::Done));
}

TEST_F(WorkerPoolTest, ShutdownDoesNotWaitForeverOrAbandonJob) {
    const auto id = add_job();
    std::promise<void> started;
    std::promise<void> let_go;
    auto released = let_go.get_future().share();
    auto short_lease = options(1);
    short_lease.lease = 600ms;
    short_lease.heartbeat = 100ms;
    WorkerPool stuck(short_lease, with_handler([&](JobContext&) -> Result {
                         started.set_value();
                         released.wait();  // ignores cancellation
                         return taskforge::Success{};
                     }));
    stuck.start();
    started.get_future().wait();

    const auto before = std::chrono::steady_clock::now();
    EXPECT_FALSE(stuck.stop(200ms));
    EXPECT_LT(std::chrono::steady_clock::now() - before, 5s);
    EXPECT_EQ(find(id).status, JobStatus::Running) << "still running here, so not handed back";

    auto quick_reaper = options(1);
    quick_reaper.reap_interval = 50ms;
    WorkerPool other(quick_reaper, with_handler([](JobContext&) -> Result { return taskforge::Success{}; }));
    other.start();
    EXPECT_TRUE(reaches(id, JobStatus::Done));
    EXPECT_EQ(find(id).attempts, 2);
    other.stop();

    let_go.set_value();  // The late result must change nothing.
    EXPECT_TRUE(stuck.stop());
    EXPECT_EQ(find(id).attempts, 2);
}

TEST_F(WorkerPoolTest, JobThatRunsTooLongIsRetriedElsewhere) {
    const auto id = add_job();
    auto limited = options(1);
    limited.max_runtime = 200ms;
    WorkerPool pool(limited, with_handler([](JobContext& context) -> Result {
                        if (context.job().attempts == 1 && !context.sleep_for(1h)) {
                            return taskforge::Cancelled{};
                        }
                        return taskforge::Success{};
                    }));
    pool.start();

    EXPECT_TRUE(reaches(id, JobStatus::Done));
    EXPECT_EQ(find(id).last_error, "exceeded the maximum runtime");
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
    WorkerPool pool(options(2), with_handler([](JobContext&) -> Result { return taskforge::Success{}; }));
    pool.start();
    // At least the two workers; maintenance connects in the background.
    EXPECT_GE(query("SELECT count(pg_terminate_backend(pid)) FROM pg_stat_activity "
                    "WHERE datname = current_database() AND pid <> pg_backend_pid()"),
              2);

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
