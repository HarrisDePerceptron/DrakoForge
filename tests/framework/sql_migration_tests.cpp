#include "app/server/server.h"
#include "support/database_fixture.h"
#include "support/temporary_directory.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <format>
#include <fstream>
#include <string_view>

namespace {

using namespace APP_NAMESPACE;
using test_support::open_fixture_database;
using test_support::TemporaryDirectory;

std::vector<TableSchema> app_tables(const DatabaseBackendPtr& db) {
    std::vector<TableSchema> tables;
    for (const auto make : forge().schema().tables)
        tables.push_back(make(db));
    return tables;
}

// Exercise adoption and migration editing against a routine baseline even
// when the checked-in application has reviewed migrations pending.
struct BaselineFixture {
    std::map<std::string, std::string> sources;
    std::vector<MigrationFile> files;
    BaselineFixture() {
        auto db = test_support::open_test_database(":memory:");
        auto tables = app_tables(db);
        for (bool postgres : {false, true}) {
            TemporaryDirectory temp;
            drogon::sync_wait(generate_local_sql_migrations(
                temp.path(), {}, tables, postgres, db));
            for (auto& item :
                 std::filesystem::directory_iterator(temp.path())) {
                std::ifstream input(item.path(), std::ios::binary);
                sources[item.path().filename().string()] = {
                    std::istreambuf_iterator<char>(input), {}};
            }
        }
        for (auto& [name, contents] : sources)
            files.push_back({name, contents});
    }
};
std::span<const MigrationFile> fixture_files() {
    static const BaselineFixture baseline;
    return baseline.files;
}

bool uses_postgres(const DatabaseBackendPtr& db) {
    return db->client()->type() == drogon::orm::ClientType::PostgreSQL;
}

std::string next_file(std::span<const MigrationFile> files,
                      std::string_view suffix, unsigned offset = 1) {
    unsigned long long sequence = 0;
    for (const auto& file : files) {
        if (file.name.ends_with(".sql"))
            sequence = std::max(
                sequence, std::stoull(std::string(file.name.substr(0, 14))));
    }
    return std::format("{:014}_{}", sequence + offset, suffix);
}

MigrationResult run(const DatabaseBackendPtr& db, SqlMigrationBatch& batch,
                    const std::vector<TableSchema>& tables,
                    MigrationMode mode) {
    return drogon::sync_wait(
        prepare_database(db, tables, batch.migrations, mode, batch.policy));
}

}

TEST_CASE("SQL history preserves existing data when adopting the baseline",
          "[sql-migrations]") {
    const auto db = open_fixture_database();
    auto tables = app_tables(db);
    drogon::sync_wait(prepare_database(db, tables, {}, MigrationMode::apply));
    db->client()->execSqlSync("INSERT INTO users (username, password_hash) "
                              "VALUES ('existing', 'hash')");
    auto batch = load_sql_migrations(fixture_files(), uses_postgres(db));
    REQUIRE(run(db, batch, tables, MigrationMode::apply).database);
    const auto rows = db->client()->execSqlSync(
        "SELECT disposition FROM _drakoforge_migrations ORDER BY id");
    REQUIRE(rows.size() == batch.migrations.size());
    CHECK(rows[0][0].as<std::string>() == "baseline");
    CHECK(db->client()->execSqlSync("SELECT id FROM users").size() == 1);
    CHECK(run(db, batch, tables, MigrationMode::validate).report.current());
}

TEST_CASE("Local SQL generation emits and reuses a nullable-column migration",
          "[sql-migrations]") {
    const auto db = open_fixture_database();
    TemporaryDirectory directory;
    const auto files = fixture_files();
    for (const auto& file : files)
        std::ofstream(directory.path() / file.name) << file.contents;
    auto tables = app_tables(db);
    auto previous = load_sql_migrations(files, uses_postgres(db));
    REQUIRE(run(db, previous, tables, MigrationMode::apply).database);
    auto& table = *std::ranges::find(tables, std::string_view{"social_posts"},
                                     &TableSchema::name);
    table.columns.insert(
        table.columns.begin(),
        {"summary", ColumnType::text, true, false, false, false, {}});
    auto generate = [&] {
        return drogon::sync_wait(generate_local_sql_migrations(
            directory.path(), files, tables, uses_postgres(db), db));
    };
    const auto previous_count = previous.migrations.size();
    auto batch = generate();
    REQUIRE(batch.migrations.size() == previous_count + 1);
    CHECK_FALSE(batch.migrations.back().requires_confirmation);
    REQUIRE(run(db, batch, tables, MigrationMode::apply).database);
    CHECK(
        db->client()->execSqlSync("SELECT summary FROM social_posts").empty());
    auto repeated = generate();
    REQUIRE(repeated.migrations.size() == previous_count + 1);
    CHECK(repeated.migrations.back().checksum ==
          batch.migrations.back().checksum);
    CHECK(run(db, repeated, tables, MigrationMode::validate).report.current());
}

