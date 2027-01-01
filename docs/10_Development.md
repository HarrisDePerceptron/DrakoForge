# Development

Run commands from the project root. For the native prerequisites and first build, see [Introduction](/docs/introduction).

## Native tools

Xmake formats C++ in `src/` and `tests/` before compiling. Run
`xmake build format_cpp` for a format-only pass. Xmake also refreshes
`build/compile_commands.json`, which the repository's `.clangd` uses. To
refresh it manually, run `xmake project -k compile_commands build`.

After editing a view or Tailwind source, run `npm ci` and `npm run build:css`.
Include the regenerated `public/demo.css` in your change.

## Testing

See [Testing](/docs/testing) for an endpoint test example, suite commands, and
guidance on where to add tests.

## Sanitizers

ASan and UBSan are off by default. Enable both for a debug build.

```sh
xmake f -m debug -o build/sanitized --sanitizers=y
UBSAN_OPTIONS=halt_on_error=1 xmake test --output-on-failure
```

Run `xmake f -m debug -o build --sanitizers=n` to switch back to the regular
debug build. Xmake saves these settings for subsequent builds.

## Develop with Docker

Use Docker Engine with Buildx and Compose v2. Run these commands as your
regular user.

```sh
export DEV_UID="$(id -u)" DEV_GID="$(id -g)"
mkdir -p build .xmake node_modules public/uploads
docker compose -f compose.dev.yaml up --build
```

Open <http://127.0.0.1:8081> and use the credentials from `config.json`.
Set `APP_DEV_PORT` in your shell to change the host port. The container sets
the server's bind address and private state directory through `APP_SERVER`.

Edit in your host editor or open a shell with
`docker compose -f compose.dev.yaml exec app bash`. Saving an input rebuilds
the app, regenerates `public/demo.css`, and restarts the server after a
successful build. Refresh the browser to see the changes. Build errors appear
in the Compose logs while the previous executable keeps serving.
Rerun the startup command after editing the Dockerfile, Compose file, or watcher.

The first run installs build dependencies into Docker volumes. Xmake formats
C++ and Tailwind writes its generated CSS back to the checkout with your UID
and GID. Development has its own SQLite and upload volumes. Set
`APP_JWT_SECRET` in the ignored `.env` file to keep sessions across rebuilds.
Use `docker compose -f compose.dev.yaml down` to stop development and keep its
data and build caches. If you already have development volumes from before
the rename, find the previous project with `docker compose ls --all` and
pass `-p <previous-project>` to each development Compose command to reuse
those volumes.

## Run the container image

From a checkout of the repository, start the local build or pull the GitHub
Container Registry image. Use a recent Docker Engine with Buildx and Compose v2.

```sh
# Build and run from this checkout.
docker compose up --build --wait

# Or replace v1.0.0 with the release you want to run.
export APP_IMAGE=ghcr.io/harrisdeperceptron/drakoforge:v1.0.0
docker compose pull
docker compose up --no-build --wait
```

Open <http://127.0.0.1:8080>. Run `docker compose logs app` to find the demo
username and password printed on first startup. The container generates a
password unless you set both `APP_APPLICATION_TEST_USER` and
`APP_APPLICATION_TEST_PASSWORD`. Set
`APP_HOST_PORT` to use a different loopback port.

Set `APP_JWT_SECRET` to a stable key generated with `openssl rand -hex 32` to keep
sessions valid after recreation. Export these settings or place them in the
ignored `.env` file next to `compose.yaml`. Compose passes them to the container
at runtime.

The `state` volume holds SQLite data and the `uploads` volume holds uploaded
files. `docker compose down` preserves both. `docker compose down --volumes`
permanently removes both volumes for this Compose project. For a consistent
backup, stop the service and back up both volumes before upgrading.

## Container CI and releases

GitHub Actions runs Docker-based SQLite and PostgreSQL tests on pull requests,
pushes to `main`, and release tag pushes. Release tags such as `v1.0.0` also
build and smoke-test the runtime image on native Linux AMD64 and ARM64. After
the tests pass, CI publishes the image to GitHub Container Registry and lists
the multi-platform digest in the workflow summary. To pin a version or roll
back, set `APP_IMAGE` to `ghcr.io/harrisdeperceptron/drakoforge@sha256:<digest>`,
then rerun the pull and start commands. Restore a compatible backup if a newer
image changed the database schema.

The first published package is private by default. A package administrator can
make it public in its settings for anonymous pulls. For a private package, sign
in with `docker login ghcr.io` using a GitHub token with package read access.

To verify the container locally, build the `test` stage to run Catch2, then
run the Compose smoke test against the local runtime image. The smoke test
uses `curl`, `jq`, and `openssl`.

```sh
docker buildx build --target test-sqlite --output type=cacheonly .
APP_IMAGE=drakoforge:local docker compose build
APP_IMAGE=drakoforge:local bash scripts/smoke_container.sh
```

When changing C++ dependencies, regenerate the Xmake lock on both Linux
architectures. On each native runner, export the SQLite-only and PostgreSQL
locks into separate directories, then merge the entries for that platform into
`xmake-requires.lock`. Keep both Drogon configuration keys and the `libpq`
dependency entries.

```sh
sqlite_lock=$(mktemp -d)
postgres_lock=$(mktemp -d)
docker buildx build --target dependency-lock --output "type=local,dest=$sqlite_lock" .
docker buildx build --build-arg ENABLE_POSTGRESQL=y --target dependency-lock \
  --output "type=local,dest=$postgres_lock" .
```

## PostgreSQL integration tests

Configure with `xmake f --postgresql=y` to have Xmake build the `libpq` client
library. Integration tests also need a running PostgreSQL server. For a local
Compose image, set `ENABLE_POSTGRESQL=y` when building. The published runtime
image uses SQLite.

```sh
docker buildx build --build-arg ENABLE_POSTGRESQL=y --target test \
  --no-cache-filter test --output type=cacheonly .
```

Use a disposable PostgreSQL 17 database to match CI. Set
`TEST_POSTGRES_CONNECTION` when running `xmake run app_tests` to exercise the
shared DAO and CRUD cases against PostgreSQL. The test runner creates isolated
schemas in that database. Set `TEST_POSTGRES_CONNECTION` when running
`xmake run app_e2e_tests` against a separate disposable database. Use a libpq keyword/value
connection string and a role with permission to create schemas. The E2E fixture
creates a private schema and generates the PostgreSQL baseline from the app
DAOs in a temporary checkout. Server startup reopens that schema using the
generated files. Teardown drops the fixture schema and removes the checkout.
SQLite E2E tests use the committed SQLite migrations. Production PostgreSQL
deployments still need their own reviewed migration history. Drop the
disposable databases after testing. The container test stage runs both
backends. For the restricted-role regression test, use a disposable
PostgreSQL test user with `CREATEROLE`.
