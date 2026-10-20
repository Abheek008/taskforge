#include "taskforge/job.h"

namespace taskforge {

bool is_terminal(JobStatus status) {
    return status == JobStatus::Done || status == JobStatus::Dead;
}

}  // namespace taskforge
