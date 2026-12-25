#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <httplib.h>

#include "support/test_database.h"
#include "taskforge/client.h"
#include "taskforge/http_api.h"
#include "taskforge/worker.h"

namespace {

using namespace std::chrono_literals;
using nlohmann::json;

// A running API with everything it needs.
struct TestApi {
    explicit TestApi(taskforge::PoolOptions options)
        : pool(std::move(options)), service(pool), api(service, 20), port(api.start("127.0.0.1", 0)) {}

    taskforge::ConnectionPool pool;
    taskforge::JobService service;
    taskforge::HttpApi api;
    int port;
};

struct Reply {
    int status{};
    json body;
    std::string location;

    std::string code() const { return body.at("error").at("code"); }
    std::string field() const { return body.at("error").value("field", ""); }
};

Reply to_reply(const httplib::Result& result) {
    if (!result) {
        throw std::runtime_error("no response: " + httplib::to_string(result.error()));
    }
    EXPECT_EQ(result->get_header_value("Content-Type"), "application/json");
    return {result->status, json::parse(result->body), result->get_header_value("Location")};
}

Reply get(int port, const std::string& path) {
    httplib::Client client("127.0.0.1", port);
    client.set_read_timeout(20s);
    return to_reply(client.Get(path));
}

Reply post(int port, const std::string& body, const std::string& type = "application/json") {
    httplib::Client client("127.0.0.1", port);
    client.set_read_timeout(20s);
    return to_reply(client.Post("/v1/jobs", body, type));
}

class HttpApiTest : public taskforge::testing::DatabaseTest {
protected:
    void SetUp() override {
        DatabaseTest::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        server_ = std::make_unique<TestApi>(
            taskforge::PoolOptions{.database_url = connection_string(), .statement_timeout = 3s});
    }

    // The server must go before the database it uses.
    void TearDown() override { server_.reset(); }

    Reply get(const std::string& path) const { return ::get(server_->port, path); }
    Reply post(const json& body) const { return ::post(server_->port, body.dump()); }
    int port() const { return server_->port; }

    Reply retry(const std::string& id, const std::string& body,
                const std::string& type = "application/json") const {
        httplib::Client client("127.0.0.1", port());
        return to_reply(client.Post("/v1/jobs/" + id + "/retry", body, type));
    }

    void execute(const std::string& sql) const {
        auto connection = connect();
        pqxx::work tx(connection);
        tx.exec(sql);
        tx.commit();
    }

