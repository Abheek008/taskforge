#pragma once

#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include <pqxx/pqxx>

#include "taskforge/background_thread.h"
#include "taskforge/cancellation.h"
#include "taskforge/job.h"
#include "taskforge/metrics.h"

namespace taskforge {

struct HeartbeatOptions {
    std::string database_url{};
    std::string worker_id{};
    std::chrono::milliseconds lease{std::chrono::seconds{30}};
    std::chrono::milliseconds interval{std::chrono::seconds{10}};
    std::chrono::milliseconds max_runtime{std::chrono::minutes{15}};
};

// Renews the leases of the jobs this worker is running, from one background
// thread with its own connection. A job that passes its maximum runtime is no
// longer renewed, so a hung handler cannot keep it for ever.
class HeartbeatManager {
public:
    // Keeps one job's lease alive until destroyed.
    class Hold {
    public:
        ~Hold();
        Hold(const Hold&) = delete;
        Hold& operator=(const Hold&) = delete;
        Cancellation& cancellation() { return *cancellation_; }

    private:
        friend class HeartbeatManager;
        Hold(HeartbeatManager& manager, Claim claim, std::shared_ptr<Cancellation> cancellation)
            : manager_(manager), claim_(std::move(claim)), cancellation_(std::move(cancellation)) {}

        HeartbeatManager& manager_;
        Claim claim_;
        std::shared_ptr<Cancellation> cancellation_;
    };

    explicit HeartbeatManager(HeartbeatOptions options,
                              std::shared_ptr<Metrics> metrics = std::make_shared<Metrics>());
    ~HeartbeatManager();  // calls stop()
    HeartbeatManager(const HeartbeatManager&) = delete;
    HeartbeatManager& operator=(const HeartbeatManager&) = delete;

    void start();
    // Stops renewing. Jobs still held then lose their leases in time.
    // Returns false if the thread is still busy at the deadline, for example
    // because the network is stuck. Without a deadline it waits.
    bool stop(BackgroundThread::Deadline deadline = std::nullopt);

    // `claimed_at` must be read before the claim was sent, so that this
    // worker's idea of when the lease ends is never later than the database's.
    Hold hold(const Job& job, Cancellation::Clock::time_point claimed_at);

    // Asks every held job to stop, and any that is held later.
    void cancel_all(CancelReason reason);

private:
    // By claim, not by job: this process can hold two claims on one job, if it
    // lost the first lease and claimed the job again before that handler ended.
    using HeldClaims = std::map<Claim, std::shared_ptr<Cancellation>>;

    void run();
    void renew(pqxx::connection& connection);
    void release(const Claim& claim);

    const HeartbeatOptions options_;
    const std::shared_ptr<Metrics> metrics_;
    std::mutex mutex_;
    std::condition_variable stop_requested_;
    HeldClaims held_;                              // guarded by mutex_
    CancelReason cancel_new_{CancelReason::None};  // guarded by mutex_
    bool stopping_{false};                         // guarded by mutex_
    BackgroundThread thread_;
};

}  // namespace taskforge
