#include "todo_list_service.h"

#include "todo_title.h"

namespace APP_NAMESPACE {

void TodoListService::validate_create(Create& input) const {
    todo_detail::normalize_title(input.title);
}

void TodoListService::validate_patch(Patch& input) const {
    if (auto& title = Policy::patch_value<&TodoList::title>(input))
        todo_detail::normalize_title(*title);
}

drogon::Task<PagedResult<TodoListService::Response>>
TodoListService::list_for(UserRecord::Id owner, PageQuery page,
                          Filters filters) const {
    filters.equal<&TodoList::owner_id>(owner);
    return this->list(page, std::move(filters));
}

drogon::Task<TodoListService::Response>
TodoListService::create_for(UserRecord::Id owner, Create input) const {
    input.owner_id = owner;
    return this->create(std::move(input));
}

drogon::Task<bool> TodoListService::owns(UserRecord::Id owner, Id id) const {
    const auto list = co_await this->dao().find_by_id(id).collect();
    co_return list && list->owner_id.value.key() == owner;
}

}
