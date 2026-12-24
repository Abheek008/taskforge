#pragma once

#include <chrono>
#include <string>

#include <pqxx/pqxx>

namespace taskforge {

// Opens a connection whose statements are cancelled if they take longer than
// `statement_timeout`, so that a blocked one cannot hold up its thread.
pqxx::connection connect(const std::string& database_url, std::chrono::milliseconds statement_timeout);

}  // namespace taskforge
