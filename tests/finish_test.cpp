// Tests JobRepository::complete and fail, which finish a claimed job.
#include <gtest/gtest.h>

#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "support/test_database.h"
#include "taskforge/job_repository.h"

namespace {

using namespace std::chrono_literals;
using taskforge::Job;
using taskforge::JobRepository;
using taskforge::JobStatus;

class FinishTest : public taskforge::testing::DatabaseTest {
protected:
    // Runs one repository call in its own committed transaction.
    template <typename Call>
    auto with_repository(Call call) const {
        auto connection = connect();
        pqxx::work tx(connection);
        JobRepository repository(tx);
        auto result = call(repository);
        tx.commit();
        return result;
    }

    Job add_and_claim(int max_attempts = 5) const {
        with_repository([&](JobRepository& r) {
            taskforge::NewJob job;
            job.type = "t";
            job.max_attempts = max_attempts;
            return r.insert(job);
        });
        return claim("w");
    }

    Job claim(const std::string& worker) const {
        return with_repository([&](JobRepository& r) {
            return r.claim({.worker_id = worker}).at(0);
        });
    }

    Job reload(const Job& job) const {
        return with_repository([&](JobRepository& r) { return r.find(job.id).value(); });
    }

    bool complete(const Job& job) const {
        return with_repository([&](JobRepository& r) { return r.complete(claim_of(job)); });
    }

    std::optional<JobStatus> fail(const Job& job, const taskforge::Failure& failure) const {
        return with_repository([&](JobRepository& r) { return r.fail(claim_of(job), failure); });
    }

    std::vector<taskforge::Claim> renew(const Job& job) const {
        return with_repository([&](JobRepository& r) { return r.renew({claim_of(job)}, 60s); });
    }

    void expire(const Job& job) const {
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec("UPDATE jobs SET lease_until = now() - interval '1 ms' WHERE id = $1",
                pqxx::params{job.id});
        tx.commit();
    }

    // Gives the job up, as the reaper does.
    void take_away(const Job& job) const {
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec("UPDATE jobs SET status = 'pending', lease_owner = NULL, lease_until = NULL, "
                "heartbeat_at = NULL WHERE id = $1", pqxx::params{job.id});
        tx.commit();
    }
};

TEST_F(FinishTest, CompleteMarksJobDone) {
    const Job job = add_and_claim();

    EXPECT_TRUE(complete(job));

    const Job done = reload(job);
    EXPECT_EQ(done.status, JobStatus::Done);
    EXPECT_TRUE(done.completed_at);
    EXPECT_FALSE(done.lease_owner);
    EXPECT_FALSE(done.lease_until);
    EXPECT_FALSE(done.heartbeat_at);
    EXPECT_FALSE(complete(job)) << "a finished job cannot be finished again";
}

TEST_F(FinishTest, FailureWithAttemptsLeftSchedulesRetry) {
    const Job job = add_and_claim();

    EXPECT_EQ(fail(job, {.error = "timeout", .retry_delay = 90s}), JobStatus::Pending);

    const Job retry = reload(job);
    EXPECT_EQ(retry.status, JobStatus::Pending);
    EXPECT_EQ(retry.attempts, 1);
    EXPECT_EQ(retry.last_error, "timeout");
    EXPECT_EQ(retry.run_at - retry.updated_at, 90s);
    EXPECT_FALSE(retry.lease_owner);
    EXPECT_FALSE(retry.completed_at);
}

TEST_F(FinishTest, FailureOnLastAttemptIsDead) {
    const Job job = add_and_claim(1);

    EXPECT_EQ(fail(job, {.error = "timeout"}), JobStatus::Dead);

    EXPECT_TRUE(reload(job).completed_at);
    EXPECT_EQ(reload(job).last_error, "timeout");
}

TEST_F(FinishTest, PermanentFailureIsDeadAtOnce) {
    const Job job = add_and_claim();

    EXPECT_EQ(fail(job, {.error = "bad payload", .permanent = true}), JobStatus::Dead);
    EXPECT_EQ(reload(job).attempts, 1);
}

TEST_F(FinishTest, StaleWorkerCannotFinishJob) {
    const Job stale = add_and_claim();
    take_away(stale);

    EXPECT_FALSE(complete(stale)) << "nobody owns the job now";

    // The same worker ID claims again, so only the attempt number differs.
    const Job current = claim("w");
    EXPECT_FALSE(complete(stale));
    EXPECT_FALSE(fail(stale, {.error = "late", .permanent = true}));
    EXPECT_EQ(reload(current).status, JobStatus::Running);
    EXPECT_FALSE(reload(current).last_error);

    Job wrong_owner = current;
    wrong_owner.lease_owner = "someone else";
    EXPECT_FALSE(complete(wrong_owner));

    EXPECT_TRUE(complete(current));
}

TEST_F(FinishTest, ExpiredLeaseCannotBeUsedEvenBeforeAnyoneNotices) {
    const Job job = add_and_claim();
    expire(job);

    EXPECT_FALSE(complete(job));
    EXPECT_FALSE(fail(job, {.error = "late"}));
    EXPECT_TRUE(renew(job).empty()) << "an expired lease must not come back to life";
    EXPECT_EQ(reload(job).status, JobStatus::Running);
}

TEST_F(FinishTest, RenewExtendsOnlyTheCurrentClaim) {
    const Job job = add_and_claim();

    EXPECT_EQ(renew(job), std::vector{claim_of(job)});
    const Job renewed = reload(job);
    EXPECT_GT(renewed.lease_until, job.lease_until);
    EXPECT_GT(renewed.heartbeat_at, job.heartbeat_at);
    EXPECT_EQ(renewed.updated_at, job.updated_at) << "a heartbeat is not a state change";

    Job other = job;
    other.lease_owner = "someone else";
    EXPECT_TRUE(renew(other).empty());
    other = job;
    other.attempts = 2;
    EXPECT_TRUE(renew(other).empty());
    EXPECT_EQ(reload(job).lease_until, renewed.lease_until);
}

TEST_F(FinishTest, StoresUnusualErrorText) {
    const Job job = add_and_claim();
    const std::string error = std::string("bad \xff byte, nul ") + '\0' + ", " + std::string(5000, 'x');

    EXPECT_EQ(fail(job, {.error = error}), JobStatus::Pending);

    const std::string stored = reload(job).last_error.value();
    EXPECT_EQ(stored.rfind("bad \xEF\xBF\xBD byte, nul ?, xxx", 0), 0U) << stored.substr(0, 40);
    EXPECT_LT(stored.size(), 4200U);
}

TEST_F(FinishTest, RejectsJobThatWasNeverClaimed) {
    EXPECT_THROW(complete(Job{}), std::invalid_argument);
}

}  // namespace
