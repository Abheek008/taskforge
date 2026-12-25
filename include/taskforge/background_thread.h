#pragma once

#include <chrono>
#include <functional>
#include <future>
#include <optional>
#include <thread>

namespace taskforge {

// A thread that can be waited for with a time limit, which std::thread cannot.
// A thread stuck in a network call does not end when asked to, so whoever stops
// it has to be able to move on.
class BackgroundThread {
public:
    using Deadline = std::optional<std::chrono::steady_clock::time_point>;

    BackgroundThread() = default;
    ~BackgroundThread() { join_by(std::nullopt); }
    BackgroundThread(const BackgroundThread&) = delete;
    BackgroundThread& operator=(const BackgroundThread&) = delete;

    void start(std::function<void()> work) {
        std::packaged_task<void()> task(std::move(work));
        finished_ = task.get_future();
        thread_ = std::thread(std::move(task));
    }

    // Waits for the thread to end, for ever if there is no deadline. Returns
    // false if it is still running; then this can be called again.
    bool join_by(Deadline deadline) {
        if (!thread_.joinable()) {
            return true;
        }
        if (deadline && finished_.wait_until(*deadline) != std::future_status::ready) {
            return false;
        }
        thread_.join();
        return true;
    }

private:
    std::thread thread_;
    std::future<void> finished_;
};

}  // namespace taskforge
