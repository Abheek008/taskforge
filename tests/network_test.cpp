// A network that stops passing data without closing anything. No error arrives,
// so every network call simply waits.
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <regex>
#include <string>
#include <thread>

#include "support/cutting_proxy.h"
#include "support/eventually.h"
#include "support/test_database.h"
#include "taskforge/job_repository.h"
#include "taskforge/worker.h"

namespace {

using namespace std::chrono_literals;
using taskforge::JobContext;
using taskforge::JobStatus;
using taskforge::Result;
using taskforge::testing::eventually;

class NetworkTest : public taskforge::testing::DatabaseTest {
protected:
    void SetUp() override {
        DatabaseTest::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        const auto connection = connect();
        const std::string settings = connection.connection_string();
        proxy_ = std::make_unique<taskforge::testing::CuttingProxy>(option(settings, "host", "127.0.0.1"),
                                                                    option(settings, "port", "5432"));
    }

    static std::string option(const std::string& settings, const std::string& name,
                              const std::string& fallback) {
        std::smatch match;
        const std::regex pattern("(?:^| )" + name + "='?([^ ']+)");
        return std::regex_search(settings, match, pattern) ? match[1].str() : fallback;
    }

    taskforge::WorkerOptions through_proxy() const {
        return {.database_url = connection_string() + " host=127.0.0.1 hostaddr=127.0.0.1 port=" +
                                std::to_string(proxy_->port()) + " sslmode=disable gssencmode=disable",
                .workers = 1,
                .poll_interval = 20ms,
                .lease = 2s,
                .heartbeat = 200ms,
                .reap_interval = 1h,
                .backoff = {.base = 0ms}};
    }

    void add_job() const {
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec("INSERT INTO jobs (type) VALUES ('test')");
        tx.commit();
    }

    taskforge::Job find(std::int64_t id) const {
        auto connection = connect();
        pqxx::work tx(connection);
        return taskforge::JobRepository(tx).find(id).value();
    }

    static taskforge::HandlerRegistry handling(taskforge::Handler handler) {
        taskforge::HandlerRegistry registry;
        registry.add("test", std::move(handler));
        return registry;
    }

    std::unique_ptr<taskforge::testing::CuttingProxy> proxy_;
};

TEST_F(NetworkTest, CutOffWorkerGivesUpAndAnotherFinishesTheJob) {
    add_job();
    std::atomic<bool> gave_up{false};
    taskforge::WorkerPool cut_off(
        through_proxy(), handling([&](JobContext& context) -> Result {
            proxy_->freeze(true);
            gave_up = !context.sleep_for(40s);  // told by its own clock; nothing else can reach it
            return taskforge::Success{};        // a late result, which must not count
        }));
    cut_off.start();
    ASSERT_TRUE(eventually([&] { return gave_up.load(); }));

    taskforge::WorkerPool healthy({.database_url = connection_string(),
                                   .workers = 1,
                                   .poll_interval = 20ms,
                                   .reap_interval = 50ms,
                                   .backoff = {.base = 0ms}},
                                  handling([](JobContext&) -> Result { return taskforge::Success{}; }));
    healthy.start();
    EXPECT_TRUE(eventually([&] { return find(1).status == JobStatus::Done; }));
    healthy.stop();

    proxy_->freeze(false);
    EXPECT_TRUE(cut_off.stop());
    EXPECT_EQ(find(1).status, JobStatus::Done);
    EXPECT_EQ(find(1).attempts, 2);
}

TEST_F(NetworkTest, ShutdownKeepsItsDeadlineWhenTheNetworkIsStuck) {
    add_job();
    std::atomic<bool> running{false};
    auto busy = through_proxy();
    busy.reap_interval = 20ms;  // so that every background thread uses the network
    taskforge::WorkerPool pool(busy, handling([&](JobContext& context) -> Result {
                                   running = true;
                                   context.sleep_for(40s);
                                   return taskforge::Cancelled{};
                               }));
    pool.start();
    ASSERT_TRUE(eventually([&] { return running.load(); }));
    proxy_->freeze(true);
    std::this_thread::sleep_for(500ms);  // let the reaper and heartbeat get stuck

    auto stopping = std::async(std::launch::async, [&] { return pool.stop(1s); });
    const bool in_time = stopping.wait_for(10s) == std::future_status::ready;
    proxy_->freeze(false);
    EXPECT_TRUE(in_time) << "stop(1s) was still waiting after 10 seconds";
    EXPECT_FALSE(stopping.get());
}

}  // namespace
