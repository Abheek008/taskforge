#include "taskforge/worker.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <optional>
#include <random>
#include <stdexcept>
#include <utility>

#include <unistd.h>

#include "log_event.h"
#include "taskforge/connection.h"

namespace taskforge {
namespace {

using namespace std::chrono_literals;

constexpr auto reconnect_delay = 1s;
constexpr const char* unknown_type = "unknown";  // in metrics
// Keeps many workers from flooding a database that is trying to recover.
constexpr std::chrono::milliseconds min_save_retry_delay = 100ms;

// The random part keeps the ID unique when a process ID is reused.
std::string make_worker_id() {
    std::array<char, 256> host{};
    if (gethostname(host.data(), host.size() - 1) != 0) {
        host = {'h', 'o', 's', 't'};
    }
    return std::string(host.data()) + "-" + std::to_string(getpid()) + "-" +
           std::to_string(std::random_device{}());
}

std::minstd_rand& thread_random() {
    thread_local std::minstd_rand random{std::random_device{}()};
    return random;
}

// Between 80% and 120% of the duration, so that workers do not poll in step.
std::chrono::milliseconds with_jitter(std::chrono::milliseconds duration) {
    std::uniform_real_distribution<double> factor(0.8, 1.2);
    return std::chrono::milliseconds{
        static_cast<std::int64_t>(static_cast<double>(duration.count()) * factor(thread_random()))};
}

}  // namespace

WorkerPool::WorkerPool(WorkerOptions options, HandlerRegistry handlers, std::shared_ptr<Metrics> metrics)
    : options_(std::move(options)),
      handlers_(std::move(handlers)),
      id_(make_worker_id()),
      metrics_(std::move(metrics)),
      heartbeats_({.database_url = options_.database_url,
                   .worker_id = id_,
                   .lease = options_.lease,
                   .interval = options_.heartbeat,
                   .max_runtime = options_.max_runtime},
                  metrics_),
      maintenance_({.database_url = options_.database_url,
                    .worker_id = id_,
                    .reap_interval = options_.reap_interval,
                    .backoff = options_.backoff},
                   metrics_),
      listener_(options_.database_url, options_.queue, [this] { wake(); }) {
    if (options_.workers < 1) {
        throw std::invalid_argument("a worker pool needs at least one worker");
    }
    if (options_.fair_every < 0) {
        throw std::invalid_argument("fair_every must not be negative");
    }
}

WorkerPool::~WorkerPool() {
    if (!threads_.empty() && !stop()) {
        log_event(spdlog::level::warn, "waiting_for_handler", {{"worker_id", id_}});
    }
    join();
}

void WorkerPool::start() {
    if (std::exchange(started_, true)) {
        throw std::logic_error("worker pool was already started");
    }
    // Connect first, so that a bad address is reported here and not in a thread.
    std::vector<pqxx::connection> connections;
    for (int i = 0; i < options_.workers; ++i) {
        connections.push_back(connect(options_.database_url, options_.heartbeat));
    }
    heartbeats_.start();
    maintenance_.start();
    if (options_.listen) {
        listener_.start();
    }
    for (auto& connection : connections) {
        {
            const std::lock_guard lock(mutex_);
            ++working_;
        }
        threads_.emplace_back(&WorkerPool::work, this, std::move(connection));
    }
    auto types = handlers_.types();
    types.push_back(unknown_type);
    metrics_->declare(options_.queue, types);
    metrics_->set_worker_slots(options_.workers);
    log_event(spdlog::level::info, "worker_started",
              {{"worker_id", id_}, {"queue", options_.queue}, {"threads", options_.workers}});
}

bool WorkerPool::stop(std::chrono::milliseconds grace) {
    const auto now = std::chrono::steady_clock::now();
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    stop_requested_.notify_all();
    job_announced_.notify_all();
    if (!threads_.empty()) {
        log_event(spdlog::level::info, "worker_stopping", {{"worker_id", id_}});
    }

    bool finished = wait_for_workers(now + grace * 4 / 5);
    if (!finished) {
        heartbeats_.cancel_all(CancelReason::Shutdown);
        finished = wait_for_workers(now + grace);
    }
    // They normally end at once. A stuck network must not hold up the shutdown.
    const auto deadline = std::max(now + grace, std::chrono::steady_clock::now() + 1s);
    const bool listener_ended = listener_.stop(deadline);
    const bool maintenance_ended = maintenance_.stop(deadline);
    // Last, so that running jobs keep their leases until now.
    const bool heartbeats_ended = heartbeats_.stop(deadline);
    if (!listener_ended || !maintenance_ended || !heartbeats_ended) {
        log_event(spdlog::level::err, "network_calls_still_waiting", {{"worker_id", id_}});
        return false;
    }
    if (!finished) {
        // Their leases will expire, and another worker will recover the jobs.
        log_event(spdlog::level::err, "handlers_still_running", {{"worker_id", id_}});
        return false;
    }
    if (!threads_.empty()) {
        join();
        log_event(spdlog::level::info, "worker_stopped", {{"worker_id", id_}});
    }
    return true;
}

bool WorkerPool::wait_for_workers(std::chrono::steady_clock::time_point deadline) {
    std::unique_lock lock(mutex_);
    return worker_finished_.wait_until(lock, deadline, [this] { return working_ == 0; });
}

void WorkerPool::join() {
    for (auto& thread : threads_) {
        thread.join();
    }
    threads_.clear();
}

bool WorkerPool::stopping() {
    const std::lock_guard lock(mutex_);
    return stopping_;
}

void WorkerPool::pause(std::chrono::milliseconds duration) {
    std::unique_lock lock(mutex_);
    stop_requested_.wait_for(lock, with_jitter(duration), [this] { return stopping_; });
}

void WorkerPool::wait_for_job() {
    std::unique_lock lock(mutex_);
    job_announced_.wait_for(lock, with_jitter(options_.poll_interval),
                            [this] { return stopping_ || wake_ups_ > 0; });
    if (wake_ups_ > 0) {
        --wake_ups_;
    }
}

void WorkerPool::wake() {
    {
        const std::lock_guard lock(mutex_);
        // More than one for each thread would only cause empty claims.
        wake_ups_ = std::min(wake_ups_ + 1, options_.workers);
    }
    job_announced_.notify_one();
}

void WorkerPool::work(pqxx::connection first_connection) {
    std::optional<pqxx::connection> connection(std::move(first_connection));
    while (!stopping()) {
        try {
            if (!connection) {
                connection.emplace(connect(options_.database_url, options_.heartbeat));
                log_event(spdlog::level::info, "worker_reconnected", {{"worker_id", id_}});
            }
            if (!run_next(*connection)) {
                wait_for_job();
            }
        } catch (const std::exception& error) {
            // Handler errors never get here, so this is a database problem.
            // Start again with a new connection.
            log_event(spdlog::level::err, "database_error", {{"worker_id", id_}, {"error", error.what()}});
            connection.reset();
            pause(reconnect_delay);
        }
    }
    {
        const std::lock_guard lock(mutex_);
        --working_;
    }
    worker_finished_.notify_all();
}

// Returns one job, or none if none is due.
std::vector<Job> WorkerPool::claim_one(pqxx::connection& connection) {
    ClaimRequest request{.queue = options_.queue, .worker_id = id_, .limit = 1, .lease = options_.lease};
    const auto fair_every = static_cast<unsigned>(options_.fair_every);
    if (fair_every != 0 && ++claims_ % fair_every == 0) {
        request.order = ClaimOrder::LongestDue;
    }

    // Each claim is one statement, which PostgreSQL runs as a transaction of its
    // own. An explicit one would add BEGIN and COMMIT, two more round trips, and
    // hold the claim's row locks across them. BENCHMARKS.md has the numbers.
    pqxx::nontransaction tx(connection);
    JobRepository repository(tx);
    auto claimed = repository.claim(request);
    if (claimed.empty() && request.order == ClaimOrder::LongestDue) {
        // Another worker may have taken that very job. Others can still be due.
        request.order = ClaimOrder::Priority;
        claimed = repository.claim(request);
    }
    return claimed;
}

// Runs one job. Returns false if none was available.
bool WorkerPool::run_next(pqxx::connection& connection) {
    const auto claimed_at = Cancellation::Clock::now();
    const std::vector<Job> claimed = claim_one(connection);
    if (claimed.empty()) {
        return false;
    }
    // PostgreSQL merges equal notifications from one transaction, so a hundred
    // new jobs can arrive as one. Where there was a job there may be more, so
    // each worker that finds one wakes another.
    if (options_.listen) {
        wake();
    }
    const Job& job = claimed.front();
    auto hold = heartbeats_.hold(job, claimed_at);

    // No transaction is open here, however long the handler takes.
    // If the pool began to stop while this was being claimed, do not start it.
    if (stopping()) {
        hold.cancellation().cancel(CancelReason::Shutdown);
        record(connection, job, Cancelled{}, hold.cancellation());
        return true;
    }
    if (job.attempts == 1 && job.started_at) {
        const std::chrono::duration<double> waited = *job.started_at - std::max(job.run_at, job.created_at);
        metrics_->waited(job.queue, waited.count());
    }
    metrics_->started();
    // Logged first, so that a handler which crashes the process can be found.
    log_event(spdlog::level::info, "job_started",
              {{"worker_id", id_},
               {"job_id", job.id},
               {"queue", job.queue},
               {"type", job.type},
               {"attempt", job.attempts}});
    const auto began = std::chrono::steady_clock::now();
    const Result result = run_handler(job, hold.cancellation());
    const std::chrono::duration<double> took = std::chrono::steady_clock::now() - began;
    metrics_->executed(job.queue, metric_type(job),
                       std::holds_alternative<Success>(result)     ? "success"
                       : std::holds_alternative<Cancelled>(result) ? "cancelled"
                                                                   : "failure",
                       took.count());
    record(connection, job, result, hold.cancellation());
    return true;
}

Result WorkerPool::run_handler(const Job& job, Cancellation& cancellation) const {
    const Handler* handler = handlers_.find(job.type);
    if (handler == nullptr) {
        // Retry rather than give up: a newer worker may know this type.
        return Retry{"no handler is registered for type " + job.type};
    }
    try {
        JobContext context(job, cancellation);
        return (*handler)(context);
    } catch (const std::exception& error) {
        return Retry{error.what()};
    } catch (...) {
        return Retry{"handler threw something that is not a std::exception"};
    }
}

// Saves the result, trying again through a database outage for as long as the
// lease can still be valid. After that the job belongs to whoever claims it next.
void WorkerPool::record(pqxx::connection& connection, const Job& job, const Result& result,
                        Cancellation& cancellation) {
    const auto retry_delay = random_backoff(options_.backoff, job.attempts, thread_random());
    const auto reason = cancellation.reason();
    const bool give_back = std::holds_alternative<Cancelled>(result) && reason == CancelReason::Shutdown;
    std::optional<Failure> failure;
    if (const auto* retry = std::get_if<Retry>(&result)) {
        failure = Failure{.error = retry->error, .retry_delay = retry_delay};
    } else if (const auto* permanent = std::get_if<Permanent>(&result)) {
        failure = Failure{.error = permanent->error, .permanent = true};
    } else if (std::holds_alternative<Cancelled>(result) && !give_back) {
        failure = Failure{.error = reason == CancelReason::TooSlow ? "exceeded the maximum runtime"
                                                                   : "stopped before finishing",
                          .retry_delay = retry_delay};
    }

    std::optional<JobStatus> status;
    bool first_try = true;
    while (true) {
        try {
            if (!connection.is_open()) {
                connection = connect(options_.database_url, options_.heartbeat);
            }
            status = try_record(connection, job, failure, give_back);
            if (!status && !first_try) {
                // An earlier try may have been saved just before its connection
                // broke. Only this attempt could have done that.
                pqxx::work tx(connection);
                const auto saved = JobRepository(tx).find(job.id);
                if (saved && saved->attempts == job.attempts &&
                    (failure     ? saved->last_error == failure->error
                     : give_back ? saved->status == JobStatus::Pending
                                 : saved->status == JobStatus::Done)) {
                    status = saved->status;
                }
            }
            break;
        } catch (const pqxx::failure& error) {
            if (connection.is_open()) {
                throw;  // The database refused it; trying again cannot help.
            }
            log_event(
                spdlog::level::err, "result_not_saved_yet",
                {{"worker_id", id_}, {"job_id", job.id}, {"attempt", job.attempts}, {"error", error.what()}});
            first_try = false;
            if (Cancellation::Clock::now() >= cancellation.lease_ends()) {
                break;
            }
            std::this_thread::sleep_for(std::max(options_.heartbeat / 20, min_save_retry_delay));
        }
    }

    report(job, failure, give_back, status);
}

void WorkerPool::report(const Job& job, const std::optional<Failure>& failure, bool give_back,
                        std::optional<JobStatus> status) {
    nlohmann::ordered_json fields{{"worker_id", id_},
                                  {"job_id", job.id},
                                  {"queue", job.queue},
                                  {"type", job.type},
                                  {"attempt", job.attempts}};
    if (!status) {
        metrics_->result_discarded(job.queue);
        log_event(spdlog::level::warn, "result_discarded", fields);
    } else if (failure) {
        metrics_->failed(job.queue, metric_type(job), *status);
        fields["status"] = to_string(*status);
        fields["error"] = failure->error;
        if (*status == JobStatus::Pending) {
            fields["retry_in_ms"] = failure->retry_delay.count();
        }
        log_event(spdlog::level::warn, "job_failed", fields);
    } else if (give_back) {
        metrics_->given_back(job.queue);
        log_event(spdlog::level::info, "job_given_back", fields);
    } else {
        metrics_->completed(job.queue, metric_type(job));
        log_event(spdlog::level::info, "job_done", fields);
    }
}

// Clients choose job types, so only registered ones may become label values.
std::string WorkerPool::metric_type(const Job& job) const {
    return handlers_.find(job.type) != nullptr ? job.type : unknown_type;
}

// Returns the job's new status, or nothing if the claim is no longer current.
std::optional<JobStatus> WorkerPool::try_record(pqxx::connection& connection, const Job& job,
                                                const std::optional<Failure>& failure, bool give_back) {
    pqxx::nontransaction tx(connection);  // one statement, as in claim_one()
    JobRepository repository(tx);
    std::optional<JobStatus> status;
    if (failure) {
        status = repository.fail(claim_of(job), *failure);
    } else if (give_back) {
        if (repository.release(claim_of(job))) {
            status = JobStatus::Pending;
        }
    } else if (repository.complete(claim_of(job))) {
        status = JobStatus::Done;
    }
    return status;
}

}  // namespace taskforge
