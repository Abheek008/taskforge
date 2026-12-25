#pragma once

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>

#include <pqxx/pqxx>

#include "taskforge/background_thread.h"
#include "taskforge/backoff.h"
#include "taskforge/metrics.h"

namespace taskforge {

struct MaintenanceOptions {
    std::string database_url{};
    std::string worker_id{};
    std::chrono::milliseconds reap_interval{std::chrono::seconds{5}};
    BackoffPolicy backoff{};
    std::chrono::milliseconds sample_interval{std::chrono::seconds{15}};
};

// One background thread, with its own connection. It returns jobs whose worker
// stopped renewing them, and measures the queues for the metrics. Every worker process runs one. They can all
// work at once, because each expired job is locked by only one of them.
class Maintenance {
public:
    explicit Maintenance(MaintenanceOptions options,
                         std::shared_ptr<Metrics> metrics = std::make_shared<Metrics>());
    ~Maintenance();  // calls stop()
    Maintenance(const Maintenance&) = delete;
    Maintenance& operator=(const Maintenance&) = delete;

    void start();
    // Returns false if the thread is still busy at the deadline, for example
    // because the network is stuck. Without a deadline it waits.
    bool stop(BackgroundThread::Deadline deadline = std::nullopt);

private:
    void run();
    void reap(pqxx::connection& connection);
    bool stopping();

    void sample(pqxx::connection& connection);

    const MaintenanceOptions options_;
    const std::shared_ptr<Metrics> metrics_;
    std::chrono::steady_clock::time_point next_sample_{};
    std::mutex mutex_;
    std::condition_variable stop_requested_;
    bool stopping_{false};  // guarded by mutex_
    BackgroundThread thread_;
};

}  // namespace taskforge
