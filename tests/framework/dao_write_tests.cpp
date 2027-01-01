#include "app/dao/user_dao.h"
#include "support/dao_records.h"
#include "support/database_fixture.h"
#include "support/event_loop.h"
#include "support/temporary_directory.h"

#include <catch2/catch_test_macros.hpp>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace APP_NAMESPACE;
using test_support::open_test_database;
using test_support::run_on_event_loop;
using test_support::TemporaryDirectory;

TEST_CASE("Base DAO provides asynchronous CRUD and bound SQL", "[users]") {
    TemporaryDirectory temporary;
    const auto users =
        drogon::sync_wait(UserDao::init(test_support::open_fixture_database(
            temporary.path() / "crud.sqlite3")));
    CHECK(drogon::sync_wait(users.find().limit(1).collect()).items.empty());
    CHECK_FALSE(drogon::sync_wait(users.find_by_id(99).collect()));
    const auto bob_id =
        drogon::sync_wait(users.create({{"bob", "hash", std::nullopt}}));
    const auto alice_id =
        drogon::sync_wait(users.create({{"alice", "hash", "seed"}}));
    CHECK(alice_id > bob_id);
    CHECK_THROWS(
        drogon::sync_wait(users.create({{"bob", "other", std::nullopt}})));
    CHECK_THROWS_AS(drogon::sync_wait(users.find().limit(0).collect()).items,
                    std::invalid_argument);
    const auto page = drogon::sync_wait(users.find()
                                            .limit(1)
                                            .offset(1)
                                            .select<&UserRecord::seed_key>()
                                            .order_by<&UserRecord::id>()
                                            .collect())
                          .items;
    REQUIRE(page.size() == 1);
    CHECK(page[0].username.value == "alice");
    CHECK(page[0].seed_key.value == "seed");
    const auto alice = drogon::sync_wait(users.find_by_id(alice_id).collect());
    REQUIRE(alice);
    CHECK(alice->seed_key.value == "seed");

    UserRecord missing{{"missing", "new hash", std::nullopt}};
    missing.id = 99;
    CHECK_FALSE(drogon::sync_wait(users.update(missing)));
    UserRecord conflict{{"bob", "conflict", "seed"}};
    conflict.id = bob_id;
    CHECK_THROWS(drogon::sync_wait(users.update(conflict)));
    auto changed = *alice;
    changed.password_hash = "new hash";
    changed.seed_key.value.reset();
    CHECK(drogon::sync_wait(users.update(changed)));
    const auto updated =
        drogon::sync_wait(users.find_by_id(alice_id).collect());
    REQUIRE(updated);
    CHECK(updated->password_hash == "new hash");
    CHECK_FALSE(updated->seed_key.value);
    const auto bob = drogon::sync_wait(users.find_by_id(bob_id).collect());
    REQUIRE(bob);
    CHECK(bob->password_hash == "hash");
    CHECK(drogon::sync_wait(users.count()
                                .where<&UserRecord::id>(in({alice_id, bob_id}))
                                .collect()) == 2);

    trantor::EventLoopThread thread;
    thread.run();
    const auto check_loop =
        [](std::reference_wrapper<trantor::EventLoopThread> thread_arg,
           decltype(std::ref(users)) users_arg) static
        -> drogon::Task<std::pair<bool, bool>> {
        auto* loop = thread_arg.get().getLoop();
        co_await drogon::switchThreadCoro(loop);
        const auto result = co_await users_arg.get().execute_sql(
            test_support::fixture_sql(
                "SELECT username FROM users WHERE username = ?"),
            "alice");
        const bool success = result.size() == 1 && loop->isInLoopThread();
        try {
            co_await users_arg.get().execute_sql(
                "SELECT missing_column FROM users");
        } catch (const std::exception&) {
            co_return std::pair{success, loop->isInLoopThread()};
        }
        co_return std::pair{success, false};
    };
    const auto [success, error] =
        drogon::sync_wait(check_loop(std::ref(thread), std::ref(users)));
    CHECK(success);
    CHECK(error);
    CHECK(drogon::sync_wait(users.delete_by_id(alice_id)));
    CHECK_FALSE(drogon::sync_wait(users.delete_by_id(alice_id)));
    CHECK(drogon::sync_wait(users.count()
                                .where<&UserRecord::password_hash>("hash")
                                .collect()) == 1);
}

