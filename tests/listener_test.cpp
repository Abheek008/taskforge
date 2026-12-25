#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "support/eventually.h"
#include "support/test_database.h"
#include "taskforge/client.h"
#include "taskforge/listener.h"
#include "taskforge/worker.h"

namespace {

using namespace std::chrono_literals;
using taskforge::Listener;
using taskforge::NewJob;
using taskforge::testing::eventually;

class ListenerTest : public taskforge::testing::DatabaseTest {
protected:
    void execute(const std::string& sql) const {
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec(sql);
        tx.commit();
    }

    void enqueue(const NewJob& job, int copies = 1) const {
        auto connection = connect();
        pqxx::work tx(connection);
        for (int i = 0; i < copies; ++i) {
            taskforge::enqueue(tx, job);
        }
        tx.commit();
    }

    int number(const std::string& sql) const {
        auto connection = connect();
        pqxx::work tx(connection);
        return tx.exec(sql).one_field().as<int>();
    }

    bool someone_listens() const {
        return eventually([&] {
            return number(
                       "SELECT count(*) FROM pg_stat_activity WHERE datname = current_database() "
                       "AND query ILIKE 'LISTEN%'") == 1;
        });
    }

    // Polls only once an hour, so a job that starts soon was announced.
    taskforge::WorkerOptions sleepy(int workers) const {
        return {.database_url = connection_string(), .workers = workers, .poll_interval = 1h};
    }

    taskforge::HandlerRegistry handlers() {
        taskforge::HandlerRegistry registry;
        registry.add("test", [this](taskforge::JobContext&) -> taskforge::Result {
            ++runs_;
            return taskforge::Success{};
        });
        return registry;
    }

    std::atomic<int> runs_{0};
};

TEST_F(ListenerTest, ReportsOnlyCommittedDueJobsOfItsQueue) {
    std::atomic<int> calls{0};
    Listener listener(connection_string(), "mine", [&] { ++calls; });
    listener.start();
    ASSERT_TRUE(eventually([&] { return calls == 1; })) << "called once on connecting";

    enqueue({.queue = "other", .type = "test"});
    enqueue({.queue = "mine", .type = "test", .delay = 1h});
    enqueue({.queue = "mine", .type = "test", .notify = false});
    {
        auto connection = connect();
        pqxx::work tx(connection);
        taskforge::enqueue(tx, {.queue = "mine", .type = "test"});
        tx.abort();
    }
    enqueue({.queue = "mine", .type = "test"});

    // Notifications arrive in commit order, so any wrong one came before this.
    ASSERT_TRUE(eventually([&] { return calls >= 2; }));
    EXPECT_EQ(calls, 2);
}

TEST_F(ListenerTest, StopsPromptly) {
    Listener listener(connection_string(), "q", [] {});
    listener.start();
    ASSERT_TRUE(someone_listens());
    const auto before = std::chrono::steady_clock::now();
    listener.stop();
    EXPECT_LT(std::chrono::steady_clock::now() - before, 5s);
}

TEST_F(ListenerTest, IdleWorkerStartsAnnouncedJob) {
    taskforge::WorkerPool pool(sleepy(1), handlers());
    pool.start();
    ASSERT_TRUE(someone_listens());
    std::this_thread::sleep_for(100ms);  // let the worker go to sleep

    enqueue({.type = "test"});
    EXPECT_TRUE(eventually([&] { return runs_ == 1; }));
}

// One transaction sends one notification, however many jobs it adds.
TEST_F(ListenerTest, OneNotificationIsEnoughForManyJobs) {
    std::atomic<int> running{0};
    std::atomic<int> most{0};
    taskforge::HandlerRegistry registry;
    registry.add("test", [&](taskforge::JobContext& context) -> taskforge::Result {
        const int now = ++running;
        for (int seen = most; now > seen && !most.compare_exchange_weak(seen, now);) {
        }
        context.sleep_for(300ms);
        --running;
        ++runs_;
        return taskforge::Success{};
    });
    taskforge::WorkerPool pool(sleepy(4), std::move(registry));
    pool.start();
    ASSERT_TRUE(someone_listens());
    std::this_thread::sleep_for(100ms);

    enqueue({.type = "test"}, 12);
    EXPECT_TRUE(eventually([&] { return runs_ == 12; }));
    EXPECT_EQ(most, 4) << "every idle worker should have been woken";
}

TEST_F(ListenerTest, ReconnectingWakesWorkersForMissedJobs) {
    taskforge::WorkerPool pool(sleepy(1), handlers());
    pool.start();
    ASSERT_TRUE(someone_listens());
    std::this_thread::sleep_for(100ms);

    execute(
        "SELECT pg_terminate_backend(pid, 5000) FROM pg_stat_activity "
        "WHERE datname = current_database() AND query ILIKE 'LISTEN%'");
    enqueue({.type = "test"});  // nobody is listening now
    EXPECT_TRUE(eventually([&] { return runs_ == 1; }));
}

// The correctness rule: notifications may all be lost, and jobs still run.
TEST_F(ListenerTest, JobsRunWithoutAnyNotification) {
    auto options = sleepy(2);
    options.poll_interval = 50ms;
    taskforge::WorkerPool pool(options, handlers());
    pool.start();
    enqueue({.type = "test", .notify = false}, 20);
    EXPECT_TRUE(eventually([&] { return runs_ == 20; }));
}

TEST_F(ListenerTest, PoolCanRunWithoutListening) {
    auto options = sleepy(1);
    options.poll_interval = 50ms;
    options.listen = false;
    taskforge::WorkerPool pool(options, handlers());
    pool.start();
    enqueue({.type = "test"});
    EXPECT_TRUE(eventually([&] { return runs_ == 1; }));
    EXPECT_EQ(number("SELECT count(*) FROM pg_stat_activity WHERE datname = current_database() "
                     "AND query ILIKE 'LISTEN%'"),
              0);
}

}  // namespace
