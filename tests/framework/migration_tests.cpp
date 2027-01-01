#include "framework/db/base_dao.h"
#include "support/database_fixture.h"
#include "support/temporary_directory.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <array>
#include <future>

namespace {

using namespace APP_NAMESPACE;
using test_support::open_fixture_database;
using test_support::open_test_database;
using test_support::TemporaryDirectory;

}

namespace APP_NAMESPACE::migration_test_records {

struct OriginalFields {
    static constexpr std::string_view table_name = "migration_posts";
    std::string title;
};

struct OptionalFields {
    static constexpr auto table_name = OriginalFields::table_name;
    std::string title;
    std::optional<std::string> summary;
};

struct RenamedFields {
    static constexpr auto table_name = OriginalFields::table_name;
    std::string title;
    std::optional<std::string> excerpt;
};

struct RequiredFields {
    static constexpr auto table_name = OriginalFields::table_name;
    std::string title;
    std::string excerpt;
};

struct NumericFields {
    static constexpr auto table_name = OriginalFields::table_name;
    std::int64_t title{};
};

struct CommentFields {
    static constexpr std::string_view table_name = "migration_comments";
    RequiredForeign<DaoRecord<OriginalFields>> post_id;
    std::string content;
};

}

namespace {

using namespace APP_NAMESPACE::migration_test_records;

template <typename Fields> using PostDao = BaseDao<DaoRecord<Fields>>;
using CommentDao = BaseDao<DaoRecord<CommentFields>>;

template <typename Fields>
MigrationResult prepare(const DatabaseBackendPtr& database,
                        std::span<const Migration> migrations = {},
                        MigrationMode mode = MigrationMode::apply) {
    std::vector<TableSchema> schemas{PostDao<Fields>::schema(database),
                                     CommentDao::schema(database)};
    return drogon::sync_wait(
        prepare_database(database, std::move(schemas), migrations, mode));
}

const std::array rename_summary{
    Migration{"001_rename_summary",
              [](MigrationContext& db) -> drogon::Task<> {
                  co_await db.ensure_nullable_column(
                      "migration_posts", "summary", ColumnType::text);
                  co_await db.rename_column("migration_posts", "summary",
                                            "excerpt");
              }},
};

}

TEST_CASE(
    "Managed schema adopts tables and automatically adds an optional field",
    "[migrations]") {
    const auto database = open_fixture_database();
    const auto existing =
        drogon::sync_wait(PostDao<OriginalFields>::init(database));
    const auto id = drogon::sync_wait(existing.create({{"first post"}}));
    const auto baseline = prepare<OriginalFields>(database);
    REQUIRE(baseline.database);
    const auto status =
        prepare<OptionalFields>(database, {}, MigrationMode::status);
    CHECK_FALSE(status.report.current());
    CHECK(status.report.issues.empty());
    CHECK_THROWS(
        prepare<OptionalFields>(database, {}, MigrationMode::validate));

    const auto prepared = prepare<OptionalFields>(database);
    REQUIRE(prepared.database);
    const auto posts =
        drogon::sync_wait(PostDao<OptionalFields>::init(*prepared.database));
    const auto original = drogon::sync_wait(posts.find_by_id(id).collect());
    REQUIRE(original);
    CHECK(original->title == "first post");
    CHECK_FALSE(original->summary);
    CHECK(prepare<OptionalFields>(database).report.current());
    CHECK(prepare<OptionalFields>(database, {}, MigrationMode::validate)
              .report.current());
    CHECK_THROWS(
        drogon::sync_wait(PostDao<OriginalFields>::init(*prepared.database)));
}

