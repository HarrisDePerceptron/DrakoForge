# Introduction

Build APIs in C++26 with just a few lines of code. Drako Forge provides
the foundations for building type-safe, database-backed web applications.

## Framework features

- [Composable, type-safe routing](/docs/routing#section-combine-route-groups)
- Consistent JSON responses
- [Code-first database migrations](/docs/database-and-daos#section-evolve-a-schema)
- [SQLite and experimental PostgreSQL](/docs/configuration#section-database)
- [Automatic CRUD generation](/docs/crud)
- Coroutine-enabled, high-throughput I/O
- Built-in logging and [authentication](/docs/auth-and-middleware)
- Automatic dependency injection
- [Environment and file configuration](/docs/configuration)
- [Automated testing with Catch2](/docs/testing)
- [Automatic OpenAPI documentation](/docs/routing#section-automatic-http-api-reference)
- [Interactive API testing](/docs/routing#section-try-requests-from-the-reference)

## Prerequisites

For a native build, install the following tools.

- [Xmake](https://xmake.io/guide/quick-start.html#installation)
- A C++26 compiler and standard library with `std::println` support
- `clang-format` or Xcode’s formatter on macOS
- Node.js and npm for the default build, which embeds these docs

The first build needs access to the Xmake package repositories or a populated
package cache. For container setup, see [Develop with Docker](/docs/development#section-develop-with-docker).

## Build and run

From the project root:

```sh
npm ci
xmake f -m debug
xmake
xmake run app_server
```

The local server offers the social demo and the interactive API reference.
The shipped demo account uses `test_user` and `test_password`.
[Social demo](http://127.0.0.1:8080/) · [API reference](http://127.0.0.1:8080/apidocs)

## Make your first request

```sh
curl -s http://127.0.0.1:8080/status
```

The status endpoint returns a JSON response with `success: true`, an item containing `ok: true`, and request metadata.

## Configuration

Set local defaults in `config.json`. For environment overrides, secrets,
and the full list of server settings, see [Configuration](/docs/configuration).

## Build without documentation

```sh
xmake f --docs=n --apidocs=n
xmake
```

Use `--docs=y` to include the built-in guide at `/docs` and `--apidocs=y` to
include the API reference at `/apidocs`. In release builds, also set
[`server.api_docs.enabled`](/docs/configuration#section-api-documentation) to `true`.

Continue with [Application Structure](/docs/application-structure) to see how the app starts, or
see [Development](/docs/development) for Docker, tests, and sanitizers.
