#pragma once

#include "database_backend.h"

namespace APP_NAMESPACE {

using SchemaSnapshot = std::vector<TableSchema>;

enum class MigrationAction { status, apply, baseline, verify };

void check_migrations(const std::filesystem::path& directory,
                      SchemaSnapshot expected);

std::optional<std::filesystem::path>
generate_migration(const std::filesystem::path& directory, std::string name,
                   SchemaSnapshot expected, bool manual);

drogon::Task<std::vector<std::string>>
run_migrations(const DatabaseBackendPtr& database,
               const std::filesystem::path& directory, SchemaSnapshot expected,
               MigrationAction action);

namespace detail {

std::vector<std::string> sqlite_schema_sql(const TableSchema& table,
                                           bool create);
std::vector<std::string> postgres_schema_sql(const TableSchema& table,
                                             bool create);
std::string sqlite_add_column(std::string_view table,
                              const DatabaseColumn& column);
std::string postgres_add_column(std::string_view table,
                                const DatabaseColumn& column);

}

}
