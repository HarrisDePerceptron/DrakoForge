#include "app/services/user_service.h"
#include "framework/support/workers.h"
#include "support/dao_records.h"
#include "support/database_fixture.h"
#include "support/event_loop.h"
#include "support/password_hasher.h"
#include "support/temporary_directory.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <fstream>
#include <future>
#include <glaze/chrono.hpp>
#include <iterator>
#include <latch>
#include <sodium.h>
#include <vector>

namespace {
using namespace APP_NAMESPACE;
using APP_NAMESPACE::test_support::provision_dao;
using test_support::open_test_database;
using test_support::run_on_event_loop;
using test_support::TemporaryDirectory;

bool authenticate(const UserService& users, std::string username,
                  std::string password) {
    return run_on_event_loop(
               users.authenticate(std::move(username), std::move(password)))
        .has_value();
}

TEST_CASE("A soft-deleted demo account still counts as existing", "[users]") {
    const auto users = drogon::sync_wait(provision_dao<UserDao>(
        test_support::open_fixture_database(":memory:")));
    CHECK_FALSE(drogon::sync_wait(users.has_demo()));
    REQUIRE(drogon::sync_wait(users.insert_demo("demo", "hash")));
    const auto demo = drogon::sync_wait(users.find_by_username("demo"));
    REQUIRE(demo);
    CHECK(drogon::sync_wait(users.has_demo()));
    REQUIRE(drogon::sync_wait(users.soft_delete_by_id(demo->id.value())));
    CHECK_FALSE(drogon::sync_wait(users.find_by_username("demo")));
    CHECK(drogon::sync_wait(users.has_demo()));
}

TEST_CASE(
    "Generated IDs and managed timestamps cover custom demo writes and opt-out",
    "[users]") {
    TemporaryDirectory temporary;
    const auto users = drogon::sync_wait(provision_dao<UserDao>(
        open_test_database(temporary.path() / "managed.sqlite3")));
    CHECK(drogon::sync_wait(users.insert_demo("demo", "hash")));
    auto first = drogon::sync_wait(users.find_by_username("demo"));
    REQUIRE(first);
    REQUIRE(first->id);
    REQUIRE(first->created_at);
    const auto columns = drogon::sync_wait(
        users.execute_sql("SELECT name FROM pragma_table_info('users')"));
    std::vector<std::string> names;
    for (const auto& column : columns)
        names.push_back(column[0].as<std::string>());
    CHECK(names == std::vector<std::string>{
                       "username", "password_hash", "seed_key", "roles", "id",
                       "deleted_at", "created_at", "updated_at"});
    CHECK(first->updated_at == first->created_at);
    CHECK(drogon::sync_wait(
              users.find().where<&UserRecord::id>(*first->id).collect())
              .items.size() == 1);
    CHECK(drogon::sync_wait(
              users.find()
                  .where<&UserRecord::created_at>(*first->created_at)
                  .collect())
              .items.size() == 1);
    const auto json = glz::write_json(*first->created_at);
    REQUIRE(json);
    CHECK(json->ends_with("Z\""));
    const auto decoded = glz::read_json<DaoDateTime>(*json);
    REQUIRE(decoded);
    CHECK(*decoded == *first->created_at);
    drogon::sync_wait(users.execute_sql(
        "UPDATE users SET updated_at = 'invalid' WHERE id = ?", *first->id));
    CHECK_THROWS_WITH(drogon::sync_wait(users.find_by_id(*first->id).collect()),
                      "invalid DAO UTC datetime");

    drogon::sync_wait(users.execute_sql(
        "UPDATE users SET updated_at = NULL WHERE id = ?", *first->id));
    CHECK_FALSE(drogon::sync_wait(users.insert_demo("ignored", "hash")));
    CHECK_FALSE(
        drogon::sync_wait(users.find_by_id(*first->id).collect())->updated_at);
    drogon::sync_wait(users.replace_demo("renamed", "new hash"));
    const auto renamed = drogon::sync_wait(users.find_by_username("renamed"));
    REQUIRE(renamed);
    CHECK(renamed->id == first->id);
    CHECK(renamed->created_at == first->created_at);
    CHECK(renamed->updated_at);
    CHECK(drogon::sync_wait(users.delete_by_id(*first->id)));
    CHECK(drogon::sync_wait(users.create({{"next", "hash"}})) > *first->id);

    const auto disabled = drogon::sync_wait(provision_dao<UntimedUserDao>(
        open_test_database(temporary.path() / "disabled.sqlite3")));
    const auto id = drogon::sync_wait(disabled.create({{"plain", "hash"}}));
    const auto plain = drogon::sync_wait(disabled.find_by_id(id).collect());
    REQUIRE(plain);
    CHECK_FALSE(plain->created_at);
    CHECK_FALSE(plain->updated_at);
    CHECK(drogon::sync_wait(disabled.execute_sql(
                                "SELECT name FROM pragma_table_info('users') "
                                "WHERE name IN ('created_at', 'updated_at')"))
              .empty());
}

TEST_CASE("SQLite persists only the hashed demo credential", "[users]") {
    REQUIRE(sodium_init() >= 0);
    Workers workers;
    TemporaryDirectory temporary;
    const auto path = temporary.path() / "users with spaces.sqlite3";
    const UserService first_run(
        drogon::sync_wait(provision_dao<UserDao>(open_test_database(path))),
        test_password_hasher(workers));
    const auto credentials = run_on_event_loop(first_run.seed_demo());
    REQUIRE(credentials.has_value());
    CHECK(credentials->username.starts_with("demo-"));
    CHECK(credentials->password.size() == 32);

    const UserService second_run(
        drogon::sync_wait(provision_dao<UserDao>(open_test_database(path))),
        test_password_hasher(workers));
    CHECK_FALSE(run_on_event_loop(second_run.seed_demo()));
    CHECK(
        authenticate(second_run, credentials->username, credentials->password));
    CHECK_FALSE(authenticate(second_run, credentials->username, "wrong"));
    CHECK_FALSE(authenticate(second_run, "missing", credentials->password));

    std::ifstream database(path, std::ios::binary);
    const std::string raw{std::istreambuf_iterator<char>(database), {}};
    CHECK(raw.find("$argon2id$") != std::string::npos);
    CHECK(raw.find(credentials->password) == std::string::npos);
}

TEST_CASE("Configured demo credentials replace a generated account and survive "
          "restart",
          "[users]") {
    REQUIRE(sodium_init() >= 0);
    Workers workers;
    TemporaryDirectory temporary;
    const auto path = temporary.path() / "users.sqlite3";
    const UserService users(
        drogon::sync_wait(provision_dao<UserDao>(open_test_database(path))),
        test_password_hasher(workers));
    const auto previous = run_on_event_loop(users.seed_demo());
    REQUIRE(previous);

    run_on_event_loop(users.configure_demo("test_user", "test_password"));
    CHECK_FALSE(authenticate(users, previous->username, previous->password));
    CHECK(authenticate(users, "test_user", "test_password"));

    const UserService reopened(
        drogon::sync_wait(provision_dao<UserDao>(open_test_database(path))),
        test_password_hasher(workers));
    run_on_event_loop(reopened.configure_demo("test_user", "new_password"));
    CHECK_FALSE(authenticate(reopened, "test_user", "test_password"));
    CHECK(authenticate(reopened, "test_user", "new_password"));
    CHECK_FALSE(run_on_event_loop(reopened.seed_demo()));
}

TEST_CASE("Concurrent demo seeding returns credentials to exactly one caller",
          "[users]") {
    REQUIRE(sodium_init() >= 0);
    Workers workers;
    TemporaryDirectory temporary;
    const auto path = temporary.path() / "users.sqlite3";
    std::latch start(2);
    const auto seed = [&] {
        start.arrive_and_wait();
        const UserService users(
            drogon::sync_wait(provision_dao<UserDao>(open_test_database(path))),
            test_password_hasher(workers));
        return run_on_event_loop(users.seed_demo());
    };
    auto first = std::async(std::launch::async, seed);
    const auto second_result = seed();
    const auto first_result = first.get();

    REQUIRE(first_result.has_value() != second_result.has_value());
    const auto& credentials = first_result ? *first_result : *second_result;
    const UserService reopened(
        drogon::sync_wait(provision_dao<UserDao>(open_test_database(path))),
        test_password_hasher(workers));
    CHECK_FALSE(run_on_event_loop(reopened.seed_demo()));
    CHECK(authenticate(reopened, credentials.username, credentials.password));
}

}
