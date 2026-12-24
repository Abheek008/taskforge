#include "taskforge/job_repository.h"

#include <stdexcept>

namespace taskforge {

JobRepository::JobRepository(const std::string& connection_string)
    : connection_(connection_string) {}

std::int64_t JobRepository::enqueue(const NewJob& job) {
    if (job.queue.empty()) {
        throw std::invalid_argument("Job queue cannot be empty");
    }

    if (job.type.empty()) {
        throw std::invalid_argument("Job type cannot be empty");
    }

    if (job.max_attempts <= 0) {
        throw std::invalid_argument("max_attempts must be positive");
    }

    pqxx::work transaction(connection_);

    const auto result = transaction.exec(
        R"(
            INSERT INTO jobs (queue, type, payload, max_attempts)
            VALUES ($1, $2, $3::jsonb, $4)
            RETURNING id
        )",
        pqxx::params{
            job.queue,
            job.type,
            job.payload,
            job.max_attempts
        }
    );

    const std::int64_t id = result[0][0].as<std::int64_t>();

    transaction.commit();

    return id;
}

}  // namespace taskforge
