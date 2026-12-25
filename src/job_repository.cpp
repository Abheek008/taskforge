#include "taskforge/job_repository.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string>
#include <tuple>

namespace taskforge {
namespace {

// Times are read as whole microseconds since 1970, which avoids parsing text
// that depends on the session's time zone and date style.
std::string columns_with_payload(const std::string& payload) {
    return "id, queue, type, " + payload + " AS payload, " + R"(
           status, priority, attempts, max_attempts,
           lease_owner, idempotency_key, last_error,
           (extract(epoch FROM run_at)       * 1000000)::bigint AS run_at,
           (extract(epoch FROM lease_until)  * 1000000)::bigint AS lease_until,
           (extract(epoch FROM heartbeat_at) * 1000000)::bigint AS heartbeat_at,
           (extract(epoch FROM created_at)   * 1000000)::bigint AS created_at,
           (extract(epoch FROM updated_at)   * 1000000)::bigint AS updated_at,
           (extract(epoch FROM started_at)   * 1000000)::bigint AS started_at,
           (extract(epoch FROM completed_at) * 1000000)::bigint AS completed_at
)";
}

const std::string job_columns = columns_with_payload("payload::text");

// Starts the jobs listed in "claimed".
const std::string start_claimed = R"(
    UPDATE jobs
    SET status = 'running',
        attempts = attempts + 1,
        lease_owner = $3,
        lease_until = now() + $4 * interval '1 ms',
        heartbeat_at = now(),
        started_at = now(),
        updated_at = now()
    FROM claimed
    WHERE id = claimed_id
    RETURNING )" + job_columns;

// Lists the priorities that have pending jobs, highest first, with one index
// lookup each. The jobs_claim index is ordered by priority and then run_at, so
// within one priority a search can stop at the first job that is not due. A
// plain ORDER BY priority DESC, run_at would instead read every future job of
// a high priority before reaching a due job of a lower one.
const std::string priority_levels = R"(
    levels (level) AS (
        (SELECT priority FROM jobs WHERE queue = $1 AND status = 'pending'
         ORDER BY priority DESC LIMIT 1)
        UNION ALL
        SELECT (SELECT priority FROM jobs
                WHERE queue = $1 AND status = 'pending' AND priority < level
                ORDER BY priority DESC LIMIT 1)
        FROM levels WHERE level IS NOT NULL
    )
)";

// "claimed" picks and locks the rows; the UPDATE changes exactly those. SKIP
// LOCKED makes concurrent claimers move on to different rows. Levels are
// visited in order, and only until enough jobs are found. claimed_id is named
// so that "id" in job_columns can only mean jobs.id.
const std::string claim_sql = "WITH RECURSIVE" + priority_levels + R"(,
    claimed AS (
        SELECT claimed_id
        FROM levels CROSS JOIN LATERAL (
            SELECT id AS claimed_id
            FROM jobs
            WHERE queue = $1 AND status = 'pending' AND priority = level AND run_at <= now()
            ORDER BY run_at, id
            LIMIT $2
            FOR UPDATE SKIP LOCKED
        ) AS due
        WHERE level IS NOT NULL
        LIMIT $2
    )
)" + start_claimed;

// Each priority offers its longest-due job, and the oldest of those is locked.
// Only that one is locked, so claims by priority are not disturbed. run_at is
// checked again on the locked row, in case it was rescheduled meanwhile. $2, the
// limit, is not needed here but must be mentioned to have a type.
const std::string claim_longest_due_sql = "WITH RECURSIVE" + priority_levels + R"(,
    claimed AS (
        SELECT id AS claimed_id
        FROM jobs
        WHERE status = 'pending' AND run_at <= now() AND $2::int > 0 AND id = (
            SELECT due.id
            FROM levels CROSS JOIN LATERAL (
                SELECT id, run_at
                FROM jobs
                WHERE queue = $1 AND status = 'pending' AND priority = level AND run_at <= now()
                ORDER BY run_at, id
                LIMIT 1
            ) AS due
            WHERE level IS NOT NULL
            ORDER BY due.run_at, due.id
            LIMIT 1
        )
        FOR UPDATE SKIP LOCKED
    )
)" + start_claimed;

Timestamp to_timestamp(std::int64_t microseconds) {
    return Timestamp{std::chrono::microseconds{microseconds}};
}

std::optional<Timestamp> optional_timestamp(const pqxx::row& row, const char* column) {
    const auto microseconds = row[column].as<std::optional<std::int64_t>>();
    return microseconds ? std::optional{to_timestamp(*microseconds)} : std::nullopt;
}

