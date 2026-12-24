#include "taskforge/config.h"

#include <cstdlib>

namespace taskforge {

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
    return Config{.database_url = *database_url};
}

}  // namespace taskforge
