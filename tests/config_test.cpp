#include <gtest/gtest.h>

#include <optional>
#include <string>

#include "taskforge/config.h"

namespace {

taskforge::SettingLookup database_url(std::optional<std::string> value) {
    return [value](const std::string& name) {
        return name == "TASKFORGE_DATABASE_URL" ? value : std::nullopt;
    };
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

}  // namespace
