#include "todo_item_service.h"

#include "todo_title.h"

namespace APP_NAMESPACE {

void TodoItemService::validate_create(Create& input) const {
    todo_detail::normalize_title(input.title);
}

void TodoItemService::validate_patch(Patch& input) const {
    if (auto& title = Policy::patch_value<&TodoItem::title>(input))
        todo_detail::normalize_title(*title);
}

drogon::Task<PagedResult<TodoItemService::Response>>
TodoItemService::list_for(UserRecord::Id owner, TodoList::Id list_id,
                          PageQuery page) const {
    if (!co_await lists_->owns(owner, list_id))
        co_return page.finish(std::vector<Response>{});
    Filters filters;
    filters.equal<&TodoItem::list_id>(list_id);
    co_return co_await this->list(page, std::move(filters));
}

drogon::Task<TodoItemService::Response>
TodoItemService::create_for(UserRecord::Id owner, Create input) const {
    if (!co_await lists_->owns(owner, input.list_id.value.key()))
        throw CrudValidationError("Choose an available list.");
    co_return co_await this->create(std::move(input));
}

drogon::Task<bool> TodoItemService::owns(UserRecord::Id owner, Id id) const {
    const auto item = co_await this->dao().find_by_id(id).collect();
    if (!item)
        co_return false;
    co_return co_await lists_->owns(owner, item->list_id.value.key());
}

}
