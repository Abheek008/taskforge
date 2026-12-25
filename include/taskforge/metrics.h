#pragma once

#include <memory>
#include <string>
#include <vector>

#include "taskforge/job_repository.h"

namespace taskforge {

// Counts what this process does, in Prometheus's format. Thread-safe.
//
// Counters start at zero with each process, so a crash loses recent counts.
// The jobs table is the source of truth. Job IDs are never labels, because
// every new label value uses memory for ever.
class Metrics {
public:
    Metrics();
    ~Metrics();
    Metrics(const Metrics&) = delete;
    Metrics& operator=(const Metrics&) = delete;

    void enqueued(const std::string& queue, bool created);

    // How long a job was due before its first attempt began.
    void waited(const std::string& queue, double seconds);
    // A handler was called, and later returned. outcome is success, failure or
    // cancelled.
    void started();
    void executed(const std::string& queue, const std::string& type, const std::string& outcome,
                  double seconds);

    // What was saved for the job.
    void completed(const std::string& queue, const std::string& type);
    void failed(const std::string& queue, const std::string& type, JobStatus now);
    void given_back(const std::string& queue);
    void result_discarded(const std::string& queue);

    void lease_expired(const ReapedJob& job);
    void heartbeat_failed();

    // Publishes a worker's counters at zero. Prometheus measures increases, so
    // it would miss the first event of a counter that only appears with it.
    void declare(const std::string& queue, const std::vector<std::string>& types);

    void set_worker_slots(int count);
    void set_overdue_handlers(int count);
    void set_queue_stats(const std::vector<QueueStats>& stats);

    // The text served at /metrics.
    std::string render() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace taskforge
