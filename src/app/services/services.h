#pragma once

#include "app/config.h"
#include "app/dao/daos.h"
#include "framework/http/server_runtime.h"
#include "password_hasher.h"
#include "social_service.h"
#include "todo_item_service.h"
#include "todo_list_service.h"
#include "user_service.h"

#include <cstdio>
#include <memory>
#include <print>
#include <utility>

namespace APP_NAMESPACE {

struct Services {
    UserService users;
    SocialService social;
    std::shared_ptr<const TodoListService> todo_lists;
    std::shared_ptr<const TodoItemService> todo_items;
};

inline drogon::Task<std::shared_ptr<Services>>
// Startup awaits initialization before releasing the prepared state.
initialize_services(Daos daos, const Config& config,
                    const ServerRuntime& runtime) {
    auto list_service =
        std::make_shared<TodoListService>(std::move(daos.lists));
    auto item_service =
        std::make_shared<TodoItemService>(std::move(daos.items), list_service);
    auto services = std::make_shared<Services>(
        UserService(std::move(daos.users), PasswordHasher(runtime.workers())),
        SocialService(std::move(daos.posts), std::move(daos.comments),
                      std::move(daos.likes)),
        std::move(list_service), std::move(item_service));
    if (!config.test_user.empty()) {
        co_await services->users.configure_demo(config.test_user,
                                                config.test_password);
    } else if (const auto credentials = co_await services->users.seed_demo()) {
        std::println("Demo account created. Username: {} Password: {}",
                     credentials->username, credentials->password);
        std::fflush(stdout);
    }
    co_return services;
}

}
