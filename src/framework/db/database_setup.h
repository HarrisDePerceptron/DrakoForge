#pragma once

#include "migrations.h"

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
};

template <typename... Daos>
ManagedSchema managed_schema(std::vector<Migration> migrations = {}) {
    return {{&Daos::schema...}, std::move(migrations)};
}

drogon::Task<MigrationResult>
prepare_managed_database(DatabaseTarget target, const ManagedSchema& schema,
                         MigrationMode mode);

int run_migration_command(DatabaseTarget target, const ManagedSchema& schema,
                          MigrationMode mode);

}
