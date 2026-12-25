// Shows a job's whole life: enqueue, claim, run, retry and finish.
//
// Run `taskforge migrate` first. The example uses its own queue, so it does not
// touch other jobs. Its finished jobs stay in the table for you to look at.

#include <chrono>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include <pqxx/pqxx>

#include "email_notification/email_handler.h"
#include "taskforge/client.h"
#include "taskforge/config.h"
#include "taskforge/job_repository.h"
#include "taskforge/log.h"
#include "taskforge/worker.h"

namespace {

using namespace std::chrono_literals;

// A new queue for each run, so that two runs do not take each other's jobs.
std::string new_queue_name() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return "email-example-" +
           std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

std::vector<std::int64_t> enqueue_emails(pqxx::connection& connection, const std::string& queue) {
    const std::vector<nlohmann::json> payloads{
        {{"to", "asha@example.com"}, {"subject", "Your order has shipped"}},
        {{"to", "ben@example.com"}, {"subject", "Password changed"}, {"fail_times", 1}},
        {{"subject", "This one has no recipient"}},
    };
    std::vector<std::int64_t> ids;
    pqxx::work tx(connection);
    for (const auto& payload : payloads) {
        ids.push_back(
            taskforge::enqueue(tx, {.queue = queue, .type = "email_notification", .payload = payload}).id);
    }
    tx.commit();
    return ids;
}

std::vector<taskforge::Job> load(pqxx::connection& connection, const std::vector<std::int64_t>& ids) {
    std::vector<taskforge::Job> jobs;
    pqxx::work tx(connection);
    for (const auto id : ids) {
        jobs.push_back(taskforge::JobRepository(tx).find(id).value());
    }
    return jobs;
}

bool all_finished(const std::vector<taskforge::Job>& jobs) {
    for (const auto& job : jobs) {
        if (!job.completed_at) {
            return false;
        }
    }
    return true;
}

int run() {
    const auto config = taskforge::load_config();
    taskforge::configure_logging("error");  // so that only the example's own output shows
    pqxx::connection connection(config.database_url);
    const auto queue = new_queue_name();
    const auto ids = enqueue_emails(connection, queue);
    std::cout << "Saved 3 email jobs: a normal one, one whose first try fails, and one without a recipient.\n"
                 "Starting 2 worker threads:\n";

    taskforge::HandlerRegistry handlers;
    handlers.add("email_notification", email_notification::send_email);
    taskforge::WorkerPool pool({.database_url = config.database_url, .queue = queue, .workers = 2},
                               std::move(handlers));
    pool.start();

    const auto deadline = std::chrono::steady_clock::now() + 30s;
    auto jobs = load(connection, ids);
    while (!all_finished(jobs) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(100ms);
        jobs = load(connection, ids);
    }
    pool.stop();

    std::cout << "How each job ended:\n";
    for (const auto& job : jobs) {
        const std::string tries = std::to_string(job.attempts) + (job.attempts == 1 ? " try" : " tries");
        if (job.status == taskforge::JobStatus::Done) {
            std::cout << "  Job " << job.id << " was sent after " << tries;
        } else {
            std::cout << "  Job " << job.id << " was given up after " << tries;
        }
        if (job.last_error) {
            std::cout << ". Its last error was: " << *job.last_error;
        }
        std::cout << "\n";
    }
    return all_finished(jobs) ? 0 : 1;
}

}  // namespace

int main() {
    try {
        return run();
    } catch (const std::exception& error) {
        std::cerr << "email example: " << error.what() << "\n";
        return 1;
    }
}
