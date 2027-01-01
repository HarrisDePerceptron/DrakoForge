#include "app/dao/user_dao.h"
#include "framework/http/drakoforge_app.h"
#include "support/database_fixture.h"
#include "support/temporary_directory.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <memory>

using namespace APP_NAMESPACE;

namespace {

struct TestConfig {
    int value = 42;
};

// sync_wait runs the initializer on a worker and joins before assertions.
std::vector<int> startup_calls;

template <int Id> struct TestDao {
    TestDao(TestDao&&) = default;
    TestDao& operator=(TestDao&&) = default;
    TestDao(const TestDao&) = delete;

    static TableSchema schema(const DatabaseBackendPtr&) { return {}; }

    static drogon::Task<TestDao> init(const PreparedDatabase&) {
        startup_calls.push_back(Id);
        if constexpr (Id == 2)
            throw std::runtime_error("DAO initialization failed");
        co_return TestDao{Id};
    }

  private:
    explicit TestDao(int) {}
};

drogon::Task<int> setup_daos(TestDao<1>, TestDao<3>) {
    startup_calls.push_back(4);
    co_return 42;
}

template <int Id>
// Startup awaits initialization before releasing the prepared state.
drogon::Task<int> setup_with_borrows(TestDao<1>, const TestConfig& config,
                                     const ServerRuntime& runtime, TestDao<Id>,
                                     TestDao<3>) {
    startup_calls.push_back(4);
    co_return config.value + runtime.config().worker_threads;
}

template <int Id> struct DaoBundle {
    TestDao<1> first;
    TestDao<Id> second;
    TestDao<3> third;
};

template <int Id> drogon::Task<int> setup_bundle(DaoBundle<Id>) {
    startup_calls.push_back(4);
    co_return 42;
}

drogon::Task<int> setup_overlapping_bundle(DaoBundle<5>, TestDao<3>) {
    co_return 42;
}

template <typename Initializer>
concept HasAppSetup =
    requires(DrakoForgeApp<TestConfig> app, Initializer initialize) {
        app.setup(initialize, nullptr);
    };

using PreparedDatabaseInitializer = drogon::Task<int> (*)(
    const PreparedDatabase&, const TestConfig&, const ServerRuntime&);

static_assert(!HasAppSetup<PreparedDatabaseInitializer>);

struct RouteServices {
    int count{};
    std::unique_ptr<int> limit;
};

struct AmbiguousRouteServices {
    int first;
    int second;
};

template <typename Services, typename Module>
concept CanRegisterModule = requires(DrakoForgeApp<TestConfig, Services>& app,
                                     Module module) { app.routes(module); };

static_assert(CanRegisterModule<RouteServices,
                                void (*)(int, ServerRuntime&, const Tokens&,
                                         const std::unique_ptr<int>&)>);
static_assert(CanRegisterModule<RouteServices, void (*)(ServerRuntime&,
                                                        const RouteServices&)>);
static_assert(CanRegisterModule<int, void (*)(ServerRuntime&)>);
static_assert(
    !CanRegisterModule<RouteServices, void (*)(ServerRuntime&, long)>);
static_assert(!CanRegisterModule<AmbiguousRouteServices, void (*)(int)>);
static_assert(!CanRegisterModule<RouteServices, void (*)(int&)>);
static_assert(
    !CanRegisterModule<RouteServices, void (*)(std::unique_ptr<int>)>);
static_assert(!CanRegisterModule<int, void (*)(ServerRuntime&, long)>);

struct StartupFixture {
    test_support::TemporaryDirectory directory;
    ServerRuntime runtime{
        drogon::app(), resolve_server_config(directory.path(), ServerConfig{}),
        Logger{LogLevel::error}, Tokens{"test", std::chrono::seconds{60}}};
    DatabaseBackendPtr backend = test_support::open_test_database(":memory:");
    MigrationResult database = drogon::sync_wait(prepare_database(
        backend, {UserDao::schema(backend)}, {}, MigrationMode::apply));
    TestConfig config;
};

}

TEST_CASE("A route group injects dependencies and invokes modules in order",
          "[app-routes]") {
    StartupFixture fixture;
    const auto calls = std::make_shared<std::vector<int>>();
    struct Dependencies {
        std::shared_ptr<std::vector<int>> calls;
        RouteServices values{};
        int count{};
    };
    const Dependencies dependencies{calls, {99, std::make_unique<int>(17)}, 3};

    detail::register_route_group(
        fixture.runtime, dependencies, +[](ServerRuntime& runtime) {
            runtime.route(
                +[](const Tokens& tokens, ServerRuntime& module_runtime,
                    std::shared_ptr<std::vector<int>> calls, int count) {
                    CHECK(&tokens == &module_runtime.tokens());
                    calls->push_back(count);
                });
            runtime.route(+[](const RouteServices& values,
                              const std::shared_ptr<std::vector<int>>& calls) {
                calls->push_back(*values.limit);
            });
        });

    CHECK(*calls == std::vector<int>{3, 17});
    CHECK_THROWS_AS(fixture.runtime.route(+[](ServerRuntime&) {}),
                    std::logic_error);
}

TEST_CASE(
    "A route group rejects a missing exact dependency and clears its scope",
    "[app-routes]") {
    StartupFixture fixture;
    const RouteServices dependencies{1, std::make_unique<int>(2)};
    CHECK_THROWS_WITH(detail::register_route_group(
                          fixture.runtime, dependencies,
                          +[](ServerRuntime& runtime) {
                              runtime.route(+[](long) { FAIL("Module ran"); });
                          }),
                      Catch::Matchers::StartsWith("Missing route dependency:"));
    CHECK_THROWS_AS(fixture.runtime.route(+[](int) {}), std::logic_error);
}