TEST_CASE("Managed renames preserve values and work when an additive release "
          "is skipped",
          "[migrations]") {
    const auto database = open_fixture_database();
    prepare<OriginalFields>(database);
    const auto& client = database->client();
    client->execSqlSync("INSERT INTO migration_posts (title) VALUES ('first')");
    bool has_summary = false;
    SECTION("The optional field has data") {
        has_summary = true;
        prepare<OptionalFields>(database);
        client->execSqlSync("UPDATE migration_posts SET summary = 'keep me'");
    }
    SECTION("The optional-field release was skipped") {}
    const auto upgraded = prepare<RenamedFields>(database, rename_summary);
    REQUIRE(upgraded.database);
    const auto fields =
        client->execSqlSync("SELECT title, excerpt FROM migration_posts");
    CHECK(fields[0][0].as<std::string>() == "first");
    if (has_summary)
        CHECK(fields[0][1].as<std::string>() == "keep me");
    else
        CHECK(fields[0][1].isNull());
    CHECK(prepare<RenamedFields>(database, rename_summary).report.current());
    CHECK_THROWS(prepare<OriginalFields>(database));
}

TEST_CASE(
    "Column renames validate immediately and own identifiers until awaited",
    "[migrations]") {
    const auto database = open_fixture_database();
    prepare<OptionalFields>(database);
    const std::array migrations{
        Migration{
            .id = "001_deferred_rename",
            .apply = [](MigrationContext& db) -> drogon::Task<> {
                try {
                    static_cast<void>(
                        db.rename_column("migration_posts", "", "excerpt"));
                    throw std::logic_error("Accepted an empty column name");
                } catch (const std::invalid_argument&) {
                }
                std::string source = "summary";
                auto rename = db.rename_column(
                    std::string{"migration_posts"}, source,
                    std::string_view{"excerpt_extra"}.substr(0, 7));
                source[0] = 'x';
                co_await db.execute("SELECT summary FROM migration_posts");
                co_await rename;
            },
            .checksum = {}},
    };
    REQUIRE(prepare<RenamedFields>(database, migrations).database);
    CHECK_NOTHROW(
        database->client()->execSqlSync("SELECT excerpt FROM migration_posts"));
}

TEST_CASE("Fresh databases record historical upgrades as covered",
          "[migrations]") {
    const auto database = open_fixture_database();
    REQUIRE(prepare<RenamedFields>(database, rename_summary).database);
    const auto rows = database->client()->execSqlSync(
        "SELECT disposition FROM _drakoforge_migrations WHERE id = "
        "'001_rename_summary'");
    REQUIRE(rows.size() == 1);
    CHECK(rows[0][0].as<std::string>() == "baseline");
    CHECK(prepare<RenamedFields>(database, rename_summary).report.current());
}

TEST_CASE("An unsuccessful managed batch rolls back schema, rows and migration "
          "history",
          "[migrations]") {
    const auto database = open_fixture_database();
    prepare<OriginalFields>(database);
    const auto& client = database->client();
    client->execSqlSync(
        "INSERT INTO migration_posts (title) VALUES ('first'), ('first')");
    const std::array migrations{
        rename_summary.front(),
        Migration{"002_backfill",
                  [](MigrationContext& db) -> drogon::Task<> {
                      co_await db.execute(
                          "UPDATE migration_posts SET excerpt = 'filled'");
                      co_await db.execute("CREATE UNIQUE INDEX migration_title "
                                          "ON migration_posts(title)");
                  }},
    };
    CHECK_THROWS_WITH(prepare<RenamedFields>(database, migrations),
                      Catch::Matchers::ContainsSubstring("002_backfill"));
    CHECK(prepare<OriginalFields>(database, {}, MigrationMode::validate)
              .report.current());
    CHECK(client->execSqlSync("SELECT id FROM _drakoforge_migrations").empty());
    CHECK(client->execSqlSync("SELECT title FROM migration_posts").size() == 2);
    client->execSqlSync(
        "UPDATE migration_posts SET title = 'second' WHERE id = 2");
    CHECK(prepare<RenamedFields>(database, rename_summary).database);
}

