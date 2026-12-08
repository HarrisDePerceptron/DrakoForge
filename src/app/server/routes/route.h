#pragma once

#include "app/config.h"
#include "app/server/app_dependencies.h"
#include "framework/http/drakoforge_app.h"
#include "framework/http/server_runtime.h"

#include <memory>

namespace APP_NAMESPACE {

using ServerApp = DrakoForgeApp<Config, AppDependencies>;

namespace route_detail {

void register_demo_routes(ServerRuntime& runtime);
#ifdef APP_INCLUDE_DOCS
void register_docs_routes(ServerRuntime& runtime);
#endif
void register_auth_routes(ServerRuntime& runtime,
                          std::shared_ptr<const UserService> users,
                          const Tokens& tokens);
void register_social_routes(ServerRuntime& runtime,
                            std::shared_ptr<const UserService> users,
                            std::shared_ptr<const SocialService> social,
                            const Tokens& tokens,
                            const PublicUrlPrefix& asset_prefix);
void register_todo_routes(ServerRuntime& runtime,
                          std::shared_ptr<const UserService> users,
                          std::shared_ptr<const TodoListService> todo_lists,
                          std::shared_ptr<const TodoItemService> todo_items,
                          const PublicUrlPrefix& asset_prefix);
void register_upload_routes(ServerRuntime& runtime);
void register_content_routes(ServerRuntime& runtime);

}

inline void register_app_routes(ServerApp& app) {
    app.routes(route_detail::register_demo_routes)
#ifdef APP_INCLUDE_DOCS
        .routes(route_detail::register_docs_routes)
#endif
        .routes(route_detail::register_auth_routes)
        .routes(route_detail::register_social_routes)
        .routes(route_detail::register_todo_routes)
        .routes(route_detail::register_upload_routes)
        .routes(route_detail::register_content_routes);
}

}
