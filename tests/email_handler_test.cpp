#include <gtest/gtest.h>

#include <variant>

#include "email_notification/email_handler.h"

namespace {

taskforge::Result send(const nlohmann::json& payload, int attempt = 1) {
    taskforge::Job job;
    job.payload = payload;
    job.attempts = attempt;
    taskforge::Cancellation never;
    taskforge::JobContext context(job, never);
    return email_notification::send_email(context);
}

TEST(EmailHandlerTest, SendsValidEmail) {
    EXPECT_TRUE(std::holds_alternative<taskforge::Success>(send({{"to", "a@b.c"}, {"subject", "s"}})));
}

TEST(EmailHandlerTest, RejectsUnusablePayloadPermanently) {
    EXPECT_TRUE(std::holds_alternative<taskforge::Permanent>(send(nlohmann::json::object())));
    EXPECT_TRUE(std::holds_alternative<taskforge::Permanent>(send({{"to", 5}, {"subject", "s"}})));
}

TEST(EmailHandlerTest, FailsTheRequestedNumberOfTimes) {
    const nlohmann::json payload{{"to", "a@b.c"}, {"subject", "s"}, {"fail_times", 2}};
    EXPECT_TRUE(std::holds_alternative<taskforge::Retry>(send(payload, 2)));
    EXPECT_TRUE(std::holds_alternative<taskforge::Success>(send(payload, 3)));
}

TEST(EmailHandlerTest, StopsEarlyWhenCancelled) {
    taskforge::Job job;
    job.payload = {{"to", "a@b.c"}, {"subject", "s"}, {"take_ms", 60000}};
    taskforge::Cancellation cancellation;
    cancellation.cancel(taskforge::CancelReason::Shutdown);
    taskforge::JobContext context(job, cancellation);
    EXPECT_TRUE(std::holds_alternative<taskforge::Cancelled>(email_notification::send_email(context)));
}

}  // namespace