    int job_count() const {
        auto connection = connect();
        pqxx::work tx(connection);
        return tx.exec("SELECT count(*) FROM jobs").one_field().as<int>();
    }

private:
    std::unique_ptr<TestApi> server_;
};

TEST_F(HttpApiTest, EnqueuesAndReturnsJob) {
    const auto created = post({{"queue", "email"},
                               {"type", "welcome"},
                               {"payload", {{"user", 7}}},
                               {"priority", 3},
                               {"max_attempts", 2},
                               {"idempotency_key", "k"}});
    ASSERT_EQ(created.status, 201);
    EXPECT_EQ(created.body["created"], true);
    const auto id = created.body["id"].get<std::int64_t>();
    EXPECT_EQ(created.location, "/v1/jobs/" + std::to_string(id));

    const auto job = get(created.location);
    EXPECT_EQ(job.status, 200);
    EXPECT_EQ(job.body["id"], id);
    EXPECT_EQ(job.body["queue"], "email");
    EXPECT_EQ(job.body["type"], "welcome");
    EXPECT_EQ(job.body["payload"], (json{{"user", 7}}));
    EXPECT_EQ(job.body["status"], "pending");
    EXPECT_EQ(job.body["priority"], 3);
    EXPECT_EQ(job.body["attempts"], 0);
    EXPECT_EQ(job.body["max_attempts"], 2);
    EXPECT_EQ(job.body["idempotency_key"], "k");
    EXPECT_TRUE(job.body["completed_at"].is_null());
}

TEST_F(HttpApiTest, RepeatedKeyReturnsFirstJob) {
    const auto first = post({{"type", "t"}, {"idempotency_key", "k"}});
    const auto second = post({{"type", "t"}, {"idempotency_key", "k"}});

    EXPECT_EQ(first.status, 201);
    EXPECT_EQ(second.status, 200);
    EXPECT_EQ(second.body, (json{{"id", first.body["id"]}, {"created", false}}));
}

TEST_F(HttpApiTest, ConcurrentRepeatsCreateOneJob) {
    std::vector<std::future<Reply>> replies;
    for (int i = 0; i < 16; ++i) {
        replies.push_back(
            std::async(std::launch::async, [&] { return post({{"type", "t"}, {"idempotency_key", "k"}}); }));
    }
    int created = 0;
    std::set<std::int64_t> ids;
    for (auto& future : replies) {
        const auto reply = future.get();
        created += reply.status == 201 ? 1 : 0;
        ids.insert(reply.body["id"].get<std::int64_t>());
    }
    EXPECT_EQ(created, 1);
    EXPECT_EQ(ids.size(), 1U);
}

TEST_F(HttpApiTest, RejectsBadEnqueueRequests) {
    struct Case {
        std::string body;
        std::string code;
        std::string field;
    };
    const std::vector<Case> cases{
        {"", "invalid_json", ""},
        {"{", "invalid_json", ""},
        {"{\"type\":\"\xff\"}", "invalid_json", ""},
        {"[]", "invalid_field", "body"},
        {"{}", "invalid_field", "type"},
        {R"({"type":5})", "invalid_field", "type"},
        {R"({"type":"t","payload":[]})", "invalid_field", "payload"},
        {R"({"type":"t","payload":{"a":"\u0000"}})", "invalid_field", "payload"},
        {R"({"type":"t","max_attempts":4294967301})", "invalid_field", "max_attempts"},
        {R"({"type":"t","delay_ms":-1})", "invalid_field", "delay_ms"},
        {R"({"type":"t","idempotencykey":"k"})", "unknown_field", "idempotencykey"},
        {R"({"type":"t","payload":{"a":)" + std::string(100'000, '[') + std::string(100'000, ']') + "}}",
         "invalid_field", "payload"},
    };
    for (const auto& c : cases) {
        const auto reply = ::post(port(), c.body);
        EXPECT_EQ(reply.status, 400) << c.body.substr(0, 60);
        EXPECT_EQ(reply.code(), c.code) << c.body.substr(0, 60);
        EXPECT_EQ(reply.field(), c.field) << c.body.substr(0, 60);
    }
    EXPECT_EQ(job_count(), 0);
}

TEST_F(HttpApiTest, ChecksContentType) {
    const std::string body = R"({"type":"t"})";
    EXPECT_EQ(::post(port(), body, "text/plain").status, 415);
    EXPECT_EQ(::post(port(), body, "text/plain").code(), "unsupported_media_type");
    EXPECT_EQ(::post(port(), body, "Application/JSON; charset=utf-8").status, 201);
}

TEST_F(HttpApiTest, LimitsBodySize) {
    const auto body_of = [](std::size_t size) {
        const std::string start = R"({"type":"t","payload":{"a":")";
        const std::string end = "\"}}";
        return start + std::string(size - start.size() - end.size(), 'x') + end;
    };
    EXPECT_EQ(::post(port(), body_of(256 * 1024)).status, 201);
    const auto reply = ::post(port(), body_of(256 * 1024 + 1));
    EXPECT_EQ(reply.status, 413);
    EXPECT_EQ(reply.code(), "payload_too_large");
}

TEST_F(HttpApiTest, UnknownJobsAndRoutesAreNotFound) {
    for (const std::string path : {"/v1/jobs/999", "/v1/jobs/0", "/v1/jobs/-1", "/v1/jobs/abc", "/v1/jobs/1x",
                                   "/v1/jobs/99999999999999999999", "/index.php", "/v2/jobs"}) {
        const auto reply = get(path);
        EXPECT_EQ(reply.status, 404) << path;
        EXPECT_EQ(reply.code(), "not_found") << path;
    }
}

TEST_F(HttpApiTest, ListsNewestFirstInPages) {
    execute(
        "INSERT INTO jobs (type, queue) SELECT 't', CASE WHEN i % 2 = 0 THEN 'even' ELSE 'odd' END "
        "FROM generate_series(1, 5) i ORDER BY i");
    const auto ids = [](const Reply& reply) {
        std::vector<int> result;
        for (const auto& job : reply.body["jobs"]) {
            result.push_back(job["id"]);
        }
        return result;
    };

    const auto first = get("/v1/jobs?limit=2");
    EXPECT_EQ(ids(first), (std::vector{5, 4}));
    EXPECT_FALSE(first.body["jobs"][0].contains("payload"));
    EXPECT_EQ(first.body["next_cursor"], "4");

    execute("INSERT INTO jobs (type) VALUES ('t')");  // must not shift the next page
    EXPECT_EQ(ids(get("/v1/jobs?limit=2&cursor=4")), (std::vector{3, 2}));

    const auto last = get("/v1/jobs?limit=2&cursor=2");
    EXPECT_EQ(ids(last), std::vector{1});
    EXPECT_TRUE(last.body["next_cursor"].is_null());

    EXPECT_EQ(ids(get("/v1/jobs?queue=even")), (std::vector{4, 2}));
    execute("UPDATE jobs SET status = 'dead', completed_at = now() WHERE id = 3");
    EXPECT_EQ(ids(get("/v1/jobs?status=dead")), std::vector{3});
    EXPECT_EQ(ids(get("/v1/jobs?status=dead&queue=even")), std::vector<int>{});
}

TEST_F(HttpApiTest, RejectsBadListRequests) {
    for (const auto& [query, field] :
         std::vector<std::pair<std::string, std::string>>{{"limit=0", "limit"},
                                                          {"limit=101", "limit"},
                                                          {"limit=x", "limit"},
                                                          {"status=paused", "status"},
                                                          {"cursor=-1", "cursor"},
                                                          {"queue=", "queue"},
                                                          {"queue=%00", "queue"},
                                                          {"queue=%FF", "queue"},
                                                          {"offset=5", "offset"}}) {
        const auto reply = get("/v1/jobs?" + query);
        EXPECT_EQ(reply.status, 400) << query;
        EXPECT_EQ(reply.field(), field) << query;
    }
}

TEST_F(HttpApiTest, CountsJobsInEachQueue) {
    EXPECT_EQ(get("/v1/queues").body["queues"], json::array());
    execute(R"(
        INSERT INTO jobs (queue, type, run_at) VALUES
            ('a', 't', now() - interval '1 minute'), ('a', 't', now() + interval '1 hour');
        INSERT INTO jobs (queue, type, status, completed_at) VALUES
            ('a', 't', 'dead', now()), ('b', 't', 'done', now()), ('b', 't', 'done', now());
    )");
    const auto reply = get("/v1/queues");
    ASSERT_EQ(reply.status, 200);
    EXPECT_EQ(reply.body["recent_jobs"], 10'000);
    const auto& queues = reply.body["queues"];
    ASSERT_EQ(queues.size(), 2U);
    EXPECT_EQ(queues[0]["queue"], "a");
    EXPECT_EQ(queues[0]["pending"], 2);
    EXPECT_EQ(queues[0]["scheduled"], 1);
    EXPECT_EQ(queues[0]["dead"], 1);
    EXPECT_NEAR(queues[0]["oldest_due_seconds"].get<double>(), 60, 5);
    // A queue whose jobs are all done is still listed.
    EXPECT_EQ(queues[1]["queue"], "b");
    EXPECT_EQ(queues[1]["recent_done"], 2);
    EXPECT_EQ(queues[1]["pending"], 0);
}

TEST_F(HttpApiTest, RetriesDeadJob) {
    execute(
        "INSERT INTO jobs (type, status, attempts, max_attempts, completed_at, last_error) "
        "VALUES ('t', 'dead', 3, 3, now(), 'service was down')");
    const auto dead = get("/v1/jobs/1");
    EXPECT_EQ(dead.body["status"], "dead");
    EXPECT_EQ(dead.body["last_error"], "service was down");
    EXPECT_FALSE(dead.body["completed_at"].is_null());

    const auto retried = retry("1", R"({"extra_attempts": 2})");
    EXPECT_EQ(retried.status, 200);
    EXPECT_EQ(retried.body["status"], "pending");
    EXPECT_EQ(retried.body["attempts"], 3) << "attempts must never go down";
    EXPECT_EQ(retried.body["max_attempts"], 5);
    EXPECT_EQ(retried.body["last_error"], "service was down");
    EXPECT_TRUE(retried.body["completed_at"].is_null());

    const auto again = retry("1", "{}");
    EXPECT_EQ(again.status, 409);
    EXPECT_EQ(again.code(), "not_dead");
}

TEST_F(HttpApiTest, RejectsBadRetryRequests) {
    EXPECT_EQ(retry("1", "{}").status, 404);
    EXPECT_EQ(retry("x", "{}").status, 404);
    EXPECT_EQ(retry("1", "{}", "text/plain").status, 415);
    EXPECT_EQ(retry("1", R"({"extra_attempts": 0})").field(), "extra_attempts");
    EXPECT_EQ(retry("1", R"({"extra_attempts": 101})").field(), "extra_attempts");
    EXPECT_EQ(retry("1", R"({"attempts": 1})").code(), "unknown_field");
}

TEST_F(HttpApiTest, ReportsHealthAndReadiness) {
    EXPECT_EQ(get("/healthz").status, 200);
    EXPECT_EQ(get("/readyz").status, 200);
}

TEST_F(HttpApiTest, RecoversFromStaleConnections) {
    ASSERT_EQ(post({{"type", "t"}}).status, 201);
    execute(
        "SELECT pg_terminate_backend(pid, 5000) FROM pg_stat_activity "
        "WHERE datname = current_database() AND pid <> pg_backend_pid()");

    EXPECT_EQ(post({{"type", "t"}}).status, 201);
    EXPECT_EQ(job_count(), 2);
}

TEST_F(HttpApiTest, ReportsUnknownOutcomeWhenCommitIsCutOff) {
    // A deferred trigger runs during COMMIT, and here it ends its own session.
    execute(R"(
        CREATE FUNCTION cut_connection() RETURNS trigger LANGUAGE plpgsql AS
            'BEGIN PERFORM pg_terminate_backend(pg_backend_pid()); RETURN NULL; END';
        CREATE CONSTRAINT TRIGGER cut AFTER INSERT ON jobs
            DEFERRABLE INITIALLY DEFERRED FOR EACH ROW EXECUTE FUNCTION cut_connection();
    )");

    const auto reply = post({{"type", "t"}});
    EXPECT_EQ(reply.status, 503);
    EXPECT_EQ(reply.code(), "outcome_unknown");
}

TEST_F(HttpApiTest, GivesUpOnBlockedStatement) {
    auto connection = connect();
    pqxx::work tx(connection);
    taskforge::enqueue(tx, {.type = "t", .idempotency_key = "k"});  // not committed

    const auto reply = post({{"type", "t"}, {"idempotency_key", "k"}});
    EXPECT_EQ(reply.status, 503);
    EXPECT_EQ(reply.code(), "unavailable");
}

TEST_F(HttpApiTest, HidesInternalErrors) {
    execute("ALTER TABLE jobs RENAME TO hidden_table");
    const auto reply = get("/v1/jobs/1");
    EXPECT_EQ(reply.status, 500);
    EXPECT_EQ(reply.body, (json{{"error", {{"code", "internal"}, {"message", "unexpected error"}}}}));
}

TEST_F(HttpApiTest, JobPostedToApiIsRunByWorker) {
    const auto location = post({{"type", "greet"}, {"payload", {{"name", "Asha"}}}}).location;

    taskforge::HandlerRegistry handlers;
    std::promise<std::string> name;
    handlers.add("greet", [&](taskforge::JobContext& context) -> taskforge::Result {
        name.set_value(context.job().payload.at("name"));
        return taskforge::Success{};
    });
    taskforge::WorkerPool pool({.database_url = connection_string(), .workers = 1, .poll_interval = 20ms},
                               std::move(handlers));
    pool.start();
    EXPECT_EQ(name.get_future().get(), "Asha");
    pool.stop();

    const auto job = get(location);
    EXPECT_EQ(job.body["status"], "done");
    EXPECT_EQ(job.body["attempts"], 1);
}

TEST(HttpApiWithoutDatabaseTest, StaysAliveAndReportsOutage) {
    TestApi server({.database_url = "host=127.0.0.1 port=1 connect_timeout=2"});

    EXPECT_EQ(get(server.port, "/healthz").status, 200);
    EXPECT_EQ(get(server.port, "/readyz").status, 503);
    const auto reply = post(server.port, R"({"type":"t"})");
    EXPECT_EQ(reply.status, 503);
    EXPECT_EQ(reply.code(), "unavailable");
    EXPECT_EQ(post(server.port, "{}").status, 400) << "validation needs no database";
}

TEST(HttpApiWithoutDatabaseTest, ServesTheDashboard) {
    TestApi server({.database_url = ""});
    httplib::Client client("127.0.0.1", server.port);
    for (const auto& [path, type] : {std::pair<std::string, std::string>{"/", "text/html; charset=utf-8"},
                                     {"/style.css", "text/css; charset=utf-8"},
                                     {"/app.js", "text/javascript; charset=utf-8"}}) {
        const auto file = client.Get(path);
        ASSERT_TRUE(file);
        EXPECT_EQ(file->status, 200) << path;
        EXPECT_EQ(file->get_header_value("Content-Type"), type);
        EXPECT_FALSE(file->body.empty());
        const auto policy = file->get_header_value("Content-Security-Policy");
        EXPECT_NE(policy.find("frame-ancestors 'none'"), std::string::npos) << path;
        EXPECT_EQ(policy.find("unsafe"), std::string::npos) << path;
    }
}

TEST(HttpApiWithoutDatabaseTest, RefusesPortAlreadyInUse) {
    TestApi first({.database_url = ""});
    taskforge::HttpApi second(first.service, 1);
    EXPECT_THROW(second.start("127.0.0.1", first.port), std::runtime_error);
}

}  // namespace
