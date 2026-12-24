#include "taskforge/config.h"

#include <charconv>
#include <cstdlib>
#include <system_error>

namespace taskforge {

namespace {

int read_integer(const SettingLookup& lookup, const std::string& name, int fallback, int min,
                 int max) {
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
    config.poll_interval = std::chrono::milliseconds{
        read_integer(lookup, "TASKFORGE_POLL_MS", 500, 10, 60'000)};
    config.lease = std::chrono::milliseconds{
        read_integer(lookup, "TASKFORGE_LEASE_MS", 30'000, 1'000, 3'600'000)};
    if (const auto host = lookup("TASKFORGE_HTTP_HOST")) {
        if (host->empty()) {
            throw ConfigError("TASKFORGE_HTTP_HOST must not be empty");
        }
        config.http_host = *host;
    }
    config.http_port = read_integer(lookup, "TASKFORGE_HTTP_PORT", config.http_port, 1, 65'535);
    config.api_pool_size = read_integer(lookup, "TASKFORGE_API_POOL_SIZE", config.api_pool_size, 1, 64);
    return config;
}

}  // namespace taskforge
