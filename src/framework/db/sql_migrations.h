#pragma once

#include "migrations.h"

namespace APP_NAMESPACE {

struct MigrationFile {
    std::string_view name;
    std::string_view contents;
};

struct SqlMigrationBatch {
    std::vector<Migration> migrations;
    SqlMigrationPolicy policy;
};

SqlMigrationBatch load_sql_migrations(std::span<const MigrationFile> files,
                                      bool postgres);

drogon::Task<SqlMigrationBatch>
generate_local_sql_migrations(const std::filesystem::path& directory,
                              std::span<const MigrationFile> embedded,
                              const std::vector<TableSchema>& tables,
                              bool postgres, DatabaseBackendPtr target = {});

drogon::Task<>
reconcile_local_sql_history(SqlMigrationBatch& batch,
                            const std::vector<TableSchema>& tables);

}
