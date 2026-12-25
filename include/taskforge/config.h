#pragma once

#include <chrono>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>

namespace taskforge {

class ConfigError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Config {
    // libpq connection string. It may contain a password, so never log it.
    std::string database_url{};

    // Used by `taskforge worker`.
    std::string queue{"default"};
    int workers{4};
    std::chrono::milliseconds poll_interval{500};
    int fair_every{10};
    std::chrono::milliseconds lease{std::chrono::seconds{30}};
    std::chrono::milliseconds heartbeat{std::chrono::seconds{10}};
    std::chrono::milliseconds reap_interval{std::chrono::seconds{5}};
    std::chrono::milliseconds max_runtime{std::chrono::minutes{15}};
    std::chrono::milliseconds backoff_base{std::chrono::seconds{1}};
    std::chrono::milliseconds backoff_cap{std::chrono::minutes{5}};
    std::chrono::milliseconds shutdown_grace{std::chrono::seconds{25}};

    // Used by `taskforge api`. It has no authentication, so keep it local.
    std::string http_host{"127.0.0.1"};
    int http_port{8080};
    int api_pool_size{8};

    // Where `taskforge worker` serves /metrics; 0 turns it off. Uses http_host.
    int metrics_port{9091};

    std::string log_level{"info"};
    std::string log_format{"auto"};  // see log.h

    // Announce new jobs with NOTIFY, and listen for them.
    bool notify{true};
};

// Returns a setting's value, or nothing if it is not set.
using SettingLookup = std::function<std::optional<std::string>(const std::string& name)>;

// Reads from the process environment.
std::optional<std::string> environment_setting(const std::string& name);

// Throws ConfigError, naming the setting but never its value.
Config load_config(const SettingLookup& lookup = environment_setting);

}  // namespace taskforge
