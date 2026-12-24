#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <limits>

#include "taskforge/backoff.h"

namespace {

using namespace std::chrono_literals;
using taskforge::BackoffPolicy;
using taskforge::max_backoff;
using taskforge::random_backoff;

TEST(BackoffTest, DoublesUntilCap) {
    const BackoffPolicy policy{.base = 1s, .cap = 5min};
    EXPECT_EQ(max_backoff(policy, 1), 2s);
    EXPECT_EQ(max_backoff(policy, 2), 4s);
    EXPECT_EQ(max_backoff(policy, 8), 256s);
    EXPECT_EQ(max_backoff(policy, 9), 5min);
    EXPECT_EQ(max_backoff(policy, std::numeric_limits<int>::max()), 5min);
}

TEST(BackoffTest, HandlesUnusualPolicies) {
    EXPECT_EQ(max_backoff({.base = 0ms, .cap = 1s}, 50), 0ms);
    EXPECT_EQ(max_backoff({.base = 10s, .cap = 1s}, 1), 1s);
}

TEST(BackoffTest, SpreadsWaitsOverTheWholeRange) {
    const BackoffPolicy policy{.base = 1s, .cap = 5min};
    std::minstd_rand random(1);
    auto shortest = std::chrono::milliseconds::max();
    auto longest = 0ms;
    auto total = 0ms;
    constexpr int samples = 10'000;
    for (int i = 0; i < samples; ++i) {
        const auto wait = random_backoff(policy, 3, random);  // up to 8 seconds
        ASSERT_GE(wait, 0ms);
        ASSERT_LE(wait, 8s);
        shortest = std::min(shortest, wait);
        longest = std::max(longest, wait);
        total += wait;
    }
    EXPECT_LT(shortest, 100ms);
    EXPECT_GT(longest, 7900ms);
    EXPECT_NEAR(static_cast<double>(total.count()) / samples, 4000, 100);
}

}  // namespace
