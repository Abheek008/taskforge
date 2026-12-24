#include "taskforge/cancellation.h"

#include <algorithm>

namespace taskforge {

void Cancellation::cancel(CancelReason reason) {
    {
        const std::lock_guard lock(mutex_);
        // A lost lease matters more than any earlier request: the worker must
        // not try to record a result.
        if (requested_ == CancelReason::None || reason == CancelReason::LeaseLost) {
            requested_ = reason;
        }
    }
    changed_.notify_all();
}

void Cancellation::lease_renewed(Clock::time_point lease_ends) {
    const std::lock_guard lock(mutex_);
    lease_ends_ = lease_ends;
}

CancelReason Cancellation::reason() const {
    const std::lock_guard lock(mutex_);
    return reason_locked(Clock::now());
}

Cancellation::Clock::time_point Cancellation::lease_ends() const {
    const std::lock_guard lock(mutex_);
    return lease_ends_;
}

CancelReason Cancellation::reason_locked(Clock::time_point now) const {
    if (requested_ == CancelReason::LeaseLost || now >= lease_ends_) {
        return CancelReason::LeaseLost;
    }
    if (requested_ != CancelReason::None) {
        return requested_;
    }
    return now >= must_finish_by_ ? CancelReason::TooSlow : CancelReason::None;
}

bool Cancellation::sleep_for(std::chrono::milliseconds duration) {
    const auto wake_at = Clock::now() + duration;
    std::unique_lock lock(mutex_);
    while (true) {
        const auto now = Clock::now();
        if (reason_locked(now) != CancelReason::None) {
            return false;
        }
        if (now >= wake_at) {
            return true;
        }
        // The lease may be renewed meanwhile, so look again after each wait.
        changed_.wait_until(lock, std::min({wake_at, lease_ends_, must_finish_by_}));
    }
}

}  // namespace taskforge
