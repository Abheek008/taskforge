#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace taskforge {

enum class CancelReason {
    None,
    LeaseLost,  // someone else may be running the job now
    TooSlow,    // the job passed its maximum runtime
    Shutdown    // the worker is stopping
};

// Tells one running handler to stop. C++ cannot safely kill a thread, so the
// handler has to look. Thread-safe.
//
// Expiry is checked against this machine's steady clock, so a worker cut off
// from the database still notices. It only makes the worker give up early:
// PostgreSQL's clock alone decides who owns a job.
class Cancellation {
public:
    using Clock = std::chrono::steady_clock;

    // Never cancelled until asked.
    Cancellation() = default;
    Cancellation(Clock::time_point lease_ends, Clock::time_point must_finish_by)
        : lease_ends_(lease_ends), must_finish_by_(must_finish_by) {}

    void cancel(CancelReason reason);
    void lease_renewed(Clock::time_point lease_ends);

    CancelReason reason() const;
    Clock::time_point lease_ends() const;

    // Sleeps, but returns early if cancelled. Returns false if cancelled.
    bool sleep_for(std::chrono::milliseconds duration);

private:
    CancelReason reason_locked(Clock::time_point now) const;

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    CancelReason requested_{CancelReason::None};
    Clock::time_point lease_ends_{Clock::time_point::max()};
    const Clock::time_point must_finish_by_{Clock::time_point::max()};
};

}  // namespace taskforge
