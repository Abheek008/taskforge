#include <gtest/gtest.h>

#include <algorithm>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <future>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "support/test_database.h"
#include "taskforge/client.h"
#include "taskforge/job_repository.h"

namespace {

using namespace std::chrono_literals;
using taskforge::ClaimRequest;
using taskforge::Job;
using taskforge::JobRepository;
using taskforge::JobStatus;

class ClaimTest : public taskforge::testing::DatabaseTest {
protected:
    void execute(const std::string& sql) const {
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec(sql);
        tx.commit();
    }

    std::int64_t add_job() const {
        auto connection = connect();
        pqxx::work tx(connection);
        taskforge::NewJob job;
        job.type = "test";
        const auto id = taskforge::enqueue(tx, job).id;
        tx.commit();
        return id;
    }

    std::vector<Job> claim_and_commit(const ClaimRequest& request) const {
        auto connection = connect();
        pqxx::work tx(connection);
        auto jobs = JobRepository(tx).claim(request);
        tx.commit();
        return jobs;
    }

    Job find(std::int64_t id) const {
        auto connection = connect();
        pqxx::work tx(connection);
        return JobRepository(tx).find(id).value();
    }

    // Fails with a database error, rather than hanging, if a claim waits.
    static void forbid_waiting(pqxx::work& tx) {
        tx.exec("SET LOCAL lock_timeout = '2s'");
    }

