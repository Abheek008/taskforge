#include <gtest/gtest.h>

#include <set>
#include <string>

#include "support/test_database.h"

namespace {

class SchemaTest : public taskforge::testing::DatabaseTest {
protected:
    // Returns the name of the constraint that rejects the statement, or "".
    std::string violated_by(const std::string& sql) const {
        auto connection = connect();
        pqxx::work tx(connection);
        try {
            tx.exec(sql);
        } catch (const pqxx::sql_error& error) {
            const std::string message = error.what();
            const std::string marker = "constraint \"";
            const auto start = message.find(marker);
            if (start == std::string::npos) {
                return "unexpected error: " + message;
            }
            const auto name = start + marker.size();
            return message.substr(name, message.find('"', name) - name);
        }
        return "";
    }
};

TEST_F(SchemaTest, NewJobHasApprovedDefaults) {
    auto connection = connect();
    pqxx::work tx(connection);
    const auto row = tx.exec(R"(
        INSERT INTO jobs (type) VALUES ('t')
        RETURNING queue, payload::text, status, priority, attempts, max_attempts,
                  run_at = created_at, lease_owner IS NULL
    )").one_row();

    EXPECT_EQ(row[0].as<std::string>(), "default");
    EXPECT_EQ(row[1].as<std::string>(), "{}");
    EXPECT_EQ(row[2].as<std::string>(), "pending");
    EXPECT_EQ(row[3].as<int>(), 0);
    EXPECT_EQ(row[4].as<int>(), 0);
    EXPECT_EQ(row[5].as<int>(), 5);
    EXPECT_TRUE(row[6].as<bool>());
    EXPECT_TRUE(row[7].as<bool>());
}

TEST_F(SchemaTest, AcceptsValidRunningJob) {
    EXPECT_EQ(violated_by(R"(
        INSERT INTO jobs (type, status, attempts, lease_owner, lease_until, heartbeat_at)
        VALUES ('t', 'running', 1, 'w', now(), now()))"), "");
}

TEST_F(SchemaTest, RejectsImpossibleJobs) {
    EXPECT_EQ(violated_by("INSERT INTO jobs (type, status) VALUES ('t', 'paused')"),
              "jobs_status_valid");
    EXPECT_EQ(violated_by("INSERT INTO jobs (type) VALUES ('')"), "jobs_type_length");
    EXPECT_EQ(violated_by("INSERT INTO jobs (type, queue) VALUES ('t', '')"), "jobs_queue_length");
    EXPECT_EQ(violated_by("INSERT INTO jobs (type, idempotency_key) VALUES ('t', '')"),
              "jobs_key_length");
    EXPECT_EQ(violated_by("INSERT INTO jobs (type, payload) VALUES ('t', '[1]')"),
              "jobs_payload_object");
    EXPECT_EQ(violated_by("INSERT INTO jobs (type, max_attempts) VALUES ('t', 0)"),
              "jobs_attempts_valid");
    EXPECT_EQ(violated_by("INSERT INTO jobs (type, attempts, max_attempts) VALUES ('t', 5, 5)"),
              "jobs_pending_budget");
    EXPECT_EQ(violated_by("INSERT INTO jobs (type, status, attempts) VALUES ('t', 'running', 1)"),
              "jobs_lease_state");
    EXPECT_EQ(violated_by("INSERT INTO jobs (type, lease_owner) VALUES ('t', 'w')"),
              "jobs_lease_state");
    EXPECT_EQ(violated_by("INSERT INTO jobs (type, status) VALUES ('t', 'done')"),
              "jobs_completed_state");
}

TEST_F(SchemaTest, IdempotencyKeyIsUniqueWithinQueue) {
    const std::string first =
        "INSERT INTO jobs (type, queue, idempotency_key) VALUES ('t', 'a', 'k');";

    EXPECT_EQ(violated_by(first + first), "jobs_idempotency");
    EXPECT_EQ(violated_by(first +
        "INSERT INTO jobs (type, queue, idempotency_key) VALUES ('t', 'b', 'k')"), "");
    EXPECT_EQ(violated_by("INSERT INTO jobs (type) VALUES ('t'), ('t')"), "");
}

TEST_F(SchemaTest, HasApprovedIndexes) {
    auto connection = connect();
    pqxx::work tx(connection);
    std::set<std::string> names;
    for (const auto& row : tx.exec("SELECT indexname FROM pg_indexes WHERE tablename = 'jobs'")) {
        names.insert(row[0].as<std::string>());
    }

    EXPECT_EQ(names, (std::set<std::string>{
        "jobs_pkey", "jobs_claim", "jobs_running", "jobs_dead", "jobs_idempotency"}));
}

}  // namespace
