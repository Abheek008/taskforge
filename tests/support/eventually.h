#pragma once

#include <chrono>
#include <functional>
#include <thread>

namespace taskforge::testing {

// Checks the condition until it is true or the time is up. The limit is long
// because it only costs time when a test is failing anyway.
inline bool eventually(const std::function<bool()>& condition,
                       std::chrono::seconds limit = std::chrono::seconds{45}) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < deadline) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
    }
    return condition();
}

}  // namespace taskforge::testing
