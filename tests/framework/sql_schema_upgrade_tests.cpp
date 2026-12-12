#include "framework/db/sql_migrations.h"
#include "framework/db/database_setup.h"
#include "support/database_fixture.h"
#include "support/temporary_directory.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <algorithm>
#include <fstream>
#include <map>

namespace {

using namespace APP_NAMESPACE;
using test_support::open_fixture_database;
using test_support::TemporaryDirectory;

DatabaseColumn field(std::string name, ColumnType type = ColumnType::text,
                     bool nullable = false) {
    return {std::move(name), type, nullable, false, false, false, {}};
}

TableSchema table(std::string name, std::vector<DatabaseColumn> columns,
                  bool generated = false) {
    auto id = field("id", ColumnType::int64);
    id.primary = true;
    id.generated = generated;
    columns.insert(columns.begin(), std::move(id));
    columns.push_back(field("deleted_at", ColumnType::datetime, true));
    return {std::move(name), std::move(columns), {}};
}

DatabaseColumn reference(std::string name, std::string_view parent,
                         std::string_view key = "id",
                         ColumnType type = ColumnType::int64) {
    auto column = field(std::move(name), type);
    column.foreign_key = ForeignKey{parent, key};
    return column;
}

class Upgrade {
  public:
    explicit Upgrade(std::vector<TableSchema> tables)
        : database(open_fixture_database()), desired(std::move(tables)) {
        auto baseline = drogon::sync_wait(generate_local_sql_migrations(
            files_.path(), {}, desired, this->postgres(), database));
        REQUIRE(this->run(baseline, desired, MigrationMode::apply).database);
        for (const auto& entry :
             std::filesystem::directory_iterator(files_.path())) {
            std::ifstream file(entry.path(), std::ios::binary);
            sources_.emplace(
                entry.path().filename().string(),
                std::string(std::istreambuf_iterator<char>(file), {}));
        }
    }

    bool postgres() const {
        return database->client()->type() ==
               drogon::orm::ClientType::PostgreSQL;
    }

    drogon::orm::Result query(const std::string& sql) const {
        return database->client()->execSqlSync(sql);
    }

    std::vector<MigrationFile> sources() const {
        std::vector<MigrationFile> result;
        for (const auto& [name, contents] : sources_)
            result.push_back({name, contents});
        return result;
    }

    std::size_t history() const {
        return this->query("SELECT id FROM _drakoforge_migrations").size();
    }

    MigrationResult run(const SqlMigrationBatch& batch,
                        const std::vector<TableSchema>& tables,
                        MigrationMode mode) const {
        return drogon::sync_wait(prepare_database(
            database, tables, batch.migrations, mode, batch.policy));
    }

    void rejects(const std::vector<TableSchema>& tables,
                 const std::string& reason, std::string_view sql = {},
                 bool rebuild = false) {
        const auto count = this->history();
        auto batch = this->with_sql(sql, rebuild);
        const auto preview = this->run(batch, tables, MigrationMode::status);
        CHECK_FALSE(preview.report.current());
        batch.policy.approved = preview.report.pending;
        CHECK_THROWS_WITH(this->run(batch, tables, MigrationMode::apply),
                          Catch::Matchers::ContainsSubstring(reason));
        CHECK(this->history() == count);
        this->current();
    }

    void apply(std::vector<TableSchema> tables, std::string_view sql,
               bool rebuild = false) {
        const auto count = this->history();
        auto batch = this->with_sql(sql, rebuild);
        const auto preview = this->run(batch, tables, MigrationMode::status);
        REQUIRE(preview.report.issues.empty());
        REQUIRE(preview.report.confirmation_required);
        batch.policy.approved = preview.report.pending;
        REQUIRE(this->run(batch, tables, MigrationMode::apply).database);
        CHECK(this->history() == count + 1);
        desired = std::move(tables);
        this->save_sql(sql, rebuild);
        this->current();
    }

    void current() const {
        const auto batch =
            load_sql_migrations(this->sources(), this->postgres());
        const auto count = this->history();
        CHECK(this->run(batch, desired, MigrationMode::validate)
                  .report.current());
        CHECK(this->run(batch, desired, MigrationMode::apply).report.current());
        CHECK(this->history() == count);
    }

    DatabaseBackendPtr database;
    std::vector<TableSchema> desired;

  private:
    SqlMigrationBatch with_sql(std::string_view sql, bool rebuild) const {
        auto files = this->sources();
        const std::string prefix = this->next_id();
        const auto common = prefix + ".sql";
        const auto sqlite = prefix + ".sqlite.rebuild.sql";
        const auto pg = prefix + ".postgres.sql";
        if (rebuild) {
            REQUIRE_FALSE(this->postgres());
            files.push_back({sqlite, sql});
            files.push_back({pg, "SELECT 1;"});
        } else if (!sql.empty()) {
            files.push_back({common, sql});
        }
        return load_sql_migrations(files, this->postgres());
    }

    void save_sql(std::string_view sql, bool rebuild) {
        const auto prefix = this->next_id();
        if (rebuild) {
            sources_.emplace(prefix + ".sqlite.rebuild.sql", sql);
            sources_.emplace(prefix + ".postgres.sql", "SELECT 1;");
        } else {
            sources_.emplace(prefix + ".sql", sql);
        }
        ++sequence_;
    }

