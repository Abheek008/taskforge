#pragma once

#include <chrono>
#include <string>

#include <pqxx/pqxx>

namespace taskforge {

// Opens a connection. Use this rather than pqxx::connection directly: if the
// connection string is malformed, PostgreSQL's error message quotes part of it,
// which can be the password. This one does not.
pqxx::connection open_connection(const std::string& database_url);

// Opens a connection whose statements are cancelled if they take longer than
// `statement_timeout`, so that a blocked one cannot hold up its thread.
pqxx::connection connect(const std::string& database_url, std::chrono::milliseconds statement_timeout);

}  // namespace taskforge
