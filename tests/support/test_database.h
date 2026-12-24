#pragma once

#include <memory>
#include <string>

#include <gtest/gtest.h>
#include <pqxx/pqxx>

namespace taskforge::testing {

// A new, empty database that is dropped when this object is destroyed. It only
// ever drops the database it created itself.
class TestDatabase {
public:
    explicit TestDatabase(const std::string& admin_connection_string);
    ~TestDatabase();

    TestDatabase(const TestDatabase&) = delete;
    TestDatabase& operator=(const TestDatabase&) = delete;

    const std::string& connection_string() const { return connection_string_; }

    // Ends every session and refuses new ones, as if the server were down, but
    // for this database only.
    void begin_outage();
    void end_outage();

private:
    void administer(const std::string& sql);

    pqxx::connection admin_;
    std::string name_;
    std::string connection_string_;
};

// Gives each test its own empty database. TASKFORGE_TEST_DB says which server
// to use. Without it the test is skipped, or fails if TASKFORGE_REQUIRE_DB=1.
class EmptyDatabaseTest : public ::testing::Test {
protected:
    void SetUp() override;
    pqxx::connection connect() const;
    const std::string& connection_string() const { return database_->connection_string(); }
    TestDatabase& database() const { return *database_; }

private:
    std::unique_ptr<TestDatabase> database_;
};

// As above, with all migrations applied.
class DatabaseTest : public EmptyDatabaseTest {
protected:
    void SetUp() override;
};

}  // namespace taskforge::testing
