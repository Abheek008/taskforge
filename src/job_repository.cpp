#include "taskforge/job_repository.h"

#include <chrono>
#include <stdexcept>
#include <string_view>

namespace taskforge {
namespace {

// Times are read as whole microseconds since 1970, which avoids parsing text
// that depends on the session's time zone and date style.
constexpr std::string_view find_sql = R"(
    SELECT id, queue, type, payload::text AS payload, status, priority, attempts, max_attempts,
           lease_owner, idempotency_key, last_error,
           (extract(epoch FROM run_at)       * 1000000)::bigint AS run_at,
           (extract(epoch FROM lease_until)  * 1000000)::bigint AS lease_until,
           (extract(epoch FROM heartbeat_at) * 1000000)::bigint AS heartbeat_at,
           (extract(epoch FROM created_at)   * 1000000)::bigint AS created_at,
           (extract(epoch FROM updated_at)   * 1000000)::bigint AS updated_at,
           (extract(epoch FROM started_at)   * 1000000)::bigint AS started_at,
           (extract(epoch FROM completed_at) * 1000000)::bigint AS completed_at
    FROM jobs
    WHERE id = $1
)";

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
    const auto rows = tx_.exec(find_sql, pqxx::params{id});
    if (rows.empty()) {
        return std::nullopt;
    }
    return read_job(rows.one_row());
}

std::optional<std::int64_t> JobRepository::find_id_by_key(const std::string& queue,
                                                          const std::string& idempotency_key) {
    return optional_id(tx_.exec(
        "SELECT id FROM jobs WHERE queue = $1 AND idempotency_key = $2",
        pqxx::params{queue, idempotency_key}));
}

}  // namespace taskforge
