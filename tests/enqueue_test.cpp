#include <gtest/gtest.h>

#include <atomic>
#include <barrier>
#include <chrono>
#include <future>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "support/test_database.h"
#include "taskforge/client.h"
#include "taskforge/job_repository.h"

namespace {

using namespace std::chrono_literals;
using taskforge::EnqueueResult;
using taskforge::NewJob;

NewJob email_job() {
    NewJob job;
    job.type = "email";
    return job;
}

NewJob keyed_job(const std::string& key) {
    NewJob job = email_job();
    job.idempotency_key = key;
    return job;
}

class EnqueueTest : public taskforge::testing::DatabaseTest {
protected:
    void SetUp() override {
        DatabaseTest::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec("CREATE TABLE orders (id INT PRIMARY KEY)");
        tx.commit();
    }

    // Counts committed rows, as another client would see them.
    int count(const std::string& table) const {
        auto connection = connect();
        pqxx::work tx(connection);
        return tx.exec("SELECT count(*) FROM " + table).one_field().as<int>();
    }

    EnqueueResult enqueue_and_commit(const NewJob& job) const {
        auto connection = connect();
        pqxx::work tx(connection);
        const auto result = taskforge::enqueue(tx, job);
        tx.commit();
        return result;
    }

    // Waits until some session is blocked on a lock; false after 10 seconds.
    bool someone_is_waiting() const {
        auto connection = connect();
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while (std::chrono::steady_clock::now() < deadline) {
            pqxx::nontransaction tx(connection);
            if (tx.exec("SELECT EXISTS (SELECT 1 FROM pg_locks WHERE NOT granted)").one_field().as<bool>()) {
                return true;
            }
            std::this_thread::sleep_for(5ms);
        }
        return false;
    }
};

TEST_F(EnqueueTest, CommitSavesOrderAndJobTogether) {
    auto connection = connect();
    pqxx::work tx(connection);
    tx.exec("INSERT INTO orders VALUES (1)");
    taskforge::enqueue(tx, email_job());

    EXPECT_EQ(count("jobs"), 0) << "job must be invisible before commit";
    tx.commit();

    EXPECT_EQ(count("orders"), 1);
    EXPECT_EQ(count("jobs"), 1);
}

TEST_F(EnqueueTest, RollbackRemovesOrderAndJobTogether) {
    auto connection = connect();
    {
        pqxx::work tx(connection);
        tx.exec("INSERT INTO orders VALUES (1)");
        taskforge::enqueue(tx, email_job());
        tx.abort();
    }
    EXPECT_EQ(count("orders"), 0);
    EXPECT_EQ(count("jobs"), 0);
}

TEST_F(EnqueueTest, FailureAfterEnqueueRemovesJob) {
    auto connection = connect();
    EXPECT_THROW(
        {
            pqxx::work tx(connection);
            tx.exec("INSERT INTO orders VALUES (1)");
            taskforge::enqueue(tx, email_job());
            tx.exec("INSERT INTO orders VALUES (1)");  // duplicate key
            tx.commit();
        },
        pqxx::unique_violation);

    EXPECT_EQ(count("jobs"), 0);
}

TEST_F(EnqueueTest, InvalidJobLeavesTransactionUsable) {
    auto connection = connect();
    pqxx::work tx(connection);
    tx.exec("INSERT INTO orders VALUES (1)");
    EXPECT_THROW(taskforge::enqueue(tx, NewJob{}), taskforge::InvalidJob);
    tx.commit();

    EXPECT_EQ(count("orders"), 1);
    EXPECT_EQ(count("jobs"), 0);
}

TEST_F(EnqueueTest, StoresAndReadsBackEveryValue) {
    NewJob job;
    job.queue = "q'; DROP TABLE jobs; --";
    job.type = "naïve \"type\"";
    job.payload = nlohmann::json::parse(
        R"({"text": "日本 ' \" \\", "big": 9007199254740993, "list": [1, null, true, {"x": 1.5}]})");
    job.priority = -3;
    job.max_attempts = 2;
    job.delay = 90s;
    job.idempotency_key = "key";
    const auto id = enqueue_and_commit(job).id;

    auto connection = connect();
    pqxx::work tx(connection);
    const auto found = taskforge::JobRepository(tx).find(id);

    ASSERT_TRUE(found);
    EXPECT_EQ(found->id, id);
    EXPECT_EQ(found->queue, job.queue);
    EXPECT_EQ(found->type, job.type);
    EXPECT_EQ(found->payload, job.payload);
    EXPECT_EQ(found->status, taskforge::JobStatus::Pending);
    EXPECT_EQ(found->priority, -3);
    EXPECT_EQ(found->attempts, 0);
    EXPECT_EQ(found->max_attempts, 2);
    EXPECT_EQ(found->run_at - found->created_at, 90s);
    EXPECT_EQ(found->idempotency_key, "key");
    EXPECT_FALSE(found->lease_owner);
    EXPECT_FALSE(found->lease_until);
    EXPECT_FALSE(found->started_at);
    EXPECT_FALSE(found->completed_at);
}

TEST_F(EnqueueTest, RunsAtTheGivenTimeOrNowIfItHasPassed) {
    using namespace std::chrono;
    const auto now = floor<microseconds>(system_clock::now());
    NewJob later = email_job();
    later.run_at = now + 24h + 1us;
    NewJob past = email_job();
    past.run_at = now - 24h;
    const auto later_id = enqueue_and_commit(later).id;
    const auto past_id = enqueue_and_commit(past).id;

    auto connection = connect();
    pqxx::work tx(connection);
    taskforge::JobRepository repository(tx);
    EXPECT_EQ(repository.find(later_id)->run_at, later.run_at);
    const auto job = repository.find(past_id);
    EXPECT_EQ(job->run_at, job->created_at) << "a past time must not jump the queue";
}

TEST_F(EnqueueTest, FindReturnsNothingForUnknownId) {
    auto connection = connect();
    pqxx::work tx(connection);
    EXPECT_FALSE(taskforge::JobRepository(tx).find(12345));
}

TEST_F(EnqueueTest, JobsWithoutKeysAreNeverDuplicates) {
    EXPECT_TRUE(enqueue_and_commit(email_job()).created);
    EXPECT_TRUE(enqueue_and_commit(email_job()).created);
    EXPECT_EQ(count("jobs"), 2);
}

TEST_F(EnqueueTest, DuplicateKeyReturnsFirstJobUnchanged) {
    const auto first = enqueue_and_commit(keyed_job("k"));
    NewJob different = keyed_job("k");
    different.payload = {{"changed", true}};
    const auto second = enqueue_and_commit(different);

    EXPECT_TRUE(first.created);
    EXPECT_FALSE(second.created);
    EXPECT_EQ(second.id, first.id);

    auto connection = connect();
    pqxx::work tx(connection);
    EXPECT_EQ(taskforge::JobRepository(tx).find(first.id)->payload, nlohmann::json::object());
}

TEST_F(EnqueueTest, DuplicateKeyInSameTransaction) {
    auto connection = connect();
    pqxx::work tx(connection);
    const auto first = taskforge::enqueue(tx, keyed_job("k"));
    const auto second = taskforge::enqueue(tx, keyed_job("k"));
    tx.commit();

    EXPECT_FALSE(second.created);
    EXPECT_EQ(second.id, first.id);
}

TEST_F(EnqueueTest, SameKeyInAnotherQueueIsAnotherJob) {
    NewJob other = keyed_job("k");
    other.queue = "other";

    EXPECT_TRUE(enqueue_and_commit(keyed_job("k")).created);
    EXPECT_TRUE(enqueue_and_commit(other).created);
}

TEST_F(EnqueueTest, KeyOfFinishedJobIsStillTaken) {
    for (const std::string status : {"done", "dead"}) {
        const auto first = enqueue_and_commit(keyed_job(status));
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec("UPDATE jobs SET status = $1, completed_at = now() WHERE id = $2",
                pqxx::params{status, first.id});
        tx.commit();

        const auto second = enqueue_and_commit(keyed_job(status));
        EXPECT_FALSE(second.created) << status;
        EXPECT_EQ(second.id, first.id) << status;
    }
}

TEST_F(EnqueueTest, ConcurrentDuplicatesCreateOneJob) {
    constexpr int callers = 16;
    std::vector<pqxx::connection> connections;
    for (int i = 0; i < callers; ++i) {
        connections.push_back(connect());
    }

    std::barrier start(callers);
    std::atomic<int> created{0};
    std::vector<std::future<EnqueueResult>> results;
    for (auto& connection : connections) {
        results.push_back(std::async(std::launch::async, [&] {
            start.arrive_and_wait();
            pqxx::work tx(connection);
            const auto result = taskforge::enqueue(tx, keyed_job("k"));
            tx.commit();
            created += result.created ? 1 : 0;
            return result;
        }));
    }
    std::set<std::int64_t> ids;
    for (auto& result : results) {
        ids.insert(result.get().id);
    }

    EXPECT_EQ(created, 1);
    EXPECT_EQ(ids.size(), 1U);
    EXPECT_EQ(count("jobs"), 1);
}

TEST_F(EnqueueTest, DuplicateWaitsAndFindsJobCommittedMeanwhile) {
    auto connection = connect();
    pqxx::work first_tx(connection);
    const auto first = taskforge::enqueue(first_tx, keyed_job("k"));

    auto second = std::async(std::launch::async, [&] { return enqueue_and_commit(keyed_job("k")); });
    EXPECT_TRUE(someone_is_waiting());
    first_tx.commit();

    const auto result = second.get();
    EXPECT_FALSE(result.created);
    EXPECT_EQ(result.id, first.id);
}

TEST_F(EnqueueTest, DuplicateWaitsAndCreatesJobIfFirstRollsBack) {
    auto connection = connect();
    pqxx::work first_tx(connection);
    taskforge::enqueue(first_tx, keyed_job("k"));

    auto second = std::async(std::launch::async, [&] { return enqueue_and_commit(keyed_job("k")); });
    EXPECT_TRUE(someone_is_waiting());
    first_tx.abort();

    EXPECT_TRUE(second.get().created);
    EXPECT_EQ(count("jobs"), 1);
}

TEST_F(EnqueueTest, RepeatableReadReportsConflictInsteadOfGuessing) {
    auto connection = connect();
    pqxx::transaction<pqxx::isolation_level::repeatable_read> tx(connection);
    tx.exec("SELECT count(*) FROM jobs");  // takes this transaction's only snapshot
    enqueue_and_commit(keyed_job("k"));

    EXPECT_THROW(taskforge::enqueue(tx, keyed_job("k")), pqxx::serialization_failure);
}

}  // namespace
