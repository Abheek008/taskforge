#include "taskforge/worker_process.h"

#include <cstdlib>
#include <memory>
#include <utility>

#include "stop_signals.h"
#include "taskforge/log.h"
#include "taskforge/metrics.h"
#include "taskforge/monitoring.h"
#include "taskforge/worker.h"

namespace taskforge {

int run_worker_process(const Config& config, HandlerRegistry handlers) {
    StopSignals stop_signals;
    configure_logging(config.log_level, config.log_format);

    const auto metrics = std::make_shared<Metrics>();
    WorkerPool pool({.database_url = config.database_url,
                     .queue = config.queue,
                     .workers = config.workers,
                     .poll_interval = config.poll_interval,
                     .fair_every = config.fair_every,
                     .listen = config.notify,
                     .lease = config.lease,
                     .heartbeat = config.heartbeat,
                     .max_runtime = config.max_runtime,
                     .reap_interval = config.reap_interval,
                     .backoff = {.base = config.backoff_base, .cap = config.backoff_cap}},
                    std::move(handlers), metrics);
    MonitoringServer monitoring(metrics);
    if (config.metrics_port != 0) {
        monitoring.start(config.http_host, config.metrics_port);
    }
    pool.start();
    stop_signals.wait();
    if (!pool.stop(config.shutdown_grace)) {
        // Destructors would wait for the handler, so leave without them.
        std::_Exit(1);
    }
    return 0;
}

}  // namespace taskforge
