#pragma once

#include <cstdint>
#include <string>

namespace taskforge {

enum class JobStatus {
    Pending,
    Running,
    Done,
    Dead
};

struct Job {
    std::int64_t id{};
    std::string queue;
    std::string type;
    std::string payload;
    JobStatus status{JobStatus::Pending};
    int attempts{0};
    int max_attempts{3};
};

bool is_terminal(JobStatus status);

}  // namespace taskforge