TEST_CASE("Backend-specific files preserve paired checksums and require a "
          "matching variant",
          "[sql-migrations]") {
    const auto embedded = fixture_files();
    std::vector<MigrationFile> files(embedded.begin(), embedded.end());
    const MigrationFile sqlite{"99999999999999_backend.sqlite.sql",
                               "SELECT 1;"};
    const MigrationFile postgres{"99999999999999_backend.postgres.sql",
                                 "SELECT 2;"};

    files.push_back(sqlite);
    CHECK_THROWS_WITH(load_sql_migrations(files, true),
                      Catch::Matchers::ContainsSubstring(
                          "No PostgreSQL SQL migration variant"));
    const auto sqlite_only = load_sql_migrations(files, false);

    files.push_back(postgres);
    const auto checksum = migration_checksum(
        migration_checksum(sqlite.name) + migration_checksum(sqlite.contents) +
        migration_checksum(postgres.name) +
        migration_checksum(postgres.contents));
    CHECK(load_sql_migrations(files, false).migrations.back().checksum ==
          checksum);
    CHECK(load_sql_migrations(files, true).migrations.back().checksum ==
          checksum);
    CHECK(sqlite_only.migrations.back().checksum != checksum);

    files[files.size() - 2] = postgres;
    files.pop_back();
    CHECK_THROWS_WITH(
        load_sql_migrations(files, false),
        Catch::Matchers::ContainsSubstring("No SQLite SQL migration variant"));
    CHECK(load_sql_migrations(files, true).migrations.back().checksum !=
          checksum);
}

TEST_CASE(
    "Reviewed SQL requires confirmation and rejects edits to applied files",
    "[sql-migrations]") {
    const auto db = open_fixture_database();
    const auto embedded = fixture_files();
    std::vector<MigrationFile> files(embedded.begin(), embedded.end());
    const auto name = next_file(embedded, "seed_reference.sql");
    files.push_back({name, "INSERT INTO users (username, password_hash) VALUES "
                           "('example; seed', 'hash');"});
    auto batch = load_sql_migrations(files, uses_postgres(db));
    const auto tables = app_tables(db);
    auto status = run(db, batch, tables, MigrationMode::status);
    REQUIRE(status.report.confirmation_required);
    CHECK_THROWS(run(db, batch, tables, MigrationMode::apply));
    CHECK_THROWS(db->client()->execSqlSync("SELECT id FROM users"));
    batch.policy.approved = status.report.pending;
    REQUIRE(run(db, batch, tables, MigrationMode::apply).database);
    CHECK(db->client()
              ->execSqlSync("SELECT username FROM users")[0][0]
              .as<std::string>() == "example; seed");

    files.back().contents =
        "INSERT INTO users (username, password_hash) VALUES ('other', 'hash');";
    auto edited = load_sql_migrations(files, uses_postgres(db));
    CHECK_THROWS_WITH(run(db, edited, tables, MigrationMode::apply),
                      Catch::Matchers::ContainsSubstring("checksum mismatch"));
}

TEST_CASE("A failing reviewed SQL batch rolls back statements and history",
          "[sql-migrations]") {
    const auto db = open_fixture_database();
    const auto embedded = fixture_files();
    std::vector<MigrationFile> files(embedded.begin(), embedded.end());
    const auto name = next_file(embedded, "failed.sql");
    files.push_back({name, "INSERT INTO users (username, password_hash) VALUES "
                           "('before failure', 'hash');"
                           "INSERT INTO users (username, password_hash) VALUES "
                           "('before failure', 'hash');"});
    auto batch = load_sql_migrations(files, uses_postgres(db));
    auto tables = app_tables(db);
    batch.policy.approved =
        run(db, batch, tables, MigrationMode::status).report.pending;
    CHECK_THROWS_WITH(run(db, batch, tables, MigrationMode::apply),
                      Catch::Matchers::ContainsSubstring("_failed"));
    CHECK_THROWS(
        db->client()->execSqlSync("SELECT id FROM _drakoforge_migrations"));
    CHECK_THROWS(db->client()->execSqlSync("SELECT id FROM users"));
    CHECK_THROWS(db->client()->execSqlSync(
        "SELECT filename FROM _drakoforge_migration_files"));
}

