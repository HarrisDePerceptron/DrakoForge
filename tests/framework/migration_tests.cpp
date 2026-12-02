#include "app/dao/app_schema.h"
#include "framework/db/base_dao.h"
#include "support/database_fixture.h"
#include "support/temporary_directory.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <fstream>
#include <future>

namespace APP_NAMESPACE::test_support {

struct MigrationPostFields {
    static constexpr std::string_view table_name = "migration_posts";
    std::string text;
};

using MigrationPostDao = BaseDao<DaoRecord<MigrationPostFields>>;

}

namespace {

using namespace APP_NAMESPACE;
using test_support::MigrationPostDao;
using test_support::TemporaryDirectory;
namespace fs = std::filesystem;

TEST_CASE("Committed migrations replay against the application schema",
          "[migrations]") {
    const auto database = test_support::open_fixture_database();
    const auto directory = fs::current_path() / "migrations";
    check_migrations(directory, app_schema());
    CHECK_FALSE(
        drogon::sync_wait(run_migrations(database, directory, app_schema(),
                                         MigrationAction::apply))
            .empty());
    CHECK_FALSE(
        drogon::sync_wait(run_migrations(database, directory, app_schema(),
                                         MigrationAction::verify))
            .empty());
}

struct UpgradeRelease {
    TemporaryDirectory directory;
    SchemaSnapshot schema{MigrationPostDao::describe_table()};

    UpgradeRelease() {
        generate_migration(directory.path(), "initial", schema, false);
    }

    std::vector<std::string> run(const DatabaseBackendPtr& db,
                                 MigrationAction action) const {
        return drogon::sync_wait(
            run_migrations(db, directory.path(), schema, action));
    }

