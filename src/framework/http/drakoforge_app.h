#pragma once
#include "framework/db/migration_files.h"

#include "framework/db/database_setup.h"
#include "framework/http/server.h"
#include "framework/http/server_runtime.h"
#include "framework/support/base_config.h"

#include <drogon/HttpAppFramework.h>
#include <glaze/core/reflect.hpp>

#include <array>
#include <concepts>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>

namespace APP_NAMESPACE {

// Supplied by the migration embedding rule for the application target.
std::span<const MigrationFile> app_migration_files();

template <typename Settings> struct AppConfig {
    ServerConfig server{};
    Settings application{};

    void validate() const {
        server.validate();
        config_detail::validate(application);
    }
};

namespace detail {

using StartApp = std::function<int(const std::filesystem::path&,
                                   std::optional<MigrationMode>, bool)>;

using RecoverFiles =
    std::function<int(const std::filesystem::path&, const RecoveryOptions&)>;
int run_app_cli(int argc, char* argv[], const StartApp& start,
                const RecoverFiles& recover);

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

template <typename Arg>
concept SetupAggregate =
    std::is_aggregate_v<Arg> && std::same_as<Arg, std::remove_cvref_t<Arg>>;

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
consteval std::size_t aggregate_field_count() {
    // Required fields can make every partial initializer ill-formed.
    if constexpr (accepts_aggregate_fields<Aggregate>(
                      std::make_index_sequence<Count>{})) {
        static_assert(Count <= 128, "Aggregate exceeds Glaze's field limit");
        if constexpr (Count <= 128)
            return aggregate_field_count<Aggregate, Count + 1, true>();
    } else if constexpr (Matched) {
        return Count - 1;
    } else {
        static_assert(Count <= 128, "Cannot reflect aggregate fields");
        if constexpr (Count <= 128)
            return aggregate_field_count<Aggregate, Count + 1>();
    }
}

template <typename Aggregate> struct SetupDaoAggregate {
    static constexpr auto field_count = aggregate_field_count<Aggregate>();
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
        std::tuple<std::optional<Dao<Index>>...> daos;
        // Complete each await before starting the next DAO initialization.
        (static_cast<void>(std::get<Index>(daos).emplace(
             co_await Dao<Index>::init(database))),
         ...);
        co_return Aggregate{std::move(*std::get<Index>(daos))...};
    }
};

template <typename Arg> void add_setup_dao(SchemaBuilder& builder) {
    if constexpr (SetupDao<Arg>) {
        builder.add_dao<Arg>();
    } else if constexpr (SetupAggregate<Arg>) {
        using Aggregate = SetupDaoAggregate<Arg>;
        Aggregate::add_schemas(builder, typename Aggregate::Indices{});
    }
}

template <typename Arg, typename Config>
// Startup awaits initialization before releasing the prepared state.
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

template <typename Services> auto route_fields(const Services& services) {
    return glz::to_tie<const Services&, aggregate_field_count<Services>()>(
        services);
}

template <typename Arg, typename Fields, std::size_t... Index>
consteval std::optional<std::size_t>
route_field_index(std::index_sequence<Index...>) {
    using Value = std::remove_cvref_t<Arg>;
    constexpr std::array<bool, sizeof...(Index)> matches{
        std::same_as<Value, std::remove_cvref_t<decltype(glz::get<Index>(
                                std::declval<Fields&>()))>>...};
    constexpr std::array<bool, sizeof...(Index)> compatible{
        std::is_convertible_v<
            decltype(glz::get<Index>(std::declval<const Fields&>())), Arg>...};
    std::optional<std::size_t> match;
    for (std::size_t index = 0; index < matches.size(); ++index) {
        if (matches[index]) {
            if (match || !compatible[index])
                return std::nullopt;
            match = index;
        }
    }
    return match;
}

template <typename Arg, typename Services>
consteval std::optional<std::size_t> route_field_index() {
    using Value = std::remove_cvref_t<Arg>;
    if constexpr (std::is_aggregate_v<Services> &&
                  (std::same_as<Arg, Value> ||
                   std::same_as<Arg, const Value&>)) {
        using Fields = decltype(route_fields(std::declval<const Services&>()));
        return route_field_index<Arg, Fields>(
            std::make_index_sequence<glz::tuple_size_v<Fields>>{});
    }
    return std::nullopt;
}

template <typename Arg, typename Services>
concept RouteDependency =
    std::same_as<Arg, ServerRuntime&> || std::same_as<Arg, const Tokens&> ||
    route_field_index<Arg, Services>().has_value();

template <typename Arg, typename Services>
decltype(auto) route_argument(ServerRuntime& runtime,
                              const Services& services) {
    if constexpr (std::same_as<Arg, ServerRuntime&>)
        return (runtime);
    else if constexpr (std::same_as<Arg, const Tokens&>)
        return runtime.tokens();
    else
        return glz::get<*route_field_index<Arg, Services>()>(
            route_fields(services));
}

template <typename Services>
void register_route_group(ServerRuntime& runtime, const Services& services,
                          void (*group)(ServerRuntime&)) {
    RouteDependencies dependencies;
    if constexpr (std::is_aggregate_v<Services>) {
        glz::apply(
            [&dependencies](const auto&... fields) {
                (dependencies.add(fields), ...);
            },
            route_fields(services));
    }
    dependencies.run(runtime, group);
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

    template <typename... Args>
        requires(detail::RouteDependency<Args, Services> && ...)
    DrakoForgeApp& routes(void (*module)(Args...)) {
        return this->routes(
            [module](ServerRuntime& runtime, const Services& services) {
                module(detail::route_argument<Args>(runtime, services)...);
            });
    }

    // Keep invalid typed modules from falling back to implicit conversions.
    template <typename... Args>
        requires(!(detail::RouteDependency<Args, Services> && ...) &&
                 !std::same_as<void (*)(Args...),
                               void (*)(ServerRuntime&, const Services&)>)
    DrakoForgeApp& routes(void (*)(Args...)) = delete;

    DrakoForgeApp& route(void (*group)(ServerRuntime&)) & {
        return this->routes(
            [group](ServerRuntime& runtime, const Services& services) {
                detail::register_route_group(runtime, services, group);
            });
    }

    DrakoForgeApp route(void (*group)(ServerRuntime&)) && {
        this->route(group);
        return std::move(*this);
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
            argc, argv,
            [this](const auto& root, auto mode, bool yes) {
                if (mode)
                    return this->migrate(root, *mode, yes);
                return this->run_server(root);
            },
            [this](const auto& root, const detail::RecoveryOptions& options) {
                if (!files_ &&
                    options.action == detail::RecoveryOptions::Action::status)
                    return 0;
                if (!files_)
                    throw std::runtime_error(
                        "SQL migrations are not configured");
                const auto config = load_config<AppConfig<Config>>(root);
                return detail::recover_files(
                    resolve_server_config(root, config.server).database, root,
                    options);
            });
    }

