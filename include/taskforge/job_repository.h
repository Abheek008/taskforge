#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include <pqxx/pqxx>

#include "taskforge/job.h"

namespace taskforge {

// The SQL for the jobs table, one statement per function. It runs in a
// transaction that the caller owns, and never begins, commits or rolls back.
class JobRepository {
public:
    explicit JobRepository(pqxx::transaction_base& tx) : tx_(tx) {}

    // Returns the new ID, or nothing if the queue already has a job with this
    // idempotency key. Does not validate; see enqueue() in client.h.
    std::optional<std::int64_t> insert(const NewJob& job);

    std::optional<Job> find(std::int64_t id);

    std::optional<std::int64_t> find_id_by_key(const std::string& queue,
                                               const std::string& idempotency_key);

private:
    pqxx::transaction_base& tx_;
};

}  // namespace taskforge
