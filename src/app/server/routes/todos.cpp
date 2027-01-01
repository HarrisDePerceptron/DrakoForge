#include "route.h"

#include "app/services/todo_item_service.h"
#include "app/services/todo_list_service.h"
#include "app/services/user_service.h"
#include "framework/auth/auth.h"
#include "framework/crud/crud_router.h"
#include "framework/http/json_response.h"
#include "framework/http/pagination.h"

#include <drogon/drogon.h>

#include <concepts>
#include <string>
#include <utility>

namespace APP_NAMESPACE {

namespace {

using namespace drogon;

// The awaiting route owns the service and its DAO for this call.
Task<UserRecord::Id> require_todo_owner(const UserService& users,
                                        const HttpRequest& request) {
    const auto owner = co_await users.find_id(get_current_username(request));
    if (!owner)
        throw AuthenticationRequired("Sign in to use your todo lists.");
    co_return *owner;
}

template <typename Service>
auto require_record_owner(std::shared_ptr<const UserService> users,
                          std::shared_ptr<const Service> service) {
    return [users = std::move(users),
            service = std::move(service)](const HttpRequestPtr& request) {
        const auto execute =
            [](decltype(users) users_arg, decltype(service) service_arg,
               HttpRequestPtr request_arg) static -> Task<HttpResponsePtr> {
            const auto& path = request_arg->getRoutingParameters();
            if (path.empty())
                co_return nullptr;

            const auto id = parse_crud_integer<TodoList::Id>(path.front());
            const auto owner =
                co_await require_todo_owner(*users_arg, *request_arg);
            if (!co_await service_arg->owns(owner, id))
                co_return api_error(*request_arg, k404NotFound, "NOT_FOUND",
                                    "Resource not found.");

            co_return nullptr;
        };
        return execute(users, service, request);
    };
}

TodoItemService::ListQuery read_item_query(const HttpRequest& request) {
    for (const auto& [name, value] : request.parameters()) {
        if (name != "page" && name != "per_page" && name != "list_id")
            throw CrudValidationError("Unknown item filter.");
    }
    const auto list_id =
        parse_crud_integer<TodoList::Id>(request.getParameter("list_id"));
    if (list_id <= 0)
        throw CrudValidationError("Use a positive list_id as the item filter.");
    return {list_id};
}

template <typename Service>
class TodoRouter final : public CrudRouter<Service> {
    using Base = CrudRouter<Service>;

    using typename Base::Items;
    using typename Base::Policy;
    using typename Base::Request;
    using typename Base::Response;

  public:
    TodoRouter(std::shared_ptr<const Service> service,
               std::shared_ptr<const UserService> users)
        : Base(std::move(service)), users_(std::move(users)) {}

  protected:
    Task<Items> list(const Request& request, PageQuery page) const override {
        const auto owner = co_await require_todo_owner(*users_, request);
        if constexpr (std::same_as<Service, TodoListService>) {
            co_return co_await this->service().list_for(
                owner, page, read_crud_filters<Service>(request));
        } else {
            co_return co_await this->service().list_for(
                owner, read_item_query(request).list_id, page);
        }
    }

    Task<Response> create(const Request& request) const override {
        const auto owner = co_await require_todo_owner(*users_, request);
        co_return co_await this->service().create_for(
            owner, Policy::parse_create(this->object_body(request)));
    }

  private:
    std::shared_ptr<const UserService> users_;
};

Task<CrudPage<TodoListService>>
list_user_todos(std::shared_ptr<const UserService> users,
                std::shared_ptr<const TodoListService> todo_lists,
                HttpRequestPtr request, std::string user_id) {
    const auto id = parse_crud_integer<UserRecord::Id>(user_id);
    if (id <= 0)
        throw RequestValidationError("Invalid user ID.");

    const auto owner = co_await require_todo_owner(*users, *request);
    if (id != owner)
        co_return api_error(*request, k404NotFound, "NOT_FOUND",
                            "Resource not found.");

    auto lists = co_await todo_lists->list_for(
        owner, read_page(*request, 100),
        read_crud_filters<TodoListService>(*request));
    co_return std::move(lists);
}

Task<HttpResponsePtr> todo_page(std::string asset_prefix, HttpRequestPtr) {
    HttpViewData data;
    data.insert("public_url_prefix", asset_prefix);
    co_return HttpResponse::newHttpViewResponse("AppViews::todos", data);
}

}

void register_todo_routes(ServerRuntime& runtime,
                          std::shared_ptr<const UserService> users,
                          std::shared_ptr<const TodoListService> todo_lists,
                          std::shared_ptr<const TodoItemService> todo_items,
                          const PublicUrlPrefix& asset_prefix) {
    runtime.routes().with(asset_prefix.value).get<"/todos">(todo_page).build();

    auto lists =
        std::make_shared<TodoRouter<TodoListService>>(todo_lists, users);
    lists
        ->route<"/api/todo-lists">(runtime, Auth(),
                                   require_record_owner(users, todo_lists))
        .build();

    auto items =
        std::make_shared<TodoRouter<TodoItemService>>(todo_items, users);
    items
        ->route<"/api/todo-items">(runtime, Auth(),
                                   require_record_owner(users, todo_items))
        .build();

    runtime.routes<"/api/users">()
        .with(users, todo_lists)
        .get<"/{1}/todo-lists">(Auth(), list_user_todos)
        .document(ApiDoc("List user todos").error(404, "Resource not found"))
        .build();
}

}
