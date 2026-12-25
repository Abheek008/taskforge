#pragma once

#include <string_view>

#include <spdlog/spdlog.h>
#include <nlohmann/json.hpp>

namespace taskforge {

// Writes one structured log line. Never pass payloads, connection strings or
// idempotency keys: they can hold personal data or secrets.
void log_event(spdlog::level::level_enum level, std::string_view event,
               const nlohmann::ordered_json& fields = nlohmann::ordered_json::object());

}  // namespace taskforge
