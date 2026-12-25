#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <vector>

#include "taskforge/client.h"
#include "taskforge/connection_pool.h"
#include "taskforge/job.h"
#include "taskforge/job_repository.h"

namespace taskforge {

// The database could not do the work. Nothing was written.
class Unavailable : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The connection was lost during commit, so the change may or may not exist.
class OutcomeUnknown : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Only dead jobs can be retried.
class NotDead : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Job operations that each run in a transaction of their own, for callers that
// have none, such as the REST API. To enqueue as part of your own transaction,
// use enqueue(tx, job) in client.h.
//
// Thread-safe. Every function except ready() can throw Unavailable.
class JobService {
public:
    // `notify` says whether new jobs are announced to idle workers.
    explicit JobService(ConnectionPool& pool, bool notify = true) : pool_(pool), notify_(notify) {}

    // Also throws InvalidJob or OutcomeUnknown.
    EnqueueResult enqueue(const NewJob& job);

    std::optional<Job> find(std::int64_t id);

    std::vector<Job> list(const JobFilter& filter);

    // See JobRepository::queue_stats(). Sorted by name.
    std::vector<QueueStats> queues(int done_window);

    // Makes a dead job pending again. Returns the job, or nothing if there is no
    // such job. Throws NotDead if it has another status, or OutcomeUnknown.
    std::optional<Job> retry(std::int64_t id, int extra_attempts);

    // True if the database answers.
    bool ready();

private:
    template <typename Work>
    auto run(Work work);

    ConnectionPool& pool_;
    const bool notify_;
};

}  // namespace taskforge