    void claim_everything_concurrently(int jobs, int workers, int batch) const;
};

std::vector<std::int64_t> ids(const std::vector<Job>& jobs) {
    std::vector<std::int64_t> result;
    for (const auto& job : jobs) {
        result.push_back(job.id);
    }
    return result;
}

TEST_F(ClaimTest, MovesJobToRunningUnderLease) {
    const auto id = add_job();

    const auto claimed = claim_and_commit({.worker_id = "w1", .lease = 45s});

    ASSERT_EQ(ids(claimed), std::vector{id});
    const Job stored = find(id);
    for (const Job& job : {claimed[0], stored}) {
        EXPECT_EQ(job.status, JobStatus::Running);
        EXPECT_EQ(job.attempts, 1);
        EXPECT_EQ(job.lease_owner, "w1");
        ASSERT_TRUE(job.started_at && job.heartbeat_at && job.lease_until);
        EXPECT_GE(*job.started_at, job.created_at);
        EXPECT_EQ(*job.lease_until - *job.heartbeat_at, 45s);
        EXPECT_FALSE(job.completed_at);
    }
}

TEST_F(ClaimTest, EmptyQueueReturnsNothing) {
    EXPECT_TRUE(claim_and_commit({.worker_id = "w"}).empty());
}

TEST_F(ClaimTest, FollowsPriorityThenDueTimeThenId) {
    execute(R"(
        INSERT INTO jobs (type, priority, run_at) VALUES
            ('t', 0, now() - interval '1 min'),    -- 1
            ('t', 0, now() - interval '3 min'),    -- 2
            ('t', 5, now() - interval '1 min'),    -- 3
            ('t', 0, now() - interval '3 min'),    -- 4
            ('t', -1, now() - interval '9 min')    -- 5
    )");

    EXPECT_EQ(ids(claim_and_commit({.worker_id = "w", .limit = 3})),
              (std::vector<std::int64_t>{3, 2, 4}));
    EXPECT_EQ(ids(claim_and_commit({.worker_id = "w", .limit = 3})),
              (std::vector<std::int64_t>{1, 5}));
}

TEST_F(ClaimTest, LeavesJobsThatAreNotEligible) {
    execute(R"(
        INSERT INTO jobs (type, priority, run_at) VALUES ('future', 9, now() + interval '1 hour');
        INSERT INTO jobs (type, queue) VALUES ('t', 'other');
        INSERT INTO jobs (type, status, completed_at) VALUES ('t', 'done', now()), ('t', 'dead', now());
        INSERT INTO jobs (type, status, attempts, lease_owner, lease_until, heartbeat_at)
        VALUES ('t', 'running', 1, 'w0', now() - interval '1 min', now());
    )");

    EXPECT_TRUE(claim_and_commit({.worker_id = "w", .limit = 10}).empty());
    EXPECT_EQ(claim_and_commit({.queue = "other", .worker_id = "w", .limit = 10}).size(), 1U);
}

TEST_F(ClaimTest, SkipsJobsLockedByAnUnfinishedClaim) {
    const auto first = add_job();
    const auto second = add_job();
    auto connection_a = connect();
    auto connection_b = connect();

    pqxx::work tx_a(connection_a);
    ASSERT_EQ(ids(JobRepository(tx_a).claim({.worker_id = "a"})), std::vector{first});

    // A has not committed. B must get the other job, then nothing, at once.
    pqxx::work tx_b(connection_b);
    forbid_waiting(tx_b);
    EXPECT_EQ(ids(JobRepository(tx_b).claim({.worker_id = "b"})), std::vector{second});
    EXPECT_TRUE(JobRepository(tx_b).claim({.worker_id = "b"}).empty());
}

TEST_F(ClaimTest, ReleasesLocksWhenClaimCommits) {
    const auto id = add_job();
    auto connection_a = connect();
    pqxx::work tx_a(connection_a);
    JobRepository(tx_a).claim({.worker_id = "a"});

    const std::string lock = "SELECT 1 FROM jobs WHERE id = " + std::to_string(id) + " FOR UPDATE NOWAIT";
    EXPECT_THROW(execute(lock), pqxx::sql_error);
    tx_a.commit();
    EXPECT_NO_THROW(execute(lock));  // A is still connected, but no longer holds the row.
}

TEST_F(ClaimTest, RollbackReturnsJob) {
    const auto id = add_job();
    {
        auto connection = connect();
        pqxx::work tx(connection);
        ASSERT_EQ(JobRepository(tx).claim({.worker_id = "a"}).size(), 1U);
        tx.abort();
    }
    EXPECT_EQ(find(id).status, JobStatus::Pending);
    EXPECT_EQ(find(id).attempts, 0);
    EXPECT_EQ(ids(claim_and_commit({.worker_id = "b"})), std::vector{id});
}

TEST_F(ClaimTest, LostConnectionBeforeCommitReturnsJob) {
    const auto id = add_job();
    auto connection = connect();
    pqxx::work tx(connection);
    ASSERT_EQ(JobRepository(tx).claim({.worker_id = "a"}).size(), 1U);

    // The second argument waits up to 5 seconds for the session to end.
    execute("SELECT pg_terminate_backend(" + std::to_string(connection.backendpid()) + ", 5000)");

    EXPECT_THROW(tx.commit(), pqxx::failure);
    EXPECT_EQ(ids(claim_and_commit({.worker_id = "b"})), std::vector{id});
}

TEST_F(ClaimTest, RejectsInvalidRequests) {
    auto connection = connect();
    pqxx::work tx(connection);
    JobRepository repository(tx);
    EXPECT_THROW(repository.claim({}), std::invalid_argument);
    EXPECT_THROW(repository.claim({.worker_id = "w", .limit = 0}), std::invalid_argument);
    EXPECT_THROW(repository.claim({.worker_id = "w", .lease = 0s}), std::invalid_argument);
}

// Every worker claims until it finds nothing. Nothing completes or expires, so
// any job that is claimed twice, or never, is a bug in the claim.
void ClaimTest::claim_everything_concurrently(int jobs, int workers, int batch) const {
    execute("INSERT INTO jobs (type) SELECT 't' FROM generate_series(1, " +
            std::to_string(jobs) + ")");

    std::vector<pqxx::connection> connections;
    for (int i = 0; i < workers; ++i) {
        connections.push_back(connect());
    }

    std::barrier start(workers);
    std::vector<std::future<std::vector<std::int64_t>>> results;
    for (int i = 0; i < workers; ++i) {
        results.push_back(std::async(std::launch::async, [&, i] {
            const ClaimRequest request{
                .worker_id = "worker-" + std::to_string(i), .limit = batch, .lease = 1h};
            std::vector<std::int64_t> mine;
            start.arrive_and_wait();
            while (true) {
                pqxx::work tx(connections[static_cast<std::size_t>(i)]);
                const auto claimed = ids(JobRepository(tx).claim(request));
                tx.commit();
                if (claimed.empty()) {
                    return mine;
                }
                mine.insert(mine.end(), claimed.begin(), claimed.end());
            }
        }));
    }

    std::map<std::int64_t, std::string> owner;
    int duplicates = 0;
    int busy_workers = 0;
    for (int i = 0; i < workers; ++i) {
        const auto mine = results[static_cast<std::size_t>(i)].get();
        busy_workers += mine.empty() ? 0 : 1;
        for (const auto id : mine) {
            duplicates += owner.emplace(id, "worker-" + std::to_string(i)).second ? 0 : 1;
        }
    }

    EXPECT_EQ(duplicates, 0);
    EXPECT_EQ(owner.size(), static_cast<std::size_t>(jobs));
    EXPECT_GE(busy_workers, 2) << "the workers did not overlap, so this run proves nothing";

    // The database must agree with what each worker believes it owns.
    auto connection = connect();
    pqxx::work tx(connection);
    int wrong_rows = 0;
    const auto rows = tx.exec("SELECT id, lease_owner, status = 'running' AND attempts = 1 FROM jobs");
    for (const auto& row : rows) {
        const auto found = owner.find(row[0].as<std::int64_t>());
        const bool correct = found != owner.end() && row[2].as<bool>() &&
                             row[1].as<std::optional<std::string>>() == found->second;
        wrong_rows += correct ? 0 : 1;
    }
    EXPECT_EQ(static_cast<int>(rows.size()), jobs);
    EXPECT_EQ(wrong_rows, 0);
}

TEST_F(ClaimTest, TenThousandJobsClaimedOnceOneAtATime) {
    claim_everything_concurrently(10'000, 8, 1);
}

TEST_F(ClaimTest, TenThousandJobsClaimedOnceInBatches) {
    claim_everything_concurrently(10'000, 8, 25);
}

}  // namespace
