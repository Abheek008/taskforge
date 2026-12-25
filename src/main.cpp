#include <cstdlib>
#include <exception>
#include <future>
#include <iostream>
#include <string_view>
#include <utility>

#include <pqxx/pqxx>

#include "email_notification/email_handler.h"
#include "stop_signals.h"
#include "taskforge/config.h"
#include "taskforge/connection.h"
#include "taskforge/connection_pool.h"
#include "taskforge/http_api.h"
#include "taskforge/job_service.h"
#include "taskforge/log.h"
#include "taskforge/migrate.h"
#include "taskforge/worker_process.h"

namespace {

constexpr std::string_view usage =
    "Usage: taskforge <command>\n"
    "\n"
    "Commands:\n"
    "  migrate   Create or update the database schema\n"
    "  api       Serve the REST API and the web dashboard until interrupted\n"
    "  worker    Run jobs with the demo handlers until interrupted\n"
    "\n"
    "Set TASKFORGE_DATABASE_URL to a PostgreSQL connection string.\n";

int run_migrate() {
    const taskforge::Config config = taskforge::load_config();
    pqxx::connection connection = taskforge::open_connection(config.database_url);

    const auto applied = taskforge::migrate(connection);
    for (const auto& migration : applied) {
        std::cout << "Applied " << migration.version << " " << migration.name << "\n";
    }
    if (applied.empty()) {
        std::cout << "Schema is up to date\n";
    }
    return 0;
}

int run_api() {
    taskforge::StopSignals stop_signals;
    const taskforge::Config config = taskforge::load_config();
    taskforge::configure_logging(config.log_level, config.log_format);

    taskforge::ConnectionPool pool({.database_url = config.database_url, .size = config.api_pool_size});
    taskforge::JobService service(pool, config.notify);
    // A few more threads than connections, so that /healthz still answers when
    // every connection is busy.
    taskforge::HttpApi api(service, config.api_pool_size + 4);
    api.start(config.http_host, config.http_port);
    stop_signals.wait();
    auto stopped = std::async(std::launch::async, [&api] { api.stop(); });
    if (stopped.wait_for(config.shutdown_grace) != std::future_status::ready) {
        // A request is stuck, probably on the network. Leave without it.
        std::cerr << "taskforge: requests did not finish in time\n";
        std::_Exit(1);
    }
    return 0;
}

int run_worker() {
    taskforge::HandlerRegistry handlers;
    handlers.add("email_notification", email_notification::send_email);
    return taskforge::run_worker_process(taskforge::load_config(), std::move(handlers));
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
