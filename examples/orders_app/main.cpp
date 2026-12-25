// A small shop that shows why TaskForge exists: an order and the job that sends
// its confirmation are saved in one transaction, so there is never one without
// the other.
//
// Run `taskforge migrate` first. The example keeps its own tables in the schema
// "orders_demo", which it creates again on every run.

#include <chrono>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <thread>
#include <utility>

#include <pqxx/pqxx>

#include "taskforge/client.h"
#include "taskforge/config.h"
#include "taskforge/connection.h"
#include "taskforge/log.h"
#include "taskforge/worker.h"

namespace {

using namespace std::chrono_literals;

void say(const std::string& text) {
    std::cout << text + "\n" << std::flush;
}

void create_shop(pqxx::connection& connection) {
    pqxx::work tx(connection);
    tx.exec(R"(
        DROP SCHEMA IF EXISTS orders_demo CASCADE;
        CREATE SCHEMA orders_demo;
        CREATE TABLE orders_demo.stock (item TEXT PRIMARY KEY, quantity INT CHECK (quantity >= 0));
        CREATE TABLE orders_demo.orders (id BIGSERIAL PRIMARY KEY, customer TEXT, item TEXT);
        CREATE TABLE orders_demo.emails (job_id BIGINT PRIMARY KEY, order_id BIGINT, customer TEXT);
        INSERT INTO orders_demo.stock VALUES ('keyboard', 5), ('mouse', 5), ('monitor', 0);
    )");
    tx.commit();
}

// Saves the order and its job together. Nothing is saved if any step fails.
void place_order(pqxx::connection& connection, const std::string& queue, const std::string& customer,
                 const std::string& item) {
    pqxx::work tx(connection);
    const auto order_id =
        tx.exec("INSERT INTO orders_demo.orders (customer, item) VALUES ($1, $2) RETURNING id",
                pqxx::params{customer, item})
            .one_field()
            .as<std::int64_t>();
    taskforge::enqueue(tx, {.queue = queue,
                            .type = "order_confirmation",
                            .payload = {{"order_id", order_id}, {"customer", customer}},
                            .idempotency_key = "order-confirmation-" + std::to_string(order_id)});
    // The job is already in the transaction when this finds the shelf empty.
    tx.exec("UPDATE orders_demo.stock SET quantity = quantity - 1 WHERE item = $1", pqxx::params{item});
    tx.commit();
}

// Records the email in the same database, under the job's ID, so running the
// job again sends nothing twice. A real mail service would get the job's ID as
// its idempotency key instead.
taskforge::Result send_confirmation(const std::string& database_url, taskforge::JobContext& context) {
    const auto& job = context.job();
    const auto customer = job.payload.at("customer").get<std::string>();
    if (customer == "Chen" && job.attempts == 1) {
        say("  worker: mail server is down, so Chen's email will be retried");
        return taskforge::Retry{"mail server is down"};
    }
    pqxx::connection connection = taskforge::open_connection(database_url);
    pqxx::work tx(connection);
    const auto sent = tx.exec(
        "INSERT INTO orders_demo.emails (job_id, order_id, customer) VALUES ($1, $2, $3) "
        "ON CONFLICT (job_id) DO NOTHING",
        pqxx::params{job.id, job.payload.at("order_id").get<std::int64_t>(), customer});
    tx.commit();
    if (sent.affected_rows() == 1) {
        say("  worker: emailed " + customer + " (attempt " + std::to_string(job.attempts) + ")");
    }
    return taskforge::Success{};
}

int run() {
    const auto config = taskforge::load_config();
    taskforge::configure_logging("error");
    auto connection = taskforge::open_connection(config.database_url);
    create_shop(connection);
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const std::string queue =
        "orders-demo-" + std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(now).count());

    say("Placing three orders:");
    for (const auto& [customer, item] :
         {std::pair<std::string, std::string>{"Asha", "keyboard"}, {"Ben", "monitor"}, {"Chen", "mouse"}}) {
        try {
            place_order(connection, queue, customer, item);
            say("  " + customer + "'s " + item + ": order and job saved together");
        } catch (const pqxx::check_violation&) {
            say("  " + customer + "'s " + item + ": sold out, so neither order nor job exists");
        }
    }

    say("Starting two workers:");
    taskforge::HandlerRegistry handlers;
    handlers.add("order_confirmation", [url = config.database_url](taskforge::JobContext& context) {
        return send_confirmation(url, context);
    });
    taskforge::WorkerPool pool({.database_url = config.database_url,
                                .queue = queue,
                                .workers = 2,
                                .backoff = {.base = 200ms, .cap = 1s}},
                               std::move(handlers));
    pool.start();

    const auto number = [&connection](const std::string& sql, const pqxx::params& params = {}) {
        pqxx::nontransaction tx(connection);
        return tx.exec(sql, params).one_field().as<int>();
    };
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    while (number("SELECT count(*) FROM jobs WHERE queue = $1 AND completed_at IS NULL", {queue}) > 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(50ms);
    }
    pool.stop();

    const int orders = number("SELECT count(*) FROM orders_demo.orders");
    const int emails = number("SELECT count(*) FROM orders_demo.emails");
    const int jobs = number("SELECT count(*) FROM jobs WHERE queue = $1 AND status = 'done'", {queue});
    say("Result: " + std::to_string(orders) + " orders, " + std::to_string(jobs) + " finished jobs, " +
        std::to_string(emails) + " emails");
    return orders == 2 && jobs == 2 && emails == 2 ? 0 : 1;
}

}  // namespace

int main() {
    try {
        return run();
    } catch (const std::exception& error) {
        std::cerr << "orders example: " << error.what() << "\n";
        return 1;
    }
}