    std::string next_id() const {
        auto sequence = std::to_string(sequence_);
        return std::string(14 - sequence.size(), '0') + sequence +
               "_test_upgrade";
    }

    TemporaryDirectory files_;
    std::map<std::string, std::string> sources_;
    unsigned sequence_ = 1;
};

std::string rebuild_items(std::string_view definition, std::string_view value) {
    return "CREATE TABLE replacement (id INTEGER NOT NULL PRIMARY KEY, value " +
           std::string(definition) +
           ", deleted_at DATETIME); "
           "INSERT INTO replacement SELECT id, " +
           std::string(value) +
           ", deleted_at FROM items; DROP TABLE items; "
           "ALTER TABLE replacement RENAME TO items;";
}

void write_sources(const TemporaryDirectory& checkout,
                   const std::vector<MigrationFile>& files) {
    for (const auto& file : files)
        std::ofstream(checkout.path() / file.name) << file.contents;
}

std::string read_source(const TemporaryDirectory& checkout,
                        std::string_view name) {
    std::ifstream file(checkout.path() / name, std::ios::binary);
    REQUIRE(file);
    return {std::istreambuf_iterator<char>(file), {}};
}

}

TEST_CASE("SQL management does not create a missing declared index",
          "[sql-migrations]") {
    Upgrade db({table("items", {field("value")})});
    db.query("INSERT INTO items(id, value) VALUES (1, 'saved')");
    auto indexed = db.desired;
    indexed[0].columns[1].indexed = true;

    TemporaryDirectory checkout;
    const auto files = db.sources();
    write_sources(checkout, files);
    CHECK_THROWS_WITH(
        drogon::sync_wait(generate_local_sql_migrations(
            checkout.path(), files, indexed, db.postgres(), db.database)),
        Catch::Matchers::ContainsSubstring("Incomplete SQL migration"));
    const auto draft = read_source(
        checkout, db.postgres() ? "00000000000001_schema_changes.postgres.sql"
                                : "00000000000001_schema_changes.sqlite.sql");
    CHECK(draft.contains("-- drakoforge:draft"));
    CHECK(draft.contains("index"));
    CHECK(db.history() == 1);
    db.rejects(indexed, "index");

    const auto index_query =
        db.postgres() ? "SELECT indexname FROM pg_indexes WHERE schemaname = "
                        "current_schema() "
                        "AND indexname = 'items_value_idx'"
                      : "SELECT name FROM pragma_index_list('items') WHERE "
                        "name = 'idx_5_items_value'";
    CHECK(db.query(index_query).empty());
    const auto create = db.postgres()
                            ? "CREATE INDEX items_value_idx ON items(value);"
                            : "CREATE INDEX idx_5_items_value ON items(value);";
    db.apply(indexed, create);
    CHECK(db.query(index_query).size() == 1);
    CHECK(db.query("SELECT value FROM items")[0][0].as<std::string>() ==
          "saved");

    indexed[0].columns[1].index_descending = true;
    db.rejects(indexed, "index");
    db.apply(indexed, db.postgres()
                          ? "DROP INDEX items_value_idx; CREATE INDEX "
                            "items_value_idx ON items(value DESC);"
                          : "DROP INDEX idx_5_items_value; CREATE INDEX "
                            "idx_5_items_value ON items(value DESC);");
}

TEST_CASE("SQL composite uniqueness must match the DAO declaration",
          "[sql-migrations]") {
    auto items =
        table("items", {field("first"), field("second"), field("third")});
    Upgrade db({items});
    db.query("INSERT INTO items(id, first, second, third) VALUES (1, 'a', 'b', "
             "'c')");
    auto constrained = db.desired;
    constrained[0].composite = {{"first", "second"}};
    db.apply(constrained,
             "CREATE UNIQUE INDEX custom_pair ON items(first, second);");
    CHECK_THROWS(db.query("INSERT INTO items(id, first, second, third) VALUES "
                          "(2, 'a', 'b', 'd')"));

    SECTION("Removal needs SQL and then allows duplicates") {
        db.rejects({items}, "unexpected composite unique index");
        CHECK_THROWS(db.query("INSERT INTO items(id, first, second, third) "
                              "VALUES (2, 'a', 'b', 'd')"));
        db.apply({items}, "DROP INDEX custom_pair;");
        CHECK_NOTHROW(db.query("INSERT INTO items(id, first, second, third) "
                               "VALUES (2, 'a', 'b', 'd')"));
    }
    SECTION("A replacement cannot leave the original rule behind") {
        auto replacement = db.desired;
        replacement[0].composite = {{"first", "third"}};
        db.rejects(
            replacement, "unexpected composite unique index",
            "CREATE UNIQUE INDEX replacement_pair ON items(first, third);");
        db.apply(
            replacement,
            "DROP INDEX custom_pair; "
            "CREATE UNIQUE INDEX replacement_pair ON items(first, third);");
        CHECK_NOTHROW(db.query("INSERT INTO items(id, first, second, third) "
                               "VALUES (2, 'a', 'b', 'd')"));
        CHECK_THROWS(db.query("INSERT INTO items(id, first, second, third) "
                              "VALUES (3, 'a', 'e', 'd')"));
    }
}

