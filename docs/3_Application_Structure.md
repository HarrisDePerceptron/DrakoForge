# Application Structure

The application defines records, business rules, and HTTP endpoints. The framework provides the server runtime, database primitives, routing, authentication, and response helpers.

## Project layout

| Path | Responsibility |
| --- | --- |
| `src/main.cpp` | Calls the application entry point. |
| `src/app/server/` | Configures startup, wires services, and registers routes. |
| `src/app/server/routes/` | Defines handlers in separate route modules and wires them together in `route.h`. |
| `src/app/routes/dto/` | Defines HTTP request and response payloads. |
| `src/app/services/` | Implements business rules, coordinates DAOs, and wires services in `services.h`. |
| `src/app/dao/` | Defines persisted records and database queries. |
| `src/framework/` | Provides reusable database, CRUD, HTTP, and support code. |
| `views/` and `public/` | Hold server-rendered templates and browser assets. |
| `tests/` | Holds Catch2 unit and integration tests. |

## Startup

`src/main.cpp` forwards `argc` and `argv` to `forge().run(argc, argv)`.
The framework handles HTTP startup and the `migrate` commands.
In `src/app/server/server.h`, `forge()` chains `.setup(setup_server)` and
`.route(register_app_routes)`. The setup function takes `Daos` by value and
calls `initialize_services()`. The DAO fields declare the managed schema.

For HTTP startup, the framework creates the `ServerRuntime`, prepares the
configured database, and awaits the app's service initializer.
`register_app_routes(ServerRuntime&)` then calls `runtime.route(...)` for each
module in order. The framework supplies `ServerRuntime&` and `const Tokens&`
and matches other parameters by exact type against the top-level fields
returned by setup. A missing or ambiguous match fails startup. Modules
registered directly with the app builder's `.routes(...)` check dependencies
at compile time. Bind owning service handles or copy values with `.with(...)`
when a handler needs a dependency after route registration.

## Follow a request

An HTTP handler parses transport inputs and calls a service. The service applies domain rules and calls its DAO. The handler returns a response using `api_ok()` or `api_error()`. Unexpected exceptions reach the shared exception hook.

## Choose the right layer

Add domain-specific features under `src/app/`. Inspect the framework’s routing, CRUD, and DAO extension points before introducing a new API. See [Build a Feature](/docs/build-a-feature) for a complete example.
