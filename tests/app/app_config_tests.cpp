#include "app/config.h"
#include "framework/support/base_config.h"
#include "framework/support/log.h"
#include "support/saved_environment.h"
#include "support/temporary_directory.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <cstdlib>
#include <fstream>

namespace {
using namespace APP_NAMESPACE;
using test_support::SavedEnvironment;
using test_support::TemporaryDirectory;

TEST_CASE(
    "The app config loads listener settings and demo credentials together",
    "[config]") {
    TemporaryDirectory temporary;
    const auto path = temporary.path() / "config.json";
    std::ofstream(path)
        << R"({"server":{"port":8080,"log_level":"warn","jwt_lifetime_seconds":86400},)"
           R"("test_user":"demo","test_password":"password"})";
    const auto config = load_config<Config>(temporary.path());
    CHECK(config.server.jwt_lifetime_seconds == 86400);
    CHECK(parse_log_level(config.server.log_level) == LogLevel::warn);
    CHECK(config.test_user == "demo");
    CHECK(config.test_password == "password");
}

TEST_CASE("The app config requires demo credentials to be supplied together",
          "[config]") {
    TemporaryDirectory temporary;
    const auto path = temporary.path() / "config.json";
    std::ofstream(path) << R"({"test_user":"demo"})";
    CHECK_THROWS_WITH(load_config<Config>(temporary.path()),
                      "test_user and test_password must be configured together "
                      "and limited to 128 and 1024 bytes respectively");
    std::ofstream(path) << "{}";
    const auto config = load_config<Config>(temporary.path());
    CHECK(config.test_user.empty());
    CHECK(config.test_password.empty());
}

TEST_CASE("The app config combines JSON with env-only credentials and "
          "framework overrides",
          "[config]") {
    TemporaryDirectory temporary;
    SavedEnvironment password("APP_TEST_PASSWORD");
    SavedEnvironment user("APP_TEST_USER");
    SavedEnvironment server("APP_SERVER");
    REQUIRE(unsetenv("APP_TEST_PASSWORD") == 0);
    REQUIRE(unsetenv("APP_TEST_USER") == 0);
    REQUIRE(unsetenv("APP_SERVER") == 0);
    std::ofstream(temporary.path() / "config.json")
        << R"({"server":{"log_level":"info"},"test_user":"demo"})";
    std::ofstream(temporary.path() / ".env")
        << "APP_TEST_PASSWORD='synthetic $dollar #hash = value'\n"
           "APP_TEST_USER=local-demo\nAPP_SERVER='{\"log_level\":\"warn\"}'"
           "\n";
    REQUIRE(setenv("APP_SERVER",
                   R"({"log_level":"error","jwt_lifetime_seconds":3600})",
                   1) == 0);

    const auto config = load_config<Config>(temporary.path());
    CHECK(config.test_user == "local-demo");
    CHECK(config.test_password == "synthetic $dollar #hash = value");
    CHECK(config.server.log_level == "error");
    CHECK(config.server.jwt_lifetime_seconds == 3600);

    REQUIRE(setenv("APP_SERVER", R"({"jwt_lifetime_seconds":"invalid"})", 1) ==
            0);
    CHECK_THROWS_WITH(load_config<Config>(temporary.path()),
                      "invalid value for APP_SERVER");
}

}