TEST_CASE("Making a field required preserves dependents and generated ID state",
          "[migrations]") {
    const auto database = open_fixture_database();
    prepare<RenamedFields>(database);
    const auto& client = database->client();
    client->execSqlSync(
        "INSERT INTO migration_posts (title) VALUES ('first'), ('removed')");
    client->execSqlSync("DELETE FROM migration_posts WHERE id = 2");
    client->execSqlSync("INSERT INTO migration_comments (post_id, content) "
                        "VALUES (1, 'child')");
    const std::array migrations{
        Migration{"001_require_excerpt",
                  [](MigrationContext& db) -> drogon::Task<> {
                      co_await db.execute("CREATE INDEX migration_post_title "
                                          "ON migration_posts(title)");
                      co_await db.execute(
                          "CREATE VIEW migration_post_titles AS SELECT title "
                          "FROM migration_posts");
                      co_await db.execute(
                          "UPDATE migration_posts SET excerpt = 'filled'");
                      co_await db.set_not_null("migration_posts", "excerpt");
                  },
                  true},
    };
    REQUIRE(prepare<RequiredFields>(database, migrations).database);
    CHECK(client->execSqlSync("SELECT title FROM migration_post_titles")[0][0]
              .as<std::string>() == "first");
    CHECK(client
              ->execSqlSync(
                  "SELECT content FROM migration_comments WHERE post_id = 1")
              .size() == 1);
    const auto rows = client->execSqlSync(
        "INSERT INTO migration_posts (title, excerpt) VALUES ('new', 'value') "
        "RETURNING id");
    REQUIRE(rows.size() == 1);
    CHECK(rows[0][0].as<int>() == 3);
    CHECK_THROWS(client->execSqlSync(
        "INSERT INTO migration_posts (title) VALUES ('invalid')"));
    CHECK(prepare<RequiredFields>(database, migrations, MigrationMode::validate)
              .report.current());
}

TEST_CASE("Managed validation detects live schema drift without repairing it",
          "[migrations]") {
    const auto database = open_fixture_database();
    prepare<OriginalFields>(database);
    database->client()->execSqlSync(
        "ALTER TABLE migration_posts ADD COLUMN manual TEXT");
    const auto status =
        prepare<OriginalFields>(database, {}, MigrationMode::status);
    REQUIRE(status.report.issues.size() == 1);
    CHECK_THAT(status.report.issues.front(),
               Catch::Matchers::ContainsSubstring("schema drift"));
    CHECK_THROWS(prepare<OriginalFields>(database));
    CHECK_NOTHROW(
        database->client()->execSqlSync("SELECT manual FROM migration_posts"));
}

TEST_CASE("Concurrent SQLite migrators run each upgrade once", "[migrations]") {
    TemporaryDirectory directory;
    const auto path = directory.path() / "migrations.sqlite3";
    const auto first = open_test_database(path);
    const auto second = open_test_database(path);
    prepare<OriginalFields>(first);
    auto run = [](DatabaseBackendPtr database) {
        return prepare<RenamedFields>(database, rename_summary);
    };
    auto one = std::async(std::launch::async, run, first);
    auto two = std::async(std::launch::async, run, second);
    CHECK(one.get().database);
    CHECK(two.get().database);
    const auto rows =
        first->client()->execSqlSync("SELECT id FROM _drakoforge_migrations");
    CHECK(rows.size() == 1);
}

TEST_CASE(
    "SQLite rejects an orphan created in a rebuild batch and rolls it back",
    "[migrations]") {
    const auto database = open_test_database(":memory:");
    prepare<RenamedFields>(database);
    const auto& client = database->client();
    client->execSqlSync("INSERT INTO migration_posts(title, excerpt) VALUES "
                        "('hello', 'world')");
    const std::array migrations{
        Migration{"001_require_excerpt",
                  [](MigrationContext& db) -> drogon::Task<> {
                      co_await db.set_not_null("migration_posts", "excerpt");
                      co_await db.execute(
                          "INSERT INTO migration_comments(post_id, content) "
                          "VALUES (999, 'orphan')");
                  },
                  true},
    };
    CHECK_THROWS_WITH(prepare<RequiredFields>(database, migrations),
                      Catch::Matchers::ContainsSubstring("foreign key"));
    CHECK(prepare<RenamedFields>(database, {}, MigrationMode::validate)
              .report.current());
    CHECK(client->execSqlSync("SELECT id FROM migration_comments").empty());
    CHECK(client->execSqlSync("PRAGMA foreign_keys")[0][0].as<int>() == 1);
}

