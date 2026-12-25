// Kills real worker processes. A killed thread would not test the same thing,
// because its process could still clean up.
#include <gtest/gtest.h>

#include <chrono>
#include <csignal>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "support/eventually.h"
#include "support/process.h"
#include "support/test_database.h"

namespace {

using namespace std::chrono_literals;
using taskforge::testing::eventually;
using taskforge::testing::Process;

class CrashTest : public taskforge::testing::DatabaseTest {
protected:
    void SetUp() override {
        DatabaseTest::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        // The same tables as tests/chaos/schema.sql.
        execute(R"(
            CREATE TABLE runs (job_id BIGINT NOT NULL, attempt INTEGER NOT NULL);
            CREATE TABLE unprotected_effects (job_id BIGINT NOT NULL);
            CREATE TABLE protected_effects (job_id BIGINT PRIMARY KEY);
        )");
    }

    // Short times, so that recovery takes about two seconds. A shorter lease
    // could be lost to a stall on a busy machine, which is not what is tested.
    Process start_worker(std::map<std::string, std::string> settings = {}) const {
        const std::map<std::string, std::string> defaults{{"TASKFORGE_DATABASE_URL", connection_string()},
                                                          {"TASKFORGE_WORKERS", "2"},
                                                          {"TASKFORGE_POLL_MS", "20"},
                                                          {"TASKFORGE_LEASE_MS", "2000"},
                                                          {"TASKFORGE_HEARTBEAT_MS", "200"},
                                                          {"TASKFORGE_REAP_MS", "100"},
                                                          {"TASKFORGE_BACKOFF_BASE_MS", "1"},
                                                          {"TASKFORGE_BACKOFF_CAP_MS", "20"},
                                                          {"TASKFORGE_SHUTDOWN_MS", "10000"},
                                                          {"TASKFORGE_METRICS_PORT", "0"},
                                                          {"TASKFORGE_LOG_LEVEL", "error"}};
        settings.insert(defaults.begin(), defaults.end());
        return Process(TEST_WORKER_PATH, settings);
    }

    void execute(const std::string& sql) const {
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec(sql);
        tx.commit();
    }

    void add_job(const std::string& payload, int max_attempts = 5) const {
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec("INSERT INTO jobs (type, payload, max_attempts) VALUES ('test', $1::jsonb, $2)",
                pqxx::params{payload, max_attempts});
        tx.commit();
    }

    int number(const std::string& sql) const {
        auto connection = connect();
        pqxx::work tx(connection);
        return tx.exec(sql).one_field().as<int>();
    }

