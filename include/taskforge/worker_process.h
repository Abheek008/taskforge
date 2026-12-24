#pragma once

#include "taskforge/config.h"
#include "taskforge/handler_registry.h"

namespace taskforge {

// The main function of a worker program: runs jobs until SIGINT or SIGTERM,
// then shuts down within config.shutdown_grace. Also sets up logging and
// serves /healthz and /metrics. Call it before starting any threads.
//
// Returns the exit code. If a handler ignores cancellation, it ends the
// process with code 1 instead of returning, because the thread cannot be
// stopped; another worker recovers the job when its lease expires.
int run_worker_process(const Config& config, HandlerRegistry handlers);

}  // namespace taskforge