    int migrate(const std::filesystem::path& root, MigrationMode mode,
                bool yes = false) const {
        const auto config = load_config<AppConfig<Config>>(root);
        return this->migrate(root, config.server, mode, yes);
    }

    int migrate(const std::filesystem::path& root, const ServerConfig& server,
                MigrationMode mode, bool yes = false) const {
        const auto resolved = resolve_server_config(root, server);
        return run_migration_command(resolved.database, this->schema(), mode,
                                     yes);
    }

    int run_server(const std::filesystem::path& root) const {
        const auto config = load_config<AppConfig<Config>>(root);
        return this->start_server(root, config.server, config.application);
    }

    int run_server(const std::filesystem::path& root,
                   const ServerConfig& server,
                   const Config& application) const {
        config_detail::validate(application);
        return this->start_server(root, server, application);
    }

  private:
    friend class DrakoForgeApp<Config, void>;

    DrakoForgeApp(Setup setup, MigrationFiles files)
        : setup_(std::move(setup)), files_(files) {}

    int start_server(const std::filesystem::path& root,
                     const ServerConfig& server,
                     const Config& application) const {
        return run_http_server(
            drogon::app(), root, server,
            [this, &root, &application](ServerRuntime& runtime) {
                const auto execute =
                    [](auto self, decltype(std::ref(root)) root_arg,
                       decltype(std::ref(application)) application_arg,
                       std::reference_wrapper<ServerRuntime> runtime_arg) static
                    -> drogon::Task<> {
                    const auto& resolved = runtime_arg.get().config();
                    const auto mode = resolved.database_startup_mode;
                    auto managed = self->schema();
                    std::filesystem::path source;
                    if (managed.uses_sql() && std::filesystem::is_regular_file(
                                                  root_arg.get() / "xmake.lua"))
                        source = root_arg.get() / "src/app/migrations";
                    auto result = co_await prepare_managed_database(
                        resolved.database, std::move(managed), mode,
                        std::move(source));
                    const auto services = co_await self->setup_(
                        *result.database, application_arg.get(),
                        runtime_arg.get());
                    for (const auto& register_routes : self->route_modules_)
                        register_routes(runtime_arg.get(), services);
                };
                return execute(this, std::ref(root), std::ref(application),
                               std::ref(runtime));
            });
    }

    Setup setup_;
    MigrationFiles files_;
    std::vector<RegisterDaos> dao_modules_;
    std::vector<RegisterRoutes> route_modules_;
};

template <typename Config> class DrakoForgeApp<Config, void> {
  public:
    template <typename Services, typename... Args>
        requires((detail::SetupDao<Args> || detail::SetupAggregate<Args> ||
                  detail::is_setup_borrow<Args, Config>) &&
                 ...)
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
            (detail::add_setup_dao<Args>(builder), ...);
        });
        return app;
    }
};

}
