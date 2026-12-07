# Services

Services implement business rules and own initialized DAOs. Route handlers deal with HTTP input and output while delegating the operation to the service.

## Wire dependencies once

Declare service DAOs in `Daos` under `src/app/dao/`. The framework initializes them in field order and passes the aggregate by value to `initialize_services()`. Move each DAO into its service. Add the service to the application’s `Services` container. Route registration can then bind a shared handle to that container.

```cpp
auto users = co_await UserDao::init(database);
auto user_service = UserService(std::move(users),
                                PasswordHasher(runtime.workers()));
```

## Put business rules in the service

Keep rules such as title normalization, parent ownership, and transaction coordination close to the operations that rely on them. For generated CRUD services, override `validate_create()` or `validate_patch()` when a request needs additional validation or normalization.

A service may return a `PagedResult<T>` to preserve pagination. To project the result, call `std::move(result).map(mapper)` before passing it to `api_ok()`.

## Run blocking work

Database operations already use coroutine APIs. For synchronous filesystem or CPU work needed inside an HTTP handler, bind the runtime and await its bounded worker pool.

```cpp
auto file = co_await runtime.run_blocking([&runtime, &name] {
    return runtime.uploads().find(name);
});
```

Keep borrowed objects alive until the work completes. The caller resumes on its event loop, and an unavailable worker pool maps to an HTTP `503`.

Set `server.worker_threads` and `server.worker_queue_capacity` in `config.json`
or override the server object with `APP_SERVER`. Both settings accept positive
integers. The defaults allow four blocking jobs to run and 32 to wait. When the
queue fills, HTTP requests that need a worker receive `503 Service Unavailable`.
`max_connections` controls HTTP connections separately.

For a deliberate delay, await Drogon's coroutine timer on the current event
loop so the request can wait without using a worker.

For a workload of five signups per second, 12 workers is a starting point to
benchmark when a password hash takes about 1.8 seconds. Choose production limits
using latency and resource measurements under realistic concurrent load.