TEST_CASE(
    "Partial and expression composite indexes stay outside DAO validation",
    "[sql-migrations]") {
    Upgrade db({table("items", {field("first"), field("second")})});
    db.apply(
        db.desired,
        "CREATE UNIQUE INDEX partial_pair ON items(first, second) WHERE id > "
        "0; "
        "CREATE UNIQUE INDEX expression_pair ON items(lower(first), second);");
    CHECK_NOTHROW(
        db.query("INSERT INTO items(id, first, second) VALUES (1, 'a', 'b')"));
    CHECK_THROWS(
        db.query("INSERT INTO items(id, first, second) VALUES (2, 'A', 'b')"));
}

TEST_CASE("SQL can add and remove single-column uniqueness",
          "[sql-migrations]") {
    Upgrade db({table("items", {field("value")})});
    db.query("INSERT INTO items(id, value) VALUES (1, 'a'), (2, 'a')");
    auto unique = db.desired;
    unique[0].columns[1].unique = true;
    const auto create = "CREATE UNIQUE INDEX custom_value ON items(value);";
    db.rejects(unique, "Migration ", create);
    CHECK(db.query("SELECT id FROM items").size() == 2);
    db.query("UPDATE items SET value = 'b' WHERE id = 2");
    db.apply(unique, create);
    CHECK_THROWS(db.query("INSERT INTO items(id, value) VALUES (3, 'a')"));
    unique[0].columns[1].unique = false;
    db.apply(unique, "DROP INDEX custom_value;");
    CHECK_NOTHROW(db.query("INSERT INTO items(id, value) VALUES (3, 'a')"));
}

TEST_CASE(
    "A reviewed SQL upgrade preserves rows through column and table renames",
    "[sql-migrations]") {
    Upgrade db(
        {table("owners", {field("name")}),
         table("items", {reference("owner_id", "owners"), field("value")})});
    db.query("INSERT INTO owners(id, name) VALUES (1, 'owner')");
    db.query("INSERT INTO items(id, owner_id, value) VALUES (2, 1, 'saved')");
    auto renamed = db.desired;
    renamed[0].name = "supervisors";
    renamed[1].columns[1].foreign_key = ForeignKey{"supervisors", "id"};
    renamed[1].columns[2].name = "excerpt";
    db.apply(renamed, "ALTER TABLE owners RENAME TO supervisors; "
                      "ALTER TABLE items RENAME COLUMN value TO excerpt;");
    CHECK(db.query("SELECT excerpt FROM items WHERE owner_id = 1")[0][0]
              .as<std::string>() == "saved");
    CHECK(db.query("SELECT name FROM supervisors")[0][0].as<std::string>() ==
          "owner");
    CHECK_THROWS(db.query(
        "INSERT INTO items(id, owner_id, excerpt) VALUES (3, 99, 'x')"));
}

TEST_CASE(
    "Removed fields generate reviewed drops that preserve data and timestamps",
    "[sql-migrations][drops]") {
    auto indexed = field("old_note", ColumnType::text, true);
    indexed.indexed = true;
    auto items = table("items", {field("value"), field("obsolete"), indexed});
    for (auto name : {"created_at", "updated_at"}) {
        auto stamp = field(name, ColumnType::datetime, true);
        stamp.timestamp = true;
        items.columns.push_back(stamp);
    }
    Upgrade db({items});
    db.query("INSERT INTO items(id,value,obsolete,old_note) "
             "VALUES(1,'keep','discard','note')");
    auto next = db.desired;
    next[0].columns.erase(next[0].columns.begin() + 2,
                          next[0].columns.begin() + 4);
    TemporaryDirectory checkout;
    const auto files = db.sources();
    write_sources(checkout, files);
    const auto generate = [&] {
        return drogon::sync_wait(generate_local_sql_migrations(
            checkout.path(), files, next, db.postgres(), db.database));
    };
    auto batch = generate();
    REQUIRE(batch.migrations.size() == 2);
    const auto script = read_source(
        checkout, db.postgres() ? "00000000000001_schema_changes.postgres.sql"
                                : "00000000000001_schema_changes.sqlite.sql");
    CHECK(script.starts_with("-- drakoforge:review"));
    CHECK_FALSE(script.contains("drakoforge:draft"));
    CHECK(script.contains("DROP INDEX"));
    CHECK(script.contains("DROP COLUMN \"obsolete\""));
    CHECK(script.contains("DROP COLUMN \"old_note\""));
    CHECK_FALSE(script.contains("CASCADE"));
    CHECK_THROWS(db.run(batch, next, MigrationMode::apply));
    CHECK(db.query("SELECT old_note FROM items")[0][0].as<std::string>() ==
          "note");
    batch.policy.approved =
        db.run(batch, next, MigrationMode::status).report.pending;
    REQUIRE(db.run(batch, next, MigrationMode::apply).database);
    CHECK(db.query("SELECT value FROM items")[0][0].as<std::string>() ==
          "keep");
    CHECK_THROWS(db.query("SELECT obsolete FROM items"));
    db.query("UPDATE items SET updated_at=NULL");
    db.query("UPDATE items SET value='edited'");
    CHECK_FALSE(db.query("SELECT updated_at FROM items")[0][0].isNull());
    CHECK(generate().migrations.size() == 2);
    CHECK(db.query("SELECT checksum FROM _drakoforge_migration_files WHERE "
                   "migration_id='00000000000001_schema_changes'")[0][0]
              .as<std::string>() == migration_checksum(script));
}