TEST_CASE("SQL history replays an optional addition before a later rename",
          "[sql-migrations]") {
    const auto db = open_fixture_database();
    const auto embedded = fixture_files();
    std::vector<MigrationFile> files(embedded.begin(), embedded.end());
    const auto add = next_file(embedded, "add_summary.sql");
    const auto rename = next_file(embedded, "rename_summary.sql", 2);
    files.push_back(
        {add, R"(ALTER TABLE "social_posts" ADD COLUMN "summary" TEXT;)"});
    files.push_back(
        {rename,
         R"(ALTER TABLE "social_posts" RENAME COLUMN "summary" TO "excerpt";)"});
    auto batch = load_sql_migrations(files, uses_postgres(db));
    auto tables = app_tables(db);
    auto& table = *std::ranges::find(tables, std::string_view{"social_posts"},
                                     &TableSchema::name);
    table.columns.insert(
        table.columns.begin(),
        {"excerpt", ColumnType::text, true, false, false, false, {}});
    batch.policy.approved =
        run(db, batch, tables, MigrationMode::status).report.pending;
    REQUIRE(run(db, batch, tables, MigrationMode::apply).database);
    CHECK(
        db->client()->execSqlSync("SELECT excerpt FROM social_posts").empty());
    CHECK(db->client()
              ->execSqlSync("SELECT id FROM _drakoforge_migrations")
              .size() == batch.migrations.size());
}

TEST_CASE("A reviewed SQLite rebuild SQL script keeps child rows valid",
          "[sql-migrations]") {
    const auto db = test_support::open_test_database(":memory:");
    const auto embedded = fixture_files();
    std::vector<MigrationFile> files(embedded.begin(), embedded.end());
    const auto sqlite = next_file(embedded, "copy_parent.sqlite.rebuild.sql");
    const auto pg = next_file(embedded, "copy_parent.postgres.sql");
    files.push_back({sqlite,
                     "CREATE TABLE parent (id INTEGER PRIMARY KEY);"
                     "CREATE TABLE child (parent_id INTEGER REFERENCES "
                     "parent(id) ON DELETE RESTRICT);"
                     "INSERT INTO parent VALUES (5);"
                     "INSERT INTO child VALUES (5);"
                     "CREATE TABLE replacement (id INTEGER PRIMARY KEY);"
                     "INSERT INTO replacement SELECT id FROM parent;"
                     "DROP TABLE parent;"
                     "ALTER TABLE replacement RENAME TO parent;"});
    files.push_back({pg, "SELECT 1;"});
    auto batch = load_sql_migrations(files, false);
    REQUIRE(batch.migrations.back().rebuild_sqlite);
    auto tables = app_tables(db);
    batch.policy.approved =
        run(db, batch, tables, MigrationMode::status).report.pending;
    REQUIRE(run(db, batch, tables, MigrationMode::apply).database);
    CHECK(db->client()
              ->execSqlSync("SELECT parent_id FROM child")[0][0]
              .as<int>() == 5);
    CHECK(db->client()->execSqlSync("PRAGMA foreign_keys")[0][0].as<int>() ==
          1);
    CHECK(db->client()->execSqlSync("PRAGMA foreign_key_check").empty());
}

