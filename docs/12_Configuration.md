# Configuration

## Add application settings

Add the fields and checks in this excerpt to the existing `Config` in
`src/app/config.h`.

```cpp
struct Config {
    // Existing fields go here.
    std::string site_name = "My app";
    int items_per_page = 20;
    bool show_welcome = true;

    void validate() const {
        // Keep the existing demo-credential checks here.
        if (site_name.empty())
            throw std::runtime_error("site_name must not be empty");
        if (items_per_page < 1)
            throw std::runtime_error("items_per_page must be positive");
    }
};
```

Add the matching keys under `application` in `config.json`.

```json
{
  "application": {
    "site_name": "Books",
    "items_per_page": 10,
    "show_welcome": false
  }
}
```

`DrakoForgeApp` loads `AppConfig<Config>` and validates both the `server`
and `application` sections after applying environment overrides. Omit either
section to use its C++ defaults. The setup callback receives the application
settings as `const Config&`. To see the values at startup, include `<print>`
in `src/app/server/server.h` and print them inside `setup_server()`.

```cpp
std::println("Starting {} ({} items per page, welcome: {})",
             config.site_name, config.items_per_page, config.show_welcome);
```

Run with an environment override. The app prints
`Starting Local Books (10 items per page, welcome: false)`.

```sh
APP_APPLICATION_SITE_NAME="Local Books" xmake run app_server
```

## Environment overrides

Settings resolve from the process environment, then `.env`, then
`config.json`, then C++ defaults. To name an override, join the uppercase
members of its field path with underscores and add the `APP_` prefix.
For example, `application.test_user` maps to `APP_APPLICATION_TEST_USER` and
`server.port` maps to `APP_SERVER_PORT`.

Use one `KEY=VALUE` per line in `.env`. Blank lines and lines beginning with
`#` are ignored. Outer single or double quotes preserve whitespace and special
characters. Dollar signs are literal. String fields use text values. Other
fields use JSON values.

```dotenv
APP_SERVER='{"port":8081,"log_level":"warn","worker_threads":8}'
```

`APP_SERVER` replaces the entire `server` object. Omitted fields use the
C++ defaults. Within a source, a nested field override such as
`APP_SERVER_PORT=8082` is applied after its parent object. A process-level
`APP_SERVER` also replaces any `.env` settings under `server`.

## Server settings

Set the listen port and log level in the project root's `config.json`.

```json
{
  "server": {
    "port": 8081,
    "log_level": "warn"
  }
}
```

Start the app with `xmake run app_server`. It listens on
`http://127.0.0.1:8081` with the remaining server defaults.

| Server field | Default |
| --- | --- |
| `bind_address` | `127.0.0.1` |
| `port` | `8080` |
| `api_docs.enabled` | Debug `true`, release `false` |
| `api_docs.live_test` | Debug `true`, release `false` |
| `max_connections` | `64` |
| `worker_threads` | `4` concurrent blocking jobs |
| `worker_queue_capacity` | `32` waiting blocking jobs |
| `log_level` | `info` |
| `jwt_lifetime_seconds` | `1800` (valid range 1–86400) |
| `state_directory` | `.local` |
| `database` | SQLite at `users.sqlite3` inside the state directory |
| `public_directory` | `public` |
| `public_url_prefix` | `/public/` |
| `uploads_subdirectory` | `uploads` inside the public directory |
| `request_cache_subdirectory` | `request-cache` inside the state directory |
| `max_upload_bytes` | `10485760` (10 MiB) |

Relative directories resolve from the app root. Public files and private state
must be in separate directory trees. Use leading and trailing slashes for the
public URL prefix and literal components made of letters, digits, hyphens,
underscores, or tildes.
Place the demo assets in the configured public directory. Drogon allows an
additional 64 KiB per request for multipart framing.

The app reserves `/public/uploads/` for downloads and returns upload links
under that prefix.
`public_url_prefix` controls static asset URLs, and `uploads_subdirectory`
controls where uploaded files are stored. For older links issued with custom
settings, replace the old upload URL prefix with `/public/uploads/` and keep
the filename.

## API documentation

The demo calls `runtime.api_docs()` when built with `--apidocs=y` (the default).
Debug builds serve the interactive reference by default. Release builds leave
both settings off. Each setting defaults independently.

To publish the reference without Scalar’s **Test Request** button, add this
object to `config.json` or merge its `api_docs` field into your existing `server`.

