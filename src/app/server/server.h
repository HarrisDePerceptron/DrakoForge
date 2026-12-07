#pragma once

#include "app/config.h"
#include "app/dao/social_dao.h"
#include "app/dao/todo_dao.h"
#include "app/dao/user_dao.h"
#include "framework/db/database_setup.h"
#include "framework/http/server.h"
#include "framework/http/server_runtime.h"
#include "framework/support/base_config.h"
#include "routes.h"
#include "services.h"

#include <drogon/HttpAppFramework.h>

#include <filesystem>

namespace APP_NAMESPACE {

std::span<const MigrationFile> app_migration_files();

inline ManagedSchema app_schema() {
    auto schema = managed_schema<UserDao, SocialPostDao, SocialCommentDao,
                                 SocialLikeDao, TodoListDao, TodoItemDao>();
    schema.files = app_migration_files();
    schema.sql_managed = true;
    return schema;
}

inline int serve(const std::filesystem::path& root) {
    const auto config = load_config<Config>(root);
    return run_http_server(
        drogon::app(), root, config.server,
        [&config, &root](ServerRuntime& runtime) -> drogon::Task<> {
            DatabaseTarget target{runtime.config().database_path,
                                  config.postgres_connection};
            const auto mode = target.startup_mode(config.migrate_on_startup);
            const auto schema = app_schema();
            auto source = root / "src/app/migrations";
            if (!std::filesystem::is_regular_file(root / "xmake.lua"))
                source.clear();
            auto result = co_await prepare_managed_database(
                std::move(target), schema, mode, std::move(source));
            auto services =
                co_await initialize_services(*result.database, config, runtime);
            register_app_routes(runtime, services);
        });
}

inline int migrate(const std::filesystem::path& root, MigrationMode mode,
                   bool yes = false) {
    const auto config = load_config<Config>(root);
    const auto resolved = resolve_server_config(root, config.server);
    return run_migration_command(
        {resolved.database_path, config.postgres_connection}, app_schema(),
        mode, yes);
}

}