TEST_CASE(
    "PostgreSQL serializes managed upgrades and validates with a serving role",
    "[migrations][postgres]") {
    const auto* connection = std::getenv("TEST_POSTGRES_CONNECTION");
    if (!connection || !*connection)
        SKIP("Requires a disposable PostgreSQL database");

    const auto first = open_fixture_database();
    const auto& client = first->client();
    const auto schema =
        client->execSqlSync("SELECT current_schema()")[0][0].as<std::string>();
    const auto second = drogon::sync_wait(open_postgres_database(
        std::string(connection) + " options='-c search_path=" + schema + "'"));
    prepare<OriginalFields>(first);
    auto run = [](DatabaseBackendPtr database) {
        return prepare<RenamedFields>(database, rename_summary);
    };
    auto one = std::async(std::launch::async, run, first);
    auto two = std::async(std::launch::async, run, second);
    CHECK(one.get().database);
    CHECK(two.get().database);
    CHECK(client->execSqlSync("SELECT id FROM _drakoforge_migrations").size() ==
          1);

    const auto can_create_role =
        client->execSqlSync("SELECT rolcreaterole OR rolsuper FROM pg_roles "
                            "WHERE rolname = current_user");
    if (!can_create_role[0][0].as<bool>())
        SKIP("Requires a PostgreSQL test role that can create serving roles");
    const auto role = detail::quote_identifier(schema + "_serve");
    const auto qualified_schema = detail::quote_identifier(schema);
    client->execSqlSync("CREATE ROLE " + role);
    try {
        client->execSqlSync("GRANT " + role + " TO CURRENT_USER");
        client->execSqlSync("GRANT USAGE ON SCHEMA " + qualified_schema +
                            " TO " + role);
        client->execSqlSync("GRANT SELECT ON ALL TABLES IN SCHEMA " +
                            qualified_schema + " TO " + role);
        client->execSqlSync("SET ROLE " + role);
        CHECK_FALSE(
            client
                ->execSqlSync(
                    "SELECT has_schema_privilege(current_schema(), 'CREATE')")
                    [0][0]
                .as<bool>());
        CHECK(prepare<RenamedFields>(first, rename_summary,
                                     MigrationMode::validate)
                  .report.current());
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

TEST_CASE("SQLite rebuild rejects values with the wrong storage type",
          "[migrations]") {
    const auto database = open_test_database(":memory:");
    prepare<OriginalFields>(database);
    const auto& client = database->client();
    client->execSqlSync(
        "INSERT INTO migration_posts(title) VALUES ('not a number')");
    const std::array migrations{
        Migration{
            "001_convert_title",
            [](MigrationContext& db) -> drogon::Task<> {
                co_await db.rebuild_sqlite_table(
                    "migration_posts",
                    R"("title" INTEGER NOT NULL, "id" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, )"
                    R"("deleted_at" DATETIME, "created_at" DATETIME, "updated_at" DATETIME)");
            },
            true},
    };
    CHECK_THROWS_WITH(prepare<NumericFields>(database, migrations),
                      Catch::Matchers::ContainsSubstring(
                          "invalid SQLite value for migration_posts.title"));
    CHECK(client->execSqlSync("SELECT title FROM migration_posts")[0][0]
              .as<std::string>() == "not a number");
    client->execSqlSync("UPDATE migration_posts SET title = '17'");
    CHECK(prepare<NumericFields>(database, migrations).database);
    CHECK(client->execSqlSync("SELECT typeof(title) FROM migration_posts")[0][0]
              .as<std::string>() == "integer");
}

TEST_CASE("A missing last migration entry blocks replay against a newer schema",
          "[migrations]") {
    const auto database = open_fixture_database();
    REQUIRE(prepare<RenamedFields>(database, rename_summary).database);
    database->client()->execSqlSync(
        "DELETE FROM _drakoforge_migrations WHERE id = '001_rename_summary'");
    CHECK_THROWS_WITH(
        prepare<RenamedFields>(database, rename_summary),
        Catch::Matchers::ContainsSubstring("accepted schema revision"));
}
