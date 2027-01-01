#include "app/dao/user_dao.h"
#include "framework/db/row_to_struct.h"
#include "framework/http/json_response.h"
#include "support/dao_records.h"
#include "support/database_fixture.h"
#include "support/event_loop.h"
#include "support/temporary_directory.h"

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <chrono>
#include <stdexcept>
#include <vector>

namespace APP_NAMESPACE::test_support {

struct SampleRow {
    int count{};
    std::optional<std::string> label;
};

}

namespace {
using namespace APP_NAMESPACE;
using test_support::open_test_database;
using test_support::run_on_event_loop;
using test_support::SampleRow;
using test_support::TemporaryDirectory;

template <auto member, typename Value>
concept SupportsWhere = requires(Value value) { where<member>(value); };

template <typename Dao, typename Filter>
concept SupportsFind =
    requires(const Dao& dao, Filter filter) { dao.find().where(filter); };

static_assert(SupportsWhere<&UserRecord::username, std::string>);
static_assert(!SupportsWhere<&UserRecord::username, int>);
static_assert(!SupportsWhere<static_cast<drogon::Task<bool> (UserDao::*)()
                                             const&>(&UserDao::has_demo),
                             int>);
static_assert(!SupportsFind<UserDao, decltype(where<&SampleRow::count>(1))>);

template <auto member, typename TargetDao>
concept SupportsForeignFind =
    requires(const PostDao& posts, const TargetDao& target) {
        posts.find_by_id(1).with_foreign<member>(target).collect();
    };

static_assert(SupportsForeignFind<&PostRecord::author_id, UserDao>);
static_assert(!SupportsForeignFind<&PostRecord::title, UserDao>);
static_assert(!SupportsForeignFind<&PostRecord::author_id, IndexedDao>);
static_assert(!SupportsForeignFind<&UserRecord::username, UserDao>);

template <auto member, typename Dao>
concept SupportsForeignPage =
    requires(const PostDao& posts, const Dao& target) {
        posts.find().with_foreign<member>(target);
    };

static_assert(SupportsForeignPage<&PostRecord::author_id, UserDao>);
static_assert(!SupportsForeignPage<&PostRecord::author_id, IndexedDao>);
static_assert(!SupportsForeignPage<&PostRecord::title, UserDao>);
static_assert(!SupportsForeignPage<&UserRecord::username, UserDao>);

TEST_CASE("Foreign selections load one ordered page with shared and nullable "
          "references",
          "[users]") {
    const auto database = test_support::open_fixture_database(":memory:");
    const auto users = drogon::sync_wait(UserDao::init(database));
    const auto reviewers = drogon::sync_wait(IndexedDao::init(database));
    const auto posts = drogon::sync_wait(PostDao::init(database));
    const auto author = drogon::sync_wait(users.create({{"author", "hash"}}));
    drogon::sync_wait(reviewers.create({{7, "reviewer"}}));
    drogon::sync_wait(posts.create({{"first", author, {}}}));
    const auto second =
        drogon::sync_wait(posts.create({{"second", author, 7}}));
    const auto third = drogon::sync_wait(posts.create({{"third", author, {}}}));

    const auto page =
        drogon::sync_wait(posts.find()
                              .limit(2)
                              .offset(1)
                              .order_by<&PostRecord::id>()
                              .with_foreign<&PostRecord::author_id>(users)
                              .with_foreign<&PostRecord::reviewer_id>(reviewers)
                              .collect());
    CHECK(page.query.offset() == 1);
    CHECK_FALSE(page.query.page_number());
    CHECK_FALSE(page.has_more);
    const auto& items = page.items;
    REQUIRE(items.size() == 2);
    CHECK(items[0].id == second);
    CHECK(items[1].id == third);
    for (const auto& post : items) {
        REQUIRE(post.author_id.value.record());
        CHECK(post.author_id.value.record()->username.value == "author");
    }
    REQUIRE(items[0].reviewer_id.record());
    CHECK(items[0].reviewer_id.record()->category.value == "reviewer");
    CHECK(items[1].is_loaded<&PostRecord::reviewer_id>());
    CHECK_FALSE(items[1].reviewer_id.record());

    const auto other_users = drogon::sync_wait(
        UserDao::init(test_support::open_fixture_database(":memory:")));
    CHECK_THROWS_WITH(
        drogon::sync_wait(posts.find()
                              .limit(2)
                              .offset(100)
                              .with_foreign<&PostRecord::author_id>(other_users)
                              .collect())
            .items,
        "foreign DAOs must use the same database backend");
}

TEST_CASE(
    "Foreign page batches resolve uncommitted keys in the caller transaction",
    "[users]") {
    const auto database = open_test_database(":memory:");
    const auto users = drogon::sync_wait(UserDao::init(database));
    const auto reviewers = drogon::sync_wait(IndexedDao::init(database));
    const auto posts = drogon::sync_wait(PostDao::init(database));

    run_on_event_loop(database->transaction([&](DaoTransaction& tx) {
        const auto execute =
            [](std::reference_wrapper<const DaoTransaction> tx_arg,
               decltype(std::ref(users)) users_arg,
               decltype(std::ref(posts)) posts_arg) static -> drogon::Task<> {
            for (int index = 0; index <= 500; ++index) {
                const auto username = "author-" + std::to_string(index);
                const auto author = co_await users_arg.get().create(
                    tx_arg.get(), {{username, "hash"}});
                co_await posts_arg.get().create(tx_arg.get(),
                                                {{username, author, {}}});
            }
            const auto page =
                (co_await posts_arg.get()
                     .find(tx_arg.get())
                     .limit(501)
                     .order_by<&PostRecord::id>()
                     .with_foreign<&PostRecord::author_id>(users_arg.get())
                     .collect())
                    .items;
            REQUIRE(page.size() == 501);
            for (const auto& post : page) {
                REQUIRE(post.author_id.value.record());
                CHECK(post.author_id.value.record()->username.value ==
                      post.title);
            }
        };
        return execute(std::ref(tx), std::ref(users), std::ref(posts));
    }));
}

TEST_CASE("Foreign record fields enforce references and load related records "
          "on demand",
          "[users]") {
    TemporaryDirectory temporary;
    const auto database = test_support::open_fixture_database(
        temporary.path() / "relations.sqlite3");
    const auto users = drogon::sync_wait(UserDao::init(database));
    const auto reviewers = drogon::sync_wait(IndexedDao::init(database));
    const auto author = drogon::sync_wait(users.create({{"author", "hash"}}));
    drogon::sync_wait(reviewers.create({{7, "reviewer"}}));
    const auto posts = drogon::sync_wait(PostDao::init(database));
    CHECK_THROWS(
        drogon::sync_wait(posts.create({{"invalid", author + 1, {}}})));
    const auto id = drogon::sync_wait(posts.create({{"first", author, {}}}));
    auto post = drogon::sync_wait(posts.find_by_id(id).collect());
    REQUIRE(post);
    CHECK(post->author_id.value.key() == author);
    const auto with_null =
        drogon::sync_wait(posts.find_by_id(id)
                              .with_foreign<&PostRecord::reviewer_id>(reviewers)
                              .collect());
    REQUIRE(with_null);
    CHECK_FALSE(with_null->reviewer_id.record());
    CHECK_FALSE(
        drogon::sync_wait(posts.find_by_id(id + 1)
                              .with_foreign<&PostRecord::author_id>(users)
                              .collect()));
    CHECK_FALSE(post->author_id.value.record());
    CHECK_FALSE(drogon::sync_wait(reviewers.load_foreign(post->reviewer_id)));
    CHECK(drogon::sync_wait(users.load_foreign(post->author_id.value)));
    REQUIRE(post->author_id.value.record());
    CHECK(post->author_id.value.record()->username.value == "author");
    post->reviewer_id.set_key(7);
    CHECK(drogon::sync_wait(posts.update(*post)));
    const auto selected_author =
        drogon::sync_wait(posts.find_by_id(id)
                              .with_foreign<&PostRecord::author_id>(users)
                              .collect());
    REQUIRE(selected_author);
    CHECK(selected_author->author_id.value.record());
    CHECK_FALSE(selected_author->reviewer_id.record());
    const auto selected_both =
        drogon::sync_wait(posts.find_by_id(id)
                              .with_foreign<&PostRecord::author_id>(users)
                              .with_foreign<&PostRecord::reviewer_id>(reviewers)
                              .collect());
    REQUIRE(selected_both);
    REQUIRE(selected_both->author_id.value.record());
    REQUIRE(selected_both->reviewer_id.record());
    CHECK(selected_both->author_id.value.record()->username.value == "author");
    CHECK(selected_both->reviewer_id.record()->category.value == "reviewer");
    const auto other_users =
        drogon::sync_wait(UserDao::init(test_support::open_fixture_database(
            temporary.path() / "other.sqlite3")));
    CHECK_THROWS_WITH(
        drogon::sync_wait(posts.find_by_id(id)
                              .with_foreign<&PostRecord::author_id>(other_users)
                              .collect()),
        "foreign DAOs must use the same database backend");
    const auto matches =
        drogon::sync_wait(
            posts.find().where<&PostRecord::reviewer_id>(7).collect())
            .items;
    REQUIRE(matches.size() == 1);
    CHECK_FALSE(matches[0].reviewer_id.record());
    CHECK_FALSE(matches[0].reviewer_id.key());
    CHECK_FALSE(matches[0].is_loaded<&PostRecord::reviewer_id>());
    CHECK(matches[0].author_id.value.key() == author);
    CHECK(drogon::sync_wait(posts.update(matches[0])));
    const auto projected =
        drogon::sync_wait(posts.find()
                              .select<&PostRecord::reviewer_id>()
                              .where<&PostRecord::id>(id)
                              .collect())
            .items;
    REQUIRE(projected.size() == 1);
    CHECK(projected[0].is_loaded<&PostRecord::reviewer_id>());
    CHECK(projected[0].reviewer_id.key() == 7);
    CHECK(drogon::sync_wait(reviewers.load_foreign(post->reviewer_id)));
    REQUIRE(post->reviewer_id.record());
    CHECK(post->reviewer_id.record()->category.value == "reviewer");
    post->reviewer_id.set_key(8);
    CHECK_FALSE(post->reviewer_id.record());
    CHECK_FALSE(drogon::sync_wait(reviewers.load_foreign(post->reviewer_id)));
    CHECK_THROWS(drogon::sync_wait(posts.update(*post)));
    CHECK_THROWS(drogon::sync_wait(users.delete_by_id(author)));
    CHECK(drogon::sync_wait(posts.delete_by_id(id)));
    CHECK(drogon::sync_wait(users.delete_by_id(author)));
}

TEST_CASE("Base DAO filters by record members before paginating", "[users]") {
    TemporaryDirectory temporary;
    const auto users =
        drogon::sync_wait(UserDao::init(test_support::open_fixture_database(
            temporary.path() / "filters.sqlite3")));
    const std::string punctuation = "charlie' --";
    drogon::sync_wait(users.create({{"alice", "shared", "demo"}}));
    drogon::sync_wait(users.create({{"bob", "shared", std::nullopt}}));
    drogon::sync_wait(users.create({{punctuation, "other", std::nullopt}}));

    auto demo_query = users.find()
                          .where<&UserRecord::seed_key>(std::string("demo"))
                          .collect();
    const auto demo = drogon::sync_wait(std::move(demo_query)).items;
    REQUIRE(demo.size() == 1);
    CHECK(demo[0].username.value == "alice");

    const auto match =
        drogon::sync_wait(users.find()
                              .where<&UserRecord::username>(punctuation)
                              .where<&UserRecord::seed_key>(std::nullopt)
                              .collect())
            .items;
    REQUIRE(match.size() == 1);
    CHECK(match[0].username.value == punctuation);

    CHECK(drogon::sync_wait(users.find()
                                .where<&UserRecord::username>("alice")
                                .where<&UserRecord::seed_key>(std::nullopt)
                                .collect())
              .items.empty());

    const auto page =
        drogon::sync_wait(users.find()
                              .limit(1)
                              .offset(1)
                              .order_by<&UserRecord::id>()
                              .where<&UserRecord::password_hash>("shared")
                              .collect())
            .items;
    REQUIRE(page.size() == 1);
    CHECK(page[0].username.value == "bob");
}

template <typename Dao, auto member>
concept SupportsSelect =
    requires(const Dao& dao) { dao.find().template select<member>(); };

template <typename T>
concept SupportsApiOk = requires(const drogon::HttpRequest& request, T value) {
    api_ok(request, std::move(value));
};

static_assert(SupportsApiOk<PagedResult<std::string>>);
static_assert(!SupportsApiOk<std::vector<std::string>>);

TEST_CASE("DAO paging metadata survives projection and API serialization",
          "[users]") {
    const auto users = drogon::sync_wait(
        UserDao::init(test_support::open_fixture_database(":memory:")));
    const auto alice = drogon::sync_wait(users.create({{"alice", "hash"}}));
    drogon::sync_wait(users.create({{"bob", "hash"}}));
    const auto request = drogon::HttpRequest::newHttpRequest();
    request->attributes()->insert("app.requestId", std::string("req_page"));

    auto first = drogon::sync_wait(users.find()
                                       .order_by<&UserRecord::id>()
                                       .page(PageQuery::numbered(1, 1))
                                       .collect());
    auto names = std::move(first).map(
        [](UserRecord&& user) { return std::move(user.username.value); });
    const auto response = api_ok(*request, std::move(names));
    const auto json = response->getJsonObject();
    REQUIRE(json);
    REQUIRE((*json)["data"].size() == 1);
    CHECK((*json)["data"][0].asString() == "alice");
    const auto& metadata = (*json)["meta"]["pagination"];
    CHECK(metadata["page"].asInt64() == 1);
    CHECK(metadata["per_page"].asInt64() == 1);
    CHECK(metadata["has_more"].asBool());

    const auto default_page = drogon::sync_wait(users.find().collect());
    CHECK(default_page.query.limit() == 100);
    CHECK(default_page.query.offset() == 0);
    CHECK_FALSE(default_page.has_more);
    const auto exact = drogon::sync_wait(
        users.find().where<&UserRecord::id>(alice).limit(1).collect());
    REQUIRE(exact.items.size() == 1);
    CHECK_FALSE(exact.has_more);
    const auto empty = drogon::sync_wait(
        users.find().page(PageQuery::numbered(3, 1)).collect());
    CHECK(empty.items.empty());
    CHECK(empty.query.page_number() == 3);
    CHECK_FALSE(empty.has_more);
}

TEST_CASE("The API rejects a DAO window that starts inside a numbered page",
          "[users]") {
    const auto request = drogon::HttpRequest::newHttpRequest();
    const auto result = PageQuery::window(2, 1).finish(std::vector{1});
    CHECK_THROWS_AS(api_ok(*request, result), std::invalid_argument);
}

template <typename Dao, auto member>
concept SupportsOrder =
    requires(const Dao& dao) { dao.find().template order_by<member>(); };

static_assert(!SupportsSelect<UserDao, &PostRecord::reviewer_id>);
static_assert(!SupportsOrder<UserDao, &PostRecord::title>);

template <auto member, typename Operand>
concept SupportsOperator =
    requires(Operand operand) { where<member>(operand); };

template <typename Predicate>
concept SupportsUserCount =
    requires(const UserDao& users, Predicate predicate) {
        users.count().where(predicate).collect();
    };

static_assert(SupportsOperator<&UserRecord::id, decltype(gte(1))>);
static_assert(!SupportsOperator<&UserRecord::username, decltype(gte(1))>);
static_assert(!SupportsOperator<&UserRecord::id, decltype(contains("1"))>);
static_assert(!SupportsUserCount<detail::OrderBy<&UserRecord::id>>);
static_assert(!SupportsUserCount<decltype(where<&PostRecord::id>(1))>);

TEST_CASE("Find and count share typed comparison and membership predicates",
          "[users]") {
    TemporaryDirectory temporary;
    const auto users =
        drogon::sync_wait(UserDao::init(test_support::open_fixture_database(
            temporary.path() / "predicates.sqlite3")));
    const auto first =
        drogon::sync_wait(users.create({{"Release %_notes", "hash", "dev"}}));
    const auto second =
        drogon::sync_wait(users.create({{"release %_notes", "hash"}}));
    const auto third =
        drogon::sync_wait(users.create({{"release XXnotes", "hash"}}));

    const auto lower = where<&UserRecord::id>(gte(first));
    const auto upper = where<&UserRecord::id>(lte(second));
    CHECK(drogon::sync_wait(users.find().where(lower).where(upper).collect())
              .items.size() == 2);
    CHECK(drogon::sync_wait(
              users.find().limit(1).where(lower).where(upper).collect())
              .items.size() == 1);
    CHECK(drogon::sync_wait(
              users.count().where(lower).where(upper).collect()) == 2);
    CHECK(drogon::sync_wait(users.count()
                                .where<&UserRecord::id>(gt(first))
                                .where<&UserRecord::id>(lt(third))
                                .collect()) == 1);

    const auto literal = where<&UserRecord::username>(contains("%_notes"));
    const auto capital = where<&UserRecord::username>(contains("Release"));
    CHECK(drogon::sync_wait(users.count().where(literal).collect()) == 2);
    CHECK(drogon::sync_wait(
              users.count().where(literal).where(capital).collect()) == 1);
    CHECK(drogon::sync_wait(users.count().where(negate(literal)).collect()) ==
          1);
    CHECK(drogon::sync_wait(
              users.count()
                  .where(negate(where<&UserRecord::seed_key>(contains("dev"))))
                  .collect()) == 2);
    CHECK(drogon::sync_wait(users.count()
                                .where<&UserRecord::seed_key>(eq(std::nullopt))
                                .collect()) == 2);

    const auto ids = where<&UserRecord::id>(in({first, third}));
    CHECK(drogon::sync_wait(users.find().limit(1).where(ids).collect())
              .items.size() == 1);
    CHECK(drogon::sync_wait(users.count().where(ids).where(lower).collect()) ==
          2);
    const auto empty = where<&UserRecord::id>(in(std::vector<std::int64_t>{}));
    CHECK(drogon::sync_wait(users.count().where(empty).collect()) == 0);
    CHECK(drogon::sync_wait(users.count().where(negate(empty)).collect()) == 3);
    const auto nullable = where<&UserRecord::seed_key>(in(std::array{
        std::optional<std::string>{"dev"}, std::optional<std::string>{}}));
    CHECK(drogon::sync_wait(users.count().where(nullable).collect()) == 3);
    CHECK(drogon::sync_wait(users.count().where(negate(nullable)).collect()) ==
          0);

    drogon::sync_wait(users.execute_sql(
        test_support::fixture_sql(
            "UPDATE users SET updated_at = NULL WHERE id = ?"),
        first));
    drogon::sync_wait(users.execute_sql(
        test_support::fixture_sql(
            "UPDATE users SET updated_at = ? WHERE id IN (?, ?)"),
        "2026-11-01T01:00:00.000Z", second, third));
    constexpr auto timestamp =
        detail::parse_dao_date_time("2026-11-01T01:00:00.000Z");
    const auto timed = where<&UserRecord::updated_at>(gte(timestamp));
    CHECK(drogon::sync_wait(users.count().where(timed).collect()) == 2);
    CHECK(drogon::sync_wait(users.count().where(negate(timed)).collect()) == 1);
}

TEST_CASE("Find projects nullable fields and sorts by recent updates",
          "[users]") {
    TemporaryDirectory temporary;
    const auto backend =
        open_test_database(temporary.path() / "projection.sqlite3");
    const auto users = drogon::sync_wait(UserDao::init(backend));
    const auto id =
        drogon::sync_wait(users.create({{"alpha", "hash", "seed"}}));
    const auto next = drogon::sync_wait(users.create({{"beta", "hash"}}));
    const auto third = drogon::sync_wait(users.create({{"gamma", "hash"}}));
    drogon::sync_wait(
        users.execute_sql("UPDATE users SET updated_at = ? WHERE id IN (?, ?)",
                          "2026-11-01T01:00:00.000Z", next, third));
    drogon::sync_wait(users.execute_sql(
        "UPDATE users SET updated_at = NULL WHERE id = ?", id));

    auto newest = drogon::sync_wait(users.find().collect()).items;
    REQUIRE(newest.size() == 3);
    CHECK(newest[0].id == next);
    CHECK(newest[1].id == third);
    CHECK(newest[2].id == id);
    CHECK_FALSE(newest[0].updated_at);
    CHECK_FALSE(newest[2].is_loaded<&UserRecord::seed_key>());
    CHECK(newest[2].is_loaded<&UserRecord::id>());
    newest[2].password_hash = "changed";
    CHECK(drogon::sync_wait(users.update(newest[2])));
    CHECK(drogon::sync_wait(users.find_by_id(id).collect())->seed_key.value ==
          "seed");

    auto selected = drogon::sync_wait(users.find()
                                          .select<&UserRecord::seed_key>()
                                          .order_by<&UserRecord::username>(
                                              SortDirection::desc)
                                          .collect())
                        .items;
    REQUIRE(selected.size() == 3);
    CHECK(selected[0].id == third);
    CHECK(selected[0].is_loaded<&UserRecord::seed_key>());
    CHECK_FALSE(selected[0].seed_key.value);
    CHECK(selected[2].id == id);
    selected[2].seed_key.value.reset();
    CHECK(drogon::sync_wait(users.update(selected[2])));
    CHECK_FALSE(
        drogon::sync_wait(users.find_by_id(id).collect())->seed_key.value);
    CHECK(drogon::sync_wait(users.find().select_all().collect())
              .items.front()
              .is_loaded<&UserRecord::updated_at>());

    const auto indexes = drogon::sync_wait(users.execute_sql(
        "SELECT info.name, info.[desc] FROM pragma_index_list('users') AS idx "
        "JOIN pragma_index_xinfo(idx.name) AS info WHERE info.[key] = 1 "
        "AND info.name IN ('created_at', 'updated_at')"));
    REQUIRE(indexes.size() == 2);
    for (const auto& index : indexes)
        CHECK(index[1].as<int>() == 1);

    const auto disabled = drogon::sync_wait(UntimedUserDao::init(
        open_test_database(temporary.path() / "untimed.sqlite3")));
    const auto first = drogon::sync_wait(disabled.create({{"zeta", "hash"}}));
    drogon::sync_wait(disabled.create({{"alpha", "hash"}}));
    CHECK(drogon::sync_wait(disabled.find().limit(1).collect())
              .items.front()
              .id == first);
    CHECK_THROWS_AS(
        drogon::sync_wait(
            disabled.find().order_by<&UserRecord::updated_at>().collect())
            .items,
        std::invalid_argument);
    CHECK(drogon::sync_wait(disabled.execute_sql(
                                "SELECT name FROM pragma_index_list('users') "
                                "WHERE origin = 'c'"))
              .empty());
}

template <auto first, auto second>
concept SupportsUserCursor = requires(const UserDao& users, DaoDateTime time) {
    users.find().where(where_tuple_less<first, second>(time, std::int64_t{1}));
};

static_assert(SupportsUserCursor<&UserRecord::created_at, &UserRecord::id>);
static_assert(!SupportsUserCursor<&UserRecord::created_at, &PostRecord::id>);

TEST_CASE("A typed tuple filter includes earlier rows and breaks ties by ID in "
          "a transaction",
          "[users]") {
    const auto database = test_support::open_fixture_database(":memory:");
    const auto users = drogon::sync_wait(UserDao::init(database));
    run_on_event_loop(database->transaction([&](DaoTransaction& tx) {
        const auto execute =
            [](std::reference_wrapper<const DaoTransaction> tx_arg,
               decltype(std::ref(users)) users_arg) static -> drogon::Task<> {
            const auto tied = co_await users_arg.get().create(
                tx_arg.get(), {{"tied", "match"}});
            const auto cursor = co_await users_arg.get().create(
                tx_arg.get(), {{"cursor", "match"}});
            const auto later_tie = co_await users_arg.get().create(
                tx_arg.get(), {{"later tie", "match"}});
            const auto earlier = co_await users_arg.get().create(
                tx_arg.get(), {{"earlier", "match"}});
            const auto unrelated = co_await users_arg.get().create(
                tx_arg.get(), {{"unrelated", "other"}});
            const auto stamp =
                detail::parse_dao_date_time("2026-11-25T01:00:00.000Z");
            co_await users_arg.get().execute_sql(
                tx_arg.get(),
                test_support::fixture_sql(
                    "UPDATE users SET created_at = ? WHERE id IN (?, ?, ?)"),
                stamp, tied, cursor, later_tie);
            co_await users_arg.get().execute_sql(
                tx_arg.get(),
                test_support::fixture_sql(
                    "UPDATE users SET created_at = ? WHERE id IN (?, ?)"),
                stamp - std::chrono::seconds(1), earlier, unrelated);
            const auto rows =
                (co_await users_arg.get()
                     .find(tx_arg.get())
                     .limit(5)
                     .where<&UserRecord::password_hash>("match")
                     .where(where_tuple_less<&UserRecord::created_at,
                                             &UserRecord::id>(stamp, cursor))
                     .order_by<&UserRecord::created_at>(SortDirection::desc)
                     .order_by<&UserRecord::id>(SortDirection::desc)
                     .collect())
                    .items;
            REQUIRE(rows.size() == 2);
            CHECK(rows[0].id == tied);
            CHECK(rows[1].id == earlier);
            const auto count =
                co_await users_arg.get()
                    .count(tx_arg.get())
                    .where<&UserRecord::password_hash>("match")
                    .where(where_tuple_less<&UserRecord::created_at,
                                            &UserRecord::id>(stamp, cursor))
                    .collect();
            CHECK(count == 2);
        };
        return execute(std::ref(tx), std::ref(users));
    }));
}

TEST_CASE(
    "Named filters support ranges and nullable brace lists on find and count",
    "[users]") {
    const auto users = drogon::sync_wait(
        UserDao::init(test_support::open_fixture_database(":memory:")));
    const auto alice =
        drogon::sync_wait(users.create({{"alice", "hash", "demo"}}));
    const auto bob = drogon::sync_wait(users.create({{"bob", "hash"}}));
    const auto rows =
        drogon::sync_wait(users.find()
                              .where_in<&UserRecord::id>({alice, bob})
                              .where_gte<&UserRecord::id>(alice)
                              .where_lt<&UserRecord::id>(bob)
                              .where_contains<&UserRecord::username>("lic")
                              .collect())
            .items;
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().id == alice);
    const std::array ids{alice, bob};
    CHECK(drogon::sync_wait(
              users.count()
                  .where_in<&UserRecord::id>(ids)
                  .where_in<&UserRecord::seed_key>({std::nullopt, "demo"})
                  .where_gt<&UserRecord::id>(alice)
                  .where_lte<&UserRecord::id>(bob)
                  .collect()) == 1);
    CHECK(drogon::sync_wait(
              users.count().where_in<&UserRecord::id>({}).collect()) == 0);
}