TEST_CASE("A possible rename or dependent field keeps a blocking draft",
          "[sql-migrations][drops]") {
    auto old = field("old_name");
    bool rename = false;
    SECTION("Possible rename") { rename = true; }
    SECTION("Unique constraint") { old.unique = true; }
    SECTION("Foreign key") { old = reference("old_name", "owners"); }
    Upgrade db({table("owners", {}), table("items", {field("value"), old})});
    auto next = db.desired;
    auto& columns = next[1].columns;
    if (rename)
        columns[2].name = "new_name";
    else
        columns.erase(columns.begin() + 2);
    TemporaryDirectory checkout;
    auto files = db.sources();
    write_sources(checkout, files);
    auto generate = [&] {
        return drogon::sync_wait(generate_local_sql_migrations(
            checkout.path(), files, next, db.postgres(), db.database));
    };
    CHECK_THROWS_WITH(generate(), Catch::Matchers::ContainsSubstring(
                                      "Incomplete SQL migration"));
    auto name = db.postgres() ? "00000000000001_schema_changes.postgres.sql"
                              : "00000000000001_schema_changes.sqlite.sql";
    const auto draft = read_source(checkout, name);
    CHECK(draft.contains("old_name"));
    CHECK_FALSE(draft.contains("DROP COLUMN"));
    if (rename)
        CHECK(draft.contains("-- ALTER TABLE \"items\" RENAME COLUMN "
                             "\"old_name\" TO \"new_name\";"));
    std::ofstream(checkout.path() / name, std::ios::app) << "-- my edit\n";
    CHECK_THROWS(generate());
    CHECK(read_source(checkout, name) == draft + "-- my edit\n");
    CHECK(db.history() == 1);
}

TEST_CASE(
    "Explicit SQL drops a column and a table while preserving neighboring data",
    "[sql-migrations]") {
    Upgrade db({table("items", {field("value"), field("obsolete")}),
                table("old_items", {field("value")})});
    db.query(
        "INSERT INTO items(id, value, obsolete) VALUES (1, 'keep', 'discard')");
    db.query("INSERT INTO old_items(id, value) VALUES (2, 'discard')");
    auto next = db.desired;
    next.pop_back();
    next[0].columns.erase(next[0].columns.begin() + 2);

    TemporaryDirectory checkout;
    const auto sources = db.sources();
    write_sources(checkout, sources);
    CHECK_THROWS_WITH(
        drogon::sync_wait(generate_local_sql_migrations(
            checkout.path(), sources, next, db.postgres(), db.database)),
        Catch::Matchers::ContainsSubstring("removed table old_items"));
    const auto draft = read_source(
        checkout, db.postgres() ? "00000000000001_schema_changes.postgres.sql"
                                : "00000000000001_schema_changes.sqlite.sql");
    CHECK(draft.contains("DROP COLUMN \"obsolete\""));
    CHECK_FALSE(draft.contains("DROP TABLE"));
    CHECK(db.history() == 1);

    db.apply(next,
             "ALTER TABLE items DROP COLUMN obsolete; DROP TABLE old_items;");
    CHECK(db.query("SELECT value FROM items")[0][0].as<std::string>() ==
          "keep");
    CHECK_THROWS(db.query("SELECT obsolete FROM items"));
    CHECK_THROWS(db.query("SELECT id FROM old_items"));
}

TEST_CASE("Reviewed SQL backfills and relaxes nullability",
          "[sql-migrations]") {
    Upgrade db({table("items", {field("value", ColumnType::text, true)})});
    db.query("INSERT INTO items(id, value) VALUES (1, NULL), (2, 'keep')");
    auto next = db.desired;
    next[0].columns[1].nullable = false;
    const std::string set =
        db.postgres() ? "ALTER TABLE items ALTER COLUMN value SET NOT NULL;"
                      : rebuild_items("TEXT NOT NULL", "value");
    db.rejects(next, "Migration ", set, !db.postgres());
    CHECK(db.query("SELECT value FROM items WHERE id = 1")[0][0].isNull());
    db.apply(next,
             "UPDATE items SET value = 'filled' WHERE value IS NULL; " + set,
             !db.postgres());
    CHECK(db.query("SELECT value FROM items WHERE id = 1")[0][0]
              .as<std::string>() == "filled");
    CHECK(db.query("SELECT value FROM items WHERE id = 2")[0][0]
              .as<std::string>() == "keep");
    CHECK_THROWS(db.query("INSERT INTO items(id, value) VALUES (3, NULL)"));

    next[0].columns[1].nullable = true;
    db.apply(next,
             db.postgres()
                 ? "ALTER TABLE items ALTER COLUMN value DROP NOT NULL;"
                 : rebuild_items("TEXT", "value"),
             !db.postgres());
    CHECK_NOTHROW(db.query("INSERT INTO items(id, value) VALUES (3, NULL)"));
}

