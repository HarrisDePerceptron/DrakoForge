#include "framework/http/drakoforge_app.h"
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
    const auto defaults = read_config<AppConfig<StandaloneConfig>>(path).server;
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
    const auto from_json =
        read_config<AppConfig<StandaloneConfig>>(path).server;
    CHECK(from_json.bind_address == "127.0.0.2");
    CHECK(from_json.port == 8081);
    CHECK(from_json.max_connections == 32);
    CHECK(from_json.worker_threads == 8);
    CHECK(from_json.worker_queue_capacity == 64);
    CHECK(from_json.jwt_lifetime_seconds == 2400);
    CHECK(from_json.public_url_prefix == "/assets/");

    std::ofstream(env) << "APP_SERVER='{\"port\":8082,\"log_level\":\"warn\","
                          "\"jwt_lifetime_seconds\":3600}'\n";
    const auto from_env_file =
        load_config<AppConfig<StandaloneConfig>>(temporary.path()).server;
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
    const auto from_process =
        load_config<AppConfig<StandaloneConfig>>(temporary.path()).server;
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
    REQUIRE_THROWS(read_config<AppConfig<StandaloneConfig>>(path));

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
             R"({"application":{"unexpected":true}})",
         }) {
        std::ofstream(path) << invalid;
        CHECK_THROWS(read_config<AppConfig<StandaloneConfig>>(path));
    }

    std::ofstream(path) << "{}";
    REQUIRE(setenv("APP_SERVER", R"({"port":"8080x"})", 1) == 0);
    CHECK_THROWS_WITH(read_config<AppConfig<StandaloneConfig>>(path),
                      "invalid value for APP_SERVER");
}

TEST_CASE("API documentation defaults follow the build mode",
          "[config][apidocs]") {
    const ServerConfig config;
#ifdef DRAKOFORGE_DEBUG
    CHECK(config.api_docs.enabled);
    CHECK(config.api_docs.live_test);
#else
    CHECK_FALSE(config.api_docs.enabled);
    CHECK_FALSE(config.api_docs.live_test);
#endif
}

TEST_CASE("Environment overrides API documentation file settings",
          "[config][apidocs]") {
    TemporaryDirectory temporary;
    SavedEnvironment enabled("APP_SERVER_API_DOCS_ENABLED");
    SavedEnvironment interactive("APP_SERVER_API_DOCS_LIVE_TEST");
    REQUIRE(unsetenv("APP_SERVER_API_DOCS_ENABLED") == 0);
    REQUIRE(unsetenv("APP_SERVER_API_DOCS_LIVE_TEST") == 0);
    std::ofstream(temporary.path() / "config.json")
        << R"({"server":{"api_docs":{"enabled":true,"live_test":false}}})";
    const auto settings = [&] {
        auto config =
            load_config<AppConfig<StandaloneConfig>>(temporary.path());
        return resolve_server_config(temporary.path(), config.server).api_docs;
    };
    auto file = settings();
    CHECK(file.enabled);
    CHECK_FALSE(file.live_test);
    REQUIRE(setenv("APP_SERVER_API_DOCS_ENABLED", "false", 1) == 0);
    REQUIRE(setenv("APP_SERVER_API_DOCS_LIVE_TEST", "true", 1) == 0);
    auto overridden = settings();
    CHECK_FALSE(overridden.enabled);
    CHECK(overridden.live_test);
}

