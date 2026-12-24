#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>

#include "taskforge/job_repository.h"

namespace {

const char* get_connection_string() {
    return std::getenv("TASKFORGE_TEST_DB");
}

class JobRepositoryTest : public ::testing::Test {
protected:
    void SetUp() override {
        const char* connection_string = get_connection_string();

        if (connection_string == nullptr || *connection_string == '\0') {
            GTEST_SKIP()
                << "Set TASKFORGE_TEST_DB to run database integration tests";
        }

        repository_ = std::make_unique<taskforge::JobRepository>(
            connection_string
        );
    }

    std::unique_ptr<taskforge::JobRepository> repository_;
};

TEST_F(JobRepositoryTest, EnqueueReturnsPositiveId) {
    taskforge::NewJob job;
    job.type = "email";
    job.payload = R"({"recipient":"test@example.com"})";

    const std::int64_t id = repository_->enqueue(job);

    EXPECT_GT(id, 0);
}

TEST_F(JobRepositoryTest, EnqueueRejectsEmptyType) {
    taskforge::NewJob job;
    job.type = "";

    EXPECT_THROW(repository_->enqueue(job), std::invalid_argument);
}

TEST_F(JobRepositoryTest, EnqueueRejectsInvalidAttemptLimit) {
    taskforge::NewJob job;
    job.type = "email";
    job.max_attempts = 0;

    EXPECT_THROW(repository_->enqueue(job), std::invalid_argument);
}

}  // namespace
