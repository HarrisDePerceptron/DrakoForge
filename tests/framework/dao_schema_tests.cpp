#include "app/dao/user_dao.h"
#include "support/dao_records.h"
#include "support/database_fixture.h"
#include "support/event_loop.h"
#include "support/temporary_directory.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <chrono>
#include <future>
#include <latch>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace APP_NAMESPACE::test_support {

static_assert(SqlText{""}.view().empty());
static_assert(SqlText{"O'Brien"}.view() == "O'Brien");
static_assert(SqlText{"abc"}.chars[3] == '\0');
static_assert(!std::is_convertible_v<decltype("abc"), SqlText<4>>);
static_assert(noexcept(std::declval<const SqlText<4>&>().view()));

struct ExplicitFieldValue {
    explicit constexpr ExplicitFieldValue(int input) : value(input) {}
    int value;
};

static_assert(!std::is_convertible_v<int, Indexed<ExplicitFieldValue>>);
static_assert(Indexed<ExplicitFieldValue>{42}.value.value == 42);
static_assert(!std::is_convertible_v<int, Default<ExplicitFieldValue, 0>>);
static_assert(Default<ExplicitFieldValue, 0>{42}.value.value == 42);
static_assert(std::is_convertible_v<bool, Default<bool, false>>);
static_assert(
    std::is_convertible_v<
        const char*, Indexed<Unique<Default<std::string, SqlText{"first"}>>>>);

struct ComposedFields {
    static constexpr std::string_view table_name = "composed_records";

    Indexed<Unique<Default<std::string, SqlText{"first"}>>> label;
    Indexed<Unique<Foreign<UserRecord>>> owner_id;
};

using ComposedRecord = DaoRecord<ComposedFields>;

struct MembershipFields {
    static constexpr std::string_view table_name = "memberships";

    RequiredForeign<IndexedRecord> project_id;
    RequiredForeign<UserRecord> user_id;

    static constexpr auto constraints =
        CompositeUnique<&MembershipFields::project_id,
                        &MembershipFields::user_id>{};
};

struct AssignmentFields {
    static constexpr std::string_view table_name = "assignments";

    std::string project;
    std::string person;
    std::string role;

    static constexpr auto constraints = std::tuple{
        CompositeUnique<&AssignmentFields::project,
                        &AssignmentFields::person>{},
        CompositeUnique<&AssignmentFields::person, &AssignmentFields::role>{}};
};

}

