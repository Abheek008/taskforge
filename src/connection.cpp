#include "taskforge/connection.h"

namespace taskforge {

pqxx::connection connect(const std::string& database_url,
                         std::chrono::milliseconds statement_timeout) {
    pqxx::connection connection(database_url);
    pqxx::nontransaction(connection).exec(
        "SET statement_timeout = " + std::to_string(statement_timeout.count()));
    return connection;
}

}  // namespace taskforge
