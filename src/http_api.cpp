#include "taskforge/http_api.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>

#include <httplib.h>

#include "dashboard.h"
#include "http_server.h"
#include "log_event.h"
#include "taskforge/job_json.h"

namespace taskforge {
namespace {

using httplib::Request;
using httplib::Response;
using nlohmann::json;

constexpr int default_page_size = 50;
constexpr int max_page_size = 100;
// Done jobs are counted among this many of the newest jobs; see queue_stats().
constexpr int done_window = 10'000;

// Requiring this type also stops web pages from posting here through a user's
// browser: a cross-site JSON request needs permission that we never give.
bool is_json(const Request& request) {
    std::string type = request.get_header_value("Content-Type");
    type = type.substr(0, type.find(';'));
    type.erase(std::remove_if(type.begin(), type.end(), [](unsigned char c) { return std::isspace(c) != 0; }),
               type.end());
    std::transform(type.begin(), type.end(), type.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return type == "application/json";
}

// Accepts only a whole positive number that fits.
template <typename Integer>
std::optional<Integer> parse_positive(std::string_view text) {
    Integer value{};
    const char* end = text.data() + text.size();
    const auto [parsed_to, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc{} || parsed_to != end || value < 1) {
        return std::nullopt;
    }
    return value;
}

JobFilter read_filter(const Request& request) {
    JobFilter filter{.limit = default_page_size};
    for (const auto& [name, value] : request.params) {
        if (name == "queue") {
            validate_queue(value);
            filter.queue = value;
        } else if (name == "status") {
            filter.status = parse_job_status(value);
            if (!filter.status) {
                throw InvalidJob("status", "must be pending, running, done or dead");
            }
        } else if (name == "limit") {
            const auto limit = parse_positive<int>(value);
            if (!limit || *limit > max_page_size) {
                throw InvalidJob("limit", "must be between 1 and " + std::to_string(max_page_size));
            }
            filter.limit = *limit;
        } else if (name == "cursor") {
            filter.before_id = parse_positive<std::int64_t>(value);
            if (!filter.before_id) {
                throw InvalidJob("cursor", "must be the next_cursor of an earlier page");
            }
        } else {
            throw UnknownField(name);
        }
    }
    return filter;
}

// Returns nothing if it has already sent an error.
std::optional<json> read_body(const Request& request, Response& response) {
    if (!is_json(request)) {
        send_error(response, 415, "unsupported_media_type", "send application/json");
        return std::nullopt;
    }
    try {
        return json::parse(request.body);
    } catch (const json::exception&) {
        send_error(response, 400, "invalid_json", "the body is not valid JSON");
        return std::nullopt;
    }
}

void enqueue_job(JobService& service, Metrics& metrics, const Request& request, Response& response) {
    auto body = read_body(request, response);
    if (!body) {
        return;
    }
    const NewJob job = new_job_from_json(std::move(*body));
    const EnqueueResult result = service.enqueue(job);
    metrics.enqueued(job.queue, result.created);
    response.set_header("Location", "/v1/jobs/" + std::to_string(result.id));
    send_json(response, result.created ? 201 : 200, {{"id", result.id}, {"created", result.created}});
}

void get_job(JobService& service, const Request& request, Response& response) {
    const auto id = parse_positive<std::int64_t>(request.path_params.at("id"));
    const auto job = id ? service.find(*id) : std::nullopt;
    if (!job) {
        return send_not_found(response);
    }
    send_json(response, 200, job_to_json(*job));
}

void retry_job(JobService& service, const Request& request, Response& response) {
    const auto body = read_body(request, response);
    if (!body) {
        return;
    }
    const int extra_attempts = extra_attempts_from_json(*body);
    const auto id = parse_positive<std::int64_t>(request.path_params.at("id"));
    const auto job = id ? service.retry(*id, extra_attempts) : std::nullopt;
    if (!job) {
        return send_not_found(response);
    }
    send_json(response, 200, job_to_json(*job));
}

void list_jobs(JobService& service, const Request& request, Response& response) {
    JobFilter filter = read_filter(request);
    const auto page_size = static_cast<std::size_t>(filter.limit);
    ++filter.limit;  // one extra row shows whether there is another page
    auto jobs = service.list(filter);
    const bool more = jobs.size() > page_size;
    if (more) {
        jobs.resize(page_size);
    }

    json items = json::array();
    for (const auto& job : jobs) {
        json item = job_to_json(job);
        item.erase("payload");
        items.push_back(std::move(item));
    }
    send_json(response, 200,
              {
                  {"jobs", std::move(items)},
                  {"next_cursor", more ? json(std::to_string(jobs.back().id)) : json(nullptr)},
              });
}

void list_queues(JobService& service, Response& response) {
    json queues = json::array();
    for (const auto& queue : service.queues(done_window)) {
        queues.push_back({{"queue", queue.queue},
                          {"pending", queue.pending},
                          {"scheduled", queue.scheduled},
                          {"running", queue.running},
                          {"dead", queue.dead},
                          {"recent_done", queue.recent_done},
                          {"oldest_due_seconds", queue.oldest_due_seconds}});
    }
    send_json(response, 200, {{"queues", std::move(queues)}, {"recent_jobs", done_window}});
}

void send_dashboard_file(const DashboardFile& file, Response& response) {
    // The page may load nothing from elsewhere, run no inline script, and not be
    // placed inside another site's page, where its buttons could be disguised.
    response.set_header("Content-Security-Policy",
                        "default-src 'none'; script-src 'self'; style-src 'self'; connect-src 'self'; "
                        "img-src data:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'");
    response.set_header("X-Content-Type-Options", "nosniff");
    response.set_header("Cache-Control", "no-cache");
    response.set_content(file.content, file.content_type);
}

void send_exception(const std::exception_ptr& exception, Response& response) {
    try {
        std::rethrow_exception(exception);
    } catch (const UnknownField& error) {
        send_error(response, 400, "unknown_field", error.what(), error.field());
    } catch (const InvalidJob& error) {
        send_error(response, 400, "invalid_field", error.what(), error.field());
    } catch (const NotDead& error) {
        send_error(response, 409, "not_dead", error.what());
    } catch (const OutcomeUnknown& error) {
        log_event(spdlog::level::err, "commit_outcome_unknown", {{"error", error.what()}});
        send_error(response, 503, "outcome_unknown",
                   "the change may have been saved; check before trying again");
    } catch (const Unavailable& error) {
        log_event(spdlog::level::err, "database_unavailable", {{"error", error.what()}});
        send_error(response, 503, "unavailable", "the database is unavailable; nothing was saved");
    } catch (const std::exception& error) {
        log_event(spdlog::level::err, "request_failed", {{"error", error.what()}});
        send_error(response, 500, "internal", "unexpected error");
    } catch (...) {
        log_event(spdlog::level::err, "request_failed", {{"error", "unknown exception"}});
        send_error(response, 500, "internal", "unexpected error");
    }
}

}  // namespace

struct HttpApi::Impl {
    explicit Impl(int threads) : server(threads) {}
    HttpServer server;
};

HttpApi::HttpApi(JobService& service, int threads, const std::shared_ptr<Metrics>& metrics)
    : impl_(std::make_unique<Impl>(threads)) {
    auto& server = impl_->server.routes;
    server.set_exception_handler([](const Request&, Response& response, const std::exception_ptr& error) {
        send_exception(error, response);
    });
    server.set_logger([](const Request& request, const Response& response) {
        // Dashboards and monitoring read all the time, which would hide the rest.
        const bool routine = request.method == "GET" && response.status < 400;
        log_event(routine ? spdlog::level::debug : spdlog::level::info, "http_request",
                  {{"method", request.method}, {"path", request.path}, {"status", response.status}});
    });
    impl_->server.add_monitoring(metrics);

    server.Post("/v1/jobs", [&service, metrics](const Request& request, Response& response) {
        enqueue_job(service, *metrics, request, response);
    });
    server.Get("/v1/jobs", [&service](const Request& request, Response& response) {
        list_jobs(service, request, response);
    });
    server.Get("/v1/jobs/:id", [&service](const Request& request, Response& response) {
        get_job(service, request, response);
    });
    server.Post("/v1/jobs/:id/retry", [&service](const Request& request, Response& response) {
        retry_job(service, request, response);
    });
    server.Get("/v1/queues",
               [&service](const Request&, Response& response) { list_queues(service, response); });
    for (const auto& file : dashboard_files()) {
        server.Get(file.path,
                   [&file](const Request&, Response& response) { send_dashboard_file(file, response); });
    }
    server.Get("/readyz", [&service](const Request&, Response& response) {
        if (service.ready()) {
            send_json(response, 200, {{"status", "ok"}});
        } else {
            send_error(response, 503, "unavailable", "the database is unavailable");
        }
    });
}

HttpApi::~HttpApi() = default;

int HttpApi::start(const std::string& host, int port) {
    const int used = impl_->server.start(host, port);
    log_event(spdlog::level::info, "api_ready", {{"url", "http://" + host + ":" + std::to_string(used)}});
    return used;
}

void HttpApi::stop() {
    impl_->server.stop();
}

}  // namespace taskforge
