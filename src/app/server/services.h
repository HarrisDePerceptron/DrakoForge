#pragma once

#include "app_namespace.h"

#include "app/services/social_service.h"
#include "app/services/todo_service.h"
#include "app/services/user_service.h"
#include "framework/db/migrations.h"

#include <memory>

namespace APP_NAMESPACE {

struct Config;
class ServerRuntime;

struct TodoServices {
    std::shared_ptr<const TodoListService> lists;
    std::shared_ptr<const TodoItemService> items;
};

drogon::Task<TodoServices>
initialize_todo_services(const PreparedDatabase& database);

struct Services {
    UserService users;
    SocialService social;
    TodoServices todos;
};

drogon::Task<std::shared_ptr<Services>>
initialize_services(const PreparedDatabase& database, const Config& config,
                    const ServerRuntime& runtime);

}
