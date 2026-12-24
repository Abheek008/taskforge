#pragma once

#include <chrono>
#include <random>

namespace taskforge {

struct BackoffPolicy {
    std::chrono::milliseconds base{std::chrono::seconds{1}};
    std::chrono::milliseconds cap{std::chrono::minutes{5}};
};

// The longest wait after this many attempts: min(cap, base * 2^attempt).
std::chrono::milliseconds max_backoff(const BackoffPolicy& policy, int attempt);

// "Full jitter": a random wait from zero to max_backoff(). Jobs that failed
// together then retry at different times. The generator is passed in so that
// tests can seed it.
std::chrono::milliseconds random_backoff(const BackoffPolicy& policy, int attempt,
                                         std::minstd_rand& random);

}  // namespace taskforge