TEST_CASE("Reviewed SQL converts a column or rolls back invalid data",
          "[sql-migrations]") {
    Upgrade db({table("items", {field("value")})});
    db.query(
        "INSERT INTO items(id, value) VALUES (1, 'not a number'), (2, '42')");
    auto next = db.desired;
    next[0].columns[1].type = ColumnType::int64;
    const std::string convert =
        db.postgres()
            ? "ALTER TABLE items ALTER COLUMN value TYPE BIGINT USING "
              "value::bigint;"
            : rebuild_items(
                  "INTEGER NOT NULL CHECK (typeof(value) = 'integer')",
                  "value");
    db.rejects(next, "Migration ", convert, !db.postgres());
    CHECK(db.query("SELECT CAST(value AS TEXT) FROM items WHERE id = 1")[0][0]
              .as<std::string>() == "not a number");
    db.query("UPDATE items SET value = '7' WHERE id = 1");
    db.apply(next, convert, !db.postgres());
    CHECK(db.query("SELECT value FROM items WHERE id = 1")[0][0].as<int>() ==
          7);
    CHECK(db.query("SELECT value FROM items WHERE id = 2")[0][0].as<int>() ==
          42);
}

TEST_CASE("Changing SQL defaults affects new rows while preserving old values",
          "[sql-migrations]") {
    Upgrade db({table("items", {field("value", ColumnType::text, true)})});
    db.query("INSERT INTO items(id, value) VALUES (1, 'keep')");
    auto next = db.desired;
    next[0].columns[1].default_value = std::string("first");
    db.apply(next,
             db.postgres()
                 ? "ALTER TABLE items ALTER COLUMN value SET DEFAULT 'first';"
                 : rebuild_items("TEXT DEFAULT 'first'", "value"),
             !db.postgres());
    db.query("INSERT INTO items(id) VALUES (2)");

    next[0].columns[1].default_value = std::string("second");
    db.apply(next,
             db.postgres()
                 ? "ALTER TABLE items ALTER COLUMN value SET DEFAULT 'second';"
                 : rebuild_items("TEXT DEFAULT 'second'", "value"),
             !db.postgres());
    db.query("INSERT INTO items(id) VALUES (3)");

    next[0].columns[1].default_value.reset();
    db.apply(next,
             db.postgres()
                 ? "ALTER TABLE items ALTER COLUMN value DROP DEFAULT;"
                 : rebuild_items("TEXT", "value"),
             !db.postgres());
    db.query("INSERT INTO items(id) VALUES (4)");
    const auto result = db.query("SELECT value FROM items ORDER BY id");
    REQUIRE(result.size() == 4);
    CHECK(result[0][0].as<std::string>() == "keep");
    CHECK(result[1][0].as<std::string>() == "first");
    CHECK(result[2][0].as<std::string>() == "second");
    CHECK(result[3][0].isNull());
}

TEST_CASE("Nullable SQL generation only targets the configured backend",
          "[sql-migrations]") {
    Upgrade db({table("items", {field("value")})});
    db.query("INSERT INTO items(id, value) VALUES (1, 'keep')");
    auto next = db.desired;
    auto& columns = next[0].columns;
    columns.push_back(field("summary", ColumnType::text, true));
    columns.push_back(field("count", ColumnType::int64, true));
    columns.push_back(field("enabled", ColumnType::boolean, true));
    columns.push_back(field("average", ColumnType::float64, true));

    TemporaryDirectory checkout;
    const auto sources = db.sources();
    write_sources(checkout, sources);
    const auto generate = [&] {
        return drogon::sync_wait(generate_local_sql_migrations(
            checkout.path(), sources, next, db.postgres(), db.database));
    };

    auto batch = generate();
    REQUIRE(batch.migrations.size() == 2);
    CHECK_FALSE(batch.migrations.back().requires_confirmation);
    constexpr auto sqlite_name =
        "00000000000001_add_nullable_fields.sqlite.sql";
    constexpr auto pg_name = "00000000000001_add_nullable_fields.postgres.sql";
    const auto sql =
        read_source(checkout, db.postgres() ? pg_name : sqlite_name);
    CHECK_FALSE(std::filesystem::exists(
        checkout.path() / (db.postgres() ? sqlite_name : pg_name)));
    CHECK(sql.contains(db.postgres() ? "ADD COLUMN \"count\" BIGINT;"
                                     : "ADD COLUMN \"count\" INTEGER;"));
    CHECK(sql.contains(db.postgres() ? "ADD COLUMN \"enabled\" BOOLEAN;"
                                     : "ADD COLUMN \"enabled\" INTEGER CHECK"));
    CHECK(sql.contains(db.postgres()
                           ? "ADD COLUMN \"average\" DOUBLE PRECISION;"
                           : "ADD COLUMN \"average\" REAL;"));
    REQUIRE(db.run(batch, next, MigrationMode::apply).database);
    CHECK(db.history() == 2);
    const auto rows =
        db.query("SELECT value, summary, count, enabled, average FROM items");
    REQUIRE(rows.size() == 1);
    CHECK(rows[0][0].as<std::string>() == "keep");
    for (int i = 1; i < 5; ++i)
        CHECK(rows[0][i].isNull());

    const auto repeated = generate();
    REQUIRE(repeated.migrations.size() == 2);
    CHECK(repeated.migrations[1].checksum == batch.migrations[1].checksum);
    CHECK(db.run(repeated, next, MigrationMode::validate).report.current());
    CHECK(db.run(repeated, next, MigrationMode::apply).report.current());
}

