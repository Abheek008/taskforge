#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <future>
#include <string>
#include <vector>

#include "support/eventually.h"
#include "support/test_database.h"
#include "taskforge/job_repository.h"
#include "taskforge/worker.h"

namespace {

using namespace std::chrono_literals;
using taskforge::BackoffPolicy;
using taskforge::Job;
using taskforge::JobRepository;
using taskforge::JobStatus;
using taskforge::testing::eventually;

class ReaperTest : public taskforge::testing::DatabaseTest {
protected:
    template <typename Call>
    auto with_repository(Call call) const {
        auto connection = connect();
        pqxx::work tx(connection);
        JobRepository repository(tx);
        auto result = call(repository);
        tx.commit();
        return result;
    }

    void execute(const std::string& sql) const {
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec(sql);
        tx.commit();
    }

    void add_running(int count, const std::string& lease, int attempts = 1, int max_attempts = 5) const {
        execute(
            "INSERT INTO jobs (type, status, attempts, max_attempts, lease_owner, lease_until, "
            "heartbeat_at, started_at) SELECT 't', 'running', " +
            std::to_string(attempts) + ", " + std::to_string(max_attempts) + ", 'gone', now() + interval '" +
            lease + "', now(), now() FROM generate_series(1, " + std::to_string(count) + ")");
    }

    std::vector<taskforge::ReapedJob> reap(int limit = 1000, BackoffPolicy backoff = {}) const {
        return with_repository([&](JobRepository& r) { return r.reap(limit, backoff); });
    }