Job read_job(const pqxx::row& row) {
    const auto status_text = row["status"].as<std::string>();
    const auto status = parse_job_status(status_text);
    if (!status) {
        throw std::runtime_error("unknown job status in database: " + status_text);
    }

    Job job;
    job.id = row["id"].as<std::int64_t>();
    job.queue = row["queue"].as<std::string>();
    job.type = row["type"].as<std::string>();
    job.payload = nlohmann::json::parse(row["payload"].as<std::string>());
    job.status = *status;
    job.priority = row["priority"].as<int>();
    job.attempts = row["attempts"].as<int>();
    job.max_attempts = row["max_attempts"].as<int>();
    job.run_at = to_timestamp(row["run_at"].as<std::int64_t>());
    job.lease_owner = row["lease_owner"].as<std::optional<std::string>>();
    job.lease_until = optional_timestamp(row, "lease_until");
    job.heartbeat_at = optional_timestamp(row, "heartbeat_at");
    job.idempotency_key = row["idempotency_key"].as<std::optional<std::string>>();
    job.last_error = row["last_error"].as<std::optional<std::string>>();
    job.created_at = to_timestamp(row["created_at"].as<std::int64_t>());
    job.updated_at = to_timestamp(row["updated_at"].as<std::int64_t>());
    job.started_at = optional_timestamp(row, "started_at");
    job.completed_at = optional_timestamp(row, "completed_at");
    return job;
}

std::vector<Job> read_jobs(const pqxx::result& rows) {
    std::vector<Job> jobs;
    jobs.reserve(static_cast<std::size_t>(rows.size()));
    for (const auto& row : rows) {
        jobs.push_back(read_job(pqxx::row(row)));
    }
    return jobs;
}

// Error text comes from anywhere, so it may hold bytes that PostgreSQL refuses.
// Rejecting it would leave the job stuck in running, so replace them instead.
std::string storable_text(const std::string& text) {
    using nlohmann::json;
    auto clean =
        json::parse(json(text).dump(-1, ' ', false, json::error_handler_t::replace)).get<std::string>();
    std::replace(clean.begin(), clean.end(), '\0', '?');
    return clean;
}

// Every change to a claimed job uses this condition, with the claim as $1 to $3.
const std::string claim_is_current =
    " WHERE id = $1 AND lease_owner = $2 AND attempts = $3"
    " AND status = 'running' AND lease_until > now() ";

std::optional<std::int64_t> optional_id(const pqxx::result& rows) {
    if (rows.empty()) {
        return std::nullopt;
    }
    return rows.one_field().as<std::int64_t>();
}

}  // namespace

std::optional<std::int64_t> JobRepository::insert(const NewJob& job) {
    // ON CONFLICT must repeat the partial index's WHERE clause to match it.
    const auto rows = tx_.exec(
        R"(
            WITH inserted AS (
                INSERT INTO jobs (queue, type, payload, priority, max_attempts, run_at, idempotency_key)
                VALUES ($1, $2, $3::jsonb, $4, $5,
                        CASE WHEN $8::bigint IS NULL THEN now() + $6 * interval '1 ms'
                             ELSE greatest(now(), to_timestamp($8::bigint / 1000000.0)) END, $7)
                ON CONFLICT (queue, idempotency_key) WHERE idempotency_key IS NOT NULL
                DO NOTHING
                RETURNING id, queue, run_at
            )
            SELECT id, CASE WHEN $9 AND run_at <= now() THEN pg_notify($10, queue) END
            FROM inserted
        )",
        pqxx::params{
            job.queue, job.type, job.payload.dump(), job.priority, job.max_attempts,
            static_cast<std::int64_t>(job.delay.count()), job.idempotency_key,
            job.run_at ? std::optional<std::int64_t>{job.run_at->time_since_epoch().count()} : std::nullopt,
            job.notify, notify_channel});
    // PostgreSQL delivers the notification only if this transaction commits.
    return rows.empty() ? std::nullopt : std::optional{rows.one_row()[0].as<std::int64_t>()};
}

std::optional<Job> JobRepository::find(std::int64_t id) {
    const auto rows = tx_.exec("SELECT " + job_columns + " FROM jobs WHERE id = $1", pqxx::params{id});
    if (rows.empty()) {
        return std::nullopt;
    }
    return read_job(rows.one_row());
}

std::vector<Job> JobRepository::list(const JobFilter& filter) {
    std::optional<std::string> status;
    if (filter.status) {
        status = to_string(*filter.status);
    }
    const auto rows = tx_.exec("SELECT " + columns_with_payload("'{}'") + R"(
            FROM jobs
            WHERE ($1::text IS NULL OR queue = $1)
              AND ($2::text IS NULL OR status = $2)
              AND ($3::bigint IS NULL OR id < $3)
            ORDER BY id DESC
            LIMIT $4
        )",
                               pqxx::params{filter.queue, status, filter.before_id, filter.limit});
    return read_jobs(rows);
}

