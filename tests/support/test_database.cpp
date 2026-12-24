#include "support/test_database.h"

#include <cstdlib>
#include <exception>
#include <iostream>
#include <random>
#include <string_view>

#include "taskforge/migrate.h"

namespace taskforge::testing {
namespace {

std::string random_name() {
    std::random_device random;
    return "taskforge_test_" + std::to_string(random()) + "_" + std::to_string(random());
}

std::string_view environment(const char* name) {
    const char* value = std::getenv(name);
    return value == nullptr ? std::string_view{} : std::string_view{value};
}

}  // namespace

TestDatabase::TestDatabase(const std::string& admin_connection_string)
    : admin_(admin_connection_string), name_(random_name()) {
    // CREATE DATABASE cannot run inside a transaction block.
    pqxx::nontransaction(admin_).exec("CREATE DATABASE " + admin_.quote_name(name_));

    // connection_string() is in keyword form, even if a URI was given, and
    // libpq uses the last value when a keyword is repeated.
    connection_string_ = admin_.connection_string() + " dbname=" + name_;
}

TestDatabase::~TestDatabase() {
    try {
        // FORCE closes connections that a failed test left open.
        pqxx::nontransaction(admin_).exec(
            "DROP DATABASE " + admin_.quote_name(name_) + " WITH (FORCE)");
    } catch (const std::exception& error) {
        std::cerr << "Could not drop " << name_ << ": " << error.what() << "\n";
    }
}

void TestDatabase::administer(const std::string& sql) {
    pqxx::nontransaction(admin_).exec(sql);
}

void TestDatabase::begin_outage() {
    administer("ALTER DATABASE " + admin_.quote_name(name_) + " WITH ALLOW_CONNECTIONS false");
    administer("SELECT pg_terminate_backend(pid, 5000) FROM pg_stat_activity WHERE datname = " +
               admin_.quote(name_));
}

void TestDatabase::end_outage() {
    administer("ALTER DATABASE " + admin_.quote_name(name_) + " WITH ALLOW_CONNECTIONS true");
}

void EmptyDatabaseTest::SetUp() {
    const auto server = environment("TASKFORGE_TEST_DB");
    if (server.empty()) {
        if (environment("TASKFORGE_REQUIRE_DB") == "1") {
            FAIL() << "TASKFORGE_REQUIRE_DB=1 but TASKFORGE_TEST_DB is not set";
        }
        GTEST_SKIP() << "Set TASKFORGE_TEST_DB to run database tests";
    }
    database_ = std::make_unique<TestDatabase>(std::string(server));
}

pqxx::connection EmptyDatabaseTest::connect() const {
    return pqxx::connection(connection_string());
}

void DatabaseTest::SetUp() {
    EmptyDatabaseTest::SetUp();
    if (IsSkipped() || HasFatalFailure()) {
        return;
    }
    auto connection = connect();
    migrate(connection);
}

}  // namespace taskforge::testing
