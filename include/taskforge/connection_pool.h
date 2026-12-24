#pragma once

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <pqxx/pqxx>

namespace taskforge {

struct PoolOptions {
    std::string database_url{};
    int size{8};
    std::chrono::milliseconds acquire_timeout{std::chrono::seconds{2}};
    // Stops one slow or blocked statement from holding a connection for ever.
    std::chrono::milliseconds statement_timeout{std::chrono::seconds{5}};
};

class PoolTimeout : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Lends each connection to one user at a time. Connections are opened when
// first needed, so a pool can be created while the database is down.
// Thread-safe. Must outlive everything borrowed from it.
class ConnectionPool {
public:
    // A borrowed connection. Goes back to the pool when destroyed, unless it
    // is broken, in which case it is closed.
    class Borrowed {
    public:
        ~Borrowed();
        Borrowed(const Borrowed&) = delete;
        Borrowed& operator=(const Borrowed&) = delete;

        pqxx::connection& operator*() { return *connection_; }
        pqxx::connection* operator->() { return connection_.get(); }

        // True if the connection was used before, so it may have gone stale.
        bool reused() const { return reused_; }

    private:
        friend class ConnectionPool;
        Borrowed(ConnectionPool& pool, std::unique_ptr<pqxx::connection> connection, bool reused)
            : pool_(pool), connection_(std::move(connection)), reused_(reused) {}

        ConnectionPool& pool_;
        std::unique_ptr<pqxx::connection> connection_;
        bool reused_;
    };

    explicit ConnectionPool(PoolOptions options);

    // Throws PoolTimeout if every connection stays busy, or
    // pqxx::broken_connection if a new one cannot be opened.
    Borrowed acquire();

    // Closes idle connections. Use after finding one broken: a database
    // restart breaks them all.
    void discard_idle();

private:
    void give_back(std::unique_ptr<pqxx::connection> connection) noexcept;

    const PoolOptions options_;
    std::mutex mutex_;
    std::condition_variable returned_;
    std::vector<std::unique_ptr<pqxx::connection>> idle_;  // guarded by mutex_
    int free_slots_;                                       // guarded by mutex_
};

}  // namespace taskforge
