#pragma once

#include <memory>
#include <string>

#include "taskforge/job_service.h"
#include "taskforge/metrics.h"

namespace taskforge {

// The REST API described in docs/API.md, and the web dashboard at "/". It has no authentication, so keep it
// on a loopback address.
class HttpApi {
public:
    // `threads` is how many requests can be handled at once.
    HttpApi(JobService& service, int threads,
            const std::shared_ptr<Metrics>& metrics = std::make_shared<Metrics>());
    ~HttpApi();  // calls stop()

    HttpApi(const HttpApi&) = delete;
    HttpApi& operator=(const HttpApi&) = delete;

    // Starts serving on background threads and returns the port in use. Port 0
    // picks a free one. Throws if the address is not available. Call once.
    int start(const std::string& host, int port);

    // Finishes requests already being handled, then returns.
    void stop();

private:
    struct Impl;  // keeps the HTTP library out of this header
    std::unique_ptr<Impl> impl_;
};

}  // namespace taskforge
