#include "app/dao/user_dao.h"
#include "framework/support/workers.h"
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
using test_support::open_test_database;
using test_support::run_on_event_loop;
using namespace std::chrono_literals;

TEST_CASE("DAO transactions commit or roll back typed operations across tables",
          "[users]") {
    const auto database = test_support::open_fixture_database(":memory:");
    const auto users = drogon::sync_wait(UserDao::init(database));
    const auto reviewers = drogon::sync_wait(IndexedDao::init(database));
    const auto posts = drogon::sync_wait(PostDao::init(database));
    const auto other = drogon::sync_wait(
        UserDao::init(test_support::open_fixture_database(":memory:")));
    std::int64_t author_id = 0;
    drogon::sync_wait(database->transaction([&](DaoTransaction& tx) {
        const auto execute =
            [](std::reference_wrapper<const DaoTransaction> tx_arg,
               decltype(std::ref(users)) users_arg,
               decltype(std::ref(posts)) posts_arg,
               decltype(std::ref(
                   author_id)) author_id_arg) static -> drogon::Task<> {
            author_id_arg.get() = co_await users_arg.get().create(
                tx_arg.get(), {{"author", "hash"}});
            auto post_id = co_await posts_arg.get().create(
                tx_arg.get(), {{"post", author_id_arg.get(), {}}});
            const auto discarded = co_await posts_arg.get().create(
                tx_arg.get(), {{"discard", author_id_arg.get(), {}}});
            CHECK(
                co_await posts_arg.get().delete_by_id(tx_arg.get(), discarded));
            auto post =
                co_await posts_arg.get()
                    .find_by_id(tx_arg.get(), post_id)
                    .with_foreign<&PostRecord::author_id>(users_arg.get())
                    .collect();
            REQUIRE(post);
            REQUIRE(post->author_id.value.record());
            post->title = "edited";
            CHECK(co_await posts_arg.get().update(tx_arg.get(), *post));
            const auto rows = (co_await posts_arg.get()
                                   .find(tx_arg.get())
                                   .limit(1)
                                   .where<&PostRecord::title>("edited")
                                   .collect())
                                  .items;
            CHECK(rows.size() == 1);
            CHECK(co_await posts_arg.get()
                      .count(tx_arg.get())
                      .where<&PostRecord::author_id>(author_id_arg.get())
                      .collect() == 1);
            const auto raw = co_await posts_arg.get().execute_sql(
                tx_arg.get(),
                test_support::fixture_sql(
                    "SELECT title FROM posts WHERE id = ?"),
                post_id);
            CHECK(raw[0][0].as<std::string>() == "edited");
        };
        return execute(std::ref(tx), std::ref(users), std::ref(posts),
                       std::ref(author_id));
    }));
    CHECK(drogon::sync_wait(users.find_by_id(author_id).collect()));
    CHECK(drogon::sync_wait(
              posts.count().where<&PostRecord::title>("edited").collect()) ==
          1);
    CHECK_THROWS(
        drogon::sync_wait(database->transaction([&](DaoTransaction& tx) {
            const auto execute =
                [](std::reference_wrapper<const DaoTransaction> tx_arg,
                   decltype(std::ref(users)) users_arg,
                   decltype(std::ref(
                       posts)) posts_arg) static -> drogon::Task<> {
                const auto rolled_id = co_await users_arg.get().create(
                    tx_arg.get(), {{"rolled-back", "hash"}});
                co_await posts_arg.get().create(
                    tx_arg.get(), {{"rolled-back", rolled_id, {}}});
                co_await posts_arg.get().create(tx_arg.get(),
                                                {{"invalid", 999, {}}});
            };
            return execute(std::ref(tx), std::ref(users), std::ref(posts));
        })));
    CHECK_FALSE(drogon::sync_wait(users.find_by_username("rolled-back")));
    CHECK(
        drogon::sync_wait(
            posts.count().where<&PostRecord::title>("rolled-back").collect()) ==
        0);
    CHECK_THROWS_WITH(
        drogon::sync_wait(database->transaction([&](DaoTransaction& tx) {
            const auto execute =
                [](std::reference_wrapper<const DaoTransaction> tx_arg,
                   decltype(std::ref(other)) other_arg,
                   decltype(author_id) author_id_arg) static -> drogon::Task<> {
                co_await other_arg.get()
                    .find_by_id(tx_arg.get(), author_id_arg)
                    .collect();
            };
            return execute(std::ref(tx), std::ref(other), author_id);
        })),
        "DAO and transaction must use the same database backend");
}

