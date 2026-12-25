// Runs long random sequences of operations against the database and against a
// simple model in memory, and compares them after every step. The model says
// what the rules are; the SQL has to agree.
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <vector>

#include "support/test_database.h"
#include "taskforge/client.h"
#include "taskforge/job_repository.h"

namespace {

using namespace std::chrono_literals;
using taskforge::Claim;
using taskforge::ClaimOrder;
using taskforge::JobRepository;
using taskforge::JobStatus;

struct ModelJob {
    JobStatus status{JobStatus::Pending};
    int priority{};
    int attempts{};
    int max_attempts{};
    bool due{true};
    std::string owner{};
    bool lease_valid{};
    std::int64_t run_at{};  // copied from the database; only used for ordering

    bool holds(const Claim& claim) const {
        return status == JobStatus::Running && lease_valid && owner == claim.worker_id &&
               attempts == claim.attempt;
    }
    void leave_running(JobStatus next) {
        status = next;
        owner.clear();
        lease_valid = false;
        due = true;
    }
};

class ModelTest : public taskforge::testing::DatabaseTest {
protected:
    void run(unsigned seed, int steps);
};

void ModelTest::run(unsigned seed, int steps) {
    SCOPED_TRACE("seed " + std::to_string(seed));
    std::mt19937 random(seed);
    const auto pick = [&](int limit) { return static_cast<int>(random() % static_cast<unsigned>(limit)); };

    auto connection = connect();
    std::map<std::int64_t, ModelJob> model;
    std::map<std::string, std::int64_t> keys;
    std::vector<Claim> claims;  // every claim ever made, so most are stale
    std::map<std::string, int> changes;

    const auto in_order = [&](ClaimOrder order) {
        std::vector<std::int64_t> ids;
        for (const auto& [id, job] : model) {
            if (job.status == JobStatus::Pending && job.due) {
                ids.push_back(id);
            }
        }
        std::sort(ids.begin(), ids.end(), [&](std::int64_t a, std::int64_t b) {
            const auto key = [&](std::int64_t id) {
                const auto& job = model.at(id);
                return std::tuple(order == ClaimOrder::Priority ? -job.priority : 0, job.run_at, id);
            };
            return key(a) < key(b);
        });
        return ids;
    };

    for (int step = 0; step < steps; ++step) {
        SCOPED_TRACE("step " + std::to_string(step));
        pqxx::work tx(connection);
        JobRepository repository(tx);
        std::string operation;

        switch (pick(12)) {
            case 0:
            case 1:
            case 2: {
                operation = "enqueue";
                taskforge::NewJob job{.type = "t", .priority = pick(3), .max_attempts = 1 + pick(3)};
                const bool later = pick(5) == 0;
                job.delay = later ? 1h : 0h;
                if (pick(3) == 0) {
                    job.idempotency_key = "k" + std::to_string(pick(20));
                }
                const auto result = taskforge::enqueue(tx, job);
                const auto known = job.idempotency_key ? keys.find(*job.idempotency_key) : keys.end();
                ASSERT_EQ(result.created, known == keys.end());
                if (result.created) {
                    ASSERT_FALSE(model.contains(result.id));
                    model[result.id] = {
                        .priority = job.priority, .max_attempts = job.max_attempts, .due = !later};
                    if (job.idempotency_key) {
                        keys[*job.idempotency_key] = result.id;
                    }
                } else {
                    ASSERT_EQ(result.id, known->second);
                }
                break;
            }
            case 3:
            case 4:
            case 5: {
                operation = "claim";
                taskforge::ClaimRequest request{
                    .worker_id = "w" + std::to_string(pick(3)), .limit = 1 + pick(4), .lease = 1h};
                if (pick(4) == 0) {
                    request.order = ClaimOrder::LongestDue;
                    request.limit = 1;
                }
                auto expected = in_order(request.order);
                expected.resize(std::min(expected.size(), static_cast<std::size_t>(request.limit)));
                std::vector<std::int64_t> claimed;
                for (const auto& job : repository.claim(request)) {
                    claimed.push_back(job.id);
                    claims.push_back(claim_of(job));
                }
                ASSERT_EQ(claimed, expected);
                for (const auto id : claimed) {
                    auto& job = model.at(id);
                    job.status = JobStatus::Running;
                    ++job.attempts;
                    job.owner = request.worker_id;
                    job.lease_valid = true;
                }
                break;
            }
            case 6:
            case 7:
            case 8: {
                if (claims.empty()) {
                    continue;
                }
                // Prefer recent claims, but keep trying old ones too.
                const auto recent = std::min<std::size_t>(claims.size(), 6);
                const Claim claim = pick(3) == 0 ? claims[random() % claims.size()]
                                                 : claims[claims.size() - 1 - random() % recent];
                auto& job = model.at(claim.job_id);
                const bool current = job.holds(claim);
                switch (pick(4)) {
                    case 0:
                        operation = "complete";
                        ASSERT_EQ(repository.complete(claim), current);
                        if (current) {
                            job.leave_running(JobStatus::Done);
                        }
                        break;
                    case 1: {
                        operation = "fail";
                        const bool permanent = pick(5) == 0;
                        const auto status = repository.fail(claim, {.error = "e", .permanent = permanent});
                        ASSERT_EQ(status.has_value(), current);
                        if (current) {
                            job.leave_running(permanent || job.attempts >= job.max_attempts
                                                  ? JobStatus::Dead
                                                  : JobStatus::Pending);
                            ASSERT_EQ(*status, job.status);
                        }
                        break;
                    }
                    case 2:
                        operation = "release";
                        ASSERT_EQ(repository.release(claim), current);
                        if (current) {
                            job.leave_running(JobStatus::Pending);
                            ++job.max_attempts;
                        }
                        break;
                    default:
                        operation = "renew";
                        ASSERT_EQ(repository.renew({claim}, 1h).size(), current ? 1U : 0U);
                }
                operation += current ? "" : " (stale)";
                break;
            }
            case 9: {
                operation = "expire a lease";
                const auto rows = tx.exec(
                    "UPDATE jobs SET lease_until = now() - interval '1 s' WHERE id = (SELECT id FROM jobs "
                    "WHERE status = 'running' ORDER BY md5(id::text || $1) LIMIT 1) RETURNING id",
                    pqxx::params{std::to_string(step)});
                if (!rows.empty()) {
                    model.at(rows.one_field().as<std::int64_t>()).lease_valid = false;
                }
                break;
            }
            case 10: {
                operation = "reap";
                std::size_t expired = 0;
                for (const auto& [id, job] : model) {
                    expired += job.status == JobStatus::Running && !job.lease_valid ? 1 : 0;
                }
                const auto reaped = repository.reap(1000, {.base = 0ms});
                ASSERT_EQ(reaped.size(), expired);
                for (const auto& taken : reaped) {
                    auto& job = model.at(taken.id);
                    ASSERT_TRUE(job.status == JobStatus::Running && !job.lease_valid);
                    job.leave_running(job.attempts >= job.max_attempts ? JobStatus::Dead
                                                                       : JobStatus::Pending);
                    ASSERT_EQ(taken.status, job.status);
                }
                break;
            }
            default: {
                if (model.empty()) {
                    continue;
                }
                const auto id = std::next(model.begin(), pick(static_cast<int>(model.size())))->first;
                auto& job = model.at(id);
                if (pick(2) == 0) {
                    operation = "retry dead";
                    const bool dead = job.status == JobStatus::Dead;
                    ASSERT_EQ(repository.retry_dead(id, 2), dead);
                    if (dead) {
                        job.status = JobStatus::Pending;
                        job.max_attempts = job.attempts + 2;
                    }
                } else {
                    operation = "delay passes";
                    tx.exec(
                        "UPDATE jobs SET run_at = now() WHERE id = $1 AND status = 'pending' "
                        "AND run_at > now()",
                        pqxx::params{id});
                    job.due = true;
                }
            }
        }
        ++changes[operation];

        const auto rows = tx.exec(
            "SELECT id, status, attempts, max_attempts, coalesce(lease_owner, ''), "
            "coalesce(lease_until > now(), false), priority, "
            "(extract(epoch FROM run_at) * 1000000)::bigint FROM jobs");
        tx.commit();
        ASSERT_EQ(static_cast<std::size_t>(rows.size()), model.size()) << operation;
        for (const auto& row : rows) {
            auto& job = model.at(row[0].as<std::int64_t>());
            ASSERT_EQ(row[1].as<std::string>(), to_string(job.status)) << operation;
            ASSERT_EQ(row[2].as<int>(), job.attempts) << operation;
            ASSERT_EQ(row[3].as<int>(), job.max_attempts) << operation;
            ASSERT_EQ(row[4].as<std::string>(), job.owner) << operation;
            ASSERT_EQ(row[5].as<bool>(), job.lease_valid) << operation;
            ASSERT_EQ(row[6].as<int>(), job.priority) << operation;
            job.run_at = row[7].as<std::int64_t>();
        }
    }

    // A run that never tried an operation would prove nothing about it.
    for (const std::string expected :
         {"enqueue", "claim", "complete", "complete (stale)", "fail", "fail (stale)", "release",
          "release (stale)", "renew", "renew (stale)", "reap", "retry dead"}) {
        EXPECT_GT(changes[expected], 0) << expected;
    }
}

TEST_F(ModelTest, RandomOperationsMatchModel) {
    run(std::random_device{}(), 1500);
}

TEST_F(ModelTest, FixedSequenceMatchesModel) {
    run(1, 1500);
}

}  // namespace
