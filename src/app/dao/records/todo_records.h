#pragma once

#include "user_records.h"
#include "framework/db/base_dao.h"
#include <optional>
#include <string>
namespace APP_NAMESPACE {

struct TodoListFields {
    static constexpr std::string_view table_name = "todo_lists";

    Indexed<RequiredForeign<UserRecord>> owner_id;
    std::string title;
    std::optional<std::string> new_field;
    std::string new_field_added;
};
using TodoList = DaoRecord<TodoListFields>;

struct TodoItemFields {
    static constexpr std::string_view table_name = "todo_items";

    Indexed<RequiredForeign<TodoList>> list_id;
    std::string title;
    Default<bool, false> done;
};
using TodoItem = DaoRecord<TodoItemFields>;

}
