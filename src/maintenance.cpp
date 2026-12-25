#include "taskforge/maintenance.h"

#include <exception>
#include <optional>
#include <utility>

#include "log_event.h"
#include "taskforge/connection.h"
#include "taskforge/job_repository.h"

namespace taskforge {
namespace {

constexpr int reap_batch = 100;
constexpr std::chrono::seconds statement_timeout{10};

}  // namespace

Maintenance::Maintenance(MaintenanceOptions options, std::shared_ptr<Metrics> metrics)
    : options_(std::move(options)), metrics_(std::move(metrics)) {}

Maintenance::~Maintenance() {
    stop();
}

void Maintenance::start() {
    thread_.start([this] { run(); });
}

bool Maintenance::stop(BackgroundThread::Deadline deadline) {
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    stop_requested_.notify_all();
    return thread_.join_by(deadline);
}

bool Maintenance::stopping() {
    const std::lock_guard lock(mutex_);
    return stopping_;
}

void Maintenance::run() {
    std::optional<pqxx::connection> connection;
    while (!stopping()) {
        try {
            if (!connection) {
                connection.emplace(connect(options_.database_url, statement_timeout));
            }
            reap(*connection);
            if (std::chrono::steady_clock::now() >= next_sample_) {
                sample(*connection);
                next_sample_ = std::chrono::steady_clock::now() + options_.sample_interval;
            }
        } catch (const std::exception& error) {
            log_event(spdlog::level::err, "maintenance_failed",
                      {{"worker_id", options_.worker_id}, {"error", error.what()}});
            connection.reset();
        }
        std::unique_lock lock(mutex_);
        stop_requested_.wait_for(lock, options_.reap_interval, [this] { return stopping_; });
    }
}

void Maintenance::reap(pqxx::connection& connection) {
    // Small batches, each committed, so that no lock is held for long.
    while (!stopping()) {
        pqxx::work tx(connection);
        const auto reaped = JobRepository(tx).reap(reap_batch, options_.backoff);
        tx.commit();
        for (const auto& job : reaped) {
            metrics_->lease_expired(job);
            log_event(spdlog::level::warn, "lease_expired",
                      {{"worker_id", options_.worker_id},
                       {"job_id", job.id},
                       {"queue", job.queue},
                       {"type", job.type},
                       {"attempt", job.attempts},
                       {"status", to_string(job.status)}});
        }
        if (reaped.size() < static_cast<std::size_t>(reap_batch)) {
            return;
        }
    }
}

void Maintenance::sample(pqxx::connection& connection) {
    pqxx::work tx(connection);
    const auto stats = JobRepository(tx).queue_stats();
    tx.commit();
    metrics_->set_queue_stats(stats);
}

}  // namespace taskforge
