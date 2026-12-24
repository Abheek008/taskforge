#include "taskforge/log.h"

#include <chrono>
#include <memory>

#include <spdlog/sinks/stdout_sinks.h>

#include "log_event.h"
#include "taskforge/job_json.h"

namespace taskforge {

void configure_logging(const std::string& level) {
    auto logger = std::make_shared<spdlog::logger>(
        "taskforge", std::make_shared<spdlog::sinks::stderr_sink_mt>());
    logger->set_pattern("%v");
    logger->set_level(spdlog::level::from_str(level));
    spdlog::set_default_logger(std::move(logger));
}

void log_event(spdlog::level::level_enum level, std::string_view event,
               const nlohmann::ordered_json& fields) {
    if (!spdlog::should_log(level)) {
        return;
    }
    const auto level_name = spdlog::level::to_string_view(level);
    nlohmann::ordered_json line{
        {"ts", format_timestamp(std::chrono::floor<std::chrono::microseconds>(
                   std::chrono::system_clock::now()))},
        {"level", std::string(level_name.data(), level_name.size())},
        {"event", event},
    };
    line.update(fields);
    // Error text can hold bytes that are not UTF-8. Logging must not throw.
    spdlog::log(level, "{}",
                line.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace));
}

}  // namespace taskforge