TEST_CASE("An empty checkout generates a complete SQL baseline once",
          "[sql-migrations]") {
    const auto db = open_fixture_database();
    TemporaryDirectory directory;
    const auto source = directory.path() / "migrations";
    const auto tables = app_tables(db);
    const bool postgres = uses_postgres(db);
    auto batch = drogon::sync_wait(
        generate_local_sql_migrations(source, {}, tables, postgres, db));
    REQUIRE(batch.migrations.size() == 1);
    CHECK_FALSE(batch.migrations[0].requires_confirmation);
    CHECK(std::filesystem::exists(
              source / "00000000000000_baseline.sqlite.sql") == !postgres);
    CHECK(std::filesystem::exists(
              source / "00000000000000_baseline.postgres.sql") == postgres);
    CHECK(std::filesystem::exists(source / "baseline.sqlite.schema") ==
          !postgres);
    CHECK(std::filesystem::exists(source / "baseline.postgres.schema") ==
          postgres);
    REQUIRE(run(db, batch, tables, MigrationMode::apply).database);
    const auto stored = db->client()->execSqlSync(
        "SELECT filename,checksum FROM _drakoforge_migration_files");
    REQUIRE(stored.size() == 2);
    for (const auto& row : stored) {
        std::ifstream input(source / row[0].as<std::string>(),
                            std::ios::binary);
        REQUIRE(input.good());
        const std::string bytes(std::istreambuf_iterator<char>(input), {});
        CHECK(migration_checksum(bytes) == row[1].as<std::string>());
    }
    auto repeated = drogon::sync_wait(
        generate_local_sql_migrations(source, {}, tables, postgres, db));
    REQUIRE(repeated.migrations.size() == 1);
    CHECK(repeated.migrations[0].checksum == batch.migrations[0].checksum);
    CHECK(run(db, repeated, tables, MigrationMode::validate).report.current());
}

TEST_CASE("Missing SQL assets cannot silently update an existing database",
          "[sql-migrations]") {
    TemporaryDirectory directory;
    const auto path = directory.path() / "older.sqlite3";
    const auto source = directory.path() / "migrations";
    auto db = test_support::open_test_database(path);
    const auto tables = app_tables(db);
    drogon::sync_wait(prepare_database(db, tables, {}, MigrationMode::apply));
    auto schema = forge().schema();
    schema.files = {};
    REQUIRE(schema.uses_sql());
    CHECK_THROWS_WITH(drogon::sync_wait(prepare_managed_database(
                          {path, {}}, schema, MigrationMode::apply, source)),
                      Catch::Matchers::ContainsSubstring(
                          "baseline is missing for an existing database"));
    CHECK_FALSE(std::filesystem::exists(source));
    CHECK(db->client()
              ->execSqlSync("SELECT id FROM _drakoforge_migrations")
              .empty());
    CHECK_THROWS_WITH(
        drogon::sync_wait(
            prepare_managed_database({path, {}}, schema, MigrationMode::apply)),
        Catch::Matchers::ContainsSubstring("baseline is missing"));
}

TEST_CASE(
    "SQLite adopts matching routine migrations without changing stored rows",
    "[sql-migrations]") {
    const auto db = test_support::open_test_database(":memory:");
    const auto tables = app_tables(db);
    drogon::sync_wait(prepare_database(db, tables, {}, MigrationMode::apply));
    db->client()->execSqlSync("INSERT INTO users (username, password_hash) "
                              "VALUES ('existing', 'hash')");
    db->client()->execSqlSync(
        "INSERT INTO todo_lists (owner_id, title) VALUES (1, 'keep')");
    auto batch = load_sql_migrations(fixture_files(), false);
    drogon::sync_wait(reconcile_local_sql_history(batch, tables));
    SECTION("Matching legacy schema") {
        REQUIRE(run(db, batch, tables, MigrationMode::apply).database);
        const auto recorded = db->client()->execSqlSync(
            "SELECT checksum FROM _drakoforge_migrations ORDER BY id");
        REQUIRE(recorded.size() == batch.migrations.size());
        for (std::size_t i = 0; i < recorded.size(); ++i)
            CHECK(recorded[i][0].as<std::string>() ==
                  batch.migrations[i].checksum);
    }
    SECTION("Legacy schema has drifted") {
        db->client()->execSqlSync(
            "ALTER TABLE todo_lists ADD COLUMN unexpected TEXT");
        CHECK_THROWS_WITH(run(db, batch, tables, MigrationMode::apply),
                          Catch::Matchers::ContainsSubstring(
                              "unexpected database schema drift"));
        CHECK(db->client()
                  ->execSqlSync("SELECT id FROM _drakoforge_migrations")
                  .empty());
    }
    CHECK(db->client()
              ->execSqlSync("SELECT title FROM todo_lists")[0][0]
              .as<std::string>() == "keep");
}
