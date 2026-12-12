#pragma once

#include "todo_list_service.h"

#include <memory>
#include <utility>

namespace APP_NAMESPACE {

class TodoItemService final
    : public CrudService<TodoItemDao, CrudExcludeFromPatch<&TodoItem::list_id>,
                         CrudExcludeFromFilters<&TodoItem::id, &TodoItem::title,
                                                &TodoItem::done>> {
  public:
    struct ListQuery {
        TodoList::Id list_id;
    };
    TodoItemService(TodoItemDao dao,
                    std::shared_ptr<const TodoListService> lists)
        : CrudService(std::move(dao)), lists_(std::move(lists)) {}

    drogon::Task<PagedResult<Response>>
    list_for(UserRecord::Id owner, TodoList::Id list_id, PageQuery page) const;
    drogon::Task<Response> create_for(UserRecord::Id owner, Create input) const;
    drogon::Task<bool> owns(UserRecord::Id owner, Id id) const;

  protected:
    void validate_create(Create& input) const override;
    void validate_patch(Patch& input) const override;

  private:
    std::shared_ptr<const TodoListService> lists_;
};

}
