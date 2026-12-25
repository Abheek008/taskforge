#pragma once

#include <atomic>
#include <functional>
#include <string>

#include "taskforge/background_thread.h"

namespace taskforge {

// Waits for PostgreSQL to say that a queue has new jobs, on its own thread and
// connection. This is only a hint that saves waiting for the next poll:
// notifications are not stored, and any sent while disconnected are lost. So
// nothing may depend on them, and workers must keep polling.
//
// Needs a real session. It does not work through a connection pooler that
// shares sessions between transactions.
class Listener {
public:
    // Calls `on_jobs` when jobs may be waiting: after a notification, and after
    // each connection, because some may have been missed. It must not throw.
    Listener(std::string database_url, std::string queue, std::function<void()> on_jobs);
    ~Listener();  // calls stop()
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    void start();
    // Returns false if the thread is still busy at the deadline, for example
    // because the network is stuck. Without a deadline it waits.
    bool stop(BackgroundThread::Deadline deadline = std::nullopt);

private:
    void run();

    const std::string database_url_;
    const std::string queue_;
    const std::function<void()> on_jobs_;
    std::atomic<bool> stopping_{false};
    BackgroundThread thread_;
};

}  // namespace taskforge
