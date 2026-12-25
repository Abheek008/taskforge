#pragma once

#include <memory>
#include <string>

#include "taskforge/metrics.h"

namespace taskforge {

// Serves /healthz and /metrics for a process that has no REST API.
class MonitoringServer {
public:
    explicit MonitoringServer(std::shared_ptr<Metrics> metrics);
    ~MonitoringServer();  // calls stop()
    MonitoringServer(const MonitoringServer&) = delete;
    MonitoringServer& operator=(const MonitoringServer&) = delete;

    // As HttpApi::start().
    int start(const std::string& host, int port);
    void stop();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace taskforge