std::optional<std::int64_t> JobRepository::find_id_by_key(const std::string& queue,
                                                          const std::string& idempotency_key) {
    return optional_id(tx_.exec("SELECT id FROM jobs WHERE queue = $1 AND idempotency_key = $2",
                                pqxx::params{queue, idempotency_key}));
}

std::vector<Job> JobRepository::claim(const ClaimRequest& request) {
    if (request.worker_id.empty()) {
        throw std::invalid_argument("worker_id must not be empty");
    }
    if (request.limit < 1) {
        throw std::invalid_argument("claim limit must be at least 1");
    }
    if (request.lease <= std::chrono::milliseconds{0}) {
        throw std::invalid_argument("lease must be positive");
    }

    const auto rows = tx_.exec(request.order == ClaimOrder::Priority ? claim_sql : claim_longest_due_sql,
                               pqxx::params{request.queue, request.limit, request.worker_id,
                                            static_cast<std::int64_t>(request.lease.count())});

    std::vector<Job> jobs = read_jobs(rows);
    // PostgreSQL does not promise that RETURNING keeps the CTE's order.
    std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) {
        return std::tuple(-a.priority, a.run_at, a.id) < std::tuple(-b.priority, b.run_at, b.id);
    });
    return jobs;
}

Claim claim_of(const Job& claimed) {
    if (!claimed.lease_owner) {
        throw std::invalid_argument("job was not returned by claim()");
    }
    return {.job_id = claimed.id, .worker_id = *claimed.lease_owner, .attempt = claimed.attempts};
}

std::vector<Claim> JobRepository::renew(const std::vector<Claim>& claims, std::chrono::milliseconds lease) {
    std::vector<std::int64_t> ids;
    std::vector<std::string> workers;
    std::vector<int> attempts;
    for (const auto& claim : claims) {
        ids.push_back(claim.job_id);
        workers.push_back(claim.worker_id);
        attempts.push_back(claim.attempt);
    }
    const auto rows = tx_.exec(
        R"(
            UPDATE jobs
            SET lease_until = now() + $4 * interval '1 ms', heartbeat_at = now()
            FROM unnest($1::bigint[], $2::text[], $3::int[]) AS held (job_id, worker_id, attempt)
            WHERE id = job_id AND lease_owner = worker_id AND attempts = attempt
              AND status = 'running' AND lease_until > now()
            RETURNING id, lease_owner, attempts
        )",
        // tx_ tells libpqxx the encoding, which it needs for an array of text.
        pqxx::params{tx_, ids, workers, attempts, static_cast<std::int64_t>(lease.count())});
    std::vector<Claim> renewed;
    for (const auto& row : rows) {
        renewed.push_back({.job_id = row[0].as<std::int64_t>(),
                           .worker_id = row[1].as<std::string>(),
                           .attempt = row[2].as<int>()});
    }
    return renewed;
}

bool JobRepository::complete(const Claim& claim) {
    const auto result = tx_.exec(
        R"(
            UPDATE jobs
            SET status = 'done', completed_at = now(), updated_at = now(),
                lease_owner = NULL, lease_until = NULL, heartbeat_at = NULL
        )" + claim_is_current,
        pqxx::params{claim.job_id, claim.worker_id, claim.attempt});
    return result.affected_rows() == 1;
}

std::optional<JobStatus> JobRepository::fail(const Claim& claim, const Failure& failure) {
    const auto rows = tx_.exec(
        R"(
            UPDATE jobs
            SET status       = CASE WHEN $4 OR attempts >= max_attempts THEN 'dead' ELSE 'pending' END,
                completed_at = CASE WHEN $4 OR attempts >= max_attempts THEN now() END,
                run_at       = CASE WHEN $4 OR attempts >= max_attempts THEN run_at
                                    ELSE now() + $5 * interval '1 ms' END,
                last_error   = left($6, 4096),
                updated_at   = now(),
                lease_owner = NULL, lease_until = NULL, heartbeat_at = NULL
        )" + claim_is_current +
            "RETURNING status",
        pqxx::params{claim.job_id, claim.worker_id, claim.attempt, failure.permanent,
                     static_cast<std::int64_t>(failure.retry_delay.count()), storable_text(failure.error)});
    if (rows.empty()) {
        return std::nullopt;
    }
    return parse_job_status(rows.one_field().as<std::string>());
}

