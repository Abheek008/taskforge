#include <csignal>
#include <exception>
#include <iostream>
#include <string_view>
#include <system_error>
#include <utility>

#include <pqxx/pqxx>

#include "email_notification/email_handler.h"
#include "taskforge/config.h"
#include "taskforge/connection_pool.h"
#include "taskforge/http_api.h"
#include "taskforge/job_service.h"
#include "taskforge/migrate.h"
#include "taskforge/worker.h"

namespace {

constexpr std::string_view usage =
    "Usage: taskforge <command>\n"
    "\n"
    "Commands:\n"
    "  migrate   Create or update the database schema\n"
    "  api       Serve the REST API until interrupted\n"
    "  worker    Run jobs with the demo handlers until interrupted\n"
    "\n"
    "Set TASKFORGE_DATABASE_URL to a PostgreSQL connection string.\n";

int run_migrate() {
    const taskforge::Config config = taskforge::load_config();
    pqxx::connection connection(config.database_url);

    const auto applied = taskforge::migrate(connection);
    for (const auto& migration : applied) {
        std::cout << "Applied " << migration.version << " " << migration.name << "\n";
    }
    if (applied.empty()) {
        std::cout << "Schema is up to date\n";
    }
    return 0;
}

// Blocks SIGINT and SIGTERM so that wait() can receive them on this thread.
// Create it before any other thread, because new threads inherit the block.
class StopSignals {
public:
    StopSignals() {
        sigemptyset(&signals_);
        sigaddset(&signals_, SIGINT);
        sigaddset(&signals_, SIGTERM);
        set_blocked(SIG_BLOCK);
    }

    // Returns on the first signal. A second one then ends the process at once.
    void wait() {
        int received = 0;
        const int error = sigwait(&signals_, &received);
        set_blocked(SIG_UNBLOCK);
        if (error != 0) {
            throw std::system_error(error, std::generic_category(), "sigwait");
        }
    }

private:
    void set_blocked(int how) {
        if (const int error = pthread_sigmask(how, &signals_, nullptr); error != 0) {
            throw std::system_error(error, std::generic_category(), "pthread_sigmask");
        }
    }

    sigset_t signals_{};
};

int run_api() {
    StopSignals stop_signals;
    const taskforge::Config config = taskforge::load_config();

    taskforge::ConnectionPool pool({.database_url = config.database_url, .size = config.api_pool_size});
    taskforge::JobService service(pool);
    // A few more threads than connections, so that /healthz still answers when
    // every connection is busy.
    taskforge::HttpApi api(service, config.api_pool_size + 4);
    api.start(config.http_host, config.http_port);
    stop_signals.wait();
    api.stop();
    return 0;
}

int run_worker() {
    StopSignals stop_signals;
    const taskforge::Config config = taskforge::load_config();

    taskforge::HandlerRegistry handlers;
    handlers.add("email_notification", email_notification::send_email);

    taskforge::WorkerPool pool({.database_url = config.database_url,
                                .queue = config.queue,
                                .workers = config.workers,
                                .poll_interval = config.poll_interval,
                                .lease = config.lease},
                               std::move(handlers));
    pool.start();
    stop_signals.wait();
    std::cout << "Finishing running jobs. Interrupt again to exit at once.\n" << std::flush;
    pool.stop();
    return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
    const std::string_view command = argc == 2 ? argv[1] : "";

    if (command == "help" || command == "--help") {
        std::cout << usage;
        return 0;
    }

    try {
        if (command == "migrate") {
            return run_migrate();
        }
        if (command == "api") {
            return run_api();
        }
        if (command == "worker") {
            return run_worker();
        }
    } catch (const std::exception& error) {
        std::cerr << "taskforge: " << error.what() << "\n";
        return 1;
    }

    std::cerr << usage;
    return 2;
}
