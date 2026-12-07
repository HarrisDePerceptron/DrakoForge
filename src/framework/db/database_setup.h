#pragma once

#include "sql_migrations.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <stdexcept>

namespace APP_NAMESPACE {

struct DatabaseTarget {
    std::filesystem::path sqlite_path;
    std::string postgres_connection;

    MigrationMode startup_mode(std::optional<bool> migrate_on_startup) const;
};

using TableSchemaFactory = TableSchema (*)(const DatabaseBackendPtr&);

struct ManagedSchema {
    std::vector<TableSchemaFactory> tables;
    std::vector<Migration> migrations;
    std::span<const MigrationFile> files;
    bool sql_managed = false;

    bool uses_sql() const { return sql_managed || !files.empty(); }
};

class SchemaBuilder {
  public:
    template <typename Dao> void add_dao() {
        const TableSchemaFactory factory = &Dao::schema;
        if (std::ranges::find(tables_, factory) != tables_.end())
            throw std::invalid_argument("DAO schema already registered");
        tables_.push_back(factory);
    }

    ManagedSchema build() && { return {std::move(tables_), {}, {}}; }

  private:
    std::vector<TableSchemaFactory> tables_;
};

template <typename... Daos>
ManagedSchema managed_schema(std::vector<Migration> migrations = {}) {
    return {{&Daos::schema...}, std::move(migrations), {}};
}

drogon::Task<MigrationResult> prepare_managed_database(
    DatabaseTarget target, const ManagedSchema& schema, MigrationMode mode,
    std::filesystem::path source_migrations = {},
    std::optional<std::vector<std::string>> approved = std::nullopt);

int run_migration_command(DatabaseTarget target, const ManagedSchema& schema,
                          MigrationMode mode, bool yes = false);

}