bool JobRepository::release(const Claim& claim) {
    const auto result = tx_.exec(
        R"(
            UPDATE jobs
            SET status = 'pending', max_attempts = max_attempts + 1, run_at = now(),
                updated_at = now(),
                lease_owner = NULL, lease_until = NULL, heartbeat_at = NULL
        )" + claim_is_current,
        pqxx::params{claim.job_id, claim.worker_id, claim.attempt});
    return result.affected_rows() == 1;
}

bool JobRepository::retry_dead(std::int64_t id, int extra_attempts) {
    // last_error stays, as a record of why the job died.
    const auto result = tx_.exec(
        R"(
            UPDATE jobs
            SET status = 'pending', max_attempts = attempts + $2, run_at = now(),
                completed_at = NULL, updated_at = now()
            WHERE id = $1 AND status = 'dead'
        )",
        pqxx::params{id, extra_attempts});
    return result.affected_rows() == 1;
}

std::vector<ReapedJob> JobRepository::reap(int limit, const BackoffPolicy& backoff) {
    // The same waits as random_backoff(), worked out by the database because
    // each row has its own attempt number.
    const auto rows = tx_.exec(
        R"(
            WITH expired AS (
                SELECT id AS expired_id
                FROM jobs
                WHERE status = 'running' AND lease_until <= now()
                ORDER BY lease_until
                LIMIT $1
                FOR UPDATE SKIP LOCKED
            )
            UPDATE jobs
            SET status       = CASE WHEN attempts >= max_attempts THEN 'dead' ELSE 'pending' END,
                completed_at = CASE WHEN attempts >= max_attempts THEN now() END,
                run_at       = CASE WHEN attempts >= max_attempts THEN run_at
                                    ELSE now() + random() * interval '1 ms' *
                                         least($3::float8, $2::float8 * power(2, least(attempts, 40))) END,
                last_error   = 'lease expired; the worker ' || lease_owner || ' stopped responding',
                updated_at   = now(),
                lease_owner = NULL, lease_until = NULL, heartbeat_at = NULL
            FROM expired
            WHERE id = expired_id
            RETURNING id, queue, type, status, attempts
        )",
        pqxx::params{limit, static_cast<std::int64_t>(backoff.base.count()),
                     static_cast<std::int64_t>(backoff.cap.count())});
    std::vector<ReapedJob> reaped;
    for (const auto& row : rows) {
        reaped.push_back({.id = row[0].as<std::int64_t>(),
                          .queue = row[1].as<std::string>(),
                          .type = row[2].as<std::string>(),
                          .status = parse_job_status(row[3].as<std::string>()).value(),
                          .attempts = row[4].as<int>()});
    }
    return reaped;
}

std::vector<QueueStats> JobRepository::queue_stats(int done_window) {
    // One branch per status lets each use its own partial index.
    const auto rows = tx_.exec(R"(
        SELECT queue,
               coalesce(sum(jobs) FILTER (WHERE status = 'pending'), 0)::bigint,
               coalesce(sum(jobs) FILTER (WHERE status = 'running'), 0)::bigint,
               coalesce(sum(jobs) FILTER (WHERE status = 'dead'), 0)::bigint,
               coalesce(extract(epoch FROM now() - min(oldest_due)), 0)::float8,
               coalesce(sum(scheduled), 0)::bigint,
               coalesce(sum(jobs) FILTER (WHERE status = 'done'), 0)::bigint
        FROM (
            SELECT queue, 'pending' AS status, count(*) AS jobs,
                   min(run_at) FILTER (WHERE run_at <= now()) AS oldest_due,
                   count(*) FILTER (WHERE run_at > now()) AS scheduled
            FROM jobs WHERE status = 'pending' GROUP BY queue
            UNION ALL
            SELECT queue, 'running', count(*), NULL, NULL FROM jobs WHERE status = 'running' GROUP BY queue
            UNION ALL
            SELECT queue, 'dead', count(*), NULL, NULL FROM jobs WHERE status = 'dead' GROUP BY queue
            UNION ALL
            SELECT queue, 'done', count(*), NULL, NULL
            FROM (SELECT queue, status FROM jobs ORDER BY id DESC LIMIT $1) AS newest
            WHERE status = 'done' GROUP BY queue
        ) AS counts
        GROUP BY queue
        ORDER BY queue
    )",
                               pqxx::params{done_window});
    std::vector<QueueStats> stats;
    for (const auto& row : rows) {
        stats.push_back({.queue = row[0].as<std::string>(),
                         .pending = row[1].as<std::int64_t>(),
                         .running = row[2].as<std::int64_t>(),
                         .dead = row[3].as<std::int64_t>(),
                         .oldest_due_seconds = row[4].as<double>(),
                         .scheduled = row[5].as<std::int64_t>(),
                         .recent_done = row[6].as<std::int64_t>()});
    }
    return stats;
}

}  // namespace taskforge