TEST_CASE(
    "Bulk creation returns keys in input order for generated and explicit IDs",
    "[users]") {
    const auto database = test_support::open_fixture_database(":memory:");
    const auto users = drogon::sync_wait(UserDao::init(database));
    const auto indexed = drogon::sync_wait(IndexedDao::init(database));
    CHECK(run_on_event_loop(users.create_many({})).empty());
    const auto ids = run_on_event_loop(
        users.create_many({{{"alice", "hash"}}, {{"bob", "hash"}}}));
    REQUIRE(ids.size() == 2);
    CHECK(
        drogon::sync_wait(users.find_by_id(ids[0]).collect())->username.value ==
        "alice");
    CHECK(
        drogon::sync_wait(users.find_by_id(ids[1]).collect())->username.value ==
        "bob");
    CHECK(run_on_event_loop(indexed.create_many(
              {{{7, "first"}}, {{2, "second"}}})) == std::vector<int>{7, 2});
    CHECK_THROWS(run_on_event_loop(
        users.create_many({{{"new", "hash"}}, {{"alice", "duplicate"}}})));
    CHECK(drogon::sync_wait(users.count().collect()) == 2);
    CHECK_FALSE(drogon::sync_wait(users.find_by_username("new")));
}

TEST_CASE("Bulk updates preserve omitted fields and roll back when a target is "
          "unavailable",
          "[users]") {
    const auto users = drogon::sync_wait(
        UserDao::init(test_support::open_fixture_database(":memory:")));
    const auto ids = run_on_event_loop(users.create_many(
        {{{"alice", "original", "demo"}}, {{"bob", "original"}}}));
    CHECK(run_on_event_loop(users.update_many({})));
    auto rows =
        drogon::sync_wait(users.find().order_by<&UserRecord::id>().collect())
            .items;
    REQUIRE(rows.size() == 2);
    REQUIRE_FALSE(rows.front().is_loaded<&UserRecord::seed_key>());
    rows.front().password_hash = "changed";
    rows.back().password_hash = "changed";
    CHECK(run_on_event_loop(users.update_many(rows)));
    CHECK(drogon::sync_wait(users.find_by_id(ids.front()).collect())
              ->seed_key.value == "demo");

    rows.front().password_hash = "unexpected";
    auto duplicate = rows.back();
    duplicate.username.value = rows.front().username.value;
    CHECK_THROWS(
        run_on_event_loop(users.update_many({rows.front(), duplicate})));
    auto missing = rows.back();
    missing.id = ids.back() + 100;
    CHECK_FALSE(run_on_event_loop(users.update_many({rows.front(), missing})));
    REQUIRE(drogon::sync_wait(users.soft_delete_by_id(ids.back())));
    CHECK_FALSE(run_on_event_loop(users.update_many(rows)));
    CHECK(drogon::sync_wait(users.find_by_id(ids.front()).collect())
              ->password_hash == "changed");
    CHECK(drogon::sync_wait(users.count().collect()) == 1);
    CHECK(drogon::sync_wait(users.count().include_deleted().collect()) == 2);
}

template <typename Dao>
concept TemporaryDaoWrites =
    requires(Dao&& dao) { std::move(dao).create({{"alice", "hash"}}); };

template <typename Dao>
concept TemporaryDaoSql =
    requires(Dao&& dao) { std::move(dao).execute_sql("SELECT 1"); };

template <auto member>
concept UserPatchable =
    requires(const UserDao& dao) { dao.update_by_id(1).set<member>(1); };

template <auto member>
concept UserConflictTarget = requires(const UserDao& dao) {
    dao.insert_if_absent<member>({{"user", "hash"}});
};

