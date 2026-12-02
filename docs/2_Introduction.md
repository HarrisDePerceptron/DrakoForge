# Introduction

Drako Forge is a C++26 web application starter built on Drogon. It gives you
the pieces to take an HTTP request from a typed route through your application
logic to SQLite and return a paginated JSON response.

## Framework features

- Register coroutine handlers, bind service dependencies, and group routes under a shared prefix. [Routing](/docs/routing)
- Query SQLite with typed DAOs and generate CRUD endpoints from records. [Database & DAOs](/docs/database-and-daos) · [CRUD](/docs/crud)
- Protect routes with JWT authentication, role checks, and custom middleware. [Auth & Middleware](/docs/auth-and-middleware)
- Initialize services in an async startup callback and load settings from JSON or environment variables. [Application Structure](/docs/application-structure#section-startup) · [Configuration](/docs/configuration)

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
xmake run drakoforge schema apply
xmake run app_server
```

Open [the social demo](/). The shipped local demo account uses `test_user` and `test_password`.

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
xmake f --docs=n
xmake
```

Use `xmake f --docs=y` to enable the built-in guide again. The build renders
the numbered Markdown chapters in `docs/` and embeds them in the server.

Continue with [Application Structure](/docs/application-structure) to see how the app starts, or
see [Development](/docs/development) for Docker, tests, and sanitizers.
