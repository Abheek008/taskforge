#include "taskforge/log.h"

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>

#include <spdlog/sinks/stdout_sinks.h>

#include "log_event.h"
#include "taskforge/job_json.h"

namespace taskforge {
namespace {

using Fields = nlohmann::ordered_json;

std::atomic<bool> readable{false};

// A field as plain text, or "" if it is missing. Control characters could fake
// a second log line or change the terminal, so they become spaces.
std::string text(const Fields& fields, const std::string& name) {
    const auto field = fields.find(name);
    if (field == fields.end()) {
        return "";
    }
    std::string value = field->is_string() ? field->get<std::string>() : field->dump();
    for (char& c : value) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7f) {
            c = ' ';
        }
    }
    return value;
}

std::string after_failure(const Fields& fields) {
    if (text(fields, "status") == "dead") {
        return "It is now dead: no more tries unless you retry it.";
    }
    const auto delay = fields.find("retry_in_ms");
    if (delay == fields.end()) {
        return "It will be tried again.";
    }
    const auto tenths = (delay->get<std::int64_t>() + 50) / 100;
    return "Next try in " + std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " s.";
}

// One sentence for the events that people follow, or "" for the others.
std::string sentence(std::string_view event, const Fields& fields) {
    const std::string job = "Job " + text(fields, "job_id") + " ";
    const std::string attempt = "attempt " + text(fields, "attempt");
    if (event == "job_started") {
        return job + "started: " + text(fields, "type") + ", " + attempt;
    }
    if (event == "job_done") {
        return job + "done";
    }
    if (event == "job_failed") {
        return job + "failed on " + attempt + ": " + text(fields, "error") + ". " + after_failure(fields);
    }
    if (event == "job_given_back") {
        return job + "given back unfinished, because this worker is stopping";
    }
    if (event == "lease_expired") {
        return job + "was taken back from a worker that stopped responding. " + after_failure(fields);
    }
    if (event == "lease_lost") {
        return job + "no longer belongs to this worker, so its handler was asked to stop";
    }
    if (event == "result_discarded") {
        return job + "finished too late: it no longer belonged to this worker, so the result was ignored";
    }
    if (event == "worker_started") {
        return "Worker ready: " + text(fields, "threads") + " threads, queue \"" + text(fields, "queue") +
               "\". Press Ctrl-C to stop.";
    }
    if (event == "worker_stopping") {
        return "Worker stopping: no new jobs, and running ones may finish first";
    }
    if (event == "worker_stopped") {
        return "Worker stopped";
    }
    if (event == "http_listening") {
        return "Listening on http://" + text(fields, "host") + ":" + text(fields, "port");
    }
    if (event == "http_stopped") {
        return "Stopped listening";
    }
    if (event == "api_ready") {
        return "API ready. Dashboard: " + text(fields, "url") + "  Press Ctrl-C to stop.";
    }
    if (event == "http_request") {
        return text(fields, "method") + " " + text(fields, "path") + " -> " + text(fields, "status");
    }
    return "";
}

std::string readable_line(spdlog::level::level_enum level, std::string_view event, const Fields& fields) {
    std::string line = level >= spdlog::level::err    ? "ERROR  "
                       : level == spdlog::level::warn ? "WARN   "
                                                      : "";
    if (const auto known = sentence(event, fields); !known.empty()) {
        return line + known;
    }
    line += event;
    for (const auto& [name, value] : fields.items()) {
        line += " " + name + "=" + text(fields, name);
    }
    return line;
}

}  // namespace

void configure_logging(const std::string& level, const std::string& format) {
    readable = format == "text" || (format == "auto" && isatty(STDERR_FILENO) == 1);
    auto logger =
        std::make_shared<spdlog::logger>("taskforge", std::make_shared<spdlog::sinks::stderr_sink_mt>());
    logger->set_pattern(readable ? "%H:%M:%S  %v" : "%v");
    logger->set_level(spdlog::level::from_str(level));
    spdlog::set_default_logger(std::move(logger));
}

void log_event(spdlog::level::level_enum level, std::string_view event,
               const nlohmann::ordered_json& fields) {
    if (!spdlog::should_log(level)) {
        return;
    }
    if (readable) {
        spdlog::log(level, "{}", readable_line(level, event, fields));
        return;
    }
    const auto level_name = spdlog::level::to_string_view(level);
    nlohmann::ordered_json line{
        {"ts",
         format_timestamp(std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now()))},
        {"level", std::string(level_name.data(), level_name.size())},
        {"event", event},
    };
    line.update(fields);
    // Error text can hold bytes that are not UTF-8. Logging must not throw.
    spdlog::log(level, "{}", line.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace));
}

}  // namespace taskforge
