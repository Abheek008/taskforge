#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <pqxx/pqxx>

#include "taskforge/handler_registry.h"

namespace taskforge {

struct WorkerOptions {
    std::string database_url{};
    std::string queue{"default"};
    int workers{4};
    std::chrono::milliseconds poll_interval{500};
    std::chrono::milliseconds lease{std::chrono::seconds{30}};
    std::chrono::milliseconds retry_delay{std::chrono::seconds{1}};
};

// Runs jobs from one queue on a fixed number of threads. Each thread owns a
// database connection and repeats: claim one job, run it, record the result.
//
// Leases are not renewed or expired yet, so if the process dies while a job is
// running, that job stays in running.
class WorkerPool {
public:
    WorkerPool(WorkerOptions options, HandlerRegistry handlers);
    ~WorkerPool();  // calls stop()

    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    // Connects every worker, then starts them. Throws if the database cannot
    // be reached. A pool can be started once.
    void start();

    // Stops claiming, waits for running jobs to finish, and returns. Safe to
    // call more than once, but only from one thread at a time.
    void stop();

    // Recorded as lease_owner. Different for every pool.
    const std::string& id() const { return id_; }

private:
    void work(pqxx::connection first_connection);
    bool run_next(pqxx::connection& connection);
    Result run_handler(const Job& job) const;
    void record(pqxx::connection& connection, const Job& job, const Result& result);

    // Waits about `duration`, or less if the pool is stopping.
    void pause(std::chrono::milliseconds duration);
    bool stopping();

    const WorkerOptions options_;
    const HandlerRegistry handlers_;
    const std::string id_;

    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable stop_requested_;
    bool started_{false};
    bool stopping_{false};  // guarded by mutex_
};

}  // namespace taskforge
