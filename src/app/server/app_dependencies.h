#pragma once

#include <memory>
#include <string>

namespace APP_NAMESPACE {

class UserService;
class SocialService;
class TodoListService;
class TodoItemService;

struct PublicUrlPrefix {
    std::string value;
};

struct AppDependencies {
    std::shared_ptr<const UserService> users;
    std::shared_ptr<const SocialService> social;
    std::shared_ptr<const TodoListService> todo_lists;
    std::shared_ptr<const TodoItemService> todo_items;
    PublicUrlPrefix public_url_prefix;
};

}
