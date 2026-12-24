#include <gtest/gtest.h>

#include <atomic>
#include <barrier>
#include <cstddef>
#include <exception>
#include <string>
#include <thread>
#include <vector>

#include "support/test_database.h"
#include "taskforge/migrate.h"

namespace {

using taskforge::Migration;
using taskforge::MigrationError;

class MigrateTest : public taskforge::testing::EmptyDatabaseTest {
protected:
    static bool table_exists(pqxx::connection& connection, const std::string& name) {
        pqxx::work tx(connection);
        return tx.exec("SELECT to_regclass($1) IS NOT NULL", pqxx::params{name})
            .one_field().as<bool>();
    }

    static int recorded(pqxx::connection& connection) {
        pqxx::work tx(connection);
        return tx.exec("SELECT count(*) FROM schema_migrations").one_field().as<int>();
    }

    const Migration one_{1, "one", "CREATE TABLE one (id INT)"};
    const Migration two_{2, "two", "CREATE TABLE two (id INT)"};
};

TEST_F(MigrateTest, AppliesBundledMigrationsOnce) {
    auto connection = connect();

    const auto first = taskforge::migrate(connection);
    const auto second = taskforge::migrate(connection);

    EXPECT_EQ(first.size(), taskforge::bundled_migrations().size());
    EXPECT_TRUE(second.empty());
    EXPECT_TRUE(table_exists(connection, "jobs"));
}

TEST_F(MigrateTest, AppliesOnlyWhatIsMissing) {
    auto connection = connect();
    taskforge::migrate(connection, std::vector{one_});

    const auto applied = taskforge::migrate(connection, std::vector{one_, two_});

    ASSERT_EQ(applied.size(), 1U);
    EXPECT_EQ(applied[0].version, 2);
}

TEST_F(MigrateTest, ConcurrentRunsApplyEachMigrationOnce) {
    constexpr int runners = 8;
    std::vector<pqxx::connection> connections;
    for (int i = 0; i < runners; ++i) {
        connections.push_back(connect());
    }

    std::barrier start(runners);
    std::atomic<std::size_t> applied{0};
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (auto& connection : connections) {
        threads.emplace_back([&] {
            start.arrive_and_wait();
            try {
                applied += taskforge::migrate(connection).size();
            } catch (const std::exception&) {
                ++failures;
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    EXPECT_EQ(failures, 0);
    EXPECT_EQ(applied, taskforge::bundled_migrations().size());
}

TEST_F(MigrateTest, FailedMigrationIsRolledBackAndCanBeRetried) {
    auto connection = connect();
    const Migration broken{2, "two", "CREATE TABLE two (id INT); SELECT no_such_function()"};

    EXPECT_THROW(taskforge::migrate(connection, std::vector{one_, broken}), MigrationError);

    EXPECT_TRUE(table_exists(connection, "one"));
    EXPECT_FALSE(table_exists(connection, "two"));
    EXPECT_EQ(recorded(connection), 1);

    EXPECT_EQ(taskforge::migrate(connection, std::vector{one_, two_}).size(), 1U);
}

TEST_F(MigrateTest, RejectsEditedMigration) {
    auto connection = connect();
    taskforge::migrate(connection, std::vector{one_});
    const Migration edited{1, "one", "CREATE TABLE one (id BIGINT)"};

    EXPECT_THROW(taskforge::migrate(connection, std::vector{edited}), MigrationError);
}

TEST_F(MigrateTest, RejectsDatabaseNewerThanProgram) {
    auto connection = connect();
    taskforge::migrate(connection, std::vector{one_, two_});

    EXPECT_THROW(taskforge::migrate(connection, std::vector{one_}), MigrationError);
}

TEST_F(MigrateTest, LeavesUnmanagedJobsTableAlone) {
    auto connection = connect();
    {
        pqxx::work tx(connection);
        tx.exec("CREATE TABLE jobs (note TEXT)");
        tx.exec("INSERT INTO jobs VALUES ('keep me')");
        tx.commit();
    }

    EXPECT_THROW(taskforge::migrate(connection), MigrationError);

    pqxx::work tx(connection);
    EXPECT_EQ(tx.exec("SELECT note FROM jobs").one_field().as<std::string>(), "keep me");
}

TEST(MigrationListTest, BundledMigrationsAreNumberedInOrder) {
    int expected = 1;
    for (const auto& migration : taskforge::bundled_migrations()) {
        EXPECT_EQ(migration.version, expected++);
        EXPECT_FALSE(migration.sql.empty());
    }
    EXPECT_GT(expected, 1);
}

}  // namespace
