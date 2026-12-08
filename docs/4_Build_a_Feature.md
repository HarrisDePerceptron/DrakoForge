# Build a Feature

The todo demo traces a feature from database schema to a browser interface. Open [Todos](/todos) after signing in.

## Define records and DAOs

`src/app/dao/records/todo_records.h` defines `TodoList` and `TodoItem`. A list has a title and an owner. An item has a title, a completion flag, and a required reference to its parent list.

`src/app/dao/todo_dao.h` uses plain DAOs for both records:

```cpp
using TodoListDao = BaseDao<TodoList>;
using TodoItemDao = BaseDao<TodoItem>;
```

## Initialize the services

The framework initializes the parent DAO before the item DAO using the field order in `Daos`. The initializer in `src/app/services/services.h` creates both services and shares the list service with the item service for parent ownership checks.

The services apply rules such as normalizing titles and setting the owner of a new list from the signed-in account.

## Register the routes

`src/app/server/routes/todos.cpp` mounts `/api/todo-lists` and `/api/todo-items`. Both groups use `Auth()` and callable ownership middleware for record operations.

| Operation | Request |
| --- | --- |
| Create a list | `POST /api/todo-lists` with `{"title":"Groceries"}` |
| Create an item in list 1 | `POST /api/todo-items` with `{"list_id":1,"title":"Buy milk"}` |
| List items in list 1 | `GET /api/todo-items?list_id=1` |
| Complete item 1 | `PATCH /api/todo-items/1` with `{"done":true}` |
| Fetch a user’s own lists | `GET /api/users/1/todo-lists` when signed in as user 1 |

## Test the feature

The todo E2E tests exercise the CRUD lifecycle, validation, and isolation
between accounts. Use the shared app fixture when testing a new endpoint.
[Testing](/docs/testing)

```sh
xmake run app_e2e_tests '[todo]'
xmake test --output-on-failure
```
