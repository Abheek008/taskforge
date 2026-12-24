#include "taskforge/heartbeat.h"

#include <algorithm>
#include <exception>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "log_event.h"
#include "taskforge/connection.h"
#include "taskforge/job_repository.h"

namespace taskforge {

HeartbeatManager::HeartbeatManager(HeartbeatOptions options, std::shared_ptr<Metrics> metrics)
    : options_(std::move(options)), metrics_(std::move(metrics)) {}

HeartbeatManager::~HeartbeatManager() {
    stop();
}

HeartbeatManager::Hold::~Hold() {
    manager_.release(claim_);
}

void HeartbeatManager::start() {
    thread_ = std::thread(&HeartbeatManager::run, this);
}

void HeartbeatManager::stop() {
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    stop_requested_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

HeartbeatManager::Hold HeartbeatManager::hold(const Job& job,
                                              Cancellation::Clock::time_point claimed_at) {
    auto cancellation = std::make_shared<Cancellation>(claimed_at + options_.lease,
                                                       claimed_at + options_.max_runtime);
    const std::lock_guard lock(mutex_);
    if (cancel_new_ != CancelReason::None) {
        cancellation->cancel(cancel_new_);
    }
    const Claim claim = claim_of(job);
    held_[claim] = cancellation;
    return Hold(*this, claim, std::move(cancellation));
}

void HeartbeatManager::release(const Claim& claim) {
    const std::lock_guard lock(mutex_);
    held_.erase(claim);
}

void HeartbeatManager::cancel_all(CancelReason reason) {
    const std::lock_guard lock(mutex_);
    cancel_new_ = reason;
    for (auto& [claim, held] : held_) {
        held->cancel(reason);
    }
}

void HeartbeatManager::run() {
    std::optional<pqxx::connection> connection;
    auto wait = options_.interval;
    while (true) {
        {
            std::unique_lock lock(mutex_);
            if (stop_requested_.wait_for(lock, wait, [this] { return stopping_; })) {
                return;
            }
        }
        try {
            if (!connection) {
                connection.emplace(connect(options_.database_url, options_.interval));
            }
            renew(*connection);
            wait = options_.interval;
        } catch (const std::exception& error) {
            log_event(spdlog::level::err, "heartbeat_failed",
                      {{"worker_id", options_.worker_id}, {"error", error.what()}});
            metrics_->heartbeat_failed();
            connection.reset();
            // Try again sooner: each lost interval brings the leases closer to expiry.
            wait = options_.interval / 10;
        }
    }
}

void HeartbeatManager::renew(pqxx::connection& connection) {
    HeldClaims renewing;
    {
        const std::lock_guard lock(mutex_);
        for (const auto& [claim, cancellation] : held_) {
            const auto reason = cancellation->reason();
            if (reason != CancelReason::LeaseLost && reason != CancelReason::TooSlow) {
                renewing.emplace(claim, cancellation);
            }
        }
        metrics_->set_overdue_handlers(static_cast<int>(held_.size() - renewing.size()));
    }
    if (renewing.empty()) {
        return;
    }

    std::vector<Claim> claims;
    for (const auto& [claim, cancellation] : renewing) {
        claims.push_back(claim);
    }
    const auto sent_at = Cancellation::Clock::now();
    pqxx::work tx(connection);
    const auto still_current = JobRepository(tx).renew(claims, options_.lease);
    tx.commit();

    const std::set<Claim> renewed(still_current.begin(), still_current.end());
    for (const auto& [claim, cancellation] : renewing) {
        if (renewed.contains(claim)) {
            cancellation->lease_renewed(sent_at + options_.lease);
            continue;
        }
        // It may simply have finished while we were asking.
        const std::lock_guard lock(mutex_);
        if (held_.contains(claim)) {
            log_event(spdlog::level::warn, "lease_lost",
                      {{"worker_id", claim.worker_id}, {"job_id", claim.job_id}, {"attempt", claim.attempt}});
            cancellation->cancel(CancelReason::LeaseLost);
        }
    }
}

}  // namespace taskforge