TEST_CASE(
    "Generated required defaults are reviewed before preserving existing rows",
    "[sql-migrations]") {
    Upgrade db({table("items", {field("value")})});
    db.query("INSERT INTO items(id, value) VALUES (1, 'keep')");
    auto next = db.desired;
    auto added = field("required");
    added.default_value = std::string("O'Reilly");
    next[0].columns.push_back(added);
    auto flag = field("flag", ColumnType::boolean);
    flag.default_value = true;
    next[0].columns.push_back(flag);

    TemporaryDirectory checkout;
    const auto sources = db.sources();
    write_sources(checkout, sources);
    auto batch = drogon::sync_wait(generate_local_sql_migrations(
        checkout.path(), sources, next, db.postgres(), db.database));
    REQUIRE(batch.migrations.size() == 2);
    CHECK(batch.migrations.back().requires_confirmation);
    constexpr auto sqlite_name = "00000000000001_schema_changes.sqlite.sql";
    constexpr auto pg_name = "00000000000001_schema_changes.postgres.sql";
    const auto sql =
        read_source(checkout, db.postgres() ? pg_name : sqlite_name);
    CHECK_FALSE(std::filesystem::exists(
        checkout.path() / (db.postgres() ? sqlite_name : pg_name)));
    CHECK(sql.contains("TEXT NOT NULL DEFAULT 'O''Reilly'"));
    CHECK(sql.contains(db.postgres() ? "BOOLEAN NOT NULL DEFAULT true"
                                     : "NOT NULL DEFAULT 1"));
    CHECK_THROWS_WITH(
        db.run(batch, next, MigrationMode::apply),
        Catch::Matchers::ContainsSubstring("require confirmation"));
    CHECK(db.history() == 1);
    CHECK_THROWS(db.query("SELECT required FROM items"));

    auto preview = db.run(batch, next, MigrationMode::status);
    REQUIRE(preview.report.issues.empty());
    batch.policy.approved = preview.report.pending;
    REQUIRE(db.run(batch, next, MigrationMode::apply).database);
    db.query("INSERT INTO items(id, value) VALUES (2, 'later')");
    const auto rows = db.query("SELECT required, flag FROM items ORDER BY id");
    REQUIRE(rows.size() == 2);
    for (const auto& row : rows) {
        CHECK(row[0].as<std::string>() == "O'Reilly");
        CHECK(row[1].as<bool>());
    }
    CHECK(db.query("SELECT value FROM items WHERE id = 1")[0][0]
              .as<std::string>() == "keep");
    batch.policy.approved.reset();
    CHECK(db.run(batch, next, MigrationMode::apply).report.current());
    CHECK(db.history() == 2);
}

TEST_CASE("An incomplete backfill draft holds the whole generated edit",
          "[sql-migrations]") {
    Upgrade db({table("items", {field("value")})});
    db.query("INSERT INTO items(id, value) VALUES (1, 'keep')");
    auto next = db.desired;
    next[0].columns.push_back(field("summary", ColumnType::text, true));
    next[0].columns.push_back(field("required"));

    TemporaryDirectory checkout;
    auto sources = db.sources();
    write_sources(checkout, sources);
    const auto generate = [&] {
        return drogon::sync_wait(generate_local_sql_migrations(
            checkout.path(), sources, next, db.postgres(), db.database));
    };
    const auto diagnostic =
        Catch::Matchers::ContainsSubstring("new field items.required");
    CHECK_THROWS_WITH(generate(), diagnostic);
    constexpr auto sqlite_name =
        "00000000000001_schema_changes.sqlite.rebuild.sql";
    constexpr auto pg_name = "00000000000001_schema_changes.postgres.sql";
    const auto name = db.postgres() ? pg_name : sqlite_name;
    const auto draft = read_source(checkout, name);
    CHECK(draft.contains("-- drakoforge:draft"));
    CHECK(draft.contains("ADD COLUMN \"summary\" TEXT;"));
    if (db.postgres()) {
        CHECK(draft.contains("ADD COLUMN \"required\" TEXT;"));
        CHECK(draft.contains("ALTER COLUMN \"required\" SET NOT NULL;"));
    } else {
        CHECK(draft.contains(
            "Rebuild \"items\" with \"required\" TEXT NOT NULL"));
    }
    CHECK_THROWS_WITH(generate(), diagnostic);
    CHECK(read_source(checkout, name) == draft);
    CHECK_FALSE(std::filesystem::exists(
        checkout.path() / (db.postgres() ? sqlite_name : pg_name)));
    CHECK(db.history() == 1);
    CHECK_THROWS(db.query("SELECT summary FROM items"));
    CHECK(db.query("SELECT value FROM items")[0][0].as<std::string>() ==
          "keep");

    auto pending = sources;
    pending.push_back({name, draft});
    CHECK_THROWS_WITH(load_sql_migrations(pending, db.postgres()), diagnostic);
    if (!db.postgres()) {
        ManagedSchema schema;
        schema.files = pending;
        const DatabaseTarget target{checkout.path() / "unused.sqlite", {}};
        CHECK_THROWS_WITH(
            run_migration_command(target, schema, MigrationMode::status),
            diagnostic);
        CHECK_THROWS_WITH(
            run_migration_command(target, schema, MigrationMode::apply, true),
            diagnostic);
        CHECK_FALSE(std::filesystem::exists(target.sqlite_path));
    }

    std::ofstream(checkout.path() / name)
        << "-- drakoforge:review\n"
        << (db.postgres()
                ? "ALTER TABLE items ADD COLUMN summary TEXT; "
                  "ALTER TABLE items ADD COLUMN required TEXT; "
                  "UPDATE items SET required = value; "
                  "ALTER TABLE items ALTER COLUMN required SET NOT NULL;"
                : "CREATE TABLE replacement (id INTEGER NOT NULL PRIMARY KEY, "
                  "value TEXT NOT NULL, summary TEXT, required TEXT NOT NULL, "
                  "deleted_at DATETIME); "
                  "INSERT INTO replacement SELECT id, value, NULL, value, "
                  "deleted_at FROM items; "
                  "DROP TABLE items; ALTER TABLE replacement RENAME TO items;");

    auto batch = generate();
    auto preview = db.run(batch, next, MigrationMode::status);
    REQUIRE(preview.report.issues.empty());
    REQUIRE(preview.report.confirmation_required);
    batch.policy.approved = preview.report.pending;
    REQUIRE(db.run(batch, next, MigrationMode::apply).database);
    CHECK(db.query("SELECT required FROM items")[0][0].as<std::string>() ==
          "keep");
    CHECK_THROWS(
        db.query("INSERT INTO items(id, value) VALUES (2, 'missing')"));
    batch.policy.approved.reset();
    CHECK(db.run(batch, next, MigrationMode::apply).report.current());
    CHECK(db.history() == 2);
}

