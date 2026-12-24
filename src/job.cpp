#include "taskforge/job.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>

namespace taskforge {
namespace {

constexpr std::array<std::pair<JobStatus, std::string_view>, 4> status_names{{
    {JobStatus::Pending, "pending"},
    {JobStatus::Running, "running"},
    {JobStatus::Done, "done"},
    {JobStatus::Dead, "dead"},
}};

constexpr int max_priority = 1000;
constexpr int max_attempt_limit = 100;
constexpr std::chrono::milliseconds max_delay = std::chrono::days{366};
constexpr int max_payload_depth = 64;

bool is_utf8(const std::string& text) {
    try {
        // dump() refuses text that is not valid UTF-8.
        static_cast<void>(nlohmann::json(text).dump());
        return true;
    } catch (const nlohmann::json::type_error&) {
        return false;
    }
}

bool has_nul(std::string_view text) {
    return text.find('\0') != std::string_view::npos;
}

// Length in characters, to match char_length() in the table's constraints.
std::size_t character_count(std::string_view text) {
    return static_cast<std::size_t>(std::count_if(text.begin(), text.end(), [](char c) {
        return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U;
    }));
}

void check_text(const std::string& field, const std::string& text, std::size_t max_length) {
    if (!is_utf8(text) || has_nul(text)) {
        throw InvalidJob(field, "must be valid UTF-8 without NUL characters");
    }
    const auto length = character_count(text);
    if (length < 1 || length > max_length) {
        throw InvalidJob(field, "must be 1 to " + std::to_string(max_length) + " characters");
    }
}

// Writing JSON as text recurses once per level, so very deep nesting would
// overflow the stack. This stops at the limit, so it is safe on any input.
bool deeper_than(const nlohmann::json& value, int levels) {
    if (!value.is_structured()) {
        return false;
    }
    return levels == 0 || std::any_of(value.begin(), value.end(), [levels](const auto& child) {
        return deeper_than(child, levels - 1);
    });
}

// JSON allows \u0000 in strings, but PostgreSQL's jsonb does not.
bool contains_nul(const nlohmann::json& value) {
    if (value.is_string()) {
        return has_nul(value.get_ref<const std::string&>());
    }
    if (value.is_object()) {
        return std::any_of(value.items().begin(), value.items().end(), [](const auto& item) {
            return has_nul(item.key()) || contains_nul(item.value());
        });
    }
    return value.is_array() && std::any_of(value.begin(), value.end(), contains_nul);
}

void check_payload(const nlohmann::json& payload) {
    if (!payload.is_object()) {
        throw InvalidJob("payload", "must be a JSON object");
    }
    if (deeper_than(payload, max_payload_depth)) {
        throw InvalidJob("payload", "must not be nested more than 64 levels deep");
    }
    try {
        static_cast<void>(payload.dump());
    } catch (const nlohmann::json::type_error&) {
        throw InvalidJob("payload", "must contain only valid UTF-8 text");
    }
    if (contains_nul(payload)) {
        throw InvalidJob("payload", "must not contain NUL characters");
    }
}

}  // namespace

std::string_view to_string(JobStatus status) {
    for (const auto& [value, name] : status_names) {
        if (value == status) {
            return name;
        }
    }
    throw std::logic_error("unknown JobStatus value");
}

std::optional<JobStatus> parse_job_status(std::string_view text) {
    for (const auto& [value, name] : status_names) {
        if (name == text) {
            return value;
        }
    }
    return std::nullopt;
}

bool can_transition(JobStatus from, JobStatus to) {
    switch (from) {
        case JobStatus::Pending:
            return to == JobStatus::Running;
        case JobStatus::Running:
            return to == JobStatus::Pending || to == JobStatus::Done || to == JobStatus::Dead;
        case JobStatus::Dead:
            return to == JobStatus::Pending;
        case JobStatus::Done:
            return false;
    }
    return false;
}

InvalidJob::InvalidJob(std::string field, const std::string& problem)
    : std::invalid_argument(field + " " + problem), field_(std::move(field)) {}

void validate_queue(const std::string& queue) {
    check_text("queue", queue, 128);
}

void validate(const NewJob& job) {
    validate_queue(job.queue);
    check_text("type", job.type, 128);
    if (job.idempotency_key) {
        check_text("idempotency_key", *job.idempotency_key, 255);
    }
    check_payload(job.payload);
    if (job.priority < -max_priority || job.priority > max_priority) {
        throw InvalidJob("priority", "must be between -1000 and 1000");
    }
    if (job.max_attempts < 1 || job.max_attempts > max_attempt_limit) {
        throw InvalidJob("max_attempts", "must be between 1 and 100");
    }
    if (job.delay < std::chrono::milliseconds{0} || job.delay > max_delay) {
        throw InvalidJob("delay_ms", "must be between 0 and 366 days");
    }
    if (job.run_at) {
        if (job.delay != std::chrono::milliseconds{0}) {
            throw InvalidJob("run_at", "cannot be combined with a delay");
        }
        // Catches mistakes such as a time in the wrong unit. The database's
        // clock decides when the job actually runs.
        if (*job.run_at > std::chrono::system_clock::now() + max_delay) {
            throw InvalidJob("run_at", "must be within 366 days");
        }
    }
}

}  // namespace taskforge