static_assert(!TemporaryDaoWrites<UserDao>);
static_assert(!TemporaryDaoSql<UserDao>);
static_assert(!UserPatchable<&UserRecord::id>);
static_assert(!UserPatchable<&UserRecord::created_at>);
static_assert(!UserConflictTarget<&UserRecord::password_hash>);
static_assert(UserConflictTarget<&UserRecord::username>);

TEST_CASE(
    "Partial updates write only assigned fields and clear nullable values",
    "[users]") {
    const auto users = drogon::sync_wait(
        UserDao::init(test_support::open_fixture_database(":memory:")));
    const auto id =
        drogon::sync_wait(users.create({{"alice", "original", "demo"}}));
    auto patch = users.update_by_id(id)
                     .set<&UserRecord::password_hash>("ignored")
                     .set<&UserRecord::password_hash>("new")
                     .set<&UserRecord::seed_key>(std::nullopt)
                     .execute();
    REQUIRE(drogon::sync_wait(std::move(patch)));
    const auto row = drogon::sync_wait(users.find_by_id(id).collect());
    REQUIRE(row);
    CHECK(row->username.value == "alice");
    CHECK(row->password_hash == "new");
    CHECK_FALSE(row->seed_key.value);
    CHECK_THROWS_AS(drogon::sync_wait(users.update_by_id(id).execute()),
                    std::invalid_argument);
    REQUIRE(drogon::sync_wait(users.soft_delete_by_id(id)));
    CHECK_FALSE(drogon::sync_wait(users.update_by_id(id)
                                      .set<&UserRecord::password_hash>("late")
                                      .execute()));
}

TEST_CASE("Typed conflict writes retain the row key and deletion state",
          "[users]") {
    const auto users = drogon::sync_wait(
        UserDao::init(test_support::open_fixture_database(":memory:")));
    REQUIRE(drogon::sync_wait(users.insert_if_absent<&UserRecord::username>(
        {{"alice", "hash", "demo"}})));
    CHECK_FALSE(drogon::sync_wait(
        users.insert_if_absent<&UserRecord::username>({{"alice", "ignored"}})));
    CHECK_THROWS(
        drogon::sync_wait(users.insert_if_absent<&UserRecord::username>(
            {{"other", "hash", "demo"}})));
    const auto current = drogon::sync_wait(users.find_by_username("alice"));
    REQUIRE(current);
    const auto id = current->id.value();
    REQUIRE(drogon::sync_wait(users.soft_delete_by_id(id)));
    CHECK(drogon::sync_wait(
              users.upsert<&UserRecord::seed_key, &UserRecord::password_hash>(
                  {{"untouched", "changed", "demo"}})) == id);
    const auto deleted =
        drogon::sync_wait(users.find_by_id(id).include_deleted().collect());
    REQUIRE(deleted);
    CHECK(deleted->deleted_at);
    CHECK(deleted->username.value == "alice");
    CHECK(deleted->password_hash == "changed");
}

TEST_CASE("Bulk deletion counts changed IDs once in hard and soft modes",
          "[users]") {
    const auto users = drogon::sync_wait(
        UserDao::init(test_support::open_fixture_database(":memory:")));
    const auto ids = run_on_event_loop(
        users.create_many({{{"alice", "hash"}}, {{"bob", "hash"}}}));
    REQUIRE(ids.size() == 2);
    CHECK(run_on_event_loop(
              users.soft_delete_many({ids[0], ids[0], ids[1] + 100})) == 1);
    CHECK(run_on_event_loop(users.soft_delete_many({ids[0]})) == 0);
    const auto deleted =
        drogon::sync_wait(users.find_by_id(ids[0]).include_deleted().collect());
    REQUIRE(deleted);
    REQUIRE(deleted->deleted_at);
    REQUIRE(deleted->updated_at);
    CHECK(*deleted->updated_at >= *deleted->deleted_at);
    CHECK(run_on_event_loop(
              users.delete_many({ids[0], ids[1], ids[1], ids[1] + 100})) == 2);
    CHECK(run_on_event_loop(users.delete_many({})) == 0);
    CHECK(run_on_event_loop(users.soft_delete_many({})) == 0);
    CHECK(drogon::sync_wait(users.count().include_deleted().collect()) == 0);
}

