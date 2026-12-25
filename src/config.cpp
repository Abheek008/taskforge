#include "taskforge/config.h"

#include <charconv>
#include <cstdlib>
#include <system_error>

namespace taskforge {

namespace {

int read_integer(const SettingLookup& lookup, const std::string& name, int fallback, int min, int max) {
    const auto text = lookup(name);
    if (!text) {
        return fallback;
    }
    int value{};
    const char* end = text->data() + text->size();
    const auto [parsed_to, error] = std::from_chars(text->data(), end, value);
    if (error != std::errc{} || parsed_to != end || value < min || value > max) {
        throw ConfigError(name + " must be a whole number from " + std::to_string(min) + " to " +
                          std::to_string(max));
    }
    return value;
}

// Replaces `value` if the setting is present.
void read_milliseconds(const SettingLookup& lookup, const std::string& name, std::chrono::milliseconds& value,
                       int min, int max) {
    value = std::chrono::milliseconds{read_integer(lookup, name, static_cast<int>(value.count()), min, max)};
}

}  // namespace

std::optional<std::string> environment_setting(const std::string& name) {
    const char* value = std::getenv(name.c_str());
    if (value == nullptr) {
        return std::nullopt;
    }
    return std::string(value);
}

Config load_config(const SettingLookup& lookup) {
    const auto database_url = lookup("TASKFORGE_DATABASE_URL");
    if (!database_url || database_url->empty()) {
        throw ConfigError("TASKFORGE_DATABASE_URL is not set");
    }

    Config config{.database_url = *database_url};
    if (const auto queue = lookup("TASKFORGE_QUEUE")) {
        if (queue->empty()) {
            throw ConfigError("TASKFORGE_QUEUE must not be empty");
        }
        config.queue = *queue;
    }
    config.workers = read_integer(lookup, "TASKFORGE_WORKERS", config.workers, 1, 64);
    config.fair_every = read_integer(lookup, "TASKFORGE_FAIR_EVERY", config.fair_every, 0, 1'000'000);
    constexpr int hour = 3'600'000;
    read_milliseconds(lookup, "TASKFORGE_POLL_MS", config.poll_interval, 10, 60'000);
    read_milliseconds(lookup, "TASKFORGE_LEASE_MS", config.lease, 1'000, hour);
    read_milliseconds(lookup, "TASKFORGE_HEARTBEAT_MS", config.heartbeat, 100, hour);
    read_milliseconds(lookup, "TASKFORGE_REAP_MS", config.reap_interval, 100, hour);
    read_milliseconds(lookup, "TASKFORGE_MAX_RUNTIME_MS", config.max_runtime, 1'000, 24 * hour);
    read_milliseconds(lookup, "TASKFORGE_BACKOFF_BASE_MS", config.backoff_base, 1, hour);
    read_milliseconds(lookup, "TASKFORGE_BACKOFF_CAP_MS", config.backoff_cap, 1, 24 * hour);
    read_milliseconds(lookup, "TASKFORGE_SHUTDOWN_MS", config.shutdown_grace, 0, hour);
    if (config.heartbeat * 3 > config.lease) {
        throw ConfigError(
            "TASKFORGE_HEARTBEAT_MS must be at most a third of TASKFORGE_LEASE_MS, "
            "so that a missed heartbeat does not lose the job");
    }
    if (config.backoff_cap < config.backoff_base) {
        throw ConfigError("TASKFORGE_BACKOFF_CAP_MS must not be less than TASKFORGE_BACKOFF_BASE_MS");
    }
    if (const auto host = lookup("TASKFORGE_HTTP_HOST")) {
        if (host->empty()) {
            throw ConfigError("TASKFORGE_HTTP_HOST must not be empty");
        }
        config.http_host = *host;
    }
    config.http_port = read_integer(lookup, "TASKFORGE_HTTP_PORT", config.http_port, 1, 65'535);
    config.notify = read_integer(lookup, "TASKFORGE_NOTIFY", 1, 0, 1) == 1;
    config.metrics_port = read_integer(lookup, "TASKFORGE_METRICS_PORT", config.metrics_port, 0, 65'535);
    if (const auto level = lookup("TASKFORGE_LOG_LEVEL")) {
        if (*level != "debug" && *level != "info" && *level != "warning" && *level != "error") {
            throw ConfigError("TASKFORGE_LOG_LEVEL must be debug, info, warning or error");
        }
        config.log_level = *level;
    }
    if (const auto format = lookup("TASKFORGE_LOG_FORMAT")) {
        if (*format != "auto" && *format != "text" && *format != "json") {
            throw ConfigError("TASKFORGE_LOG_FORMAT must be auto, text or json");
        }
        config.log_format = *format;
    }
    config.api_pool_size = read_integer(lookup, "TASKFORGE_API_POOL_SIZE", config.api_pool_size, 1, 64);
    return config;
}

}  // namespace taskforge
