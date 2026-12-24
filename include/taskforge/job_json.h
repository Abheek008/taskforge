#pragma once

#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "taskforge/job.h"

// JSON used by the REST API. Kept apart from job.h so that the job types do
// not depend on the wire format.
namespace taskforge {

// A field name the API does not know, usually a typing mistake.
class UnknownField : public InvalidJob {
public:
    explicit UnknownField(const std::string& field);
};

// Every field of the job; missing values are null and times are UTC ISO 8601.
nlohmann::json job_to_json(const Job& job);

// Reads and validates an enqueue request. Throws InvalidJob or UnknownField.
// Pass an untrusted body with std::move: copying very deeply nested JSON
// overflows the stack, and this function rejects it without copying.
NewJob new_job_from_json(nlohmann::json body);

// Reads the body of a retry request, which may be empty JSON. Returns the
// number of extra attempts. Throws InvalidJob or UnknownField.
int extra_attempts_from_json(const nlohmann::json& body);

std::string format_timestamp(Timestamp time);

// Reads a UTC time such as 2026-12-26T10:00:00Z or 2026-12-26T10:00:00.250Z.
std::optional<Timestamp> parse_timestamp(const std::string& text);

}  // namespace taskforge