TEST_CASE("A competing DAO write waits for rollback and commits independently",
          "[users]") {
    const auto database = test_support::open_fixture_database(":memory:");
    const auto users = drogon::sync_wait(UserDao::init(database));
    Workers pool(1, 1);
    std::promise<void> inserted;
    std::promise<void> release;
    auto transaction = std::async(std::launch::async, [&] {
        run_on_event_loop(database->transaction([&](DaoTransaction& tx) {
            const auto execute =
                [](std::reference_wrapper<const DaoTransaction> tx_arg,
                   decltype(std::ref(users)) users_arg,
                   decltype(std::ref(inserted)) inserted_arg,
                   std::reference_wrapper<Workers> executor,
                   std::future<void> signal) static -> drogon::Task<> {
                co_await users_arg.get().create(tx_arg.get(),
                                                {{"rolled-back", "hash"}});
                inserted_arg.get().set_value();
                auto wait_for_release = [ready = std::move(signal)] {
                    ready.wait();
                };
                co_await executor.get().run_blocking(
                    std::move(wait_for_release));
                throw std::runtime_error("abort transaction");
            };
            return execute(std::ref(tx), std::ref(users), std::ref(inserted),
                           std::ref(pool), release.get_future());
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
        const auto write = [](decltype(std::ref(started)) started_arg,
                              decltype(std::ref(users)) users_arg) static
            -> drogon::Task<std::int64_t> {
            started_arg.get().set_value();
            co_return co_await users_arg.get().create({{"outside", "hash"}});
        };
        return run_on_event_loop(write(std::ref(started), std::ref(users)));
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
    const auto users = drogon::sync_wait(UserDao::init(database));
    CHECK_THROWS(
        drogon::sync_wait(database->transaction([&](DaoTransaction& tx) {
            const auto execute =
                [](std::reference_wrapper<const DaoTransaction> tx_arg,
                   decltype(std::ref(
                       users)) users_arg) static -> drogon::Task<> {
                co_await users_arg.get().execute_sql(tx_arg.get(), "ROLLBACK");
                throw std::runtime_error("original failure");
            };
            return execute(std::ref(tx), std::ref(users));
        })));
    CHECK_THROWS_WITH(drogon::sync_wait(users.find().limit(1).collect()).items,
                      "SQLite backend unavailable after failed rollback");
}

TEST_CASE("A failed bulk savepoint preserves earlier and later outer "
          "transaction writes",
          "[users]") {
    const auto database = test_support::open_fixture_database(":memory:");
    const auto users = drogon::sync_wait(UserDao::init(database));
    run_on_event_loop(database->transaction([&](DaoTransaction& tx) {
        const auto execute =
            [](std::reference_wrapper<const DaoTransaction> tx_arg,
               decltype(std::ref(users)) users_arg) static -> drogon::Task<> {
            const auto owner = co_await users_arg.get().create(
                tx_arg.get(), {{"owner", "original"}});
            CHECK_THROWS(co_await users_arg.get().create_many(
                tx_arg.get(),
                {{{"rolled back", "hash"}}, {{"owner", "duplicate"}}}));
            auto row = co_await users_arg.get()
                           .find_by_id(tx_arg.get(), owner)
                           .collect();
            REQUIRE(row);
            row->password_hash = "rolled back";
            auto missing = *row;
            missing.id = owner + 100;
            CHECK_FALSE(co_await users_arg.get().update_many(tx_arg.get(),
                                                             {*row, missing}));
            const auto more = co_await users_arg.get().create_many(
                tx_arg.get(), {{{"later", "hash"}}});
            REQUIRE(more.size() == 1);
            row->password_hash = "committed";
            CHECK(co_await users_arg.get().update_many(tx_arg.get(), {*row}));
            CHECK((co_await users_arg.get().count(tx_arg.get()).collect()) ==
                  2);
        };
        return execute(std::ref(tx), std::ref(users));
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
    const auto users = drogon::sync_wait(UserDao::init(database));
    const auto reviewers = drogon::sync_wait(IndexedDao::init(database));
    const auto posts = drogon::sync_wait(PostDao::init(database));
    run_on_event_loop(database->transaction([&](DaoTransaction& tx) {
        const auto execute =
            [](std::reference_wrapper<const DaoTransaction> tx_arg,
               decltype(std::ref(users)) users_arg,
               decltype(std::ref(posts)) posts_arg) static -> drogon::Task<> {
            const auto first = co_await users_arg.get().create(
                tx_arg.get(), {{"first", "hash"}});
            const auto referenced = co_await users_arg.get().create(
                tx_arg.get(), {{"author", "hash"}});
            co_await posts_arg.get().create(
                tx_arg.get(), {{"depends on author", referenced, {}}});
            CHECK_THROWS(co_await users_arg.get().delete_many(
                tx_arg.get(), {first, referenced}));
            CHECK(co_await users_arg.get()
                      .find_by_id(tx_arg.get(), first)
                      .collect());
            CHECK((co_await users_arg.get().soft_delete_many(
                      tx_arg.get(), {referenced})) == 1);
        };
        return execute(std::ref(tx), std::ref(users), std::ref(posts));
    }));
    CHECK(drogon::sync_wait(users.count().include_deleted().collect()) == 2);
    CHECK(drogon::sync_wait(users.count().collect()) == 1);
}

}
