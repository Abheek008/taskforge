#include <gtest/gtest.h>

#include <chrono>
#include <future>

#include "taskforge/cancellation.h"

namespace {

using namespace std::chrono_literals;
using taskforge::Cancellation;
using taskforge::CancelReason;
using Clock = Cancellation::Clock;

TEST(CancellationTest, ReportsLeaseEndAndRuntimeLimit) {
    const auto now = Clock::now();
    EXPECT_EQ(Cancellation().reason(), CancelReason::None);
    EXPECT_EQ(Cancellation(now + 1h, now + 1h).reason(), CancelReason::None);
    EXPECT_EQ(Cancellation(now + 1h, now).reason(), CancelReason::TooSlow);
    EXPECT_EQ(Cancellation(now, now + 1h).reason(), CancelReason::LeaseLost);
    EXPECT_EQ(Cancellation(now, now).reason(), CancelReason::LeaseLost);
}

TEST(CancellationTest, LostLeaseOverridesOtherReasons) {
    Cancellation cancellation;
    cancellation.cancel(CancelReason::Shutdown);
    EXPECT_EQ(cancellation.reason(), CancelReason::Shutdown);
    cancellation.cancel(CancelReason::LeaseLost);
    cancellation.cancel(CancelReason::Shutdown);
    EXPECT_EQ(cancellation.reason(), CancelReason::LeaseLost);
}

TEST(CancellationTest, SleepEndsEarlyWhenCancelled) {
    Cancellation cancellation;
    EXPECT_TRUE(cancellation.sleep_for(1ms));
    auto sleeper = std::async(std::launch::async, [&] { return cancellation.sleep_for(1h); });
    cancellation.cancel(CancelReason::Shutdown);
    EXPECT_FALSE(sleeper.get());
}

TEST(CancellationTest, SleepNoticesLeaseEndAndRenewal) {
    Cancellation expires(Clock::now() + 20ms, Clock::time_point::max());
    EXPECT_FALSE(expires.sleep_for(1h));

    Cancellation renewed(Clock::now() + 100ms, Clock::time_point::max());
    renewed.lease_renewed(Clock::now() + 1h);
    EXPECT_TRUE(renewed.sleep_for(200ms));
}

}  // namespace
