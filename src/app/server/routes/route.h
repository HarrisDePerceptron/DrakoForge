#pragma once

#include "app/server/app_dependencies.h"
#include "framework/http/server_runtime.h"

#include <memory>

namespace APP_NAMESPACE {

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

inline void register_app_routes(ServerRuntime& runtime) {
    runtime.route(register_demo_routes);
#ifdef APP_INCLUDE_DOCS
    runtime.route(register_docs_routes);
#endif
    runtime.route(register_auth_routes);
    runtime.route(register_social_routes);
    runtime.route(register_todo_routes);
    runtime.route(register_upload_routes);
    runtime.route(register_content_routes);
#ifdef APP_INCLUDE_APIDOCS
    runtime.api_docs(ApiDocs()
                         .include_prefix("/api")
                         .include_prefix("/status")
                         .include_prefix("/public/uploads"));
#endif
}

}
