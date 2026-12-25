#pragma once

#include <chrono>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <pqxx/pqxx>

#include "taskforge/backoff.h"
#include "taskforge/job.h"

namespace taskforge {

// The PostgreSQL channel that announces new jobs. The payload is the queue.
inline constexpr const char* notify_channel = "taskforge_jobs";

enum class ClaimOrder {
    Priority,   // highest priority first, then earliest run_at
    LongestDue  // the one job that has been due longest, whatever its priority
};

struct ClaimRequest {
    std::string queue{"default"};
    std::string worker_id{};  // becomes lease_owner
    int limit{1};
    std::chrono::milliseconds lease{std::chrono::seconds{30}};
    ClaimOrder order{ClaimOrder::Priority};
};

// Proof of which claim a worker holds. attempts never goes down, so an old
// claim can never look like a newer one, even for the same worker.
struct Claim {
    std::int64_t job_id{};
    std::string worker_id{};
    int attempt{};

    auto operator<=>(const Claim&) const = default;
};

// The claim of a job returned by JobRepository::claim().
Claim claim_of(const Job& claimed);

struct Failure {
    std::string error{};
    bool permanent{false};  // true: do not try again
    std::chrono::milliseconds retry_delay{0};
};

struct ReapedJob {
    std::int64_t id{};
    std::string queue;
    std::string type;
    JobStatus status{};
    int attempts{};
};

struct QueueStats {
    std::string queue{};
    std::int64_t pending{};
    std::int64_t running{};
    std::int64_t dead{};
    double oldest_due_seconds{};  // zero if no job is due
    std::int64_t scheduled{};     // the part of pending that is not due yet
    std::int64_t recent_done{};   // see queue_stats()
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

    std::optional<std::int64_t> find_id_by_key(const std::string& queue, const std::string& idempotency_key);

    // Marks up to `limit` due jobs as running under this worker's lease and
    // returns them, highest priority first, then earliest run_at. Jobs that
    // another transaction has locked are skipped, never waited for.
    //
    // Commit before running the jobs: until then their rows stay locked, and a
    // rollback or lost connection makes them pending again.
    //
    // ClaimOrder::LongestDue returns at most one job. It can return none while
    // jobs are waiting, if another worker takes the same one first.
    std::vector<Job> claim(const ClaimRequest& request);

    // The functions below act on a claimed job, and change it only while the
    // claim is current: same owner, same attempt, and a lease that has not
    // expired by the database's clock. This stops a worker that lost its job
    // from changing it.

    // Extends the leases and returns the claims that are still current.
    std::vector<Claim> renew(const std::vector<Claim>& claims, std::chrono::milliseconds lease);

    // Marks the job done. Returns false if the claim is no longer current.
    bool complete(const Claim& claim);

    // Makes the job pending again after the delay, or dead if the failure is
    // permanent or no attempts are left. Returns the new status, or nothing if
    // the claim is no longer current.
    std::optional<JobStatus> fail(const Claim& claim, const Failure& failure);

    // Makes the job pending again at once, for a worker that is shutting down.
    // The job is not at fault, so it gets the attempt back, as a higher
    // max_attempts. Returns false if the claim is no longer current.
    bool release(const Claim& claim);

    // Makes a dead job pending again with `extra_attempts` more tries. Raises
    // max_attempts rather than resetting attempts, because attempts must never
    // go down (see Claim). Returns false if the job does not exist or is not dead.
    bool retry_dead(std::int64_t id, int extra_attempts);

    // Takes up to `limit` jobs whose lease has expired away from their
    // workers, and returns them. Each becomes pending again after a random
    // backoff, or dead if no attempts are left. Safe to run from several
    // places at once: jobs that another transaction has locked are skipped.
    std::vector<ReapedJob> reap(int limit, const BackoffPolicy& backoff);

    // Counts unfinished and dead jobs in every queue that has any. Done jobs are
    // counted only among the newest `done_window` jobs of all queues, because
    // there can be millions and no index covers them.
    std::vector<QueueStats> queue_stats(int done_window = 0);

private:
    pqxx::transaction_base& tx_;
};

}  // namespace taskforge
