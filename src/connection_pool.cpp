#include "taskforge/connection_pool.h"

#include <cstddef>
#include <utility>

namespace taskforge {

ConnectionPool::ConnectionPool(PoolOptions options)
    : options_(std::move(options)), free_slots_(options_.size) {
    if (options_.size < 1) {
        throw std::invalid_argument("a connection pool needs at least one connection");
    }
    // give_back() must not throw, so make room now.
    idle_.reserve(static_cast<std::size_t>(options_.size));
}

ConnectionPool::Borrowed ConnectionPool::acquire() {
    {
        std::unique_lock lock(mutex_);
        if (!returned_.wait_for(lock, options_.acquire_timeout, [this] { return free_slots_ > 0; })) {
            throw PoolTimeout("all database connections are busy");
        }
        --free_slots_;
        if (!idle_.empty()) {
            auto connection = std::move(idle_.back());
            idle_.pop_back();
            return Borrowed(*this, std::move(connection), true);
        }
    }

    // Connecting is slow, so do it without holding the lock.
    try {
        auto connection = std::make_unique<pqxx::connection>(options_.database_url);
        pqxx::nontransaction(*connection).exec(
            "SET statement_timeout = " + std::to_string(options_.statement_timeout.count()));
        return Borrowed(*this, std::move(connection), false);
    } catch (...) {
        give_back(nullptr);
        throw;
    }
}

ConnectionPool::Borrowed::~Borrowed() {
    pool_.give_back(std::move(connection_));
}

void ConnectionPool::give_back(std::unique_ptr<pqxx::connection> connection) noexcept {
    {
        const std::lock_guard lock(mutex_);
        ++free_slots_;
        if (connection && connection->is_open()) {
            idle_.push_back(std::move(connection));
        }
    }
    returned_.notify_one();
}

void ConnectionPool::discard_idle() {
    std::vector<std::unique_ptr<pqxx::connection>> closing;
    closing.reserve(static_cast<std::size_t>(options_.size));
    const std::lock_guard lock(mutex_);
    // Leaves idle_ with the reserved space, and closes after unlocking.
    closing.swap(idle_);
}

}  // namespace taskforge
