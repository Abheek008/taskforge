#pragma once

#include <chrono>
#include <functional>
#include <map>
#include <string>
#include <variant>
#include <vector>

#include "taskforge/cancellation.h"
#include "taskforge/job.h"

namespace taskforge {

// What a handler reports. Throwing any exception counts as Retry.
struct Success {};
struct Retry {
    std::string error;
};
struct Permanent {  // trying again cannot help, for example a malformed payload
    std::string error;
};
struct Cancelled {};  // stopped early because context.cancelled() was true
using Result = std::variant<Success, Retry, Permanent, Cancelled>;

// What a handler can see and do while its job runs.
class JobContext {
public:
    JobContext(const Job& job, Cancellation& cancellation) : job_(job), cancellation_(cancellation) {}
    const Job& job() const { return job_; }

    // A handler that takes more than a few seconds should check this often and
    // return Cancelled when it is true. The worker may be stopping, or the job
    // may already be running somewhere else.
    bool cancelled() const { return cancellation_.reason() != CancelReason::None; }

    // Sleeps, but returns false at once if the job is cancelled.
    bool sleep_for(std::chrono::milliseconds duration) { return cancellation_.sleep_for(duration); }

private:
    const Job& job_;
    Cancellation& cancellation_;
};

// Several worker threads call the same handler at once, so any state it uses
// must be thread-safe. A job can run more than once, so its effects must be
// safe to repeat.
using Handler = std::function<Result(JobContext&)>;

// Maps job types to handlers. Fill it before starting workers; after that it
// is only read, so it needs no lock.
class HandlerRegistry {
public:
    // Throws std::invalid_argument if the type is empty or already registered,
    // or if the handler is empty.
    void add(const std::string& type, Handler handler);

    // Returns nullptr if the type is not registered.
    const Handler* find(const std::string& type) const;

    std::vector<std::string> types() const;

private:
    std::map<std::string, Handler> handlers_;
};

}  // namespace taskforge
