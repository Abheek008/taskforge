#include "http_server.h"

#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <utility>

#include "log_event.h"
#include "taskforge/monitoring.h"

namespace taskforge {
namespace {

using httplib::Request;
using httplib::Response;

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

void send_json(Response& response, int status, const nlohmann::json& body) {
    response.status = status;
    response.set_content(body.dump(), "application/json");
}

void send_error(Response& response, int status, const std::string& code, const std::string& message,
                const std::string& field) {
    nlohmann::json error{{"code", code}, {"message", message}};
    if (!field.empty()) {
        error["field"] = field;
    }
    send_json(response, status, {{"error", error}});
}

void send_not_found(Response& response) {
    send_error(response, 404, "not_found", "no such job or route");
}

HttpServer::HttpServer(int threads) {
    routes.new_task_queue = [threads] {
        return new httplib::ThreadPool(static_cast<std::size_t>(threads));
    };
    routes.set_payload_max_length(256 * 1024);
    routes.set_read_timeout(std::chrono::seconds{5});
    routes.set_write_timeout(std::chrono::seconds{5});
    // The default options let two servers share a port, which would hide a
    // second copy started by mistake.
    routes.set_socket_options([](socket_t socket) {
        const int on = 1;
        setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    });
    routes.set_error_handler(fill_empty_error);
}

HttpServer::~HttpServer() {
    stop();
}

int HttpServer::start(const std::string& host, int port) {
    if (port == 0) {
        port = routes.bind_to_any_port(host);
    } else if (!routes.bind_to_port(host, port)) {
        throw std::runtime_error("cannot listen on " + host + ":" + std::to_string(port) +
                                 "; is another process using it?");
    }
    if (port < 0) {
        throw std::runtime_error("cannot listen on " + host);
    }
    listener_ = std::thread([this] { routes.listen_after_bind(); });
    routes.wait_until_ready();
    log_event(spdlog::level::info, "http_listening", {{"host", host}, {"port", port}});
    return port;
}

void HttpServer::stop() {
    if (listener_.joinable()) {
        routes.stop();
        listener_.join();
        log_event(spdlog::level::info, "http_stopped");
    }
}

void HttpServer::add_monitoring(std::shared_ptr<Metrics> metrics) {
    // Does not touch the database: restarting this process would not fix it.
    routes.Get("/healthz", [](const Request&, Response& response) {
        send_json(response, 200, {{"status", "ok"}});
    });
    routes.Get("/metrics", [metrics = std::move(metrics)](const Request&, Response& response) {
        response.set_content(metrics->render(), "text/plain; version=0.0.4; charset=utf-8");
    });
}

struct MonitoringServer::Impl {
    HttpServer server{2};
};

MonitoringServer::MonitoringServer(std::shared_ptr<Metrics> metrics)
    : impl_(std::make_unique<Impl>()) {
    impl_->server.add_monitoring(std::move(metrics));
}

MonitoringServer::~MonitoringServer() = default;

int MonitoringServer::start(const std::string& host, int port) {
    return impl_->server.start(host, port);
}

void MonitoringServer::stop() {
    impl_->server.stop();
}

}  // namespace taskforge