TEST_CASE("A route group rejects an ambiguous dependency", "[app-routes]") {
    StartupFixture fixture;
    CHECK_THROWS_WITH(
        detail::register_route_group(
            fixture.runtime, AmbiguousRouteServices{1, 2},
            +[](ServerRuntime& runtime) {
                runtime.route(+[](int) { FAIL("Module ran"); });
            }),
        Catch::Matchers::StartsWith("Ambiguous route dependency:"));
}

TEST_CASE("Setup parameters declare DAO schemas in parameter order",
          "[app-setup]") {
    auto app =
        DrakoForgeApp<TestConfig>{}.setup(setup_with_borrows<2>, nullptr);
    CHECK(app.schema().tables ==
          std::vector<TableSchemaFactory>{
              &TestDao<1>::schema, &TestDao<2>::schema, &TestDao<3>::schema});
}

TEST_CASE("An inferred DAO cannot also be explicitly registered",
          "[app-setup]") {
    auto app = DrakoForgeApp<TestConfig>{}.setup(setup_daos, nullptr);
    app.daos([](SchemaBuilder& schema) { schema.add_dao<TestDao<1>>(); });
    CHECK_THROWS_AS(app.schema(), std::invalid_argument);
}

TEST_CASE("Typed setup can register additional migration tables explicitly",
          "[app-setup]") {
    auto app = DrakoForgeApp<TestConfig>{}.setup(setup_daos, nullptr);
    app.daos([](SchemaBuilder& schema) { schema.add_dao<TestDao<5>>(); });
    CHECK(app.schema().tables ==
          std::vector<TableSchemaFactory>{
              &TestDao<1>::schema, &TestDao<3>::schema, &TestDao<5>::schema});
}

TEST_CASE("Startup initializes each DAO once before creating services",
          "[app-setup]") {
    StartupFixture fixture;
    REQUIRE(fixture.database.database);
    startup_calls.clear();

    CHECK(drogon::sync_wait(detail::initialize_app_services(
              setup_daos, *fixture.database.database, fixture.config,
              fixture.runtime)) == 42);
    CHECK(startup_calls == std::vector<int>{1, 3, 4});
}

TEST_CASE("Startup supplies the config and runtime alongside DAOs",
          "[app-setup]") {
    StartupFixture fixture;
    REQUIRE(fixture.database.database);
    startup_calls.clear();

    CHECK(drogon::sync_wait(detail::initialize_app_services(
              setup_with_borrows<5>, *fixture.database.database, fixture.config,
              fixture.runtime)) ==
          fixture.config.value + fixture.runtime.config().worker_threads);
    CHECK(startup_calls == std::vector<int>{1, 5, 3, 4});
}

TEST_CASE("A failed DAO prevents later startup work", "[app-setup]") {
    StartupFixture fixture;
    REQUIRE(fixture.database.database);
    startup_calls.clear();

    CHECK_THROWS_WITH(drogon::sync_wait(detail::initialize_app_services(
                          setup_with_borrows<2>, *fixture.database.database,
                          fixture.config, fixture.runtime)),
                      "DAO initialization failed");
    CHECK(startup_calls == std::vector<int>{1, 2});
}

TEST_CASE("A move-only DAO aggregate declares schemas in field order",
          "[app-setup]") {
    auto app = DrakoForgeApp<TestConfig>{}.setup(setup_bundle<5>, nullptr);
    CHECK(app.schema().tables ==
          std::vector<TableSchemaFactory>{
              &TestDao<1>::schema, &TestDao<5>::schema, &TestDao<3>::schema});
}

TEST_CASE("DAO aggregates participate in duplicate schema checks",
          "[app-setup]") {
    SECTION("Duplicate fields") {
        auto app = DrakoForgeApp<TestConfig>{}.setup(setup_bundle<1>, nullptr);
        CHECK_THROWS_AS(app.schema(), std::invalid_argument);
    }
    SECTION("Overlap with a separate DAO parameter") {
        auto app = DrakoForgeApp<TestConfig>{}.setup(setup_overlapping_bundle,
                                                     nullptr);
        CHECK_THROWS_AS(app.schema(), std::invalid_argument);
    }
    SECTION("Overlap with an explicit registration") {
        auto app = DrakoForgeApp<TestConfig>{}.setup(setup_bundle<5>, nullptr);
        app.daos([](SchemaBuilder& schema) { schema.add_dao<TestDao<3>>(); });
        CHECK_THROWS_AS(app.schema(), std::invalid_argument);
    }
}

TEST_CASE("Startup constructs each DAO in an aggregate once and in field order",
          "[app-setup]") {
    StartupFixture fixture;
    REQUIRE(fixture.database.database);
    startup_calls.clear();

    CHECK(drogon::sync_wait(detail::initialize_app_services(
              setup_bundle<5>, *fixture.database.database, fixture.config,
              fixture.runtime)) == 42);
    CHECK(startup_calls == std::vector<int>{1, 5, 3, 4});
}

TEST_CASE("A failed DAO field prevents service initialization", "[app-setup]") {
    StartupFixture fixture;
    REQUIRE(fixture.database.database);
    startup_calls.clear();

    CHECK_THROWS_WITH(drogon::sync_wait(detail::initialize_app_services(
                          setup_bundle<2>, *fixture.database.database,
                          fixture.config, fixture.runtime)),
                      "DAO initialization failed");
    CHECK(startup_calls == std::vector<int>{1, 2});
}
