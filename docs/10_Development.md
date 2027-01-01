# Development

Run commands from the project root. For the native prerequisites and first build, see [Introduction](/docs/introduction).

## Native tools

Xmake formats C++ in `src/` and `tests/` before compiling. Run
`xmake build format_cpp` for a format-only pass. Xmake also refreshes
`build/compile_commands.json`, which the repository's `.clangd` uses. To
refresh it manually, run `xmake project -k compile_commands build`.

After editing a view or Tailwind source, run `npm ci` and `npm run build:css`.
Include the regenerated `public/demo.css` in your change.

## Safety and performance

- Declare each data member separately. Initialize primitive members at declaration with `{}` for zero or false, and name meaningful domain defaults explicitly, including enum values. Let self-initializing standard library types use their default constructors.

- Prefer `constexpr` for functions and data that support meaningful compile-time evaluation. Use `consteval` when compilation must evaluate a call. Prefer templates and compile-time loops over macros. Keep macros required by third-party APIs and conditional compilation.
- Use `inline constexpr` for header globals and prefer `static constexpr` for reusable function-local data. Initialize every variable at declaration. Default to `const` for runtime values unless mutation or moving is needed. Mark non-mutating methods `const`.
- Use trailing return types such as `auto lookup(UserId id) const -> Result`. Mark single-argument constructors and conversion operators `explicit` unless implicit conversion is part of the contract. Use `[[nodiscard]]` for important results and `noexcept` only when guaranteed.
- Pass small trivially copyable types by value. Two registers is a guideline for scalars, iterators, `std::string_view` and `std::span`. Borrow larger read-only objects with `const T&`. Prefer `constexpr std::string_view` for literal views and `std::span<const T>` for read-only contiguous ranges.
- Use RAII and the Rule of Zero. Avoid const and reference data members by default. Never transfer ownership through raw pointers. Prefer values or `std::unique_ptr`. Reserve `std::shared_ptr` for shared ownership. Avoid `dynamic_cast`, explicit new/delete and C-style casts. Check narrowing ranges before using `static_cast`.
- Prefer lambdas and templates over `std::bind` and unnecessary `std::function`. Prefer standard algorithms and ranges when clearer than loops. Reserve known capacities and avoid moving named return values eligible for copy elision.
- Minimize printing. Use `std::println` when console output is necessary and keep secrets out of diagnostics.
- Test compile-time behavior with `static_assert` alongside runtime Catch2 tests.

```cpp
[[nodiscard]] constexpr auto square(const int value) noexcept -> int {
    return value * value;
}

static_assert(square(4) == 16);
static_assert(square(0) == 0);
```

### Cppcheck exceptions

Fix the cause first. Preserve coroutine ownership and intentional API conversions. For a verified false positive or design exception, place a single diagnostic-specific `// cppcheck-suppress` comment immediately before the affected line. Restrict paired begin/end comments to related parameters of one declaration. Avoid wildcard and file-wide suppressions. Check for unmatched exceptions after formatting or tool upgrades and remove obsolete ones.

### Building containers

Prefer `range | std::views::transform(mapper) | std::ranges::to<Container>()` to build a fresh container from a pure projection. Use `const auto` unless the result must be mutated or moved. Keep eager algorithms for in-place changes, consuming mappers and callbacks with side effects. Materialize borrowed views before their owners expire, including across coroutine suspension.

### Borrowed text

Prefer `const std::string_view` by value for synchronous read-only text and `std::span<const T>` for contiguous read-only ranges. Use `static constexpr` for local literal views and `inline constexpr` for header constants. Keep a string when ownership or null termination is required. A subview’s `data()` may lack a terminator. Use trailing return types for changed functions.

### Coroutine safety

The default build rejects capturing coroutine lambdas and suspension with standard locks. The reference check also flags intentional borrows. Audit a translation unit manually with the active compilation database and review each finding against the rules below.

```sh
clang-tidy -p build --checks='-*,cppcoreguidelines-avoid-reference-coroutine-parameters' --warnings-as-errors='-*' src/app/server/routes/auth.cpp
```

- Drogon tasks start lazily. Pass temporary strings, containers, request handles and other retained inputs by value. A view, reference wrapper or implicit `this` still requires a live owner.
- Never capture in a coroutine lambda. Use a named coroutine or a captureless static lambda. An ordinary callback may capture and return a task from a separate coroutine that owns its inputs.
- Preserve transaction identity. Await the callback before commit or rollback. Keep borrowed DAOs, page buffers and setup services alive until the last dependent task finishes. Review each reference, span, view and implicit `this` against its owner’s lifetime, including cancellation and shutdown. Never let transaction borrows escape the awaited callback. Never suppress capture or lock checks.
- Release standard locks before suspension. Use the database's coroutine-aware gate for transaction serialization. Keep blocking calls off the event loop. Restrict `sync_wait` to synchronous boundaries outside it.
- Await each task or return it to its owner. Detached operations need an explicit completion and error path. Forward a task directly only when no local state must survive the call.
- Worker jobs must own their inputs or borrow from an owner that outlives the job, even when the task is discarded. Destroy suspended worker tasks only on their originating event loop. Keep the loop running through worker shutdown and pending completions. Dropping a task does not cancel work already accepted by the pool.


## Testing

See [Testing](/docs/testing) for an endpoint test example, suite commands, and
guidance on where to add tests.

## Build policy

Install clang-tidy and Cppcheck alongside the compiler. On macOS run
`brew install llvm cppcheck`. Xmake also searches the Homebrew LLVM bin
directory. Use LLVM and Cppcheck versions capable of parsing your C++26
sources and standard library. An enabled tool must be installed even for
a release build. Debug builds and test targets run the analyzers and fail
on findings or tool errors. Release compilation uses `-O3` and LTO.
Warnings are errors in both modes.

Xmake remembers overrides across builds. Each command below changes only
the specified switches. Use the final command to restore the defaults,
including on checkouts that cached the old sanitizer setting.

```sh
xmake f --clang_tidy=n
xmake f --cppcheck=n
xmake f --clang_tidy=n --cppcheck=n
xmake f --clang_tidy=y --cppcheck=y
xmake f --warnings_as_errors=n
xmake f --hardening=n
xmake f --lto=n
xmake f --sanitizers=n
xmake f --clang_tidy=y --cppcheck=y --warnings_as_errors=y --hardening=y --lto=mode --sanitizers=mode
```

Use `y` to force LTO or sanitizers on. Automatic mode enables LTO in
release and sanitizers in debug. Run `xmake analyze` to force a fresh
check of enabled tools across all targets. Use `xmake tidy` or
`xmake cppcheck` to run one even when disabled. These commands also
build the targets. Analysis uses target-specific compilation databases
under the build directory so generated includes and current flags are
available before compilation. Fix diagnostics at their source. Document
any verified false positive with a narrow check and location.

## Sanitizers

Debug builds enable ASan and UBSan by default. To isolate instrumented output:

```sh
xmake f -m debug -o build/sanitized --sanitizers=y
UBSAN_OPTIONS=halt_on_error=1 xmake test --output-on-failure
```

Run `xmake f -m debug -o build --sanitizers=n` to switch back to the uninstrumented
debug build. Xmake saves these settings for subsequent builds.

Run `xmake run app_tests '[coroutine]'` for lifetime, worker shutdown and
HTTP middleware scenarios. The sanitizer profile requests stack-use-after-scope
instrumentation and sets `ASAN_OPTIONS=detect_stack_use_after_return=1` for
Xmake-run binaries when the environment has no override. The reference,
capturing-lambda and lock checks in clang-tidy remain mandatory when enabled.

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
