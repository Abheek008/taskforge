#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <pqxx/pqxx>

#include "taskforge/job.h"

namespace taskforge {

struct ClaimRequest {
    std::string queue{"default"};
    std::string worker_id{};  // becomes lease_owner
    int limit{1};
    std::chrono::milliseconds lease{std::chrono::seconds{30}};
};

struct Failure {
    std::string error{};
    bool permanent{false};  // true: do not try again
    std::chrono::milliseconds retry_delay{0};
};

struct JobFilter {
    std::optional<std::string> queue{};
    std::optional<JobStatus> status{};
    std::optional<std::int64_t> before_id{};  // only jobs with a smaller ID
    int limit{50};
};

// The SQL for the jobs table, one statement per function. It runs in a
// transaction that the caller owns, and never begins, commits or rolls back.
class JobRepository {
public:
    explicit JobRepository(pqxx::transaction_base& tx) : tx_(tx) {}

    // Returns the new ID, or nothing if the queue already has a job with this
    // idempotency key. Does not validate; see enqueue() in client.h.
    std::optional<std::int64_t> insert(const NewJob& job);

    std::optional<Job> find(std::int64_t id);

    // Newest first. Payloads can be large, so they are left empty.
    std::vector<Job> list(const JobFilter& filter);

    std::optional<std::int64_t> find_id_by_key(const std::string& queue,
                                               const std::string& idempotency_key);

    // Marks up to `limit` due jobs as running under this worker's lease and
    // returns them, highest priority first, then earliest run_at. Jobs that
    // another transaction has locked are skipped, never waited for.
    //
    // Commit before running the jobs: until then their rows stay locked, and a
    // rollback or lost connection makes them pending again.
    std::vector<Job> claim(const ClaimRequest& request);

    // Both finish a job returned by claim(). They change it only if that claim
    // is still the current one: the owner and attempt number must match. This
    // is what stops a worker that lost its job from overwriting the new owner.

    // Marks the job done. Returns false if the claim is no longer current.
    bool complete(const Job& claimed);

    // Makes the job pending again after the delay, or dead if the failure is
    // permanent or no attempts are left. Returns the new status, or nothing if
    // the claim is no longer current.
    std::optional<JobStatus> fail(const Job& claimed, const Failure& failure);

private:
    pqxx::transaction_base& tx_;
};

}  // namespace taskforge
