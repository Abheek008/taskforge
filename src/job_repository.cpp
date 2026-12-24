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

// The CTE picks and locks the rows; the UPDATE changes exactly those. SKIP
// LOCKED makes concurrent claimers move on to different rows. claimed_id is
// named so that "id" in job_columns can only mean jobs.id.
const std::string claim_sql = R"(
    WITH claimed AS (
        SELECT id AS claimed_id
        FROM jobs
        WHERE queue = $1 AND status = 'pending' AND run_at <= now()
        ORDER BY priority DESC, run_at, id
        LIMIT $2
        FOR UPDATE SKIP LOCKED
    )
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
    auto clean = json::parse(json(text).dump(-1, ' ', false, json::error_handler_t::replace))
                     .get<std::string>();
    std::replace(clean.begin(), clean.end(), '\0', '?');
    return clean;
}

const std::string& owner_of(const Job& claimed) {
    if (!claimed.lease_owner) {
        throw std::invalid_argument("job was not returned by claim()");
    }
    return *claimed.lease_owner;
}

std::optional<std::int64_t> optional_id(const pqxx::result& rows) {
    if (rows.empty()) {
        return std::nullopt;
    }
    return rows.one_field().as<std::int64_t>();
}

}  // namespace

std::optional<std::int64_t> JobRepository::insert(const NewJob& job) {
    // ON CONFLICT must repeat the partial index's WHERE clause to match it.
    return optional_id(tx_.exec(
        R"(
            INSERT INTO jobs (queue, type, payload, priority, max_attempts, run_at, idempotency_key)
            VALUES ($1, $2, $3::jsonb, $4, $5, now() + $6 * interval '1 ms', $7)
            ON CONFLICT (queue, idempotency_key) WHERE idempotency_key IS NOT NULL
            DO NOTHING
            RETURNING id
        )",
        pqxx::params{job.queue, job.type, job.payload.dump(), job.priority, job.max_attempts,
                     static_cast<std::int64_t>(job.delay.count()), job.idempotency_key}));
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
    const auto rows = tx_.exec(
        "SELECT " + columns_with_payload("'{}'") + R"(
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
    return optional_id(tx_.exec(
        "SELECT id FROM jobs WHERE queue = $1 AND idempotency_key = $2",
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

    const auto rows = tx_.exec(
        claim_sql,
        pqxx::params{request.queue, request.limit, request.worker_id,
                     static_cast<std::int64_t>(request.lease.count())});

    std::vector<Job> jobs = read_jobs(rows);
    // PostgreSQL does not promise that RETURNING keeps the CTE's order.
    std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) {
        return std::tuple(-a.priority, a.run_at, a.id) < std::tuple(-b.priority, b.run_at, b.id);
    });
    return jobs;
}

bool JobRepository::complete(const Job& claimed) {
    const auto result = tx_.exec(
        R"(
            UPDATE jobs
            SET status = 'done', completed_at = now(), updated_at = now(),
                lease_owner = NULL, lease_until = NULL, heartbeat_at = NULL
            WHERE id = $1 AND lease_owner = $2 AND attempts = $3 AND status = 'running'
        )",
        pqxx::params{claimed.id, owner_of(claimed), claimed.attempts});
    return result.affected_rows() == 1;
}

std::optional<JobStatus> JobRepository::fail(const Job& claimed, const Failure& failure) {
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
            WHERE id = $1 AND lease_owner = $2 AND attempts = $3 AND status = 'running'
            RETURNING status
        )",
        pqxx::params{claimed.id, owner_of(claimed), claimed.attempts, failure.permanent,
                     static_cast<std::int64_t>(failure.retry_delay.count()),
                     storable_text(failure.error)});
    if (rows.empty()) {
        return std::nullopt;
    }
    return parse_job_status(rows.one_field().as<std::string>());
}

}  // namespace taskforge
