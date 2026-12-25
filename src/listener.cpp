#include "taskforge/listener.h"

#include <chrono>
#include <exception>
#include <thread>
#include <utility>

#include <pqxx/pqxx>

#include "log_event.h"
#include "taskforge/connection.h"
#include "taskforge/job_repository.h"

namespace taskforge {
namespace {

// How quickly the thread notices stop().
constexpr long check_every_us = 200'000;

}  // namespace

Listener::Listener(std::string database_url, std::string queue, std::function<void()> on_jobs)
    : database_url_(std::move(database_url)), queue_(std::move(queue)), on_jobs_(std::move(on_jobs)) {}

Listener::~Listener() {
    stop();
}

void Listener::start() {
    thread_.start([this] { run(); });
}

bool Listener::stop(BackgroundThread::Deadline deadline) {
    stopping_ = true;
    return thread_.join_by(deadline);
}

void Listener::run() {
    while (!stopping_) {
        try {
            pqxx::connection connection = open_connection(database_url_);
            connection.listen(notify_channel, [this](const pqxx::notification& notification) {
                if (notification.payload == queue_) {
                    on_jobs_();
                }
            });
            on_jobs_();  // for anything sent before we were listening
            while (!stopping_) {
                connection.await_notification(0, check_every_us);
            }
        } catch (const std::exception& error) {
            // Not serious: jobs are still found by polling.
            log_event(spdlog::level::warn, "listener_disconnected", {{"error", error.what()}});
            for (int i = 0; i < 5 && !stopping_; ++i) {
                std::this_thread::sleep_for(std::chrono::microseconds{check_every_us});
            }
        }
    }
}

}  // namespace taskforge
