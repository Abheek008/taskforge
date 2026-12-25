#include "taskforge/job_service.h"

#include "log_event.h"

namespace taskforge {
namespace {

// PostgreSQL's query_canceled, which is what statement_timeout raises.
bool is_timeout(const pqxx::failure& error) {
    const auto* sql_error = dynamic_cast<const pqxx::sql_error*>(&error);
    return sql_error != nullptr && sql_error->sqlstate() == "57014";
}

void commit(pqxx::work& tx, pqxx::connection& connection) {
    try {
        tx.commit();
    } catch (const pqxx::in_doubt_error& error) {
        throw OutcomeUnknown(error.what());
    } catch (const pqxx::failure& error) {
        if (!connection.is_open()) {
            throw OutcomeUnknown(error.what());
        }
        throw;  // The database refused the commit, so nothing was saved.
    }
}

}  // namespace

// Runs work(tx) in a new transaction and commits it.
template <typename Work>
auto JobService::run(Work work) {
    while (true) {
        try {
            auto connection = pool_.acquire();
            try {
                pqxx::work tx(*connection);
                auto result = work(tx);
                commit(tx, *connection);
                return result;
            } catch (const pqxx::failure& error) {
                if (is_timeout(error)) {
                    throw Unavailable("the statement took too long");
                }
                if (connection->is_open()) {
                    throw;
                }
                // Not yet committing, so nothing was written. An old connection
                // may only be stale after a restart: try again with a new one.
                pool_.discard_idle();
                if (!connection.reused()) {
                    throw Unavailable(error.what());
                }
                log_event(spdlog::level::warn, "stale_connection_replaced");
            }
        } catch (const PoolTimeout& error) {
            throw Unavailable(error.what());
        } catch (const pqxx::broken_connection& error) {
            throw Unavailable(error.what());
        }
    }
}

EnqueueResult JobService::enqueue(const NewJob& job) {
    validate(job);  // before borrowing a connection
    NewJob announced = job;
    announced.notify = job.notify && notify_;
    return run([&](pqxx::work& tx) { return taskforge::enqueue(tx, announced); });
}

std::optional<Job> JobService::find(std::int64_t id) {
    return run([&](pqxx::work& tx) { return JobRepository(tx).find(id); });
}

std::vector<Job> JobService::list(const JobFilter& filter) {
    return run([&](pqxx::work& tx) { return JobRepository(tx).list(filter); });
}

std::vector<QueueStats> JobService::queues(int done_window) {
    return run([&](pqxx::work& tx) { return JobRepository(tx).queue_stats(done_window); });
}

std::optional<Job> JobService::retry(std::int64_t id, int extra_attempts) {
    return run([&](pqxx::work& tx) {
        JobRepository repository(tx);
        const bool retried = repository.retry_dead(id, extra_attempts);
        auto job = repository.find(id);
        if (job && !retried) {
            throw NotDead("only dead jobs can be retried; this one is " +
                          std::string(to_string(job->status)));
        }
        return job;
    });
}

bool JobService::ready() {
    try {
        return run([](pqxx::work& tx) {
            tx.exec("SELECT 1").one_field();
            return true;
        });
    } catch (const std::exception& error) {
        log_event(spdlog::level::warn, "not_ready", {{"error", error.what()}});
        return false;
    }
}

}  // namespace taskforge
