#include "email_notification/email_handler.h"

#include <iostream>
#include <sstream>
#include <string>

namespace email_notification {
namespace {

// Returns "" if the field is missing or not a string.
std::string text_field(const nlohmann::json& payload, const std::string& name) {
    const auto field = payload.find(name);
    return field != payload.end() && field->is_string() ? field->get<std::string>() : "";
}

}  // namespace

taskforge::Result send_email(taskforge::JobContext& context) {
    const taskforge::Job& job = context.job();
    const auto to = text_field(job.payload, "to");
    const auto subject = text_field(job.payload, "subject");
    if (to.empty() || subject.empty()) {
        return taskforge::Permanent{"payload needs \"to\" and \"subject\""};
    }

    const auto fail_times = job.payload.find("fail_times");
    if (fail_times != job.payload.end() && fail_times->is_number_integer() &&
        job.attempts <= fail_times->get<int>()) {
        return taskforge::Retry{"simulated mail server timeout"};
    }

    // A real handler would pass a stable key such as "job-<id>" to the mail
    // service here, so that running the job twice sends one email.
    std::ostringstream line;  // one write, so that threads do not mix their output
    line << "[email] to " << to << ": " << subject << "\n";
    std::cout << line.str() << std::flush;
    return taskforge::Success{};
}

}  // namespace email_notification
