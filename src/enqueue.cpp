#include "taskforge/client.h"

#include <stdexcept>

#include "taskforge/job_repository.h"

namespace taskforge {

EnqueueResult enqueue(pqxx::transaction_base& tx, const NewJob& job) {
    validate(job);

    JobRepository repository(tx);
    constexpr int max_tries = 3;
    for (int attempt = 0; attempt < max_tries; ++attempt) {
        if (const auto id = repository.insert(job)) {
            return {.id = *id, .created = true};
        }
        if (!job.idempotency_key) {
            throw std::logic_error("insert without an idempotency key returned no row");
        }
        // A separate statement, so that READ COMMITTED gives it a new snapshot
        // that includes a job committed while the insert was waiting.
        if (const auto id = repository.find_id_by_key(job.queue, *job.idempotency_key)) {
            return {.id = *id, .created = false};
        }
        // The existing job was deleted between the two statements. Try again.
    }
    throw std::runtime_error("could not enqueue: the job with this idempotency key keeps changing");
}

}  // namespace taskforge
