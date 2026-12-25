#pragma once

#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <pqxx/pqxx>

namespace taskforge {

struct Migration {
    int version{};
    std::string name;
    std::string sql;
};

class MigrationError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The SQL files in migrations/, in order, compiled into the library.
const std::vector<Migration>& bundled_migrations();

// Applies every migration the database does not have yet and returns the ones
// it applied. `migrations` must be numbered 1, 2, 3 and so on.
//
// Each migration commits together with its record in schema_migrations, so a
// failure leaves the earlier ones applied and the failed one absent. Several
// processes may call this at once; each migration is still applied only once.
//
// Throws MigrationError if a migration fails, if an applied one was edited, or
// if the database is newer than this program.
std::vector<Migration> migrate(pqxx::connection& connection,
                               std::span<const Migration> migrations = bundled_migrations());

}  // namespace taskforge
