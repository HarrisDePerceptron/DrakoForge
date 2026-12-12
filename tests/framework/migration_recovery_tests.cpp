#include "app/server/server.h"
#include "framework/db/migration_files.h"
#include "support/database_fixture.h"
#include "support/temporary_directory.h"
#include <catch2/catch_test_macros.hpp>
#include <fstream>

namespace {
using namespace APP_NAMESPACE;
namespace fs = std::filesystem;
using Options = detail::RecoveryOptions;
using Action = Options::Action;

std::string read_bytes(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    REQUIRE(file.good());
    return {std::istreambuf_iterator<char>(file), {}};
}

TEST_CASE(
    "Applied files recover byte for byte without replaying application SQL",
    "[sql-migrations][recovery]") {
    test_support::TemporaryDirectory temp;
    const auto root = fs::canonical(temp.path());
    const DatabaseTarget target{root / "app.db", {}};
    const auto dir = root / "src/app/migrations";
    auto schema = forge().schema();
    schema.files = {};
    auto apply = [&] {
        return drogon::sync_wait(prepare_managed_database(
            target, schema, MigrationMode::apply, dir));
    };
    REQUIRE(apply().database);
    const std::string id = "00000000000001_seed";
    const std::string sql =
        "-- café  \r\nINSERT INTO users(username,password_hash) VALUES "
        "('keep','hash');\r\n";
    const auto seed = dir / (id + ".sqlite.sql");
    std::ofstream(seed, std::ios::binary) << sql;
    std::ofstream(dir / (id + ".postgres.sql")) << "SELECT 2;";
    auto db = test_support::open_test_database(target.sqlite_path);
    std::vector<TableSchema> tables;
    for (auto make : schema.tables)
        tables.push_back(make(db));
    auto batch = drogon::sync_wait(
        generate_local_sql_migrations(dir, {}, tables, false, db));
    auto run = [&](MigrationMode mode) {
        return drogon::sync_wait(
            prepare_database(db, tables, batch.migrations, mode, batch.policy));
    };
    batch.policy.approved = run(MigrationMode::status).report.pending;
    REQUIRE(run(MigrationMode::apply).database);
    batch.policy.approved.reset();
    const auto query = [&](const std::string& statement) {
        return db->client()->execSqlSync(statement);
    };
    CHECK(query("SELECT * FROM _drakoforge_migration_files").size() == 4);
    fs::rename(dir, root / "original");
    CHECK_THROWS(apply());
    Options options{Action::restore};
    auto recover = [&] { return detail::recover_files(target, root, options); };
    options.dry = true;
    REQUIRE(recover() == 0);
    CHECK_FALSE(fs::exists(dir));
    options.dry = false;
    REQUIRE(recover() == 0);
    for (const auto& entry : fs::directory_iterator(root / "original"))
        CHECK(read_bytes(entry.path()) ==
              read_bytes(dir / entry.path().filename()));
    CHECK(apply().report.current());
    CHECK(query("SELECT * FROM users").size() == 1);
    CHECK(query("SELECT * FROM _drakoforge_migrations").size() == 2);
    CHECK(query("SELECT * FROM _drakoforge_migration_files").size() == 4);
    SECTION("Malformed edits are detected and preserved until explicitly "
            "replaced") {
        std::ofstream(seed) << "BROKEN";
        std::ofstream(dir / "00000000000002_pending.sql") << "draft";
        options.selector = id;
        options.action = Action::diff;
        CHECK(recover() == 1);
        options.action = Action::restore;
        CHECK(recover() == 1);
        CHECK(read_bytes(seed) == "BROKEN");
        options.force = options.yes = true;
        REQUIRE(recover() == 0);
        CHECK(read_bytes(seed) == sql);
        CHECK(read_bytes(dir / "00000000000002_pending.sql") == "draft");
    }
    SECTION("Corrupt storage prevents any publication") {
        query("UPDATE _drakoforge_migration_files SET contents=X'FF' WHERE "
              "filename LIKE '%.schema'");
        options.output = (root / "export").string();
        CHECK_THROWS(recover());
        CHECK_FALSE(fs::exists(options.output));
        CHECK_THROWS(run(MigrationMode::validate));
    }
    SECTION("Recovery never follows a symlink") {
        fs::remove(seed);
        fs::create_symlink(root / "original" / seed.filename(), seed);
        options.force = options.yes = true;
        CHECK_THROWS(recover());
    }
    SECTION("Legacy SQL backfill excludes unverified fingerprints") {
        query("DROP TABLE _drakoforge_migration_files");
        REQUIRE(run(MigrationMode::apply).database);
        CHECK(query("SELECT * FROM _drakoforge_migration_files").size() == 3);
        options.action = Action::trust;
        CHECK_THROWS(recover());
        options.yes = true;
        REQUIRE(recover() == 0);
        CHECK(query("SELECT * FROM _drakoforge_migration_files").size() == 4);
        std::ofstream(dir / "baseline.sqlite.schema", std::ios::app) << "\n";
        CHECK_THROWS(apply());
    }
}
}

TEST_CASE(
    "A reviewed SQLite column drop can be regenerated, applied and restored",
    "[sql-migrations][drops][recovery]") {
    test_support::TemporaryDirectory temp;
    const auto root = fs::canonical(temp.path());
    const DatabaseTarget target{root / "db.sqlite", {}};
    const auto dir = root / "src/app/migrations";
    fs::create_directories(dir);
    std::vector<MigrationFile> baseline;
    const std::string name = "00000000000001_schema_changes.sqlite.sql";
    std::string expected;
    for (const auto& file : app_migration_files()) {
        if (file.name == name)
            expected = file.contents;
        if (file.name.starts_with("00000000000000_baseline.") ||
            file.name.ends_with(".schema")) {
            baseline.push_back(file);
            std::ofstream(dir / file.name, std::ios::binary) << file.contents;
        }
    }
    REQUIRE_FALSE(expected.empty());
    auto db = test_support::open_test_database(target.sqlite_path);
    std::vector<TableSchema> tables;
    for (auto make : forge().schema().tables)
        tables.push_back(make(db));
    auto batch = drogon::sync_wait(
        generate_local_sql_migrations(dir, baseline, tables, false, db));
    REQUIRE(read_bytes(dir / name) == expected);
    auto run = [&](MigrationMode mode) {
        return drogon::sync_wait(
            prepare_database(db, tables, batch.migrations, mode, batch.policy));
    };
    CHECK_THROWS(run(MigrationMode::apply));
    batch.policy.approved = run(MigrationMode::status).report.pending;
    REQUIRE(run(MigrationMode::apply).database);
    CHECK(db->client()
              ->execSqlSync("SELECT 1 FROM pragma_table_info('todo_lists') "
                            "WHERE name='new_field'")
              .empty());
    CHECK(db->client()
              ->execSqlSync(
                  "SELECT 1 FROM sqlite_schema WHERE type='trigger' AND "
                  "tbl_name='todo_lists' AND sql LIKE '%new_field%'")
              .empty());
    fs::remove(dir / name);
    REQUIRE(detail::recover_files(target, root, {Action::restore, name}) == 0);
    CHECK(read_bytes(dir / name) == expected);
    CHECK(run(MigrationMode::validate).report.current());
}
