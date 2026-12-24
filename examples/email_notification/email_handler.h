#pragma once

#include "taskforge/handler_registry.h"

namespace email_notification {

// Pretends to send an email. The payload needs "to" and "subject". An optional
// "fail_times" makes that many attempts fail first, to show retries.
taskforge::Result send_email(taskforge::JobContext& context);

}  // namespace email_notification
