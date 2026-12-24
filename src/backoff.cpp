#include "taskforge/backoff.h"

#include <algorithm>
#include <cstdint>

namespace taskforge {

std::chrono::milliseconds max_backoff(const BackoffPolicy& policy, int attempt) {
    auto wait = std::min(policy.base, policy.cap);
    // Stops at the cap, so it cannot overflow however large attempt is.
    for (int i = 0; i < attempt && wait.count() > 0 && wait < policy.cap; ++i) {
        wait = wait > policy.cap / 2 ? policy.cap : wait * 2;
    }
    return wait;
}

std::chrono::milliseconds random_backoff(const BackoffPolicy& policy, int attempt,
                                         std::minstd_rand& random) {
    std::uniform_int_distribution<std::int64_t> wait(0, max_backoff(policy, attempt).count());
    return std::chrono::milliseconds{wait(random)};
}

}  // namespace taskforge
