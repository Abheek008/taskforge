#include "taskforge/job_json.h"

#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <regex>
#include <utility>

namespace taskforge {
namespace {

nlohmann::json or_null(const std::optional<std::string>& value) {
    return value ? nlohmann::json(*value) : nlohmann::json(nullptr);
}

nlohmann::json or_null(const std::optional<Timestamp>& value) {
    return value ? nlohmann::json(format_timestamp(*value)) : nlohmann::json(nullptr);
}

std::string read_string(const std::string& field, const nlohmann::json& value) {
    if (!value.is_string()) {
        throw InvalidJob(field, "must be a string");
    }
    return value.get<std::string>();
}

template <typename Integer>
Integer read_integer(const std::string& field, const nlohmann::json& value) {
    if (!value.is_number_integer()) {
        throw InvalidJob(field, "must be a whole number");
    }
    // Check the range first: get<int>() would silently wrap a large value.
    constexpr auto max = std::numeric_limits<Integer>::max();
    constexpr auto min = std::numeric_limits<Integer>::min();
    const bool fits = value.is_number_unsigned()
        ? value.get<std::uint64_t>() <= static_cast<std::uint64_t>(max)
        : value.get<std::int64_t>() >= min && value.get<std::int64_t>() <= max;
    if (!fits) {
        throw InvalidJob(field, "is out of range");
    }
    return value.get<Integer>();
}

}  // namespace

UnknownField::UnknownField(const std::string& field) : InvalidJob(field, "is not a known field") {}

std::string format_timestamp(Timestamp time) {
    using namespace std::chrono;
    const auto day = floor<days>(time);
    const year_month_day date{day};
    const hh_mm_ss clock{floor<milliseconds>(time - day)};

    char text[64];
    std::snprintf(text, sizeof text, "%04d-%02u-%02uT%02d:%02d:%02d.%03dZ",
                  static_cast<int>(date.year()), static_cast<unsigned>(date.month()),
                  static_cast<unsigned>(date.day()), static_cast<int>(clock.hours().count()),
                  static_cast<int>(clock.minutes().count()),
                  static_cast<int>(clock.seconds().count()),
                  static_cast<int>(clock.subseconds().count()));
    return text;
}

std::optional<Timestamp> parse_timestamp(const std::string& text) {
    static const std::regex pattern(
        R"((\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2}):(\d{2})(?:\.(\d{1,6}))?Z)");
    std::smatch part;
    if (!std::regex_match(text, part, pattern)) {
        return std::nullopt;
    }
    const auto number = [&part](std::size_t i) { return std::stoi(part[i].str()); };
    using namespace std::chrono;
    const year_month_day date{year{number(1)}, month{static_cast<unsigned>(number(2))},
                              day{static_cast<unsigned>(number(3))}};
    if (!date.ok() || number(4) > 23 || number(5) > 59 || number(6) > 59) {
        return std::nullopt;
    }
    std::string fraction = part[7].str();
    fraction.resize(6, '0');  // ".25" means 250000 microseconds
    return sys_days{date} + hours{number(4)} + minutes{number(5)} + seconds{number(6)} +
           microseconds{std::stoi(fraction)};
}

nlohmann::json job_to_json(const Job& job) {
    return {
        {"id", job.id},
        {"queue", job.queue},
        {"type", job.type},
        {"payload", job.payload},
        {"status", to_string(job.status)},
        {"priority", job.priority},
        {"attempts", job.attempts},
        {"max_attempts", job.max_attempts},
        {"run_at", format_timestamp(job.run_at)},
        {"lease_owner", or_null(job.lease_owner)},
        {"lease_until", or_null(job.lease_until)},
        {"heartbeat_at", or_null(job.heartbeat_at)},
        {"idempotency_key", or_null(job.idempotency_key)},
        {"last_error", or_null(job.last_error)},
        {"created_at", format_timestamp(job.created_at)},
        {"updated_at", format_timestamp(job.updated_at)},
        {"started_at", or_null(job.started_at)},
        {"completed_at", or_null(job.completed_at)},
    };
}

NewJob new_job_from_json(nlohmann::json body) {
    if (!body.is_object()) {
        throw InvalidJob("body", "must be a JSON object");
    }

    NewJob job;
    for (auto& [field, value] : body.items()) {
        if (field == "queue") {
            job.queue = read_string(field, value);
        } else if (field == "type") {
            job.type = read_string(field, value);
        } else if (field == "payload") {
            job.payload = std::move(value);
        } else if (field == "priority") {
            job.priority = read_integer<int>(field, value);
        } else if (field == "max_attempts") {
            job.max_attempts = read_integer<int>(field, value);
        } else if (field == "delay_ms") {
            job.delay = std::chrono::milliseconds{read_integer<std::int64_t>(field, value)};
        } else if (field == "run_at") {
            job.run_at = parse_timestamp(read_string(field, value));
            if (!job.run_at) {
                throw InvalidJob(field, "must be a UTC time such as 2026-12-26T10:00:00Z");
            }
        } else if (field == "idempotency_key") {
            job.idempotency_key = read_string(field, value);
        } else {
            throw UnknownField(field);
        }
    }
    validate(job);
    return job;
}

int extra_attempts_from_json(const nlohmann::json& body) {
    if (!body.is_object()) {
        throw InvalidJob("body", "must be a JSON object");
    }
    int extra_attempts = 5;
    for (const auto& [field, value] : body.items()) {
        if (field != "extra_attempts") {
            throw UnknownField(field);
        }
        extra_attempts = read_integer<int>(field, value);
    }
    if (extra_attempts < 1 || extra_attempts > 100) {
        throw InvalidJob("extra_attempts", "must be between 1 and 100");
    }
    return extra_attempts;
}

}  // namespace taskforge