TEST_CASE("Retargeting a foreign key rolls back when a parent is missing",
          "[sql-migrations]") {
    Upgrade db({table("owners", {field("name")}),
                table("reviewers", {field("name")}),
                table("items", {reference("owner_id", "owners")})});
    db.query("INSERT INTO owners(id, name) VALUES (1, 'original')");
    db.query("INSERT INTO items(id, owner_id) VALUES (5, 1)");
    auto changed = db.desired;
    changed[2].columns[1].foreign_key = ForeignKey{"reviewers", "id"};
    const auto retarget =
        db.postgres()
            ? "ALTER TABLE items DROP CONSTRAINT items_owner_id_fkey;"
              "ALTER TABLE items ADD FOREIGN KEY (owner_id) REFERENCES "
              "reviewers(id) "
              "ON UPDATE RESTRICT ON DELETE RESTRICT;"
            : "CREATE TABLE replacement (id INTEGER NOT NULL PRIMARY KEY, "
              "owner_id INTEGER NOT NULL REFERENCES reviewers(id) "
              "ON UPDATE RESTRICT ON DELETE RESTRICT, deleted_at DATETIME);"
              "INSERT INTO replacement SELECT id, owner_id, deleted_at FROM "
              "items;"
              "DROP TABLE items; ALTER TABLE replacement RENAME TO items;";
    db.rejects(changed,
               db.postgres() ? "Migration " : "orphaned foreign key rows",
               retarget, !db.postgres());
    CHECK(db.query("SELECT owner_id FROM items")[0][0].as<int>() == 1);
    db.query(
        "INSERT INTO reviewers(id, name) VALUES (1, 'new'), (2, 'another')");
    db.apply(changed, retarget, !db.postgres());
    CHECK(db.query("SELECT owner_id FROM items")[0][0].as<int>() == 1);
    CHECK_NOTHROW(db.query("INSERT INTO items(id, owner_id) VALUES (6, 2)"));
    CHECK_THROWS(db.query("DELETE FROM reviewers WHERE id = 1"));
}

TEST_CASE("An explicit primary key migration preserves child references",
          "[sql-migrations]") {
    Upgrade db({table("items", {}, true),
                table("children", {reference("item_id", "items")})});
    const auto id =
        db.query("INSERT INTO items DEFAULT VALUES RETURNING id")[0][0]
            .as<int>();
    REQUIRE(id == 1);
    db.query("INSERT INTO children(id, item_id) VALUES (5, 1)");
    auto next = db.desired;
    next[0].columns[0] = field("code");
    next[0].columns[0].primary = true;
    next[1].columns[1] =
        reference("item_code", "items", "code", ColumnType::text);
    const std::string stamp_type =
        db.postgres() ? "TIMESTAMPTZ(3)" : "DATETIME";
    const std::string child_id_type = db.postgres() ? "BIGINT" : "INTEGER";
    db.apply(
        next,
        "CREATE TEMP TABLE copy_children AS SELECT id, "
        "CAST(item_id AS TEXT) AS item_code, deleted_at FROM children;"
        "DROP TABLE children;"
        "CREATE TABLE next_items (code TEXT NOT NULL PRIMARY KEY, deleted_at " +
            stamp_type +
            ");"
            "INSERT INTO next_items SELECT CAST(id AS TEXT), deleted_at FROM "
            "items;"
            "DROP TABLE items; ALTER TABLE next_items RENAME TO items;"
            "CREATE TABLE children (id " +
            child_id_type +
            " NOT NULL PRIMARY KEY, item_code TEXT NOT NULL REFERENCES "
            "items(code) "
            "ON UPDATE RESTRICT ON DELETE RESTRICT, deleted_at " +
            stamp_type +
            ");"
            "INSERT INTO children SELECT id, item_code, deleted_at FROM "
            "copy_children;"
            "DROP TABLE copy_children;",
        !db.postgres());
    CHECK(db.query("SELECT item_code FROM children WHERE id = 5")[0][0]
              .as<std::string>() == "1");
    CHECK_THROWS(db.query("DELETE FROM items WHERE code = '1'"));
    CHECK_NOTHROW(db.query("INSERT INTO items(code) VALUES ('explicit')"));
}

