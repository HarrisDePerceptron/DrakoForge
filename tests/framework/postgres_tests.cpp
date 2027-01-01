#include "app/dao/user_dao.h"
#include "framework/http/json_response.h"
#include "support/dao_records.h"
#include "support/database_fixture.h"
#include "support/event_loop.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cstdlib>
#include <future>

namespace {
using namespace APP_NAMESPACE;
using test_support::run_on_event_loop;

TEST_CASE(
    "PostgreSQL adds compatible columns and rolls back incompatible schemas",
    "[postgres]") {
    if (!std::getenv("TEST_POSTGRES_CONNECTION"))
        SKIP("Requires a disposable PostgreSQL database");

    const auto database = test_support::open_fixture_database();
    const auto& client = database->client();
    client->execSqlSync("CREATE TABLE indexed_records (id integer PRIMARY KEY, "
                        "category text NOT NULL, obsolete text)");
    client->execSqlSync("INSERT INTO indexed_records VALUES (7, 'original')");

    CHECK_THROWS(drogon::sync_wait(IndexedDao::init(database)));
    CHECK(client
              ->execSqlSync("SELECT attname FROM pg_attribute "
                            "WHERE attrelid = 'indexed_records'::regclass "
                            "AND attname = 'label'")
              .empty());
    client->execSqlSync("ALTER TABLE indexed_records DROP COLUMN obsolete");

    const auto dao = drogon::sync_wait(IndexedDao::init(database));
    const auto original = drogon::sync_wait(dao.find_by_id(7).collect());
    REQUIRE(original);
    CHECK(original->category.value == "original");
    CHECK(original->label.value.value == "O'Brien");
    CHECK(original->ratio.value == 1.25);
    CHECK_NOTHROW(drogon::sync_wait(IndexedDao::init(database)));
}

TEST_CASE("PostgreSQL validates enum checks on creation and reopening",
          "[postgres]") {
    if (!std::getenv("TEST_POSTGRES_CONNECTION"))
        SKIP("Requires a disposable PostgreSQL database");

    const auto database = test_support::open_fixture_database();
    const auto dao = drogon::sync_wait(StatusDao<PostStatus>::init(database));
    const auto id = drogon::sync_wait(dao.create({{"new"}}));
    const auto record = drogon::sync_wait(dao.find_by_id(id).collect());
    REQUIRE(record);
    CHECK(record->status.value == PostStatus::draft);
    CHECK_THROWS(drogon::sync_wait(
        dao.execute_sql("UPDATE status_records SET status = 'bogus'")));
    CHECK_THROWS(drogon::sync_wait(StatusDao<ChangedStatus>::init(database)));
    CHECK_NOTHROW(drogon::sync_wait(StatusDao<PostStatus>::init(database)));
}

TEST_CASE("PostgreSQL reopens compatible tables in a read-only transaction",
          "[postgres]") {
    if (!std::getenv("TEST_POSTGRES_CONNECTION"))
        SKIP("Requires a disposable PostgreSQL database");

    const auto database = test_support::open_fixture_database();
    drogon::sync_wait(UserDao::init(database));
    database->client()->execSqlSync("SET default_transaction_read_only = on");
    CHECK_NOTHROW(drogon::sync_wait(UserDao::init(database)));
}

TEST_CASE("PostgreSQL rejects incompatible uniqueness and timestamp objects",
          "[postgres]") {
    if (!std::getenv("TEST_POSTGRES_CONNECTION"))
        SKIP("Requires a disposable PostgreSQL database");

    const auto database = test_support::open_fixture_database();
    const auto& client = database->client();
    drogon::sync_wait(UserDao::init(database));
    SECTION("Unexpected uniqueness") {
        client->execSqlSync("CREATE UNIQUE INDEX ON users (password_hash)");
        CHECK_THROWS_WITH(drogon::sync_wait(UserDao::init(database)),
                          Catch::Matchers::ContainsSubstring(
                              "incompatible unique index on password_hash"));
    }
    SECTION("Deferred conflict target") {
        client->execSqlSync(
            "ALTER TABLE users DROP CONSTRAINT users_username_key");
        client->execSqlSync(
            "ALTER TABLE users ADD UNIQUE (username) DEFERRABLE");
        CHECK_THROWS_WITH(drogon::sync_wait(UserDao::init(database)),
                          Catch::Matchers::ContainsSubstring(
                              "incompatible unique index on username"));
    }
    SECTION("Application function collision") {
        client->execSqlSync("DROP TRIGGER _drakoforge_timestamps ON users");
        client->execSqlSync("CREATE OR REPLACE FUNCTION _drakoforge_ts_users() "
                            "RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN "
                            "RETURN NULL; END; $$");
        CHECK_THROWS_WITH(drogon::sync_wait(UserDao::init(database)),
                          Catch::Matchers::ContainsSubstring(
                              "timestamp function name is already in use"));
        CHECK(client
                  ->execSqlSync("SELECT prosrc FROM pg_proc WHERE oid = "
                                "'_drakoforge_ts_users()'::regprocedure")[0][0]
                  .as<std::string>() == " BEGIN RETURN NULL; END; ");
    }
}

TEST_CASE("PostgreSQL initializes the same schema from concurrent clients",
          "[postgres]") {
    const auto* connection = std::getenv("TEST_POSTGRES_CONNECTION");
    if (!connection || !*connection)
        SKIP("Requires a disposable PostgreSQL database");

    const auto first = test_support::open_fixture_database();
    const auto schema = first->client()
                            ->execSqlSync("SELECT current_schema()")[0][0]
                            .as<std::string>();
    const auto second = drogon::sync_wait(open_postgres_database(
        std::string(connection) + " options='-c search_path=" + schema + "'"));
    auto initialization = std::async(std::launch::async, [&] {
        return drogon::sync_wait(UserDao::init(first));
    });
    CHECK_NOTHROW(drogon::sync_wait(UserDao::init(second)));
    CHECK_NOTHROW(initialization.get());
}

#ifndef DRAKOFORGE_POSTGRESQL
TEST_CASE("A SQLite-only build reports how to enable PostgreSQL", "[config]") {
    CHECK_THROWS_WITH(drogon::sync_wait(open_postgres_database("")),
                      Catch::Matchers::ContainsSubstring("--postgresql=y"));
}
#endif

TEST_CASE("PostgreSQL reopens a schema as a restricted serving role",
          "[postgres]") {
    const auto* connection = std::getenv("TEST_POSTGRES_CONNECTION");
    if (!connection || !*connection)
        SKIP("Requires a disposable PostgreSQL database");

    const auto database = test_support::open_fixture_database();
    const auto& client = database->client();
    const auto can_create_role =
        client
            ->execSqlSync("SELECT rolcreaterole OR rolsuper FROM pg_roles "
                          "WHERE rolname = current_user")[0][0]
            .as<bool>();
    if (!can_create_role)
        SKIP("Requires a PostgreSQL test role that can create roles");

    drogon::sync_wait(UserDao::init(database));
    const auto schema =
        client->execSqlSync("SELECT current_schema()")[0][0].as<std::string>();
    const auto qualified_schema = detail::quote_identifier(schema);
    const auto role = detail::quote_identifier(schema + "_serve");
    client->execSqlSync("CREATE ROLE " + role);
    try {
        client->execSqlSync("GRANT " + role + " TO CURRENT_USER");
        client->execSqlSync("GRANT USAGE ON SCHEMA " + qualified_schema +
                            " TO " + role);
        client->execSqlSync(
            "GRANT SELECT, INSERT, UPDATE, DELETE ON users TO " + role);
        client->execSqlSync("SET ROLE " + role);
        CHECK_FALSE(
            client
                ->execSqlSync(
                    "SELECT has_schema_privilege(current_schema(), 'CREATE')")
                    [0][0]
                .as<bool>());
        CHECK_NOTHROW(drogon::sync_wait(UserDao::init(database)));
    } catch (...) {
        client->execSqlSync("RESET ROLE");
        client->execSqlSync("DROP OWNED BY " + role);
        client->execSqlSync("DROP ROLE " + role);
        throw;
    }
    client->execSqlSync("RESET ROLE");
    client->execSqlSync("DROP OWNED BY " + role);
    client->execSqlSync("DROP ROLE " + role);
}

TEST_CASE("PostgreSQL DAO errors carry the original SQLSTATE", "[postgres]") {
    const auto* connection = std::getenv("TEST_POSTGRES_CONNECTION");
    if (!connection || !*connection)
        SKIP("Requires a disposable PostgreSQL database");

    const auto database = test_support::open_fixture_database();
    const auto users = drogon::sync_wait(UserDao::init(database));
    drogon::sync_wait(users.create({{"duplicate", "hash"}}));
    const auto request = drogon::HttpRequest::newHttpRequest();
    const auto verify =
        [](decltype(std::ref(users)) users_arg,
           decltype(request) request_arg) static -> drogon::Task<> {
        const auto* caller = trantor::EventLoop::getEventLoopOfCurrentThread();
        try {
            UserRecord duplicate{{"duplicate", "hash"}};
            co_await users_arg.get().create(std::move(duplicate));
            FAIL("Expected a PostgreSQL unique violation");
        } catch (const drogon::orm::UniqueViolation& error) {
            CHECK(error.sqlState() == "23505");
            CHECK(trantor::EventLoop::getEventLoopOfCurrentThread() == caller);
            CHECK(api_exception(*request_arg, error)->statusCode() ==
                  drogon::k409Conflict);
        }
        try {
            co_await users_arg.get().execute_sql(
                "SELECT * FROM missing_relation");
            FAIL("Expected an undefined PostgreSQL table error");
        } catch (const drogon::orm::SqlError& error) {
            CHECK(error.sqlState() == "42P01");
            CHECK(api_exception(*request_arg, error)->statusCode() ==
                  drogon::k500InternalServerError);
        }
    };
    run_on_event_loop(verify(std::ref(users), request));
}

}
