#include <gtest/gtest.h>

#include <stdexcept>

#include "taskforge/handler_registry.h"

namespace {

taskforge::Result succeed(taskforge::JobContext&) {
    return taskforge::Success{};
}

TEST(HandlerRegistryTest, FindsRegisteredHandlers) {
    taskforge::HandlerRegistry registry;
    registry.add("email", succeed);

    EXPECT_NE(registry.find("email"), nullptr);
    EXPECT_EQ(registry.find("Email"), nullptr);
}

TEST(HandlerRegistryTest, RejectsBadRegistrations) {
    taskforge::HandlerRegistry registry;
    registry.add("email", succeed);

    EXPECT_THROW(registry.add("email", succeed), std::invalid_argument);
    EXPECT_THROW(registry.add("", succeed), std::invalid_argument);
    EXPECT_THROW(registry.add("sms", {}), std::invalid_argument);
}

}  // namespace