TEST_CASE("Drogon rows map named columns and respect nullable members",
          "[users]") {
    const auto db =
        drogon::orm::DbClient::newSqlite3Client("filename=:memory:", 1);
    const auto result = db->execSqlSync(
        "SELECT NULL AS label, 42 AS count, 'extra' AS ignored");
    const auto row = row_to_struct<SampleRow>(result[0]);
    CHECK(row.count == 42);
    CHECK_FALSE(row.label);

    const auto missing = db->execSqlSync("SELECT 42 AS count");
    CHECK_THROWS(row_to_struct<SampleRow>(missing[0]));
    const auto required_null =
        db->execSqlSync("SELECT NULL AS count, 'label' AS label");
    CHECK_THROWS_AS(row_to_struct<SampleRow>(required_null[0]),
                    std::runtime_error);
}

TEST_CASE("Typed text search ranks literal matches alongside bound filters",
          "[users][text_search]") {
    const auto users = drogon::sync_wait(
        UserDao::init(test_support::open_fixture_database(":memory:")));
    const auto exact = drogon::sync_wait(users.create({{"!A_%'", "match"}}));
    const auto prefix =
        drogon::sync_wait(users.create({{"!a_%' prefix", "match"}}));
    const auto later = drogon::sync_wait(users.create({{"Z !a_%'", "match"}}));
    const auto earlier =
        drogon::sync_wait(users.create({{"alpha !a_%'", "match"}}));
    drogon::sync_wait(users.create({{"!aXyz'", "match"}}));
    drogon::sync_wait(users.create({{"a_%'", "match"}}));
    drogon::sync_wait(users.create({{"!a_%'", "other"}}));

    const auto rows = drogon::sync_wait(
        users.find()
            .where<&UserRecord::password_hash>("match")
            .search_text<&UserRecord::username>("!a_%'")
            .order_by_case_insensitive<&UserRecord::username>()
            .limit(4)
            .collect());
    REQUIRE(rows.items.size() == 4);
    CHECK(rows.items[0].id == exact);
    CHECK(rows.items[1].id == prefix);
    CHECK(rows.items[2].id == earlier);
    CHECK(rows.items[3].id == later);
    CHECK_FALSE(rows.has_more);
}

}
