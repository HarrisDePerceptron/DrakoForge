#pragma once

#include "framework/db/database_setup.h"
#include "framework/http/server.h"
#include "framework/http/server_runtime.h"
#include "framework/support/base_config.h"

#include <drogon/HttpAppFramework.h>
#include <glaze/core/reflect.hpp>

#include <concepts>
#include <tuple>
#include <type_traits>

namespace APP_NAMESPACE {

// Supplied by the migration embedding rule for the application target.
std::span<const MigrationFile> app_migration_files();

namespace detail {

using StartApp = std::function<int(const std::filesystem::path&,
                                   std::optional<MigrationMode>, bool)>;

int run_app_cli(int argc, char* argv[], const StartApp& start);

template <typename Arg, typename Config>
constexpr bool is_setup_borrow =
    std::same_as<Arg, const Config&> || std::same_as<Arg, const ServerRuntime&>;

template <typename Dao>
concept SetupDao = std::same_as<Dao, std::remove_cvref_t<Dao>> &&
                   requires(const PreparedDatabase& database) {
                       {
                           Dao::init(database)
                       } -> std::same_as<drogon::Task<Dao>>;
                       static_cast<TableSchemaFactory>(&Dao::schema);
                   };

struct AggregateFieldProbe {
    template <typename T> operator T() const;
};

template <typename Aggregate, std::size_t... Index>
constexpr bool accepts_aggregate_fields(std::index_sequence<Index...>) {
    return requires {
        Aggregate{(static_cast<void>(Index), AggregateFieldProbe{})...};
    };
}

template <typename Aggregate, std::size_t Count = 0, bool Matched = false>
consteval std::size_t dao_field_count() {
    // Required fields can make every partial initializer ill-formed.
    if constexpr (accepts_aggregate_fields<Aggregate>(
                      std::make_index_sequence<Count>{})) {
        static_assert(Count <= 128,
                      "DAO aggregate exceeds Glaze's field limit");
        if constexpr (Count <= 128)
            return dao_field_count<Aggregate, Count + 1, true>();
    } else if constexpr (Matched) {
        return Count - 1;
    } else {
        static_assert(Count <= 128, "DAO aggregate must contain DAO values");
        if constexpr (Count <= 128)
            return dao_field_count<Aggregate, Count + 1>();
    }
}

template <typename Aggregate> struct SetupDaoAggregate {
    static constexpr auto field_count = dao_field_count<Aggregate>();
    using Fields = decltype(glz::to_tie<Aggregate&, field_count>(
        std::declval<Aggregate&>()));
    using ConstFields = decltype(glz::to_tie<const Aggregate&, field_count>(
        std::declval<const Aggregate&>()));
    using Indices = std::make_index_sequence<glz::tuple_size_v<Fields>>;

    template <std::size_t Index, typename Tuple>
    using Field = decltype(glz::get<Index>(std::declval<Tuple&>()));

    template <std::size_t Index>
    using Dao = std::remove_cvref_t<Field<Index, Fields>>;

    template <std::size_t... Index>
    static void add_schemas(SchemaBuilder& builder,
                            std::index_sequence<Index...>) {
        static_assert(
            ((SetupDao<Dao<Index>> &&
              std::same_as<Field<Index, Fields>, Dao<Index>&> &&
              std::same_as<Field<Index, ConstFields>, const Dao<Index>&>) &&
             ...),
            "DAO aggregates must contain only DAO values");
        (builder.add_dao<Dao<Index>>(), ...);
    }

    template <std::size_t... Index>
    static drogon::Task<Aggregate> init(const PreparedDatabase& database,
                                        std::index_sequence<Index...>) {
        co_return Aggregate{co_await Dao<Index>::init(database)...};
    }
};

template <typename Arg, typename Config>
void add_setup_dao(SchemaBuilder& builder) {
    if constexpr (SetupDao<Arg>) {
        builder.add_dao<Arg>();
    } else if constexpr (std::is_aggregate_v<Arg> &&
                         std::same_as<Arg, std::remove_cvref_t<Arg>>) {
        using Aggregate = SetupDaoAggregate<Arg>;
        Aggregate::add_schemas(builder, typename Aggregate::Indices{});
    } else {
        static_assert(
            is_setup_borrow<Arg, Config>,
            "Setup expects DAO values, DAO aggregates, const Config&, "
            "or const ServerRuntime&");
    }
}

template <typename Arg, typename Config>
auto setup_argument(const PreparedDatabase& database, const Config& config,
                    const ServerRuntime& runtime)
    -> drogon::Task<std::conditional_t<
        is_setup_borrow<Arg, Config>,
        std::reference_wrapper<std::remove_reference_t<Arg>>, Arg>> {
    if constexpr (std::same_as<Arg, const Config&>)
        co_return std::cref(config);
    else if constexpr (std::same_as<Arg, const ServerRuntime&>)
        co_return std::cref(runtime);
    else if constexpr (SetupDao<Arg>)
        co_return co_await Arg::init(database);
    else {
        using Aggregate = SetupDaoAggregate<Arg>;
        co_return co_await Aggregate::init(database,
                                           typename Aggregate::Indices{});
    }
}

template <typename Config, typename Services, typename... Args>
drogon::Task<Services>
initialize_app_services(drogon::Task<Services> (*initialize)(Args...),
                        const PreparedDatabase& database, const Config& config,
                        const ServerRuntime& runtime) {
    // Braced initialization awaits each DAO in parameter order.
    std::tuple<Args...> arguments{
        co_await setup_argument<Args>(database, config, runtime)...};
    co_return co_await std::apply(initialize, std::move(arguments));
}

}

template <typename Config, typename Services = void> class DrakoForgeApp {
  public:
    using Setup = std::function<drogon::Task<Services>(
        const PreparedDatabase&, const Config&, const ServerRuntime&)>;
    using MigrationFiles = std::span<const MigrationFile> (*)();
    using RegisterDaos = std::function<void(SchemaBuilder&)>;
    using RegisterRoutes = std::function<void(ServerRuntime&, const Services&)>;

    DrakoForgeApp& daos(RegisterDaos callback) {
        dao_modules_.push_back(std::move(callback));
        return *this;
    }

    DrakoForgeApp& routes(RegisterRoutes callback) {
        route_modules_.push_back(std::move(callback));
        return *this;
    }

    DrakoForgeApp& routes(std::function<void(ServerRuntime&)> callback) {
        return this->routes([callback = std::move(callback)](
                                ServerRuntime& runtime, const Services&) {
            callback(runtime);
        });
    }

    ManagedSchema schema() const {
        SchemaBuilder builder;
        for (const auto& register_daos : dao_modules_)
            register_daos(builder);
        auto schema = std::move(builder).build();
        if (files_) {
            schema.files = files_();
            schema.sql_managed = true;
        }
        return schema;
    }

    int run(int argc, char* argv[]) const {
        return detail::run_app_cli(
            argc, argv, [this](const auto& root, auto mode, bool yes) {
                if (mode)
                    return this->migrate(root, *mode, yes);
                return this->run_server(root);
            });
    }

    int migrate(const std::filesystem::path& root, MigrationMode mode,
                bool yes = false) const {
        const auto config = load_config<Config>(root);
        const auto resolved = resolve_server_config(root, config.server);
        return run_migration_command(
            {resolved.database_path, config.postgres_connection},
            this->schema(), mode, yes);
    }

    int run_server(const std::filesystem::path& root) const {
        return this->run_server(root, load_config<Config>(root));
    }

  private:
    friend class DrakoForgeApp<Config, void>;

    DrakoForgeApp(Setup setup, MigrationFiles files)
        : setup_(std::move(setup)), files_(files) {}

    int run_server(const std::filesystem::path& root,
                   const Config& config) const {
        return run_http_server(
            drogon::app(), root, config.server,
            [this, &root, &config](ServerRuntime& runtime) -> drogon::Task<> {
                DatabaseTarget target{runtime.config().database_path,
                                      config.postgres_connection};
                const auto mode =
                    target.startup_mode(config.migrate_on_startup);
                auto schema = this->schema();
                std::filesystem::path source;
                if (schema.uses_sql() &&
                    std::filesystem::is_regular_file(root / "xmake.lua"))
                    source = root / "src/app/migrations";
                auto result = co_await prepare_managed_database(
                    std::move(target), schema, mode, std::move(source));
                const auto services =
                    co_await setup_(*result.database, config, runtime);
                for (const auto& register_routes : route_modules_)
                    register_routes(runtime, services);
            });
    }

    Setup setup_;
    MigrationFiles files_;
    std::vector<RegisterDaos> dao_modules_;
    std::vector<RegisterRoutes> route_modules_;
};

template <typename Config> class DrakoForgeApp<Config, void> {
  public:
    template <typename Initialize>
        requires std::invocable<Initialize&, const PreparedDatabase&,
                                const Config&, const ServerRuntime&>
    auto setup(
        Initialize initialize,
        std::span<const MigrationFile> (*files)() = app_migration_files) const {
        using Task = std::invoke_result_t<Initialize&, const PreparedDatabase&,
                                          const Config&, const ServerRuntime&>;
        using Services = std::remove_cvref_t<drogon::await_result_t<Task>>;
        return DrakoForgeApp<Config, Services>{std::move(initialize), files};
    }

    template <typename Services, typename... Args>
        requires(!std::invocable<drogon::Task<Services> (*)(Args...),
                                 const PreparedDatabase&, const Config&,
                                 const ServerRuntime&>)
    auto setup(
        drogon::Task<Services> (*initialize)(Args...),
        std::span<const MigrationFile> (*files)() = app_migration_files) const {
        DrakoForgeApp<Config, Services> app{
            [initialize](const PreparedDatabase& database, const Config& config,
                         const ServerRuntime& runtime) {
                return detail::initialize_app_services(initialize, database,
                                                       config, runtime);
            },
            files};
        app.daos([](SchemaBuilder& builder) {
            (detail::add_setup_dao<Args, Config>(builder), ...);
        });
        return app;
    }
};

}
