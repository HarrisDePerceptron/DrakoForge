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

// Append explicit migrations in ID order.
inline const auto app_schema =
    managed_schema<UserDao, SocialPostDao, SocialCommentDao, SocialLikeDao,
                   TodoListDao, TodoItemDao>({});

inline int serve(const std::filesystem::path& root) {
    const auto config = load_config<Config>(root);
    return run_http_server(
        drogon::app(), root, config.server,
        [&config](ServerRuntime& runtime) -> drogon::Task<> {
            DatabaseTarget target{runtime.config().database_path,
                                  config.postgres_connection};
            const auto mode = target.startup_mode(config.migrate_on_startup);
            auto result = co_await prepare_managed_database(std::move(target),
                                                            app_schema, mode);
            auto services =
                co_await initialize_services(*result.database, config, runtime);
            register_app_routes(runtime, services);
        });
}

inline int migrate(const std::filesystem::path& root, MigrationMode mode) {
    const auto config = load_config<Config>(root);
    const auto resolved = resolve_server_config(root, config.server);
    return run_migration_command(
        {resolved.database_path, config.postgres_connection}, app_schema, mode);
}

}
