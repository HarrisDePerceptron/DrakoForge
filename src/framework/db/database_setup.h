#pragma once

#include "sql_migrations.h"

#include <filesystem>
#include <optional>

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