```json
{
  "server": {
    "api_docs": {
      "enabled": true,
      "live_test": false
    }
  }
}
```

You can also set the same values in the environment or `.env`.

```sh
APP_SERVER_API_DOCS_ENABLED=true
APP_SERVER_API_DOCS_LIVE_TEST=false
```

Restart the server to apply changes. Process variables take precedence over
`.env`, which takes precedence over `config.json`.

- With `enabled=false`, the server skips registration of the page, Scalar
  bundle and OpenAPI JSON, regardless of `live_test`.
- With `enabled=true`, anyone who can reach the demo can access `/apidocs`,
  `/apidocs/scalar.js` and `/apidocs/openapi.json`.
- With `live_test=true`, readers can send real requests to the current server.
  Hiding the button leaves the API routes and their authentication rules unchanged.

Building the demo with `xmake f --apidocs=n` omits the registration call.
Runtime settings cannot enable it until you rebuild with `--apidocs=y`.
The framework guide at `/docs` has its own `--docs` switch.

## Supply settings from C++

Pass explicit settings to startup and migrations when the caller assembles
them at runtime.

```cpp
ServerConfig server;
server.port = 8081;
server.database.sqlite.filename = "example.sqlite3";
Config settings;

auto app = forge();
if (const auto result = app.migrate(root, server, MigrationMode::apply);
    result != 0)
    return result;
return app.run_server(root, server, settings);
```

These overloads skip `config.json` and `.env` loading. They validate the
supplied settings. JWT signing and libpq credentials can still use the process
environment.

## Demo credentials and JWT signing

Set `application.test_user` and `application.test_password` together, or use
`APP_APPLICATION_TEST_USER` and `APP_APPLICATION_TEST_PASSWORD`. If both are
omitted, the server generates credentials
when it first creates the demo account and prints them at startup. Use the
shipped demo credentials for local testing.

Set `APP_JWT_SECRET` in the process environment or ignored `.env` file to keep
sessions valid across server restarts. Generate the 64-character hexadecimal
value with `openssl rand -hex 32`. Keep secrets out of `config.json`. See
`.env.example` for the file format.

The C++ namespace is a build setting. It defaults to `App` and can be changed
with `xmake f --app_namespace=MyApp`.

## Database

The default backend is SQLite. Set `server.database.sqlite.filename` to use
a different filename inside `server.state_directory`. SQLite applies pending
migrations at startup by default.

PostgreSQL is experimental and requires a build configured with
`xmake f --postgresql=y`. Provision a database and set the backend and its
connection settings in `config.json`.

```json
{
  "server": {
    "database": {
      "backend": "postgres",
      "postgres": {
        "host": "127.0.0.1",
        "port": 5432,
        "database": "drakoforge",
        "user": "drakoforge"
      }
    }
  }
}
```

The named fields require `database` and `user`. The host defaults to
`127.0.0.1` and also accepts a Unix socket directory. The port defaults to
`5432`. Use `PGPASSWORD` or `PGPASSFILE` for credentials with named fields.

A non-empty `server.database.postgres.connection_string` takes precedence
over the named fields. Use libpq keyword/value or URI syntax. Supply sensitive
values through the process environment or ignored `.env` file.

```dotenv
APP_SERVER_DATABASE_BACKEND=postgres
APP_SERVER_DATABASE_POSTGRES_CONNECTION_STRING='host=127.0.0.1 port=5432 dbname=drakoforge user=drakoforge password=replace-me'
```

Run `xmake run app_server migrate` before starting PostgreSQL. The migration
role needs DDL privileges. Once the schema matches, a serving role needs
schema usage, normal table and sequence permissions, and SELECT access to
the framework's migration history and schema tables. PostgreSQL validates
the schema at startup by default. Set `APP_SERVER_DATABASE_MIGRATE_ON_STARTUP=true`
to apply pending migrations at startup on a disposable PostgreSQL development
database, or set it to `false` to require a separate migration step for SQLite.

Drogon 1.9.14 supplies PostgreSQL SQLSTATE for server-reported query errors.
The HTTP layer returns `409 Conflict` for integrity constraint violations
using SQLSTATE class `23`. This classification works across server locales.

The released Drogon transaction API reserves a session, but a statement error
rolls back the whole transaction before the adapter can recover to a
savepoint. The experimental adapter still uses a shared reconnecting
client for manual transaction control. Production support requires
session isolation with savepoint recovery and driver
logs that omit query values. A lost commit acknowledgement can leave the
transaction outcome uncertain.
