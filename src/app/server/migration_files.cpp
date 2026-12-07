#include "framework/db/sql_migrations.h"

#include "app_migration_files.h"

namespace APP_NAMESPACE {

std::span<const MigrationFile> app_migration_files() {
    return embedded_migration_files;
}

}