TEST_CASE("Nested environment overrides follow source and field precedence",
          "[config]") {
    TemporaryDirectory temporary;
    SavedEnvironment server("APP_SERVER");
    SavedEnvironment port("APP_SERVER_PORT");
    SavedEnvironment connection(
        "APP_SERVER_DATABASE_POSTGRES_CONNECTION_STRING");
    REQUIRE(unsetenv("APP_SERVER") == 0);
    REQUIRE(unsetenv("APP_SERVER_PORT") == 0);
    REQUIRE(unsetenv("APP_SERVER_DATABASE_POSTGRES_CONNECTION_STRING") == 0);

    std::ofstream(temporary.path() / "config.json")
        << R"({"server":{"port":9000,"log_level":"warn"}})";
    const auto env = temporary.path() / ".env";
    std::ofstream(env)
        << "APP_SERVER='{\"port\":9001,\"database\":{\"backend\":\"postgres\"}}"
           "'\n"
           "APP_SERVER_PORT=9002\n"
           "APP_SERVER_DATABASE_POSTGRES_CONNECTION_STRING='dbname=from-env'\n";

    const auto from_dotenv =
        load_config<AppConfig<StandaloneConfig>>(temporary.path()).server;
    CHECK(from_dotenv.port == 9002);
    CHECK(from_dotenv.log_level == "info");
    CHECK(from_dotenv.database.backend == "postgres");
    CHECK(from_dotenv.database.postgres.connection_string == "dbname=from-env");
    CHECK(std::getenv("APP_SERVER_PORT") == nullptr);

    REQUIRE(setenv("APP_SERVER_PORT", "9003", 1) == 0);
    const auto with_port =
        load_config<AppConfig<StandaloneConfig>>(temporary.path()).server;
    CHECK(with_port.port == 9003);
    CHECK(with_port.database.postgres.connection_string == "dbname=from-env");

    REQUIRE(setenv("APP_SERVER", R"({"port":9004})", 1) == 0);
    REQUIRE(unsetenv("APP_SERVER_PORT") == 0);
    const auto from_process =
        load_config<AppConfig<StandaloneConfig>>(temporary.path()).server;
    CHECK(from_process.port == 9004);
    CHECK(from_process.database.backend == "sqlite");
    CHECK(from_process.database.postgres.connection_string.empty());

    REQUIRE(setenv("APP_SERVER_PORT", "9005", 1) == 0);
    REQUIRE(setenv("APP_SERVER_DATABASE_POSTGRES_CONNECTION_STRING",
                   "dbname=from-process", 1) == 0);
    const auto with_children =
        load_config<AppConfig<StandaloneConfig>>(temporary.path()).server;
    CHECK(with_children.port == 9005);
    CHECK(with_children.database.postgres.connection_string ==
          "dbname=from-process");

    REQUIRE(setenv("APP_SERVER_PORT", "invalid", 1) == 0);
    CHECK_THROWS_WITH(
        load_config<AppConfig<StandaloneConfig>>(temporary.path()),
        "invalid value for APP_SERVER_PORT");
}

TEST_CASE("SQLite resolves its file under the private state directory",
          "[config][database-config]") {
    TemporaryDirectory temporary;
    ServerConfig config;
    const auto root = std::filesystem::canonical(temporary.path());
    CHECK(resolve_server_config(root, config).database.sqlite_path ==
          root / ".local/users.sqlite3");
    CHECK(resolve_server_config(root, config).database_startup_mode ==
          MigrationMode::apply);

    config.state_directory = "private";
    config.database.sqlite.filename = "example.sqlite3";
    config.database.migrate_on_startup = false;
    const auto custom = resolve_server_config(root, config);
    CHECK(custom.database.postgres_connection.empty());
    CHECK(custom.database.sqlite_path == root / "private/example.sqlite3");
    CHECK(custom.database_startup_mode == MigrationMode::validate);

    for (const auto* filename :
         {"../escape.sqlite3", "empty", "request-cache"}) {
        config.database.sqlite.filename = filename;
        CHECK_THROWS(resolve_server_config(root, config));
    }
}

TEST_CASE("PostgreSQL resolves named fields or a preferred connection string",
          "[config][database-config]") {
    TemporaryDirectory temporary;
    ServerConfig config;
    config.database.backend = "postgres";
    CHECK_THROWS(resolve_server_config(temporary.path(), config));

    auto& postgres = config.database.postgres;
    postgres.host = "/path with spaces";
    postgres.database = "app's db";
    postgres.user = "a\\b";
    const auto named = resolve_server_config(temporary.path(), config);
    CHECK(named.database.sqlite_path.empty());
    CHECK(
        named.database.postgres_connection ==
        R"(host='/path with spaces' port=5432 dbname='app\'s db' user='a\\b')");
    CHECK(named.database_startup_mode == MigrationMode::validate);

    postgres.port = 65536;
    CHECK_THROWS(resolve_server_config(temporary.path(), config));
    postgres.connection_string = "postgresql://user@localhost/other";
    config.database.migrate_on_startup = true;
    const auto preferred = resolve_server_config(temporary.path(), config);
    CHECK(preferred.database.postgres_connection == postgres.connection_string);
    CHECK(preferred.database_startup_mode == MigrationMode::apply);

    postgres.connection_string.clear();
    CHECK_THROWS(resolve_server_config(temporary.path(), config));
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
        << "# "
           "comment\nAPP_APPLICATION_TEST_PASSWORD='synthetic-unclosed-value\n";
    CHECK_THROWS_WITH(load_environment(path), "unclosed .env quote on line 2");
}

}
