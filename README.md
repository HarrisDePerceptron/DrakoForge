# Drako Forge

Build APIs in C++26 with just a few lines of code. Drako Forge provides
the foundations for building type-safe, database-backed web applications.

[Online documentation](https://harrisdeperceptron.github.io/DrakoForge/)

## Framework features

- [Composable, type-safe routing](docs/7_Routing.md#combine-route-groups)
- Consistent JSON responses
- [Code-first database migrations](docs/5_Database_and_DAOs.md#evolve-a-schema)
- [SQLite and experimental PostgreSQL](docs/12_Configuration.md#database)
- [Automatic CRUD generation](docs/8_CRUD.md)
- Coroutine-enabled, high-throughput I/O
- Built-in logging and [authentication](docs/9_Auth_and_Middleware.md)
- Automatic dependency injection
- [Environment and file configuration](docs/12_Configuration.md)
- [Automated testing with Catch2](docs/11_Testing.md)
- [Automatic OpenAPI documentation](docs/7_Routing.md#automatic-http-api-reference)
- [Interactive API testing](docs/7_Routing.md#try-requests-from-the-reference)

## Getting started

This Books API example shows how a request reaches SQLite through a route,
a service, and a DAO. The excerpts use the app's `APP_NAMESPACE`.

**Record and DAO** · `src/app/dao/records/book_record.h`

```cpp
struct BookFields {
    static constexpr std::string_view table_name = "books";
    Unique<std::string> title;
};

using Book = DaoRecord<BookFields>;
using BookDao = BaseDao<Book>;
```

**Service** · `src/app/services/book_service.h`

The service owns the DAO and returns book titles with paging metadata.

```cpp
class BookService {
  public:
    explicit BookService(BookDao books) : books_(std::move(books)) {}

    drogon::Task<PagedResult<std::string>> list(PageQuery page) const {
        auto rows = co_await books_.find().page(page).collect();
        co_return std::move(rows).map(
            [](const Book& book) { return book.title.value; });
    }

  private:
    BookDao books_;
};
```

**Route** · `src/app/server/routes/books.cpp`

The handler awaits the service and returns the result as JSON.

```cpp
drogon::Task<drogon::HttpResponsePtr>
list_books(std::shared_ptr<const BookService> service,
           drogon::HttpRequestPtr request) {
    auto books = co_await service->list(read_page(*request));
    co_return api_ok(*request, std::move(books));
}

void register_book_routes(ServerRuntime& runtime,
                                 std::shared_ptr<const BookService> service) {
    runtime.routes()
        .with(std::move(service))
        .get<"/api/books">(list_books)
        .build();
}
```

**Startup**

The async setup callback opens SQLite, initializes the DAO, seeds one book,
and registers the route before the server accepts requests. [Startup code](src/app/server/server.h)

```cpp
auto database = co_await open_sqlite_database(runtime.config().database_path);
auto books = co_await BookDao::init(database);
Book seed{{"The Hobbit"}};
co_await books.insert_if_absent<&Book::title>(std::move(seed));
register_book_routes(
    runtime, std::make_shared<BookService>(std::move(books)));
```

With the Books route wired up, start the app using the [native commands](#native)
and call the endpoint.

```sh
curl -fsS http://127.0.0.1:8080/api/books
```

The response includes these fields along with paging and request metadata.

```json
{"success": true, "data": ["The Hobbit"]}
```

## Development

### Native

Debug builds enable ASan, UBSan and static analysis. Release builds use
`-O3` and LTO. Both treat compiler warnings as errors. See the
[build options](docs/10_Development.md#build-policy) for installation and
independent analyzer switches.

Install Xmake, a C++26 toolchain with `std::println` support, `clang-format`
(or Xcode's formatter on macOS), clang-tidy, Cppcheck, and Node.js with npm. The default build uses
SQLite. See the [experimental PostgreSQL build instructions](docs/10_Development.md#postgresql-integration-tests)
for the opt-in configuration. The first build needs network access or cached
dependencies.

```sh
npm ci
xmake f -m debug
xmake
xmake run app_server
```

Open <http://127.0.0.1:8080>.

### Docker

Install Docker Engine with Buildx and Compose v2, then run the following
commands from the project root.

```sh
export DEV_UID="$(id -u)" DEV_GID="$(id -g)"
mkdir -p build .xmake node_modules public/uploads
docker compose -f compose.dev.yaml up --build
```

Open <http://127.0.0.1:8081>. The server restarts after each successful rebuild.

Both development setups use `test_user` / `test_password` for the local demo.

## Testing

Run both Catch2 suites with `xmake test --output-on-failure`. Xmake can run the
two executables in parallel. Catch2 runs cases in each executable one at a time.

- `app_tests` runs application unit and integration tests in `tests/app/` and
  framework tests in `tests/framework/`. The framework tests use synthetic HTTP
  routes to exercise routing, CRUD, and middleware.
- `app_e2e_tests` covers the real app endpoints in `tests/e2e/`. It starts the
  app through `serve()` on the first request. Most authenticated cases share one
  account and login.

Run a focused group with its Catch2 tag.

```sh
xmake run app_tests '[config]'
xmake run app_e2e_tests '[social]'
xmake run app_e2e_tests '[todo]'
```

After wiring up the Books app, save this test as `tests/e2e/books_tests.cpp`.

```cpp
#include "support/app_http.h"
#include <catch2/catch_test_macros.hpp>

TEST_CASE("GET /api/books returns the seeded book", "[e2e][books]") {
    const auto response = e2e_get("/api/books");

    REQUIRE(response->statusCode() == drogon::k200OK);
    const auto json = response->getJsonObject();
    REQUIRE(json);
    CHECK((*json)["success"].asBool());
    REQUIRE((*json)["data"].size() == 1);
    CHECK((*json)["data"][0].asString() == "The Hobbit");
}
```

Run the Books case with `xmake run app_e2e_tests '[books]'`. See the
[Testing guide](docs/11_Testing.md) for where to add tests and how CI runs them.

## Project layout

| Path | Contents |
| --- | --- |
| `src/main.cpp` | App entry point |
| `src/framework/` | Reusable framework code |
| `src/app/server/` | Startup and HTTP routes |
| `src/app/services/` and `src/app/dao/` | Business logic and database access |
| `views/` and `public/` | Templates and browser assets |
| `tests/` | Catch2 tests |
| `docs/` | Sources for the built-in guide at `/docs` |

See the [full guide](docs/1_Getting_Started.md) for configuration and framework examples, and the [development guide](docs/10_Development.md) for Docker and release commands.

To preview the static guide locally, run `npm ci`, `npm run build:docs`, and
`python3 -m http.server 8000 --bind 127.0.0.1 --directory build/docs-site`, then
open `http://127.0.0.1:8000/`.
