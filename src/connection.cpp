#include "taskforge/connection.h"

#include <string_view>

namespace taskforge {

pqxx::connection open_connection(const std::string& database_url) {
    try {
        return pqxx::connection(database_url);
    } catch (const pqxx::failure& error) {
        if (std::string_view(error.what()).find("connection string") != std::string_view::npos) {
            throw pqxx::broken_connection(
                "the database connection string is not valid; check its quotes, spaces and % signs");
        }
        throw;
    }
}

pqxx::connection connect(const std::string& database_url, std::chrono::milliseconds statement_timeout) {
    pqxx::connection connection = open_connection(database_url);
    pqxx::nontransaction(connection)
        .exec("SET statement_timeout = " + std::to_string(statement_timeout.count()));
    return connection;
}

}  // namespace taskforge
