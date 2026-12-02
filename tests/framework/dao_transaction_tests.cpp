#include "app/dao/user_dao.h"
#include "support/dao_records.h"
#include "support/database_fixture.h"
#include "support/event_loop.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <chrono>
#include <future>
#include <stdexcept>

namespace {
using namespace APP_NAMESPACE;
using APP_NAMESPACE::test_support::provision_dao;
using test_support::open_test_database;
using test_support::run_on_event_loop;
using namespace std::chrono_literals;

TEST_CASE("DAO transactions commit or roll back typed operations across tables",
          "[users]") {
    const auto database = test_support::open_fixture_database(":memory:");
    const auto users = drogon::sync_wait(provision_dao<UserDao>(database));
    const auto reviewers =
        drogon::sync_wait(provision_dao<IndexedDao>(database));
    const auto posts = drogon::sync_wait(provision_dao<PostDao>(database));
    const auto other = drogon::sync_wait(provision_dao<UserDao>(
        test_support::open_fixture_database(":memory:")));
    std::int64_t author_id = 0;
    drogon::sync_wait(
        database->transaction([&](DaoTransaction& tx) -> drogon::Task<> {
            author_id = co_await users.create(tx, {{"author", "hash"}});
            auto post_id = co_await posts.create(tx, {{"post", author_id, {}}});
            const auto discarded =
                co_await posts.create(tx, {{"discard", author_id, {}}});
            CHECK(co_await posts.delete_by_id(tx, discarded));
            auto post = co_await posts.find_by_id(tx, post_id)
                            .with_foreign<&PostRecord::author_id>(users)
                            .collect();
            REQUIRE(post);
            REQUIRE(post->author_id.value.record());
            post->title = "edited";
            CHECK(co_await posts.update(tx, *post));
            const auto rows = (co_await posts.find(tx)
                                   .limit(1)
                                   .where<&PostRecord::title>("edited")
                                   .collect())
                                  .items;
            CHECK(rows.size() == 1);
            CHECK(co_await posts.count(tx)
                      .where<&PostRecord::author_id>(author_id)
                      .collect() == 1);
            const auto raw = co_await posts.execute_sql(
                tx,
                test_support::fixture_sql(
                    "SELECT title FROM posts WHERE id = ?"),
                post_id);
            CHECK(raw[0][0].as<std::string>() == "edited");
        }));
    CHECK(drogon::sync_wait(users.find_by_id(author_id).collect()));
    CHECK(drogon::sync_wait(
              posts.count().where<&PostRecord::title>("edited").collect()) ==
          1);
    CHECK_THROWS(drogon::sync_wait(
        database->transaction([&](DaoTransaction& tx) -> drogon::Task<> {
            const auto rolled_id =
                co_await users.create(tx, {{"rolled-back", "hash"}});
            co_await posts.create(tx, {{"rolled-back", rolled_id, {}}});
            co_await posts.create(tx, {{"invalid", 999, {}}});
        })));
    CHECK_FALSE(drogon::sync_wait(users.find_by_username("rolled-back")));
    CHECK(
        drogon::sync_wait(
            posts.count().where<&PostRecord::title>("rolled-back").collect()) ==
        0);
    CHECK_THROWS_WITH(
        drogon::sync_wait(
            database->transaction([&](DaoTransaction& tx) -> drogon::Task<> {
                co_await other.find_by_id(tx, author_id).collect();
            })),
        "DAO and transaction must use the same database backend");
}

TEST_CASE("A competing DAO write waits for rollback and commits independently",
          "[users]") {
    const auto database = test_support::open_fixture_database(":memory:");
    const auto users = drogon::sync_wait(provision_dao<UserDao>(database));
    std::promise<void> inserted;
    std::promise<void> release;
    auto transaction = std::async(std::launch::async, [&] {
        run_on_event_loop(
            database->transaction([&](DaoTransaction& tx) -> drogon::Task<> {
                co_await users.create(tx, {{"rolled-back", "hash"}});
                inserted.set_value();
                release.get_future().wait();
                throw std::runtime_error("abort transaction");
            }));
    });
    const auto ready = inserted.get_future().wait_for(2s);
    if (ready != std::future_status::ready) {
        release.set_value();
        transaction.get();
        FAIL("transaction did not reach its first write");
    }

    std::promise<void> started;
    auto outside = std::async(std::launch::async, [&] {
        const auto write = [&]() -> drogon::Task<std::int64_t> {
            started.set_value();
            co_return co_await users.create({{"outside", "hash"}});
        };
        return run_on_event_loop(write());
    });
    started.get_future().wait();
    const auto blocked = outside.wait_for(50ms);
    release.set_value();
    CHECK(blocked == std::future_status::timeout);
    CHECK_THROWS_WITH(transaction.get(), "abort transaction");
    CHECK(drogon::sync_wait(users.find_by_id(outside.get()).collect()));
    CHECK_FALSE(drogon::sync_wait(users.find_by_username("rolled-back")));
}

TEST_CASE("A SQLite backend with a failed rollback is unavailable", "[users]") {
    const auto database = open_test_database(":memory:");
    const auto users = drogon::sync_wait(provision_dao<UserDao>(database));
    CHECK_THROWS(drogon::sync_wait(
        database->transaction([&](DaoTransaction& tx) -> drogon::Task<> {
            co_await users.execute_sql(tx, "ROLLBACK");
            throw std::runtime_error("original failure");
        })));
    CHECK_THROWS_WITH(drogon::sync_wait(users.find().limit(1).collect()).items,
                      "SQLite backend unavailable after failed rollback");
}

TEST_CASE("A failed bulk savepoint preserves earlier and later outer "
          "transaction writes",
          "[users]") {
    const auto database = test_support::open_fixture_database(":memory:");
    const auto users = drogon::sync_wait(provision_dao<UserDao>(database));
    run_on_event_loop(
        database->transaction([&](DaoTransaction& tx) -> drogon::Task<> {
            const auto owner =
                co_await users.create(tx, {{"owner", "original"}});
            CHECK_THROWS(co_await users.create_many(
                tx, {{{"rolled back", "hash"}}, {{"owner", "duplicate"}}}));
            auto row = co_await users.find_by_id(tx, owner).collect();
            REQUIRE(row);
            row->password_hash = "rolled back";
            auto missing = *row;
            missing.id = owner + 100;
            CHECK_FALSE(co_await users.update_many(tx, {*row, missing}));
            const auto more =
                co_await users.create_many(tx, {{{"later", "hash"}}});
            REQUIRE(more.size() == 1);
            row->password_hash = "committed";
            CHECK(co_await users.update_many(tx, {*row}));
            CHECK((co_await users.count(tx).collect()) == 2);
        }));
    CHECK_FALSE(drogon::sync_wait(users.find_by_username("rolled back")));
    CHECK(drogon::sync_wait(users.find_by_username("owner"))->password_hash ==
          "committed");
    CHECK(drogon::sync_wait(users.find_by_username("later")));
}

TEST_CASE("A foreign-key failure rolls back bulk deletion without discarding "
          "the outer transaction",
          "[users]") {
    const auto database = test_support::open_fixture_database(":memory:");
    const auto users = drogon::sync_wait(provision_dao<UserDao>(database));
    const auto reviewers =
        drogon::sync_wait(provision_dao<IndexedDao>(database));
    const auto posts = drogon::sync_wait(provision_dao<PostDao>(database));
    run_on_event_loop(
        database->transaction([&](DaoTransaction& tx) -> drogon::Task<> {
            const auto first = co_await users.create(tx, {{"first", "hash"}});
            const auto referenced =
                co_await users.create(tx, {{"author", "hash"}});
            co_await posts.create(tx, {{"depends on author", referenced, {}}});
            CHECK_THROWS(co_await users.delete_many(tx, {first, referenced}));
            CHECK(co_await users.find_by_id(tx, first).collect());
            CHECK((co_await users.soft_delete_many(tx, {referenced})) == 1);
        }));
    CHECK(drogon::sync_wait(users.count().include_deleted().collect()) == 2);
    CHECK(drogon::sync_wait(users.count().collect()) == 1);
}

}