namespace {
using namespace APP_NAMESPACE;
using namespace std::chrono_literals;
using test_support::AssignmentFields;
using test_support::ComposedRecord;
using test_support::MembershipFields;
using test_support::open_test_database;
using test_support::run_on_event_loop;
using test_support::TemporaryDirectory;

template <typename Fields> using ConstrainedDao = BaseDao<DaoRecord<Fields>>;

static_assert(std::same_as<decltype(UserDao::init(DatabaseBackendPtr{})),
                           drogon::Task<UserDao>>);
static_assert(std::same_as<decltype(IndexedDao::init(DatabaseBackendPtr{})),
                           drogon::Task<IndexedDao>>);
static_assert(!std::constructible_from<UserDao, DatabaseBackendPtr>);
static_assert(!std::constructible_from<IndexedDao, DatabaseBackendPtr>);
static_assert(!std::copy_constructible<UserDao>);
static_assert(std::move_constructible<UserDao>);
static_assert(std::move_constructible<IndexedDao>);

template <auto... Members>
concept SupportsCompositeUnique =
    requires { typename CompositeUnique<Members...>; };

static_assert(!SupportsCompositeUnique<&MembershipFields::project_id>);
static_assert(!SupportsCompositeUnique<&MembershipFields::project_id,
                                       &MembershipFields::project_id>);
static_assert(!SupportsCompositeUnique<&MembershipFields::project_id,
                                       &UserRecord::username>);

TEST_CASE("Composite uniqueness prevents duplicate pivot pairs without "
          "replacing the generated ID",
          "[users]") {
    const auto database = test_support::open_fixture_database(":memory:");
    const auto users = drogon::sync_wait(UserDao::init(database));
    const auto projects = drogon::sync_wait(IndexedDao::init(database));
    const auto memberships =
        drogon::sync_wait(ConstrainedDao<MembershipFields>::init(database));
    const auto alice = drogon::sync_wait(users.create({{"alice", "hash"}}));
    const auto bob = drogon::sync_wait(users.create({{"bob", "hash"}}));
    drogon::sync_wait(projects.create({{7, "first"}}));
    IndexedRecord second{{8, "second"}};
    second.label.value.value = "different";
    drogon::sync_wait(projects.create(second));
    const auto id = drogon::sync_wait(memberships.create({{7, alice}}));
    CHECK(drogon::sync_wait(memberships.find_by_id(id).collect()));
    CHECK(drogon::sync_wait(memberships.create({{7, bob}})) > id);
    CHECK(drogon::sync_wait(memberships.create({{8, alice}})) > id);
    CHECK_THROWS(drogon::sync_wait(memberships.create({{7, alice}})));

    const auto assignments =
        drogon::sync_wait(ConstrainedDao<AssignmentFields>::init(database));
    drogon::sync_wait(assignments.create({{"website", "alice", "owner"}}));
    CHECK_THROWS(drogon::sync_wait(
        assignments.create({{"website", "alice", "editor"}})));
    CHECK_THROWS(
        drogon::sync_wait(assignments.create({{"docs", "alice", "owner"}})));
    CHECK(drogon::sync_wait(assignments.create({{"docs", "alice", "editor"}})) >
          0);
}

TEST_CASE("Composite uniqueness rolls back on duplicates and reuses equivalent "
          "indexes",
          "[users]") {
    const auto database = open_test_database(":memory:");
    const auto& client = database->client();
    client->execSqlSync(
        "CREATE TABLE assignments (project TEXT NOT NULL, person TEXT NOT "
        "NULL, "
        "role TEXT NOT NULL, id INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL)");
    client->execSqlSync(
        "INSERT INTO assignments (project, person, role) "
        "VALUES ('docs', 'alice', 'editor'), ('build', 'alice', 'editor')");
    CHECK_THROWS(
        drogon::sync_wait(ConstrainedDao<AssignmentFields>::init(database)));
    CHECK(client->execSqlSync("SELECT COUNT(*) FROM assignments")[0][0]
              .as<int>() == 2);
    CHECK(
        client->execSqlSync("SELECT name FROM pragma_table_info('assignments')")
            .size() == 4);
    CHECK(
        client->execSqlSync("SELECT name FROM pragma_index_list('assignments')")
            .empty());

    client->execSqlSync("DELETE FROM assignments WHERE project = 'build'");
    client->execSqlSync("CREATE UNIQUE INDEX existing_assignment ON "
                        "assignments(project, person)");
    const auto dao =
        drogon::sync_wait(ConstrainedDao<AssignmentFields>::init(database));
    const auto indexes = drogon::sync_wait(
        dao.execute_sql("SELECT name FROM pragma_index_list('assignments') "
                        "WHERE [unique] = 1"));
    REQUIRE(indexes.size() == 2);
    CHECK(std::any_of(indexes.begin(), indexes.end(), [](const auto& row) {
        return row[0].template as<std::string>() == "existing_assignment";
    }));
    drogon::sync_wait(ConstrainedDao<AssignmentFields>::init(database));
    CHECK(drogon::sync_wait(dao.find_by_id(1).collect()));
}

using ComposedDao = BaseDao<ComposedRecord>;

TEST_CASE("Nested field annotations preserve uniqueness and foreign loading",
          "[users]") {
    const auto database = open_test_database(":memory:");
    const auto users = drogon::sync_wait(UserDao::init(database));
    const auto dao = drogon::sync_wait(ComposedDao::init(database));
    const auto owner = drogon::sync_wait(users.create({{"owner", "hash"}}));
    const auto id = drogon::sync_wait(dao.create({{{}, owner}}));
    const auto record =
        drogon::sync_wait(dao.find_by_id(id)
                              .with_foreign<&ComposedRecord::owner_id>(users)
                              .collect());
    REQUIRE(record);
    CHECK(record->label.value.value.value == "first");
    REQUIRE(record->owner_id.value.value.record());
    CHECK(record->owner_id.value.value.record()->id == owner);
    CHECK_THROWS(drogon::sync_wait(dao.create({{"first", {}}})));
    CHECK_THROWS(drogon::sync_wait(dao.create({{"other", owner}})));
    CHECK_THROWS(drogon::sync_wait(dao.create({{"other", owner + 1}})));
    CHECK(drogon::sync_wait(dao.create({{"other", {}}})) > id);
    const auto indexes = drogon::sync_wait(
        dao.execute_sql("SELECT 1 FROM pragma_index_list('composed_records') "
                        "WHERE origin = 'c'"));
    CHECK(indexes.size() ==
          2); // Only the two timestamp indexes are ordinary indexes.
}

TEST_CASE("SQLite startup adds nullable foreign columns and rejects "
          "inconsistent references",
          "[users]") {
    TemporaryDirectory temporary;
    const auto path = temporary.path() / "relations.sqlite3";
    const auto database = open_test_database(path);
    const auto users = drogon::sync_wait(UserDao::init(database));
    CHECK_THROWS_WITH(drogon::sync_wait(PostDao::init(database)),
                      "Schema mismatch for posts: invalid foreign key target "
                      "for reviewer_id; explicit migration required");
    const auto reviewers = drogon::sync_wait(IndexedDao::init(database));
    const auto author = drogon::sync_wait(users.create({{"author", "hash"}}));
    const auto legacy = drogon::orm::DbClient::newSqlite3Client(
        "filename='" + path.string() + "'", 1);
    legacy->execSqlSync(
        "CREATE TABLE posts (title TEXT NOT NULL, author_id INTEGER NOT NULL "
        "REFERENCES users(id) ON UPDATE RESTRICT ON DELETE RESTRICT, "
        "id INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL)");
    legacy->execSqlSync(
        "INSERT INTO posts (title, author_id) VALUES ('existing', ?)", author);
    const auto posts = drogon::sync_wait(PostDao::init(database));
    const auto rows =
        drogon::sync_wait(posts.find()
                              .where<&PostRecord::reviewer_id>(std::nullopt)
                              .collect())
            .items;
    REQUIRE(rows.size() == 1);
    CHECK_FALSE(rows[0].reviewer_id.key());
    legacy->execSqlSync("PRAGMA foreign_keys = OFF");
    legacy->execSqlSync("UPDATE posts SET reviewer_id = 99");
    const auto orphan =
        drogon::sync_wait(posts.find_by_id(*rows[0].id)
                              .with_foreign<&PostRecord::reviewer_id>(reviewers)
                              .collect());
    REQUIRE(orphan);
    CHECK(orphan->reviewer_id.key() == 99);
    CHECK_FALSE(orphan->reviewer_id.record());
    const auto orphans =
        drogon::sync_wait(posts.find()
                              .with_foreign<&PostRecord::reviewer_id>(reviewers)
                              .collect())
            .items;
    REQUIRE(orphans.size() == 1);
    CHECK(orphans.front().reviewer_id.key() == 99);
    CHECK_FALSE(orphans.front().reviewer_id.record());

    CHECK_THROWS_WITH(drogon::sync_wait(PostDao::init(database)),
                      "Schema mismatch for posts: orphaned foreign key rows; "
                      "explicit migration required");
    legacy->execSqlSync("DROP TABLE posts");
    legacy->execSqlSync(
        "CREATE TABLE posts (title TEXT NOT NULL, author_id INTEGER NOT NULL, "
        "reviewer_id INTEGER, id INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL)");
    CHECK_THROWS_WITH(drogon::sync_wait(PostDao::init(database)),
                      "Schema mismatch for posts: foreign key for author_id; "
                      "explicit migration required");
}

TEST_CASE("Base DAO generates and validates annotated SQLite schemas",
          "[users]") {
    TemporaryDirectory temporary;
    const auto path = temporary.path() / "schema.sqlite3";
    const auto database = open_test_database(path);
    std::latch start(2);
    auto user_init = std::async(std::launch::async, [&] {
        start.arrive_and_wait();
        return drogon::sync_wait(UserDao::init(database));
    });
    start.arrive_and_wait();
    const auto first_index = drogon::sync_wait(IndexedDao::init(database));
    const auto users = user_init.get();
    CHECK(drogon::sync_wait(users.find().limit(1).collect()).items.empty());
    const auto id =
        drogon::sync_wait(users.create({{"current", "hash", "demo"}}));
    const auto reopened_users = drogon::sync_wait(UserDao::init(database));
    CHECK(drogon::sync_wait(reopened_users.find_by_id(id).collect())
              ->seed_key.value == "demo");

    CHECK(
        drogon::sync_wait(first_index.find().limit(1).collect()).items.empty());
    const auto indexed = drogon::sync_wait(IndexedDao::init(database));
    const auto indexes = drogon::sync_wait(indexed.execute_sql(
        "SELECT name FROM pragma_index_list('indexed_records') WHERE origin = "
        "'c'"));
    REQUIRE(indexes.size() == 4);
    drogon::sync_wait(indexed.create({{7, "sample"}}));
    CHECK(
        drogon::sync_wait(
            indexed.find().where<&IndexedRecord::category>("sample").collect())
            .items.size() == 1);
}

TEST_CASE("Base DAO adds eligible columns transactionally and preserves "
          "removed columns",
          "[users]") {
    TemporaryDirectory temporary;
    const auto path = temporary.path() / "upgrade.sqlite3";
    const auto legacy = drogon::orm::DbClient::newSqlite3Client(
        "filename='" + path.string() + "'", 1);
    legacy->execSqlSync(
        "CREATE TABLE indexed_records (id INTEGER PRIMARY KEY "
        "NOT NULL CHECK (\"id\" IS NULL OR (typeof(\"id\") = 'integer' AND "
        "\"id\" BETWEEN -2147483648 AND 2147483647)), category TEXT NOT NULL)");
    legacy->execSqlSync("INSERT INTO indexed_records VALUES (7, 'original')");
    legacy->execSqlSync("CREATE TABLE unrelated (category TEXT)");
    const auto database = open_test_database(path);
    const auto users = drogon::sync_wait(UserDao::init(database));
    drogon::sync_wait(users.create({{"unaffected", "hash", std::nullopt}}));
    legacy->execSqlSync(
        "CREATE INDEX idx_15_indexed_records_category ON unrelated (category)");
    CHECK_THROWS_WITH(
        drogon::sync_wait(IndexedDao::init(database)),
        "Schema mismatch for indexed_records: invalid index "
        "idx_15_indexed_records_category; explicit migration required");
    CHECK(
        legacy
            ->execSqlSync("SELECT * FROM pragma_table_info('indexed_records')")
            .size() == 2);
    CHECK(drogon::sync_wait(users.count()
                                .where<&UserRecord::password_hash>("hash")
                                .collect()) == 1);
    legacy->execSqlSync("DROP INDEX idx_15_indexed_records_category");

    const auto dao = drogon::sync_wait(IndexedDao::init(database));
    const auto original = drogon::sync_wait(dao.find_by_id(7).collect());
    REQUIRE(original);
    CHECK(original->category.value == "original");
    CHECK_FALSE(original->note);
    CHECK_FALSE(original->active.value);
    CHECK(original->priority.value == 5);
    CHECK(original->ratio.value == 1.25);
    constexpr auto initial =
        detail::parse_dao_date_time("2027-04-01T12:34:56.789Z");
    CHECK(original->starts_at.value == initial);
    CHECK_FALSE(original->ends_at);
    CHECK(drogon::sync_wait(
              dao.find().where<&IndexedRecord::starts_at>(initial).collect())
              .items.size() == 1);
    auto edited = *original;
    edited.starts_at.value = initial + 1h;
    edited.ends_at = initial + 2h;
    CHECK(drogon::sync_wait(dao.update(edited)));
    const auto updated =
        drogon::sync_wait(
            dao.find().where<&IndexedRecord::ends_at>(initial + 2h).collect())
            .items;
    REQUIRE(updated.size() == 1);
    CHECK(updated.front().starts_at.value == initial + 1h);

    const auto reopened = drogon::sync_wait(IndexedDao::init(database));
    CHECK(drogon::sync_wait(
              reopened.find().where<&IndexedRecord::label>("O'Brien").collect())
              .items.size() == 1);
    drogon::sync_wait(reopened.create({{8, "new"}}));
    const auto created = drogon::sync_wait(reopened.find_by_id(8).collect());
    REQUIRE(created);
    CHECK(created->label.value.value == "O'Brien");
    CHECK(created->starts_at.value == initial);
    CHECK_FALSE(created->ends_at);

    legacy->execSqlSync(
        "ALTER TABLE indexed_records ADD COLUMN removed_field TEXT");
    legacy->execSqlSync(
        "UPDATE indexed_records SET removed_field = 'preserved' WHERE id = 7");
    CHECK_THROWS_WITH(drogon::sync_wait(IndexedDao::init(database)),
                      "Schema mismatch for indexed_records: extra column "
                      "removed_field; explicit migration required");
    CHECK(
        legacy
            ->execSqlSync(
                "SELECT removed_field FROM indexed_records WHERE id = 7")[0][0]
            .as<std::string>() == "preserved");
}

TEST_CASE("Soft deletion on an existing untimed table migrates and rolls back "
          "atomically",
          "[users]") {
    TemporaryDirectory temporary;
    const auto path = temporary.path() / "legacy.sqlite3";
    const auto legacy = drogon::orm::DbClient::newSqlite3Client(
        "filename='" + path.string() + "'", 1);
    legacy->execSqlSync(
        "CREATE TABLE users (username TEXT NOT NULL UNIQUE, password_hash TEXT "
        "NOT NULL, "
        "seed_key TEXT UNIQUE, id INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL)");
    legacy->execSqlSync("INSERT INTO users (username, password_hash) VALUES "
                        "('legacy', 'hash')");
    const auto database = open_test_database(path);
    const auto users = drogon::sync_wait(UntimedUserDao::init(database));
    const auto migrated = drogon::sync_wait(users.find_by_id(1).collect());
    REQUIRE(migrated);
    CHECK(UserDao::read_roles(*migrated) == std::vector{Role::member});
    CHECK_FALSE(migrated->deleted_at);
    CHECK_THROWS_WITH(
        run_on_event_loop(users.transaction([&](DaoTransaction& tx) {
            const auto execute =
                [](std::reference_wrapper<const DaoTransaction> tx_arg,
                   decltype(std::ref(
                       users)) users_arg) static -> drogon::Task<> {
                CHECK(co_await users_arg.get().soft_delete_by_id(tx_arg.get(),
                                                                 1));
                CHECK_FALSE(co_await users_arg.get()
                                .find_by_id(tx_arg.get(), 1)
                                .collect());
                const auto deleted = co_await users_arg.get()
                                         .find_by_id(tx_arg.get(), 1)
                                         .include_deleted()
                                         .collect();
                REQUIRE(deleted);
                CHECK(deleted->deleted_at);
                CHECK_FALSE(deleted->updated_at);
                CHECK((co_await users_arg.get()
                           .count(tx_arg.get())
                           .include_deleted()
                           .collect()) == 1);
                CHECK(co_await users_arg.get().restore_by_id(tx_arg.get(), 1));
                CHECK(co_await users_arg.get().soft_delete_by_id(tx_arg.get(),
                                                                 1));
                throw std::runtime_error("rollback soft delete");
            };
            return execute(std::ref(tx), std::ref(users));
        })),
        "rollback soft delete");
    CHECK(drogon::sync_wait(users.find_by_id(1).collect()));
}

TEST_CASE("DAO reflects plain enums and enforces their stored labels",
          "[users]") {
    TemporaryDirectory temporary;
    const auto database =
        open_test_database(temporary.path() / "status.sqlite3");
    database->client()->execSqlSync(
        "CREATE TABLE status_records "
        "(title TEXT NOT NULL, id INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL)");
    database->client()->execSqlSync(
        "INSERT INTO status_records (title) VALUES ('existing')");
    const auto dao = drogon::sync_wait(StatusDao<PostStatus>::init(database));
    auto existing = drogon::sync_wait(dao.find_by_id(1).collect());
    REQUIRE(existing);
    CHECK(existing->status.value == PostStatus::draft);
    CHECK_FALSE(existing->previous_status);
    existing->status.value = PostStatus::published;
    existing->previous_status = PostStatus::draft;
    CHECK(drogon::sync_wait(dao.update(*existing)));
    using Record = DaoRecord<StatusFields<PostStatus>>;
    CHECK(drogon::sync_wait(dao.count()
                                .where<&Record::status>(in(
                                    {PostStatus::published, PostStatus::draft}))
                                .collect()) == 1);
    CHECK(
        drogon::sync_wait(
            dao.find().where<&Record::status>(PostStatus::published).collect())
            .items.size() == 1);
    CHECK(drogon::sync_wait(
              dao.find()
                  .where<&Record::previous_status>(PostStatus::draft)
                  .collect())
              .items.size() == 1);
    const auto id = drogon::sync_wait(dao.create({{"new"}}));
    CHECK(drogon::sync_wait(dao.find_by_id(id).collect())->status.value ==
          PostStatus::draft);
    CHECK_THROWS_AS(
        drogon::sync_wait(dao.create({{"bad", static_cast<PostStatus>(99)}})),
        std::invalid_argument);
    CHECK_THROWS(drogon::sync_wait(dao.execute_sql(
        "UPDATE status_records SET status = 'bogus' WHERE id = 1")));
    CHECK_THROWS_WITH(
        drogon::sync_wait(StatusDao<ChangedStatus>::init(database)),
        "Schema mismatch for status_records: enum constraint for status; "
        "explicit migration required");
    drogon::sync_wait(dao.execute_sql("PRAGMA ignore_check_constraints = ON"));
    drogon::sync_wait(dao.execute_sql(
        "UPDATE status_records SET status = 'bogus' WHERE id = 1"));
    CHECK_THROWS_WITH(drogon::sync_wait(dao.find_by_id(1).collect()),
                      "unknown DAO enum label: bogus");
}

}