TEST_CASE("Changing enum labels requires rewriting existing values",
          "[sql-migrations]") {
    auto status = field("value");
    status.enum_labels = {"draft", "old"};
    Upgrade db({table("items", {status})});
    db.query("INSERT INTO items(id, value) VALUES (1, 'old'), (2, 'draft')");
    auto next = db.desired;
    next[0].columns[1].enum_labels = {"draft", "published"};
    const auto sqlite = rebuild_items(
        R"(TEXT NOT NULL CONSTRAINT "dao_enum_value" CHECK ("value" IN ('draft', 'published')))",
        "CASE WHEN value = 'old' THEN 'published' ELSE value END");
    const auto postgres =
        "ALTER TABLE items DROP CONSTRAINT items_value_check;"
        "UPDATE items SET value = 'published' WHERE value = 'old';"
        "ALTER TABLE items ADD CHECK (value IN ('draft', 'published'));";
    db.apply(next, db.postgres() ? postgres : sqlite, !db.postgres());
    CHECK(db.query("SELECT value FROM items WHERE id = 1")[0][0]
              .as<std::string>() == "published");
    CHECK(db.query("SELECT value FROM items WHERE id = 2")[0][0]
              .as<std::string>() == "draft");
    CHECK_THROWS(db.query("INSERT INTO items(id, value) VALUES (3, 'old')"));
}

TEST_CASE(
    "SQL enables and disables DAO timestamps with their dependent objects",
    "[sql-migrations]") {
    Upgrade db({table("items", {field("value")})});
    db.query("INSERT INTO items(id, value) VALUES (1, 'keep')");
    auto next = db.desired;
    const auto original = db.desired;
    for (const auto* name : {"created_at", "updated_at"}) {
        auto stamp = field(name, ColumnType::datetime, true);
        stamp.timestamp = true;
        stamp.indexed = true;
        stamp.index_descending = true;
        next[0].columns.push_back(std::move(stamp));
    }
    const auto create =
        db.postgres()
            ? "CREATE INDEX items_created_at_idx ON items(created_at DESC);"
              "CREATE INDEX items_updated_at_idx ON items(updated_at DESC);"
            : "CREATE INDEX idx_5_items_created_at ON items(created_at DESC);"
              "CREATE INDEX idx_5_items_updated_at ON items(updated_at DESC);";
    db.apply(
        next,
        std::string(db.postgres()
                        ? "ALTER TABLE items ADD COLUMN created_at "
                          "TIMESTAMPTZ(3);ALTER TABLE items ADD COLUMN "
                          "updated_at TIMESTAMPTZ(3);"
                        : "ALTER TABLE items ADD COLUMN created_at DATETIME;"
                          "ALTER TABLE items ADD COLUMN updated_at DATETIME;") +
            create);
    CHECK(db.query("SELECT updated_at FROM items WHERE id = 1")[0][0].isNull());
    db.query("UPDATE items SET value = 'changed' WHERE id = 1");
    CHECK_FALSE(
        db.query("SELECT updated_at FROM items WHERE id = 1")[0][0].isNull());
    db.query("INSERT INTO items(id, value) VALUES (2, 'new')");
    CHECK_FALSE(
        db.query("SELECT created_at FROM items WHERE id = 2")[0][0].isNull());
    const auto drop = db.postgres()
                          ? "DROP TRIGGER _drakoforge_timestamps ON items; "
                            "DROP FUNCTION _drakoforge_ts_items();"
                            "DROP INDEX items_created_at_idx; DROP INDEX "
                            "items_updated_at_idx;"
                          : "DROP TRIGGER app_ts_items_insert; DROP TRIGGER "
                            "app_ts_items_update;"
                            "DROP INDEX idx_5_items_created_at; DROP INDEX "
                            "idx_5_items_updated_at;";
    db.apply(original, std::string(drop) +
                           "ALTER TABLE items DROP COLUMN created_at; "
                           "ALTER TABLE items DROP COLUMN updated_at;");
    CHECK(db.query("SELECT value FROM items WHERE id = 1")[0][0]
              .as<std::string>() == "changed");
    CHECK_THROWS(db.query("SELECT updated_at FROM items"));
}
