#include "app/config.h"
#include "framework/support/base_config.h"
#include "support/saved_environment.h"
#include "support/temporary_directory.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <cstdlib>
#include <fstream>

namespace APP_NAMESPACE::test_support {

struct StandaloneConfig {
    bool enabled = false;
};

}

namespace {
using namespace APP_NAMESPACE;
using test_support::SavedEnvironment;
using test_support::StandaloneConfig;
using test_support::TemporaryDirectory;

TEST_CASE(
    "Server settings resolve defaults, JSON, dotenv, and process overrides",
    "[config]") {
    TemporaryDirectory temporary;
    const auto path = temporary.path() / "config.json";
    const auto env = temporary.path() / ".env";
    SavedEnvironment server("APP_SERVER");
    REQUIRE(unsetenv("APP_SERVER") == 0);

    std::ofstream(path) << "{}";
    const auto defaults = read_config<Config>(path).server;
    CHECK(defaults.bind_address == "127.0.0.1");
    CHECK(defaults.port == 8080);
    CHECK(defaults.max_connections == 64);
    CHECK(defaults.worker_threads == 4);
    CHECK(defaults.worker_queue_capacity == 32);
    CHECK(defaults.log_level == "info");
    CHECK(defaults.jwt_lifetime_seconds == 1800);
    CHECK(defaults.public_url_prefix == "/public/");

    std::ofstream(path)
        << R"({"server":{"bind_address":"127.0.0.2","port":8081,)"
           R"("max_connections":32,"public_url_prefix":"/assets/",)"
           R"("jwt_lifetime_seconds":2400,"worker_threads":8,"worker_queue_capacity":64}})";
    const auto from_json = read_config<Config>(path).server;
    CHECK(from_json.bind_address == "127.0.0.2");
    CHECK(from_json.port == 8081);
    CHECK(from_json.max_connections == 32);
    CHECK(from_json.worker_threads == 8);
    CHECK(from_json.worker_queue_capacity == 64);
    CHECK(from_json.jwt_lifetime_seconds == 2400);
    CHECK(from_json.public_url_prefix == "/assets/");

    std::ofstream(env) << "APP_SERVER='{\"port\":8082,\"log_level\":\"warn\","
                          "\"jwt_lifetime_seconds\":3600}'\n";
    const auto from_env_file = load_config<Config>(temporary.path()).server;
    CHECK(from_env_file.port == 8082);
    CHECK(from_env_file.log_level == "warn");
    CHECK(from_env_file.jwt_lifetime_seconds == 3600);
    CHECK(from_env_file.public_url_prefix == "/public/");
    CHECK(from_env_file.worker_threads == 4);
    CHECK(from_env_file.worker_queue_capacity == 32);

    REQUIRE(
        setenv(
            "APP_SERVER",
            R"({"port":8083,"worker_threads":12,"worker_queue_capacity":10})",
            1) == 0);
    const auto from_process = load_config<Config>(temporary.path()).server;
    CHECK(from_process.port == 8083);
    CHECK(from_process.log_level == "info");
    CHECK(from_process.jwt_lifetime_seconds == 1800);
    CHECK(from_process.worker_threads == 12);
    CHECK(from_process.worker_queue_capacity == 10);
}

TEST_CASE("Glaze rejects invalid application and server configuration",
          "[config]") {
    TemporaryDirectory temporary;
    SavedEnvironment server("APP_SERVER");
    REQUIRE(unsetenv("APP_SERVER") == 0);
    const auto path = temporary.path() / "config.json";
    REQUIRE_THROWS(read_config<Config>(path));

    for (const auto invalid : {
             "not JSON",
             R"({"port":8080})",
             R"({"jwt_lifetime_seconds":1800})",
             R"({"server":{"port":65536}})",
             R"({"server":{"jwt_lifetime_seconds":0}})",
             R"({"server":{"jwt_lifetime_seconds":86401}})",
             R"({"server":{"bind_address":"localhost"}})",
             R"({"server":{"max_connections":0}})",
             R"({"server":{"worker_threads":0}})",
             R"({"server":{"worker_queue_capacity":0}})",
             R"({"server":{"log_level":"invalid"}})",
             R"({"server":{"unexpected":true}})",
         }) {
        std::ofstream(path) << invalid;
        CHECK_THROWS(read_config<Config>(path));
    }

    std::ofstream(path) << "{}";
    REQUIRE(setenv("APP_SERVER", R"({"port":"8080x"})", 1) == 0);
    CHECK_THROWS_WITH(read_config<Config>(path),
                      "invalid value for APP_SERVER");
}

TEST_CASE("The framework loads a config with just the fields it declares",
          "[config]") {
    TemporaryDirectory temporary;
    SavedEnvironment enabled("APP_ENABLED");
    REQUIRE(unsetenv("APP_ENABLED") == 0);
    const auto path = temporary.path() / "config.json";
    std::ofstream(path) << R"({"enabled":true})";
    CHECK(load_config<StandaloneConfig>(temporary.path()).enabled);
    REQUIRE(setenv("APP_ENABLED", "false", 1) == 0);
    CHECK_FALSE(load_config<StandaloneConfig>(temporary.path()).enabled);
    std::ofstream(path) << R"({"enabled":true,"port":8080})";
    CHECK_THROWS(read_config<StandaloneConfig>(path));
}

TEST_CASE(
    "Invalid dotenv assignments report the line without exposing its contents",
    "[config]") {
    TemporaryDirectory temporary;
    const auto path = temporary.path() / ".env";
    std::ofstream(path)
        << "# comment\nAPP_TEST_PASSWORD='synthetic-unclosed-value\n";
    CHECK_THROWS_WITH(load_environment(path), "unclosed .env quote on line 2");
}

}
