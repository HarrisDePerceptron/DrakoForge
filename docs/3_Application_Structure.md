# Application Structure

The application defines records, business rules, and HTTP endpoints. The framework provides the server runtime, database primitives, routing, authentication, and response helpers.

## Project layout

| Path | Responsibility |
| --- | --- |
| `src/main.cpp` | Calls the application entry point. |
| `src/app/server/` | Configures startup, wires services, and registers routes. |
| `src/app/server/routes/` | Defines inline handlers and route registration in `route.h` and holds HTTP payload headers. |
| `src/app/services/` | Implements business rules, coordinates DAOs, and wires services in `services.h`. |
| `src/app/dao/` | Defines persisted records and database queries. |
| `src/framework/` | Provides reusable database, CRUD, HTTP, and support code. |
| `views/` and `public/` | Hold server-rendered templates and browser assets. |
| `tests/` | Holds Catch2 unit and integration tests. |

## Startup

`src/main.cpp` forwards `argc` and `argv` to `forge().run(argc, argv)`.
The framework handles HTTP startup and the `migrate` commands.
In `src/app/server/server.h`, `forge()` registers the service initializer
with `.setup(initialize_services)` and passes the app to
`register_app_routes()`. The initializer takes `Daos` by value. Its fields declare the managed
schema. Route registration uses `.routes(...)` to declare the route modules.

For HTTP startup, the framework creates the `ServerRuntime`, prepares the
database at the resolved path, and awaits the app's service initializer.
It then calls route modules in registration order. Each module takes the
runtime and can also take the service container. Applications that manage
their own startup can call `run_http_server()` directly.

## Follow a request

An HTTP handler parses transport inputs and calls a service. The service applies domain rules and calls its DAO. The handler returns a response using `api_ok()` or `api_error()`. Unexpected exceptions reach the shared exception hook.

## Choose the right layer

Add domain-specific features under `src/app/`. Inspect the framework’s routing, CRUD, and DAO extension points before introducing a new API. See [Build a Feature](/docs/build-a-feature) for a complete example.