    bool becomes(const std::string& condition) const {
        return eventually([&] { return number("SELECT count(*) FROM jobs WHERE " + condition) == 1; });
    }
};

TEST_F(CrashTest, JobIsRecoveredWhenWorkerIsKilledWhileRunningIt) {
    add_job(R"({"sleep_ms": 3600000})");
    auto worker = start_worker();
    ASSERT_TRUE(eventually([&] { return number("SELECT count(*) FROM runs") == 1; }));
    worker.send(SIGKILL);
    EXPECT_EQ(worker.wait(), -SIGKILL);
    EXPECT_TRUE(becomes("status = 'running'")) << "nobody has noticed yet";

    auto other = start_worker();
    EXPECT_TRUE(becomes("status = 'done' AND attempts = 2"));
    EXPECT_EQ(number("SELECT count(*) FROM unprotected_effects"), 1);
}

// The case that makes exactly-once impossible: the work is done, but nobody
// hears of it. Only an idempotent handler avoids a second effect.
TEST_F(CrashTest, WorkIsRepeatedWhenWorkerDiesBeforeAcknowledging) {
    add_job(R"({"die": "after_effect"})");
    auto worker = start_worker();
    EXPECT_EQ(worker.wait(), -SIGKILL);

    auto other = start_worker();
    EXPECT_TRUE(becomes("status = 'done' AND attempts = 2"));
    EXPECT_EQ(number("SELECT count(*) FROM runs"), 2);
    EXPECT_EQ(number("SELECT count(*) FROM unprotected_effects"), 2);
    EXPECT_EQ(number("SELECT count(*) FROM protected_effects"), 1);
}

// A job that crashes every worker must not go round for ever.
TEST_F(CrashTest, JobThatKillsItsWorkerEveryTimeBecomesDead) {
    add_job(R"({"die": "before_effect"})", 1);
    EXPECT_EQ(start_worker().wait(), -SIGKILL);

    auto other = start_worker();
    EXPECT_TRUE(becomes("status = 'dead' AND last_error LIKE 'lease expired%'"));
}

TEST_F(CrashTest, SigtermFinishesShortJob) {
    add_job(R"({"sleep_ms": 500})");
    auto worker = start_worker();
    ASSERT_TRUE(eventually([&] { return number("SELECT count(*) FROM runs") == 1; }));
    worker.send(SIGTERM);

    EXPECT_EQ(worker.wait(), 0);
    EXPECT_EQ(number("SELECT count(*) FROM jobs WHERE status = 'done' AND attempts = 1"), 1);
}

TEST_F(CrashTest, SigtermGivesBackLongJob) {
    add_job(R"({"sleep_ms": 3600000})", 1);
    // The handler is asked to stop after 4 seconds, which leaves 1 to save that.
    auto worker = start_worker({{"TASKFORGE_SHUTDOWN_MS", "5000"}});
    ASSERT_TRUE(eventually([&] { return number("SELECT count(*) FROM runs") == 1; }));
    worker.send(SIGTERM);

    EXPECT_EQ(worker.wait(), 0);
    EXPECT_EQ(number("SELECT count(*) FROM jobs WHERE status = 'pending' AND max_attempts = 2"), 1);
    // PostgreSQL needs a moment to notice that a session has ended.
    EXPECT_TRUE(eventually([&] {
        return number(
                   "SELECT count(*) FROM pg_stat_activity WHERE datname = current_database() "
                   "AND pid <> pg_backend_pid()") == 0;
    })) << "connections were left open";
}

TEST_F(CrashTest, SigtermLeavesOnTimeAndStubbornJobIsRecovered) {
    add_job(R"({"sleep_ms": 3600000, "ignore_cancel": true})");
    auto worker = start_worker({{"TASKFORGE_SHUTDOWN_MS", "500"}});
    ASSERT_TRUE(eventually([&] { return number("SELECT count(*) FROM runs") == 1; }));
    const auto before = std::chrono::steady_clock::now();
    worker.send(SIGTERM);

    EXPECT_EQ(worker.wait(), 1);
    EXPECT_LT(std::chrono::steady_clock::now() - before, 5s);

    auto other = start_worker();
    EXPECT_TRUE(becomes("status = 'done' AND attempts = 2"));
}

// Everything at once: a large queue, several processes with a reaper each,
// random kills, and two database outages, one of them longer than a lease.
TEST_F(CrashTest, NoJobIsLostUnderRandomKillsAndOutages) {
    constexpr int jobs = 1500;
    constexpr int processes = 3;
    execute(
        "INSERT INTO jobs (type, max_attempts, payload) SELECT 'test', 50, "
        "jsonb_build_object('sleep_ms', i % 20) FROM generate_series(1, " +
        std::to_string(jobs) + ") i");
    std::vector<Process> workers;
    for (int i = 0; i < processes; ++i) {
        workers.push_back(start_worker({{"TASKFORGE_WORKERS", "4"}}));
    }

    // A worker that cannot reach the database when it starts reports that and
    // exits, so like any deployment this needs something to start it again.
    const auto restart_ended_workers = [&] {
        for (auto& worker : workers) {
            if (!worker.running()) {
                worker = start_worker({{"TASKFORGE_WORKERS", "4"}});
            }
        }
    };

    const unsigned seed = std::random_device{}();
    SCOPED_TRACE("seed " + std::to_string(seed));
    std::minstd_rand random(seed);
    for (int round = 0; round < 8; ++round) {
        std::this_thread::sleep_for(std::chrono::milliseconds{100 + random() % 300});
        auto& victim = workers[random() % processes];
        victim.send(SIGKILL);
        victim.wait();
        if (round == 2 || round == 5) {
            database().begin_outage();
            victim = start_worker({{"TASKFORGE_WORKERS", "4"}});  // this one will exit
            std::this_thread::sleep_for(round == 2 ? 300ms : 2500ms);
            database().end_outage();
        }
        restart_ended_workers();
    }

    EXPECT_TRUE(eventually(
        [&] {
            restart_ended_workers();
            return number("SELECT count(*) FROM jobs WHERE status IN ('pending', 'running')") == 0;
        },
        60s));
    EXPECT_EQ(number("SELECT count(*) FROM jobs WHERE status = 'done'"), jobs);
    EXPECT_EQ(number("SELECT count(*) FROM protected_effects"), jobs);
    RecordProperty("repeated_runs", number("SELECT count(*) FROM runs") - jobs);
}

}  // namespace
