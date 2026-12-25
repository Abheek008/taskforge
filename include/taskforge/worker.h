#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <pqxx/pqxx>

#include "taskforge/backoff.h"
#include "taskforge/handler_registry.h"
#include "taskforge/heartbeat.h"
#include "taskforge/job_repository.h"
#include "taskforge/listener.h"
#include "taskforge/maintenance.h"
#include "taskforge/metrics.h"

namespace taskforge {

struct WorkerOptions {
    std::string database_url{};
    std::string queue{"default"};
    int workers{4};
    std::chrono::milliseconds poll_interval{500};
    // Every Nth claim takes the job that has been due longest, whatever its
    // priority, so that low priorities cannot wait for ever. 0 turns it off.
    int fair_every{10};
    // Also wake up when PostgreSQL announces a job. Polling goes on regardless.
    bool listen{true};
    std::chrono::milliseconds lease{std::chrono::seconds{30}};
    std::chrono::milliseconds heartbeat{std::chrono::seconds{10}};
    std::chrono::milliseconds max_runtime{std::chrono::minutes{15}};
    std::chrono::milliseconds reap_interval{std::chrono::seconds{5}};
    BackoffPolicy backoff{};
};

// Runs jobs from one queue on a fixed number of threads. Each thread owns a
// database connection and repeats: claim one job, run it, record the result.
//
// Up to three more threads renew the leases of running jobs, recover jobs from
// workers that died, and listen for new jobs.
class WorkerPool {
public:
    WorkerPool(WorkerOptions options, HandlerRegistry handlers,
               std::shared_ptr<Metrics> metrics = std::make_shared<Metrics>());

    // Stops, and waits as long as it takes for running handlers to return.
    ~WorkerPool();

    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    // Connects every worker, then starts them. Throws if the database cannot
    // be reached. A pool can be started once.
    void start();

    // Stops claiming and lets running jobs finish. After 80% of `grace` it asks
    // the remaining handlers to stop, and the jobs of those that do go back to
    // the queue at once.
    //
    // Returns false if a handler, or a call to the database, has still not
    // returned when the time is up. A handler's job is then not handed back,
    // because two copies could run together. Its lease is no longer renewed, so
    // another worker recovers it. The process should now exit; destroying the
    // pool would wait for whatever is stuck.
    //
    // Safe to call again, but only from one thread at a time.
    bool stop(std::chrono::milliseconds grace = std::chrono::seconds{25});

    // Recorded as lease_owner. Different for every pool.
    const std::string& id() const { return id_; }

private:
    void work(pqxx::connection first_connection);
    bool run_next(pqxx::connection& connection);
    std::vector<Job> claim_one(pqxx::connection& connection);
    Result run_handler(const Job& job, Cancellation& cancellation) const;
    void record(pqxx::connection& connection, const Job& job, const Result& result,
                Cancellation& cancellation);
    std::string metric_type(const Job& job) const;
    void report(const Job& job, const std::optional<Failure>& failure, bool give_back,
                std::optional<JobStatus> status);
    std::optional<JobStatus> try_record(pqxx::connection& connection, const Job& job,
                                        const std::optional<Failure>& failure, bool give_back);

    // Waits about `duration`, or less if the pool is stopping.
    void pause(std::chrono::milliseconds duration);
    // The same, but also ends when a job is announced.
    void wait_for_job();
    void wake();
    bool stopping();
    bool wait_for_workers(std::chrono::steady_clock::time_point deadline);
    void join();

    const WorkerOptions options_;
    const HandlerRegistry handlers_;
    const std::string id_;
    const std::shared_ptr<Metrics> metrics_;
    HeartbeatManager heartbeats_;
    Maintenance maintenance_;
    Listener listener_;

    std::atomic<unsigned> claims_{0};
    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable stop_requested_;
    std::condition_variable worker_finished_;
    std::condition_variable job_announced_;
    // Wake-ups not yet used. Kept as a count, because an announcement can come
    // after a worker finds nothing and before it waits. Guarded by mutex_.
    int wake_ups_{0};
    bool started_{false};
    int working_{0};        // threads that have not finished; guarded by mutex_
    bool stopping_{false};  // guarded by mutex_
};

}  // namespace taskforge
