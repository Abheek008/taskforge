#include "taskforge/worker.h"

#include <array>
#include <cstdint>
#include <exception>
#include <optional>
#include <random>
#include <stdexcept>
#include <utility>

#include <spdlog/spdlog.h>
#include <unistd.h>

#include "taskforge/job_repository.h"

namespace taskforge {
namespace {

using namespace std::chrono_literals;

constexpr auto reconnect_delay = 1s;

// The random part keeps the ID unique when a process ID is reused.
std::string make_worker_id() {
    std::array<char, 256> host{};
    if (gethostname(host.data(), host.size() - 1) != 0) {
        host = {'h', 'o', 's', 't'};
    }
    return std::string(host.data()) + "-" + std::to_string(getpid()) + "-" +
           std::to_string(std::random_device{}());
}

// Between 80% and 120% of the duration, so that workers do not poll in step.
std::chrono::milliseconds with_jitter(std::chrono::milliseconds duration) {
    thread_local std::minstd_rand random{std::random_device{}()};
    std::uniform_real_distribution<double> factor(0.8, 1.2);
    return std::chrono::milliseconds{
        static_cast<std::int64_t>(static_cast<double>(duration.count()) * factor(random))};
}

}  // namespace

WorkerPool::WorkerPool(WorkerOptions options, HandlerRegistry handlers)
    : options_(std::move(options)), handlers_(std::move(handlers)), id_(make_worker_id()) {
    if (options_.workers < 1) {
        throw std::invalid_argument("a worker pool needs at least one worker");
    }
}

WorkerPool::~WorkerPool() {
    stop();
}

void WorkerPool::start() {
    if (std::exchange(started_, true)) {
        throw std::logic_error("worker pool was already started");
    }
    // Connect first, so that a bad address is reported here and not in a thread.
    std::vector<pqxx::connection> connections;
    for (int i = 0; i < options_.workers; ++i) {
        connections.emplace_back(options_.database_url);
    }
    for (auto& connection : connections) {
        threads_.emplace_back(&WorkerPool::work, this, std::move(connection));
    }
    spdlog::info("worker {} started: {} threads on queue {}", id_, options_.workers, options_.queue);
}

void WorkerPool::stop() {
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    stop_requested_.notify_all();
    for (auto& thread : threads_) {
        thread.join();
    }
    if (!threads_.empty()) {
        threads_.clear();
        spdlog::info("worker {} stopped", id_);
    }
}

bool WorkerPool::stopping() {
    const std::lock_guard lock(mutex_);
    return stopping_;
}

void WorkerPool::pause(std::chrono::milliseconds duration) {
    std::unique_lock lock(mutex_);
    stop_requested_.wait_for(lock, with_jitter(duration), [this] { return stopping_; });
}

void WorkerPool::work(pqxx::connection first_connection) {
    std::optional<pqxx::connection> connection(std::move(first_connection));
    while (!stopping()) {
        try {
            if (!connection) {
                connection.emplace(options_.database_url);
                spdlog::info("worker {} reconnected", id_);
            }
            if (!run_next(*connection)) {
                pause(options_.poll_interval);
            }
        } catch (const std::exception& error) {
            // Handler errors never get here, so this is a database problem.
            // Start again with a new connection.
            spdlog::error("worker {}: {}", id_, error.what());
            connection.reset();
            pause(reconnect_delay);
        }
    }
}

// Runs one job. Returns false if none was available.
bool WorkerPool::run_next(pqxx::connection& connection) {
    std::vector<Job> claimed;
    {
        pqxx::work tx(connection);
        claimed = JobRepository(tx).claim(
            {.queue = options_.queue, .worker_id = id_, .limit = 1, .lease = options_.lease});
        tx.commit();
    }
    if (claimed.empty()) {
        return false;
    }
    const Job& job = claimed.front();

    // No transaction is open here, however long the handler takes.
    const Result result = run_handler(job);
    try {
        record(connection, job, result);
    } catch (const std::exception&) {
        spdlog::error("job {} attempt {}: could not record its result", job.id, job.attempts);
        throw;
    }
    return true;
}

Result WorkerPool::run_handler(const Job& job) const {
    const Handler* handler = handlers_.find(job.type);
    if (handler == nullptr) {
        // Retry rather than give up: a newer worker may know this type.
        return Retry{"no handler is registered for type " + job.type};
    }
    try {
        JobContext context(job);
        return (*handler)(context);
    } catch (const std::exception& error) {
        return Retry{error.what()};
    } catch (...) {
        return Retry{"handler threw something that is not a std::exception"};
    }
}

void WorkerPool::record(pqxx::connection& connection, const Job& job, const Result& result) {
    std::optional<Failure> failure;
    if (const auto* retry = std::get_if<Retry>(&result)) {
        failure = Failure{.error = retry->error, .retry_delay = options_.retry_delay};
    } else if (const auto* permanent = std::get_if<Permanent>(&result)) {
        failure = Failure{.error = permanent->error, .permanent = true};
    }

    pqxx::work tx(connection);
    JobRepository repository(tx);
    std::optional<JobStatus> status;
    if (failure) {
        status = repository.fail(job, *failure);
    } else if (repository.complete(job)) {
        status = JobStatus::Done;
    }
    tx.commit();

    if (!status) {
        spdlog::warn("job {} attempt {}: no longer owned, result discarded", job.id, job.attempts);
    } else if (failure) {
        spdlog::warn("job {} attempt {} failed, now {}: {}", job.id, job.attempts,
                     to_string(*status), failure->error);
    } else {
        spdlog::info("job {} attempt {} done", job.id, job.attempts);
    }
}

}  // namespace taskforge
