#include <gtest/gtest.h>

#include "taskforge/job.h"

TEST(JobStatusTest, PendingIsNotTerminal) {
    EXPECT_FALSE(taskforge::is_terminal(taskforge::JobStatus::Pending));
}

TEST(JobStatusTest, RunningIsNotTerminal) {
    EXPECT_FALSE(taskforge::is_terminal(taskforge::JobStatus::Running));
}

TEST(JobStatusTest, DoneIsTerminal) {
    EXPECT_TRUE(taskforge::is_terminal(taskforge::JobStatus::Done));
}

TEST(JobStatusTest, DeadIsTerminal) {
    EXPECT_TRUE(taskforge::is_terminal(taskforge::JobStatus::Dead));
}
