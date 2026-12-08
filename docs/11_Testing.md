# Testing

## Example

Save this as `tests/e2e/todo_example_tests.cpp`. It signs in, creates a todo
list, and reads it back through the app's HTTP endpoints.

```cpp
#include "support/app_http.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("A todo list can be read back after creation", "[e2e][todo-example]") {
    const auto& token = e2e_account().token;

    const auto created = e2e_response_item(
        e2e_request(drogon::Post, "/api/todo-lists", token,
                    R"({"title":"Weekend errands"})"),
        drogon::k201Created);
    REQUIRE(created["id"].asInt64() > 0);

    const auto path = "/api/todo-lists/" + created["id"].asString();
    const auto saved = e2e_response_item(
        e2e_request(drogon::Get, path, token), drogon::k200OK);
    CHECK(saved["id"] == created["id"]);
    CHECK(saved["title"].asString() == "Weekend errands");
}
```

Run the test from the project root.

```sh
xmake run app_e2e_tests '[todo-example]'
```

The fixture starts the app through `forge().run_server(root, server, settings)`
and gives it a temporary SQLite database. `e2e_response_item()` checks the HTTP
status and returns the single item from the JSON response.

## Where tests belong

Put each behavior in the smallest test that can catch the failure. Use focused
tests for individual rules, integration tests for component interactions, and
E2E tests for real app workflows. [Software Engineering at Google](https://abseil.io/resources/swe-book/html/ch11.html)

| Location | What to test there |
| --- | --- |
| `tests/app/` | Application configuration, demo accounts, and service behavior. |
| `tests/framework/` | Framework contracts, including DAO and database adapter behavior, configuration, workers, JWT, uploads, HTTP routing, and generic CRUD through synthetic widget routes. |
| `tests/e2e/` | Real endpoints through `forge().run_server(root, server, settings)`. For example, sign in, create a todo list, and read it back. |
| `tests/support/` | Shared fixtures and helpers, including the widget model, HTTP clients, and test password hasher. |
| `scripts/smoke_container.sh` | The packaged app, its static assets, and persistence after container recreation. |

Name each case after its observable behavior and give it its own data. Keep
closely related steps together and cover distinct failures in separate cases.
The E2E suite starts the app on the first request. Tests share a temporary
database, and most authenticated cases reuse one account and login.

## Run the suites

Run both Catch2 suites or select a focused group.

```sh
xmake test --output-on-failure
xmake run app_tests '[crud]'
xmake run app_e2e_tests '[social]'
xmake run app_e2e_tests '[todo]'
```

Xmake can run the two test executables in parallel. Catch2 runs cases in each
executable one at a time. See [Container CI and releases](/docs/development#section-container-ci-and-releases)
for the Docker smoke test.
