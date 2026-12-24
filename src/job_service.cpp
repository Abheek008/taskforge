#include "taskforge/job_service.h"

#include <spdlog/spdlog.h>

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
                spdlog::warn("replacing a stale database connection");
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
    return run([&](pqxx::work& tx) { return taskforge::enqueue(tx, job); });
}

std::optional<Job> JobService::find(std::int64_t id) {
    return run([&](pqxx::work& tx) { return JobRepository(tx).find(id); });
}

std::vector<Job> JobService::list(const JobFilter& filter) {
    return run([&](pqxx::work& tx) { return JobRepository(tx).list(filter); });
}

bool JobService::ready() {
    try {
        return run([](pqxx::work& tx) {
            tx.exec("SELECT 1").one_field();
            return true;
        });
    } catch (const std::exception& error) {
        spdlog::warn("not ready: {}", error.what());
        return false;
    }
}

}  // namespace taskforge
