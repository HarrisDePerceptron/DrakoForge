#pragma once

#include "database_backend.h"

#include <map>
#include <optional>
#include <span>
#include <string_view>

namespace APP_NAMESPACE {

class MigrationContext {
  public:
    // SQL runs on the migration transaction. Use the backend's parameter
    // syntax for raw queries and bind values separately.
    drogon::Task<drogon::orm::Result>
    execute(std::string sql, std::vector<detail::QueryValue> values = {}) const;
    drogon::Task<> ensure_nullable_column(std::string table, std::string column,
                                          ColumnType type) const;
    // Validate identifiers now and execute the owned SQL when awaited.
    auto rename_column(std::string_view table, std::string_view from,
                       std::string_view to) const -> drogon::Task<>;
    drogon::Task<> set_not_null(std::string table, std::string column) const;
    // SQLite replacement definitions are the contents of CREATE TABLE (...).
    // Each destination column gets its value from the corresponding SELECT
    // expression. An empty projection copies the existing named columns.
    drogon::Task<> rebuild_sqlite_table(
        std::string table, std::string definitions,
        std::vector<std::pair<std::string, std::string>> projection = {}) const;
    drogon::orm::ClientType driver() const;
    drogon::Task<> refresh_timestamps(std::string table) const {
        return tx_.backend().refresh_migration_timestamps(tx_,
                                                          std::move(table));
    }

  private:
    friend class SchemaRunner;

    MigrationContext(const DaoTransaction& tx, std::string schema, bool rebuild)
        : tx_(tx), schema_(std::move(schema)), rebuild_(rebuild) {}

    std::string qualified(std::string_view table) const;
    drogon::Task<> copy_sqlite_table(
        std::string table, std::string definitions,
        std::vector<std::pair<std::string, std::string>> projection) const;

    const DaoTransaction& tx_;
    std::string schema_;
    bool rebuild_;
};

struct Migration {
    std::string id;
    std::function<drogon::Task<>(MigrationContext&)> apply;
    // SQLite may need to replace a table for changes such as NOT NULL.
    bool rebuild_sqlite = false;
    std::string checksum;
    bool requires_confirmation = false;
};

struct SqlMigrationPolicy {
    std::vector<std::pair<std::string, std::string>> baseline;
    std::optional<std::vector<std::string>> approved;
    bool scratch = false;
    bool logical_baseline = false;
    bool reconcile_history = false;
    std::map<std::string, std::map<std::string, std::string>> artifacts;
};

std::string migration_checksum(std::string_view contents);
std::string table_schema_fingerprint(const TableSchema& table);

enum class MigrationMode { apply, validate, status, adopt };

struct MigrationReport {
    std::vector<std::string> changes;
    std::vector<std::string> issues;
    std::vector<std::string> pending;
    bool confirmation_required = false;

    bool current() const { return changes.empty() && issues.empty(); }
};

class PreparedDatabase {
  public:
    const DatabaseBackendPtr& backend() const { return database_; }
    void require_table(const TableSchema& table) const;

  private:
    friend class SchemaRunner;

    PreparedDatabase(DatabaseBackendPtr database,
                     std::vector<std::pair<std::string, std::string>> tables)
        : database_(std::move(database)), tables_(std::move(tables)) {}

    DatabaseBackendPtr database_;
    std::vector<std::pair<std::string, std::string>> tables_;
};

struct MigrationResult {
    std::optional<PreparedDatabase> database;
    MigrationReport report;
};

drogon::Task<MigrationResult>
prepare_database(DatabaseBackendPtr database, std::vector<TableSchema> tables,
                 std::span<const Migration> migrations, MigrationMode mode,
                 std::optional<SqlMigrationPolicy> sql = std::nullopt);

}
