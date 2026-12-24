// A worker program for the crash and chaos tests. It records every run and
// every effect in the database, and can kill itself at a chosen moment.
//
// Payload fields, all optional, that apply to the first attempt only:
//   sleep_ms  wait this long, stopping early if cancelled
//   ignore_cancel  with sleep_ms: do not stop early
//   die       "before_effect" or "after_effect": SIGKILL this process there

#include <csignal>
#include <chrono>
#include <exception>
#include <iostream>
#include <optional>
#include <string>
#include <thread>

#include <pqxx/pqxx>

#include "taskforge/config.h"
#include "taskforge/worker_process.h"

namespace {

taskforge::Result run(const std::string& database_url, taskforge::JobContext& context) {
    const auto& job = context.job();
    const bool first = job.attempts == 1;
    // One connection per thread. Opening one for every job uses up Docker
    // Desktop's port forwarding when the tests are run several times in a row.
    thread_local std::optional<pqxx::connection> kept;
    if (!kept || !kept->is_open()) {
        kept.emplace(database_url);
    }
    pqxx::connection& connection = *kept;
    {
        pqxx::work tx(connection);
        tx.exec("INSERT INTO runs (job_id, attempt) VALUES ($1, $2)",
                pqxx::params{job.id, job.attempts});
        tx.commit();
    }

    const std::chrono::milliseconds sleep{first ? job.payload.value("sleep_ms", 0) : 0};
    const std::string die = first ? job.payload.value("die", "") : "";
    if (job.payload.value("ignore_cancel", false)) {
        std::this_thread::sleep_for(sleep);
    } else if (!context.sleep_for(sleep)) {
        return taskforge::Cancelled{};
    }

    if (die == "before_effect") {
        std::raise(SIGKILL);
    }
    {
        pqxx::work tx(connection);
        // Repeats on every run, like sending an email without a key.
        tx.exec("INSERT INTO unprotected_effects (job_id) VALUES ($1)", pqxx::params{job.id});
        // Happens once per job, however often it runs.
        tx.exec("INSERT INTO protected_effects (job_id) VALUES ($1) ON CONFLICT DO NOTHING",
                pqxx::params{job.id});
        tx.commit();
    }
    if (die == "after_effect") {
        std::raise(SIGKILL);
    }
    return taskforge::Success{};
}

}  // namespace

int main() {
    try {
        const auto config = taskforge::load_config();
        taskforge::HandlerRegistry handlers;
        handlers.add("test", [url = config.database_url](taskforge::JobContext& context) {
            return run(url, context);
        });
        return taskforge::run_worker_process(config, std::move(handlers));
    } catch (const std::exception& error) {
        std::cerr << "test worker: " << error.what() << "\n";
        return 2;
    }
}