    fs::path add_subtitle() {
        auto& posts =
            *std::ranges::find(schema, "migration_posts", &TableSchema::name);
        posts.columns.push_back(
            {"subtitle", ColumnType::text, true, false, false, false, {}});
        return generate_migration(directory.path(), "add_post_subtitle", schema,
                                  false)
            .value();
    }
};

TEST_CASE("Versioned upgrades preserve rows and match a fresh install",
          "[migrations]") {
    UpgradeRelease release;
    const auto upgraded = test_support::open_fixture_database();
    CHECK(release.run(upgraded, MigrationAction::apply).size() == 1);
    const auto posts = drogon::sync_wait(MigrationPostDao::init(upgraded));
    drogon::sync_wait(posts.create({{"existing"}}));
    const auto migration = release.add_subtitle();
    REQUIRE(fs::is_regular_file(migration / "sqlite.sql"));
    check_migrations(release.directory.path(), release.schema);
    CHECK_THROWS(release.run(upgraded, MigrationAction::verify));
    CHECK(release.run(upgraded, MigrationAction::apply).size() == 1);
    const auto rows = upgraded->client()->execSqlSync(
        "SELECT text, subtitle FROM migration_posts");
    REQUIRE(rows.size() == 1);
    CHECK(rows[0][0].as<std::string>() == "existing");
    CHECK(rows[0][1].isNull());
    CHECK(release.run(upgraded, MigrationAction::verify).size() == 2);
    CHECK(release.run(upgraded, MigrationAction::apply).empty());

    const auto fresh = test_support::open_fixture_database();
    CHECK(release.run(fresh, MigrationAction::apply).size() == 2);
    CHECK(fresh->client()
              ->execSqlSync("SELECT subtitle FROM migration_posts")
              .empty());

    std::ofstream(migration / "sqlite.sql", std::ios::app) << "-- edited\n";
    CHECK_THROWS(release.run(upgraded, MigrationAction::verify));
}

TEST_CASE("A manual rename preserves persisted values", "[migrations]") {
    UpgradeRelease release;
    const auto database = test_support::open_fixture_database();
    release.add_subtitle();
    release.run(database, MigrationAction::apply);
    database->client()->execSqlSync("INSERT INTO migration_posts (text, "
                                    "subtitle) VALUES ('title', 'keep this')");

    auto& posts = *std::ranges::find(release.schema, "migration_posts",
                                     &TableSchema::name);
    std::ranges::find(posts.columns, "subtitle", &DatabaseColumn::name)->name =
        "summary";
    const auto migration =
        generate_migration(release.directory.path(), "rename_subtitle",
                           release.schema, true)
            .value();
    for (const auto* script : {"sqlite.sql", "postgres.sql"}) {
        std::ofstream(migration / script)
            << "ALTER TABLE migration_posts RENAME COLUMN subtitle TO "
               "summary;\n";
    }
    CHECK(release.run(database, MigrationAction::apply).size() == 1);
    CHECK(database->client()
              ->execSqlSync("SELECT summary FROM migration_posts")[0][0]
              .as<std::string>() == "keep this");
}

TEST_CASE("A migration that fails schema validation rolls back SQL and history",
          "[migrations]") {
    UpgradeRelease release;
    const auto database = test_support::open_fixture_database();
    release.run(database, MigrationAction::apply);
    const auto migration = release.add_subtitle();
    for (const auto* script : {"sqlite.sql", "postgres.sql"}) {
        std::ofstream(migration / script)
            << "ALTER TABLE migration_posts ADD COLUMN wrong_name TEXT;\n";
    }

    CHECK_THROWS(release.run(database, MigrationAction::apply));
    CHECK_THROWS(database->client()->execSqlSync(
        "SELECT wrong_name FROM migration_posts"));
    const auto history = database->client()->execSqlSync(
        "SELECT version FROM _drakoforge_migrations");
    REQUIRE(history.size() == 1);
    CHECK(history[0][0].as<int>() == 1);
}

TEST_CASE("Baselining requires an exact managed schema", "[migrations]") {
    UpgradeRelease release;
    const auto database = test_support::open_fixture_database();
    for (const auto& table : release.schema)
        drogon::sync_wait(database->provision_table(table));
    CHECK_THROWS(release.run(database, MigrationAction::apply));
    database->client()->execSqlSync(
        "ALTER TABLE migration_posts ADD COLUMN drift TEXT");
    CHECK_THROWS(release.run(database, MigrationAction::baseline));
    CHECK_THROWS(database->client()->execSqlSync(
        "SELECT * FROM _drakoforge_migrations"));
    database->client()->execSqlSync(
        "ALTER TABLE migration_posts DROP COLUMN drift");
    CHECK(release.run(database, MigrationAction::baseline).size() == 1);
    CHECK(release.run(database, MigrationAction::apply).empty());
}

TEST_CASE("Concurrent migration runners apply each version once",
          "[migrations]") {
    UpgradeRelease release;
    release.add_subtitle();
    TemporaryDirectory directory;
    const auto path = directory.path() / "concurrent.sqlite3";
    const auto first = test_support::open_fixture_database(path);
    DatabaseBackendPtr second;
    if (const auto* connection = std::getenv("TEST_POSTGRES_CONNECTION");
        connection && *connection) {
        const auto schema = first->client()
                                ->execSqlSync("SELECT current_schema()")[0][0]
                                .as<std::string>();
        second = drogon::sync_wait(
            open_postgres_database(std::string(connection) +
                                   " options='-c search_path=" + schema + "'"));
    } else {
        second = test_support::open_test_database(path);
    }
    auto other = std::async(std::launch::async, [&] {
        return release.run(second, MigrationAction::apply).size();
    });
    CHECK(release.run(first, MigrationAction::apply).size() + other.get() == 2);
    CHECK(release.run(first, MigrationAction::verify).size() == 2);
}

TEST_CASE("DAO initialization validates missing tables without provisioning",
          "[migrations]") {
    const auto database = test_support::open_fixture_database();
    CHECK_THROWS(drogon::sync_wait(MigrationPostDao::init(database)));
    CHECK_THROWS(
        database->client()->execSqlSync("SELECT * FROM migration_posts"));
}

TEST_CASE(
    "Schema generation ignores member ordering and requires explicit removals",
    "[migrations]") {
    UpgradeRelease release;
    std::ranges::reverse(release.schema);
    for (auto& table : release.schema)
        std::ranges::reverse(table.columns);
    CHECK_FALSE(generate_migration(release.directory.path(), "reorder",
                                   release.schema, false));
    release.schema.pop_back();
    CHECK_THROWS(generate_migration(release.directory.path(), "remove_table",
                                    release.schema, false));
    CHECK_FALSE(fs::exists(release.directory.path() / "0002_remove_table"));
    CHECK(generate_migration(release.directory.path(), "remove_table",
                             release.schema, true));
    CHECK_THROWS(check_migrations(release.directory.path(), release.schema));
}

}