    Job find(std::int64_t id) const {
        return with_repository([&](JobRepository& r) { return r.find(id).value(); });
    }
};

TEST_F(ReaperTest, ReturnsExpiredJobToPending) {
    add_running(1, "-1 second");

    const auto reaped = reap();

    ASSERT_EQ(reaped.size(), 1U);
    EXPECT_EQ(reaped[0].status, JobStatus::Pending);
    const Job job = find(1);
    EXPECT_EQ(job.status, JobStatus::Pending);
    EXPECT_EQ(job.attempts, 1) << "the lost attempt still counts";
    EXPECT_FALSE(job.lease_owner);
    EXPECT_EQ(job.last_error, "lease expired; the worker gone stopped responding");
}

TEST_F(ReaperTest, LeavesValidLeasesAndOtherJobsAlone) {
    add_running(1, "30 seconds");
    execute("INSERT INTO jobs (type) VALUES ('t')");
    execute(
        "INSERT INTO jobs (type, status, completed_at) VALUES ('t', 'done', now()), ('t', 'dead', now())");

    EXPECT_TRUE(reap().empty());
    EXPECT_EQ(find(1).lease_owner, "gone");
}

TEST_F(ReaperTest, JobWithNoAttemptsLeftIsDead) {
    add_running(1, "-1 second", 3, 3);

    EXPECT_EQ(reap().at(0).status, JobStatus::Dead);
    EXPECT_TRUE(find(1).completed_at);
    EXPECT_TRUE(find(1).last_error);
}

TEST_F(ReaperTest, BacksOffWithinLimits) {
    add_running(500, "-1 second", 3);  // base 1 s, attempt 3: up to 8 s
    reap();

    auto connection = connect();
    pqxx::work tx(connection);
    const auto row = tx.exec(
                           "SELECT min(wait), max(wait) FROM (SELECT extract(epoch FROM run_at - "
                           "updated_at) AS wait FROM jobs)")
                         .one_row();
    EXPECT_GE(row[0].as<double>(), 0);
    EXPECT_LT(row[0].as<double>(), 1);
    EXPECT_GT(row[1].as<double>(), 7);
    EXPECT_LE(row[1].as<double>(), 8);
}

TEST_F(ReaperTest, BackoffRespectsCapAtHighAttempts) {
    add_running(100, "-1 second", 2'000'000, 2'000'001);
    reap(1000, {.base = 1s, .cap = 10s});

    auto connection = connect();
    pqxx::work tx(connection);
    EXPECT_LE(
        tx.exec("SELECT max(extract(epoch FROM run_at - updated_at)) FROM jobs").one_field().as<double>(),
        10);
}

TEST_F(ReaperTest, ConcurrentReapersHandleEachJobOnce) {
    constexpr int jobs = 500;
    constexpr int reapers = 4;
    add_running(jobs, "-1 second");
    std::barrier start(reapers);
    std::vector<std::future<std::vector<std::int64_t>>> results;
    for (int i = 0; i < reapers; ++i) {
        results.push_back(std::async(std::launch::async, [&] {
            std::vector<std::int64_t> ids;
            start.arrive_and_wait();
            for (auto reaped = reap(20); !reaped.empty(); reaped = reap(20)) {
                for (const auto& job : reaped) {
                    ids.push_back(job.id);
                }
            }
            return ids;
        }));
    }
    std::vector<std::int64_t> all;
    for (auto& result : results) {
        const auto ids = result.get();
        all.insert(all.end(), ids.begin(), ids.end());
    }
    EXPECT_EQ(all.size(), static_cast<std::size_t>(jobs));
    std::sort(all.begin(), all.end());
    EXPECT_EQ(std::adjacent_find(all.begin(), all.end()), all.end());
}

// A delayed job, its retry and its recovery each wait for their own time.
TEST_F(ReaperTest, DelayRetryAndRecoveryKeepTheirOwnTimes) {
    execute("INSERT INTO jobs (type, run_at) VALUES ('t', now() + interval '1 hour')");
    const auto claim = [&] {
        return with_repository([&](JobRepository& r) { return r.claim({.worker_id = "w"}); });
    };
    EXPECT_TRUE(claim().empty());
    execute("UPDATE jobs SET run_at = now()");
    const auto first = claim().at(0);
    with_repository(
        [&](JobRepository& r) { return r.fail(claim_of(first), {.error = "x", .retry_delay = 1h}); });
    EXPECT_TRUE(claim().empty()) << "retry before its backoff";
    execute("UPDATE jobs SET run_at = now()");
    ASSERT_EQ(claim().size(), 1U);
    execute("UPDATE jobs SET lease_until = now() - interval '1 second'");
    ASSERT_EQ(reap(10, {.base = 1h, .cap = 1h}).size(), 1U);
    EXPECT_TRUE(claim().empty()) << "recovered job before its backoff";
}

TEST_F(ReaperTest, DoesNotWaitForLockedJob) {
    add_running(1, "-1 second");
    auto connection = connect();
    pqxx::work tx(connection);
    tx.exec("SELECT 1 FROM jobs FOR UPDATE");

    EXPECT_TRUE(reap().empty());
}

// The full zombie story: A stalls, the reaper takes its job, B gets it, and
// then A wakes up and tries everything it can.
TEST_F(ReaperTest, ZombieWorkerCannotTouchReclaimedJob) {
    execute("INSERT INTO jobs (type) VALUES ('t')");
    const auto claim = [&](const std::string& worker) {
        return with_repository([&](JobRepository& r) { return r.claim({.worker_id = worker}).at(0); });
    };
    const auto zombie = claim_of(claim("A"));
    execute("UPDATE jobs SET lease_until = now() - interval '1 second'");
    ASSERT_EQ(reap(10, {.base = 0ms}).size(), 1U);

    const auto zombie_tries_everything = [&] {
        EXPECT_TRUE(with_repository([&](JobRepository& r) { return r.renew({zombie}, 1h); }).empty());
        EXPECT_FALSE(with_repository([&](JobRepository& r) { return r.complete(zombie); }));
        EXPECT_FALSE(with_repository(
            [&](JobRepository& r) { return r.fail(zombie, {.error = "zombie", .permanent = true}); }));
    };
    zombie_tries_everything();  // pending again, nobody owns it

    const Job current = claim("B");
    EXPECT_EQ(current.attempts, 2);
    zombie_tries_everything();  // B owns it
    EXPECT_EQ(find(1).lease_owner, "B");
    EXPECT_EQ(find(1).lease_until, current.lease_until);

    EXPECT_TRUE(with_repository([&](JobRepository& r) { return r.complete(claim_of(current)); }));
    zombie_tries_everything();  // finished
    EXPECT_EQ(find(1).status, JobStatus::Done);
}

// The bug that resetting attempts to zero would cause: the same worker holds
// "attempt 1" twice, and its old result is accepted.
TEST_F(ReaperTest, OldClaimStaysInvalidAfterManualRetry) {
    execute("INSERT INTO jobs (type, max_attempts) VALUES ('t', 1)");
    const auto claim = [&] {
        return claim_of(with_repository([&](JobRepository& r) { return r.claim({.worker_id = "w"}).at(0); }));
    };
    const auto old_claim = claim();
    execute("UPDATE jobs SET lease_until = now() - interval '1 second'");
    ASSERT_EQ(reap().at(0).status, JobStatus::Dead);
    ASSERT_TRUE(with_repository([&](JobRepository& r) { return r.retry_dead(1, 1); }));
    const auto new_claim = claim();

    EXPECT_FALSE(with_repository([&](JobRepository& r) { return r.complete(old_claim); }));
    EXPECT_TRUE(with_repository([&](JobRepository& r) { return r.complete(new_claim); }));
}

TEST_F(ReaperTest, WorkerPoolRecoversAbandonedJobs) {
    add_running(300, "200 milliseconds");
    std::atomic<int> runs{0};
    taskforge::HandlerRegistry handlers;
    handlers.add("t", [&](taskforge::JobContext&) -> taskforge::Result {
        ++runs;
        return taskforge::Success{};
    });
    taskforge::WorkerPool pool({.database_url = connection_string(),
                                .workers = 2,
                                .poll_interval = 20ms,
                                .reap_interval = 100ms,
                                .backoff = {.base = 0ms}},
                               std::move(handlers));
    pool.start();

    EXPECT_TRUE(eventually([&] {
        auto connection = connect();
        pqxx::work tx(connection);
        return tx.exec("SELECT count(*) FROM jobs WHERE status = 'done' AND attempts = 2")
                   .one_field()
                   .as<int>() == 300;
    }));
    EXPECT_EQ(runs, 300);
}

}  // namespace
