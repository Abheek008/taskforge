#include <exception>
#include <iostream>
#include <string_view>

#include <pqxx/pqxx>

#include "taskforge/config.h"
#include "taskforge/migrate.h"

namespace {

constexpr std::string_view usage =
    "Usage: taskforge <command>\n"
    "\n"
    "Commands:\n"
    "  migrate   Create or update the database schema\n"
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
    } catch (const std::exception& error) {
        std::cerr << "taskforge: " << error.what() << "\n";
        return 1;
    }

    std::cerr << usage;
    return 2;
}
