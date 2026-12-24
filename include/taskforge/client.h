#pragma once

#include <cstdint>

#include <pqxx/pqxx>

#include "taskforge/job.h"

namespace taskforge {

struct EnqueueResult {
    std::int64_t id{};
    bool created{};  // false if the idempotency key already had a job
};

// Adds a job inside the caller's transaction. The job becomes visible to
// workers when the caller commits, and never exists if the caller rolls back.
// This function does neither.
//
// Throws InvalidJob before running any SQL, so the transaction stays usable.
// A database error is thrown as a pqxx exception and, as with any statement,
// means the caller must roll back.
//
// If another open transaction has used the same key, this waits for it to end.
EnqueueResult enqueue(pqxx::transaction_base& tx, const NewJob& job);

}  // namespace taskforge
