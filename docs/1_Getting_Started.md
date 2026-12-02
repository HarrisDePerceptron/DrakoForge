# Getting Started

Build `GET /api/books`, a single endpoint that reads book titles from SQLite
and returns paginated JSON. Follow it from server startup to the HTTP response.

Use the app's `APP_NAMESPACE` for the C++ snippets. For local setup, see
[Introduction](/docs/introduction#section-prerequisites).

## Record and DAO

In `src/app/dao/records/book_record.h`, define the `books` table and its DAO
using `framework/db/base_dao.h`. The framework supplies the integer ID.

```cpp
struct BookFields {
    static constexpr std::string_view table_name = "books";
    Unique<std::string> title;
};

using Book = DaoRecord<BookFields>;
using BookDao = BaseDao<Book>;
```

## Service

In `src/app/services/book_service.h`, use the book record header. The service
owns the DAO and maps each row to a title while keeping the paging metadata.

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

## Route

In `src/app/server/routes/books.h`, use the book service header and the
framework's server runtime, pagination, and JSON response helpers. Bind the
service to the route so the handler can return the requested page as JSON.

```cpp
inline drogon::Task<drogon::HttpResponsePtr>
list_books(std::shared_ptr<const BookService> service,
           drogon::HttpRequestPtr request) {
    auto books = co_await service->list(read_page(*request));
    co_return api_ok(*request, std::move(books));
}

inline void register_book_routes(ServerRuntime& runtime,
                                 std::shared_ptr<const BookService> service) {
    runtime.routes()
        .with(std::move(service))
        .get<"/api/books">(list_books)
        .build();
}
```

## Startup

In `src/app/server/server.h`, `serve()` loads the app config and calls
`run_http_server()`. The async setup callback opens SQLite, initializes
services, and mounts routes before the server accepts requests.

```cpp
const auto config = load_config<Config>(root);
return run_http_server(drogon::app(), root, config.server,
                       [&config](ServerRuntime& runtime) -> drogon::Task<> {
                           auto database = co_await open_sqlite_database(
                               runtime.config().database_path);
                           auto services = co_await initialize_services(
                               database, config, runtime);
                           register_app_routes(runtime, services);
                       });
```

In `src/app/server/services.h`, make the book service available from its header
and add this member to the end of `Services`.

```cpp
std::shared_ptr<const BookService> books;
```

In `src/app/server/services.cpp`, add this before constructing `Services` in
`initialize_services()`. It reuses the open database and seeds one title
across restarts.

```cpp
auto books = co_await BookDao::init(database);
Book seed{{"The Hobbit"}};
co_await books.insert_if_absent<&Book::title>(std::move(seed));
```

Pass `std::make_shared<BookService>(std::move(books))` as the final argument
to the existing `std::make_shared<Services>()` call.

In `src/app/server/routes.cpp`, use the books route and services headers,
then add this call to `register_app_routes()`.

```cpp
register_book_routes(runtime, services->books);
```

## Run and call the endpoint

Add the Books DAO to the app schema list in `src/app/dao/app_schema.cpp`.
Then run `xmake run drakoforge schema generate add_books` and review the
migration.

Once the Books API is wired up and the prerequisites are installed, start the
app from the project root. See [Introduction](/docs/introduction#section-build-and-run)
for the first build.

```sh
xmake run drakoforge schema apply
xmake run app_server
```

In another terminal, request the first page.

```sh
curl -fsS 'http://127.0.0.1:8080/api/books?page=1'
```

The response includes the seeded title and pagination metadata.

```json
{
  "success": true,
  "data": ["The Hobbit"],
  "meta": {
    "pagination": {"page": 1, "per_page": 20, "has_more": false}
  }
}
```

See [Testing](/docs/testing) for how to test an endpoint.
