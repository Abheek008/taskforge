#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

#include "support/test_database.h"
#include "taskforge/connection.h"
#include "taskforge/connection_pool.h"

namespace {

using namespace std::chrono_literals;
using taskforge::ConnectionPool;

class ConnectionPoolTest : public taskforge::testing::EmptyDatabaseTest {
protected:
    static int backend(ConnectionPool& pool) { return pool.acquire()->backendpid(); }
};

TEST_F(ConnectionPoolTest, ReusesReturnedConnection) {
    ConnectionPool pool({.database_url = connection_string(), .size = 2});
    const int first = backend(pool);
    EXPECT_EQ(backend(pool), first);
    EXPECT_TRUE(pool.acquire().reused());
}

TEST_F(ConnectionPoolTest, TimesOutWhenAllAreBusy) {
    ConnectionPool pool({.database_url = connection_string(), .size = 1, .acquire_timeout = 50ms});
    {
        auto busy = pool.acquire();
        EXPECT_THROW(pool.acquire(), taskforge::PoolTimeout);
    }
    EXPECT_NO_THROW(pool.acquire());
}

TEST_F(ConnectionPoolTest, WaitsForConnectionToComeBack) {
    ConnectionPool pool({.database_url = connection_string(), .size = 1, .acquire_timeout = 10s});
    std::promise<void> borrowed;
    auto other = std::async(std::launch::async, [&] {
        auto connection = pool.acquire();
        borrowed.set_value();
        std::this_thread::sleep_for(100ms);
    });
    borrowed.get_future().wait();
    EXPECT_NO_THROW(pool.acquire());
}

TEST_F(ConnectionPoolTest, ReplacesClosedConnection) {
    ConnectionPool pool({.database_url = connection_string(), .size = 1});
    const int first = backend(pool);
    pool.acquire()->close();
    EXPECT_NE(backend(pool), first);
}

TEST_F(ConnectionPoolTest, DiscardIdleOpensNewConnections) {
    ConnectionPool pool({.database_url = connection_string(), .size = 1});
    const int first = backend(pool);
    pool.discard_idle();
    EXPECT_NE(backend(pool), first);
}

TEST(ConnectionPoolFailureTest, FailedConnectionDoesNotUseUpASlot) {
    ConnectionPool pool(
        {.database_url = "host=127.0.0.1 port=1 connect_timeout=2", .size = 1, .acquire_timeout = 50ms});
    EXPECT_THROW(pool.acquire(), pqxx::broken_connection);
    EXPECT_THROW(pool.acquire(), pqxx::broken_connection) << "not PoolTimeout";
}

// PostgreSQL's own message for these quotes the part it did not understand.
TEST(ConnectionTest, BadConnectionStringDoesNotRevealPassword) {
    for (const std::string bad :
         {"postgresql://user:hunter2%zz@127.0.0.1/db", "hunter2",
          "host=127.0.0.1 password=has space hunter2 dbname=x", "host=127.0.0.1 password='hunter2"}) {
        try {
            taskforge::open_connection(bad);
            ADD_FAILURE() << "accepted a malformed connection string";
        } catch (const pqxx::broken_connection& error) {
            EXPECT_EQ(std::string(error.what()).find("hunter2"), std::string::npos) << error.what();
        }
    }
}

TEST(ConnectionPoolFailureTest, RejectsZeroSize) {
    EXPECT_THROW(ConnectionPool({.size = 0}), std::invalid_argument);
}

}  // namespace
