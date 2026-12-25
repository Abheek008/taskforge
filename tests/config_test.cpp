#include <gtest/gtest.h>

#include <chrono>
#include <map>
#include <optional>
#include <string>

#include "taskforge/config.h"

namespace {

taskforge::SettingLookup database_url(std::optional<std::string> value) {
    return
        [value](const std::string& name) { return name == "TASKFORGE_DATABASE_URL" ? value : std::nullopt; };
}

TEST(ConfigTest, ReadsDatabaseUrl) {
    EXPECT_EQ(taskforge::load_config(database_url("host=db")).database_url, "host=db");
}

TEST(ConfigTest, RejectsMissingDatabaseUrl) {
    EXPECT_THROW(taskforge::load_config(database_url(std::nullopt)), taskforge::ConfigError);
}

TEST(ConfigTest, RejectsEmptyDatabaseUrl) {
    EXPECT_THROW(taskforge::load_config(database_url("")), taskforge::ConfigError);
}

taskforge::Config load_with(std::map<std::string, std::string> settings) {
    settings.emplace("TASKFORGE_DATABASE_URL", "host=db");
    return taskforge::load_config([settings](const std::string& name) {
        const auto found = settings.find(name);
        return found == settings.end() ? std::nullopt : std::optional(found->second);
    });
}

TEST(ConfigTest, HasWorkerDefaults) {
    const auto config = load_with({});
    EXPECT_EQ(config.queue, "default");
    EXPECT_EQ(config.workers, 4);
    EXPECT_EQ(config.poll_interval, std::chrono::milliseconds{500});
    EXPECT_EQ(config.lease, std::chrono::seconds{30});
    EXPECT_EQ(config.fair_every, 10);
    EXPECT_EQ(config.http_host, "127.0.0.1");
    EXPECT_EQ(config.http_port, 8080);
    EXPECT_EQ(config.api_pool_size, 8);
}

TEST(ConfigTest, ReadsWorkerSettings) {
    const auto config = load_with({{"TASKFORGE_QUEUE", "email"},
                                   {"TASKFORGE_WORKERS", "8"},
                                   {"TASKFORGE_POLL_MS", "50"},
                                   {"TASKFORGE_LEASE_MS", "5000"},
                                   {"TASKFORGE_HEARTBEAT_MS", "1000"}});
    EXPECT_EQ(config.queue, "email");
    EXPECT_EQ(config.workers, 8);
    EXPECT_EQ(config.poll_interval, std::chrono::milliseconds{50});
    EXPECT_EQ(config.lease, std::chrono::seconds{5});
}

TEST(ConfigTest, RejectsSettingsThatContradictEachOther) {
    EXPECT_NO_THROW(load_with({{"TASKFORGE_LEASE_MS", "3000"}, {"TASKFORGE_HEARTBEAT_MS", "1000"}}));
    EXPECT_THROW(load_with({{"TASKFORGE_LEASE_MS", "3000"}, {"TASKFORGE_HEARTBEAT_MS", "1001"}}),
                 taskforge::ConfigError);
    EXPECT_THROW(load_with({{"TASKFORGE_BACKOFF_BASE_MS", "500"}, {"TASKFORGE_BACKOFF_CAP_MS", "499"}}),
                 taskforge::ConfigError);
}

TEST(ConfigTest, RejectsBadNumbers) {
    for (const std::string bad : {"", "0", "-1", "65", "4x", " 4", "99999999999"}) {
        EXPECT_THROW(load_with({{"TASKFORGE_WORKERS", bad}}), taskforge::ConfigError) << bad;
    }
    EXPECT_THROW(load_with({{"TASKFORGE_QUEUE", ""}}), taskforge::ConfigError);
    EXPECT_THROW(load_with({{"TASKFORGE_HTTP_PORT", "65536"}}), taskforge::ConfigError);
    EXPECT_THROW(load_with({{"TASKFORGE_HTTP_HOST", ""}}), taskforge::ConfigError);
    EXPECT_THROW(load_with({{"TASKFORGE_LOG_FORMAT", "xml"}}), taskforge::ConfigError);
}

}  // namespace
