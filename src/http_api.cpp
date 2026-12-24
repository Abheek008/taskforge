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
#include <thread>
#include <utility>

#include <httplib.h>
#include <spdlog/spdlog.h>

#include "taskforge/job_json.h"

namespace taskforge {
namespace {

using httplib::Request;
using httplib::Response;
using nlohmann::json;

constexpr std::size_t max_body_bytes = 256 * 1024;
constexpr int default_page_size = 50;
constexpr int max_page_size = 100;

void send_json(Response& response, int status, const json& body) {
    response.status = status;
    response.set_content(body.dump(), "application/json");
}

void send_error(Response& response, int status, const std::string& code, const std::string& message,
                const std::string& field = "") {
    json error{{"code", code}, {"message", message}};
    if (!field.empty()) {
        error["field"] = field;
    }
    send_json(response, status, {{"error", error}});
}

void send_not_found(Response& response) {
    send_error(response, 404, "not_found", "no such job or route");
}

// Requiring this type also stops web pages from posting here through a user's
// browser: a cross-site JSON request needs permission that we never give.
bool is_json(const Request& request) {
    std::string type = request.get_header_value("Content-Type");
    type = type.substr(0, type.find(';'));
    type.erase(std::remove_if(type.begin(), type.end(),
                              [](unsigned char c) { return std::isspace(c) != 0; }), type.end());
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

void enqueue_job(JobService& service, const Request& request, Response& response) {
    if (!is_json(request)) {
        return send_error(response, 415, "unsupported_media_type", "send application/json");
    }
    json body;
    try {
        body = json::parse(request.body);
    } catch (const json::exception&) {
        return send_error(response, 400, "invalid_json", "the body is not valid JSON");
    }
    const EnqueueResult result = service.enqueue(new_job_from_json(std::move(body)));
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
    send_json(response, 200, {
        {"jobs", std::move(items)},
        {"next_cursor", more ? json(std::to_string(jobs.back().id)) : json(nullptr)},
    });
}

void send_exception(const std::exception_ptr& exception, Response& response) {
    try {
        std::rethrow_exception(exception);
    } catch (const UnknownField& error) {
        send_error(response, 400, "unknown_field", error.what(), error.field());
    } catch (const InvalidJob& error) {
        send_error(response, 400, "invalid_field", error.what(), error.field());
    } catch (const OutcomeUnknown& error) {
        spdlog::error("commit outcome unknown: {}", error.what());
        send_error(response, 503, "outcome_unknown",
                   "the job may have been saved; retry with the same idempotency key");
    } catch (const Unavailable& error) {
        spdlog::error("database unavailable: {}", error.what());
        send_error(response, 503, "unavailable", "the database is unavailable; nothing was saved");
    } catch (const std::exception& error) {
        spdlog::error("request failed: {}", error.what());
        send_error(response, 500, "internal", "unexpected error");
    } catch (...) {
        spdlog::error("request failed with an unknown exception");
        send_error(response, 500, "internal", "unexpected error");
    }
}

// Gives errors that the HTTP library raises by itself the same JSON form.
void fill_empty_error(const Request&, Response& response) {
    if (!response.body.empty()) {
        return;
    }
    switch (response.status) {
        case 404: return send_not_found(response);
        case 413: return send_error(response, 413, "payload_too_large", "the body is over 256 KiB");
        default: return send_error(response, response.status, "http_error", "the request was refused");
    }
}

}  // namespace

struct HttpApi::Impl {
    httplib::Server server;
    std::thread listener;
};

HttpApi::HttpApi(JobService& service, int threads) : impl_(std::make_unique<Impl>()) {
    auto& server = impl_->server;
    server.new_task_queue = [threads] {
        return new httplib::ThreadPool(static_cast<std::size_t>(threads));
    };
    server.set_payload_max_length(max_body_bytes);
    server.set_read_timeout(std::chrono::seconds{5});
    server.set_write_timeout(std::chrono::seconds{5});
    // The default options let two servers share a port, which would hide a
    // second copy started by mistake.
    server.set_socket_options([](socket_t socket) {
        const int on = 1;
        setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    });

    server.set_exception_handler([](const Request&, Response& response, std::exception_ptr error) {
        send_exception(error, response);
    });
    server.set_error_handler(fill_empty_error);
    server.set_logger([](const Request& request, const Response& response) {
        spdlog::info("{} {} {}", request.method, request.path, response.status);
    });

    server.Post("/v1/jobs", [&service](const Request& request, Response& response) {
        enqueue_job(service, request, response);
    });
    server.Get("/v1/jobs", [&service](const Request& request, Response& response) {
        list_jobs(service, request, response);
    });
    server.Get("/v1/jobs/:id", [&service](const Request& request, Response& response) {
        get_job(service, request, response);
    });
    // Does not touch the database: restarting this process would not fix it.
    server.Get("/healthz", [](const Request&, Response& response) {
        send_json(response, 200, {{"status", "ok"}});
    });
    server.Get("/readyz", [&service](const Request&, Response& response) {
        if (service.ready()) {
            send_json(response, 200, {{"status", "ok"}});
        } else {
            send_error(response, 503, "unavailable", "the database is unavailable");
        }
    });
}

HttpApi::~HttpApi() {
    stop();
}

int HttpApi::start(const std::string& host, int port) {
    auto& server = impl_->server;
    if (port == 0) {
        port = server.bind_to_any_port(host);
    } else if (!server.bind_to_port(host, port)) {
        port = -1;
    }
    if (port < 0) {
        throw std::runtime_error("cannot listen on " + host + "; is the port already in use?");
    }
    impl_->listener = std::thread([&server] { server.listen_after_bind(); });
    server.wait_until_ready();
    spdlog::info("API listening on {}:{}", host, port);
    return port;
}

void HttpApi::stop() {
    if (impl_->listener.joinable()) {
        impl_->server.stop();
        impl_->listener.join();
        spdlog::info("API stopped");
    }
}

}  // namespace taskforge
