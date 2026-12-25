#pragma once

#include <memory>
#include <string>
#include <thread>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "taskforge/metrics.h"

namespace taskforge {

// What the REST API and the monitoring server have in common.
class HttpServer {
public:
    explicit HttpServer(int threads);
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    int start(const std::string& host, int port);
    void stop();

    // Adds /healthz and /metrics.
    void add_monitoring(std::shared_ptr<Metrics> metrics);

    httplib::Server routes;

private:
    std::thread listener_;
};

void send_json(httplib::Response& response, int status, const nlohmann::json& body);
void send_error(httplib::Response& response, int status, const std::string& code, const std::string& message,
                const std::string& field = "");
void send_not_found(httplib::Response& response);

}  // namespace taskforge
