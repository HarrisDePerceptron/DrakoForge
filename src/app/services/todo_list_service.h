#pragma once

#include "app/dao/todo_dao.h"
#include "framework/crud/crud_service.h"

namespace APP_NAMESPACE {

class TodoListService final
    : public CrudService<TodoListDao,
                         CrudExcludeEverywhere<&TodoList::owner_id>> {
  public:
    using CrudService::CrudService;

    drogon::Task<PagedResult<Response>>
    list_for(UserRecord::Id owner, PageQuery page, Filters filters) const;
    drogon::Task<Response> create_for(UserRecord::Id owner, Create input) const;
    drogon::Task<bool> owns(UserRecord::Id owner, Id id) const;

  protected:
    void validate_create(Create& input) const override;
    void validate_patch(Patch& input) const override;
};

}
