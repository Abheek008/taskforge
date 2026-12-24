#include <gtest/gtest.h>

#include <cstdint>
#include <stdexcept>

#include "support/test_database.h"
#include "taskforge/job_repository.h"

namespace {

class JobRepositoryTest : public taskforge::testing::DatabaseTest {};

TEST_F(JobRepositoryTest, EnqueueReturnsPositiveId) {
    taskforge::JobRepository repository(connection_string());
    taskforge::NewJob job;
    job.type = "email";
    job.payload = R"({"recipient":"test@example.com"})";

    const std::int64_t id = repository.enqueue(job);

    EXPECT_GT(id, 0);
}

TEST_F(JobRepositoryTest, EnqueueRejectsEmptyType) {
    taskforge::JobRepository repository(connection_string());
    taskforge::NewJob job;
    job.type = "";

    EXPECT_THROW(repository.enqueue(job), std::invalid_argument);
}

TEST_F(JobRepositoryTest, EnqueueRejectsInvalidAttemptLimit) {
    taskforge::JobRepository repository(connection_string());
    taskforge::NewJob job;
    job.type = "email";
    job.max_attempts = 0;

    EXPECT_THROW(repository.enqueue(job), std::invalid_argument);
}

}  // namespace
