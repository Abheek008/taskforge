#pragma once

#include <functional>
#include <map>
#include <string>
#include <variant>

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
using Result = std::variant<Success, Retry, Permanent>;

// What a handler can see and do while its job runs. A class rather than a bare
// Job, so that cancellation can be added without changing every handler.
class JobContext {
public:
    explicit JobContext(const Job& job) : job_(job) {}
    const Job& job() const { return job_; }

private:
    const Job& job_;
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

private:
    std::map<std::string, Handler> handlers_;
};

}  // namespace taskforge