TEST_CASE(
    "Soft delete hides a row and restore preserves its original creation time",
    "[users]") {
    const auto users =
        drogon::sync_wait(UserDao::init(open_test_database(":memory:")));
    const auto id = drogon::sync_wait(users.create({{"alice", "hash"}}));
    const auto active = drogon::sync_wait(users.find_by_id(id).collect());
    REQUIRE(active);
    REQUIRE(active->created_at);
    CHECK(active->updated_at == active->created_at);
    CHECK_FALSE(active->deleted_at);
    drogon::sync_wait(users.execute_sql(
        "UPDATE users SET updated_at = NULL WHERE id = ?", id));
    REQUIRE(drogon::sync_wait(users.update(*active)));
    REQUIRE(drogon::sync_wait(users.find_by_id(id).collect())->updated_at);
    drogon::sync_wait(users.execute_sql(
        "UPDATE users SET updated_at = NULL WHERE id = ?", id));

    CHECK(drogon::sync_wait(users.soft_delete_by_id(id)));
    CHECK_FALSE(drogon::sync_wait(users.soft_delete_by_id(id)));
    CHECK_FALSE(drogon::sync_wait(users.soft_delete_by_id(id + 100)));
    CHECK_FALSE(drogon::sync_wait(users.update(*active)));
    CHECK_FALSE(drogon::sync_wait(users.find_by_id(id).collect()));
    CHECK_FALSE(drogon::sync_wait(users.find_by_username("alice")));
    CHECK(drogon::sync_wait(
              users.count().where<&UserRecord::id>(id).collect()) == 0);
    CHECK(drogon::sync_wait(users.count()
                                .include_deleted()
                                .where<&UserRecord::id>(id)
                                .collect()) == 1);
    CHECK_THROWS(drogon::sync_wait(users.create({{"alice", "other"}})));

    const auto deleted =
        drogon::sync_wait(users.find_by_id(id).include_deleted().collect());
    REQUIRE(deleted);
    REQUIRE(deleted->deleted_at);
    REQUIRE(deleted->updated_at);
    CHECK(*deleted->updated_at >= *deleted->deleted_at);
    CHECK(deleted->created_at == active->created_at);
    const auto bob = drogon::sync_wait(users.create({{"bob", "hash"}}));
    const auto page =
        drogon::sync_wait(
            users.find().limit(1).order_by<&UserRecord::id>().collect())
            .items;
    REQUIRE(page.size() == 1);
    CHECK(page.front().id == bob);
    const auto tombstones =
        drogon::sync_wait(
            users.find()
                .include_deleted()
                .select<&UserRecord::deleted_at>()
                .where<&UserRecord::deleted_at>(*deleted->deleted_at)
                .collect())
            .items;
    REQUIRE(tombstones.size() == 1);
    CHECK(tombstones.front().deleted_at == deleted->deleted_at);

    drogon::sync_wait(users.execute_sql(
        "UPDATE users SET updated_at = NULL WHERE id = ?", id));
    CHECK(drogon::sync_wait(users.restore_by_id(id)));
    CHECK_FALSE(drogon::sync_wait(users.restore_by_id(id)));
    CHECK_FALSE(drogon::sync_wait(users.restore_by_id(id + 100)));
    const auto restored = drogon::sync_wait(users.find_by_id(id).collect());
    REQUIRE(restored);
    CHECK(restored->updated_at);
    CHECK(restored->created_at == active->created_at);
    CHECK_FALSE(restored->deleted_at);
    CHECK(drogon::sync_wait(users.soft_delete_by_id(id)));
    CHECK(drogon::sync_wait(users.delete_by_id(id)));
    CHECK_FALSE(
        drogon::sync_wait(users.find_by_id(id).include_deleted().collect()));
}

}
