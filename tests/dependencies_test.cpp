// Checks that the pinned third-party libraries compile, link and work together.
// Real features replace these checks as the later milestones land.
#include <gtest/gtest.h>

#include <memory>
#include <sstream>
#include <string>
#include <thread>

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <pqxx/pqxx>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>

TEST(DependenciesTest, HttpServerReturnsJson) {
    httplib::Server server;
    server.Get("/ping", [](const httplib::Request&, httplib::Response& response) {
        response.set_content(nlohmann::json{{"status", "ok"}}.dump(), "application/json");
    });

    const int port = server.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    std::thread listener([&server] { server.listen_after_bind(); });
    server.wait_until_ready();

    httplib::Client client("127.0.0.1", port);
    const auto response = client.Get("/ping");

    server.stop();
    listener.join();

    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    EXPECT_EQ(nlohmann::json::parse(response->body).at("status"), "ok");
}

TEST(DependenciesTest, LoggerWritesMessage) {
    std::ostringstream output;
    spdlog::logger logger("test", std::make_shared<spdlog::sinks::ostream_sink_mt>(output));

    logger.info("job {} done", 42);

    EXPECT_NE(output.str().find("job 42 done"), std::string::npos);
}

TEST(DependenciesTest, LibpqxxReportsConnectionFailure) {
    // Port 1 on localhost refuses connections, so this needs no database.
    EXPECT_THROW(
        pqxx::connection("host=127.0.0.1 port=1 connect_timeout=2"),
        pqxx::broken_connection);
}
