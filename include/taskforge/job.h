#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace taskforge {

enum class JobStatus {
    Pending,
    Running,
    Done,
    Dead
};

// The spelling used in the database and the API.
std::string_view to_string(JobStatus status);
std::optional<JobStatus> parse_job_status(std::string_view text);

// True for the status changes in the design's lifecycle. A heartbeat keeps a
// job running, so it is not a status change. The SQL enforces the same rules;
// this is the readable statement of them.
bool can_transition(JobStatus from, JobStatus to);

// UTC with PostgreSQL's microsecond precision.
using Timestamp = std::chrono::sys_time<std::chrono::microseconds>;

// A row of the jobs table.
struct Job {
    std::int64_t id{};
    std::string queue;
    std::string type;
    nlohmann::json payload;
    JobStatus status{JobStatus::Pending};
    int priority{};
    int attempts{};
    int max_attempts{};
    Timestamp run_at;
    std::optional<std::string> lease_owner;
    std::optional<Timestamp> lease_until;
    std::optional<Timestamp> heartbeat_at;
    std::optional<std::string> idempotency_key;
    std::optional<std::string> last_error;
    Timestamp created_at;
    Timestamp updated_at;
    std::optional<Timestamp> started_at;
    std::optional<Timestamp> completed_at;
};

// What a caller supplies to create a job.
struct NewJob {
    std::string queue{"default"};
    std::string type{};
    nlohmann::json payload = nlohmann::json::object();
    int priority{0};
    int max_attempts{5};
    // When to run: after a delay, or at a time, but not both. A time in the
    // past means now.
    std::chrono::milliseconds delay{0};
    std::optional<Timestamp> run_at{};
    std::optional<std::string> idempotency_key{};

    // Wake an idle worker as soon as the job commits, instead of leaving it for
    // the next poll. Ignored for jobs that are not due yet.
    bool notify{true};
};

// A NewJob that breaks a rule. field() names the offending field.
class InvalidJob : public std::invalid_argument {
public:
    InvalidJob(std::string field, const std::string& problem);
    const std::string& field() const noexcept { return field_; }

private:
    std::string field_;
};

// Throws InvalidJob if PostgreSQL would reject the job or a limit is exceeded.
void validate(const NewJob& job);

// The same check for a queue name on its own.
void validate_queue(const std::string& queue);

}  // namespace taskforge
