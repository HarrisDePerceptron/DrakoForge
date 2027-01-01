#pragma once

#include "route_paths.h"
#include "api_docs.h"

#include <drogon/HttpAppFramework.h>
#include <drogon/utils/coroutine.h>

#include <concepts>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace APP_NAMESPACE {

template <typename Service> class CrudRouter;

namespace detail {

struct RouteDefinition {
    drogon::HttpMethod method;
    std::string path;
    std::function<void(drogon::HttpAppFramework&, const std::string&)> install;

    std::vector<Operation> operations;
    RouteMatch match() const { return {method, path}; }
};

class RouteTable {
  public:
    explicit RouteTable(drogon::HttpAppFramework& server) : server_(server) {}
    void install(const std::vector<RouteDefinition>& routes);

    void serve(ApiDocs options, bool live_test);

  private:
    struct InstalledRoute {
        drogon::HttpMethod method;
        std::string path;

        std::vector<Operation> operations;
        RouteMatch match() const { return {method, path}; }
    };

    drogon::HttpAppFramework& server_;
    std::vector<InstalledRoute> installed_;
};

template <typename Call, typename... Args>
    requires(sizeof...(Args) > 0)
auto with_handler_last(Call call, Args... args) {
    auto arguments = std::tuple<Args...>(std::move(args)...);
    return [&]<std::size_t... Index>(std::index_sequence<Index...>) {
        return call(std::get<sizeof...(Args) - 1>(std::move(arguments)),
                    std::get<Index>(std::move(arguments))...);
    }(std::make_index_sequence<sizeof...(Args) - 1>{});
}

inline drogon::internal::HttpConstraint
middleware_constraint(drogon::internal::HttpConstraint constraint) {
    if (constraint.type() != drogon::internal::ConstraintType::HttpMiddleware)
        throw std::invalid_argument(
            "Expected route middleware before the handler");
    return constraint;
}

using RouteMiddlewareTask = drogon::Task<drogon::HttpResponsePtr>;
using RouteMiddleware =
    std::function<RouteMiddlewareTask(const drogon::HttpRequestPtr&)>;

template <typename Middleware>
concept CallableRouteMiddleware =
    std::copy_constructible<Middleware> &&
    requires(const Middleware& middleware,
             const drogon::HttpRequestPtr& request) {
        requires std::same_as<decltype(std::invoke(middleware, request)),
                              drogon::HttpResponsePtr> ||
                     std::same_as<decltype(std::invoke(middleware, request)),
                                  RouteMiddlewareTask>;
    };

template <typename Middleware>
concept NativeRouteMiddleware =
    std::convertible_to<Middleware, drogon::internal::HttpConstraint>;

template <typename Middleware>
concept RouteMiddlewareArgument =
    NativeRouteMiddleware<Middleware> || CallableRouteMiddleware<Middleware>;

struct RouteMiddlewareChain {
    std::vector<drogon::internal::HttpConstraint> native;
    std::vector<RouteMiddleware> callables;

    template <RouteMiddlewareArgument Middleware>
    void append(Middleware middleware) {
        if constexpr (NativeRouteMiddleware<Middleware>) {
            if (!callables.empty())
                throw std::invalid_argument(
                    "Native route middleware must precede callable middleware");
            native.push_back(middleware_constraint(std::move(middleware)));
        } else {
            callables.emplace_back(
                [middleware = std::make_shared<const Middleware>(std::move(
                     middleware))](const drogon::HttpRequestPtr& request) {
                    const auto invoke_handler =
                        [](decltype(middleware) chain,
                           drogon::HttpRequestPtr req) static
                        -> RouteMiddlewareTask {
                        if constexpr (std::same_as<decltype(std::invoke(*chain,
                                                                        req)),
                                                   RouteMiddlewareTask>)
                            co_return co_await std::invoke(*chain, req);
                        else
                            co_return std::invoke(*chain, req);
                    };
                    return invoke_handler(middleware, request);
                });
        }
    }
};

template <RouteMiddlewareArgument... Middleware>
auto route_middleware_chain(Middleware... middleware) {
    RouteMiddlewareChain chain;
    (chain.append(std::move(middleware)), ...);
    return chain;
}

inline RouteMiddlewareTask
run_route_middleware(std::span<const RouteMiddleware> middleware,
                     drogon::HttpRequestPtr request) {
    for (const auto& callable : middleware) {
        if (auto response = co_await callable(request))
            co_return response;
    }
    co_return nullptr;
}

}

template <RoutePath Prefix = RoutePath{""}, typename Bindings = std::tuple<>,
          typename... Keys>
class RouteRegistrar {
  public:
    explicit RouteRegistrar(detail::RouteTable& table) : table_(table) {
        static_assert(detail::valid_route_prefix(Prefix.view()),
                      "Invalid route prefix");
    }

    template <typename... More> [[nodiscard]] auto with(More... more) const {
        auto bindings = std::tuple_cat(dependencies_,
                                       std::tuple<More...>(std::move(more)...));
        return RouteRegistrar<Prefix, decltype(bindings), Keys...>(
            table_, std::move(bindings), definitions_);
    }

    template <RoutePath OtherPrefix, typename OtherBindings,
              typename... OtherKeys>
        requires(detail::RouteKeys<Keys...>::template can_merge<OtherKeys...>)
    auto
    merge(const RouteRegistrar<OtherPrefix, OtherBindings, OtherKeys...>& other)
        const {
        if (&table_ != &other.table_)
            throw std::invalid_argument(
                "Route groups must use the same runtime");
        auto definitions = definitions_;
        definitions.insert(definitions.end(), other.definitions_.begin(),
                           other.definitions_.end());
        return RouteRegistrar<Prefix, Bindings, Keys..., OtherKeys...>(
            table_, dependencies_, std::move(definitions));
    }

    auto document(ApiDoc doc) const {
        auto copy = *this;
        if (copy.definitions_.empty())
            throw std::logic_error("Document a route first");
        auto& operations = copy.definitions_.back().operations;
        for (auto& op : operations) {
            if (&op == &operations.back())
                op.extra = std::move(doc);
            else
                op.extra = doc;
        }
        return copy;
    }
    void build() const { table_.install(definitions_); }

    template <RoutePath Path, typename... Args>
        requires(detail::DistinctRoute<
                 detail::RouteKey<drogon::Get, Prefix, Path>, Keys...>)
    [[nodiscard]] auto get(Args... args) const {
        return this->template add_bound<drogon::Get, Path>(std::move(args)...);
    }

    template <RoutePath Path, typename... Args>
        requires(detail::DistinctRoute<
                 detail::RouteKey<drogon::Post, Prefix, Path>, Keys...>)
    [[nodiscard]] auto post(Args... args) const {
        return this->template add_bound<drogon::Post, Path>(std::move(args)...);
    }

    template <RoutePath Path, typename... Args>
        requires(detail::DistinctRoute<
                 detail::RouteKey<drogon::Put, Prefix, Path>, Keys...>)
    [[nodiscard]] auto put(Args... args) const {
        return this->template add_bound<drogon::Put, Path>(std::move(args)...);
    }

    template <RoutePath Path, typename... Args>
        requires(detail::DistinctRoute<
                 detail::RouteKey<drogon::Patch, Prefix, Path>, Keys...>)
    [[nodiscard]] auto patch(Args... args) const {
        return this->template add_bound<drogon::Patch, Path>(
            std::move(args)...);
    }

    template <RoutePath Path, typename... Args>
        requires(detail::DistinctRoute<
                 detail::RouteKey<drogon::Delete, Prefix, Path>, Keys...>)
    [[nodiscard]] auto del(Args... args) const {
        return this->template add_bound<drogon::Delete, Path>(
            std::move(args)...);
    }

  private:
    template <RoutePath, typename, typename...> friend class RouteRegistrar;
    template <typename> friend class CrudRouter;

    RouteRegistrar(detail::RouteTable& table, Bindings dependencies,
                   std::vector<detail::RouteDefinition> definitions)
        : table_(table), dependencies_(std::move(dependencies)),
          definitions_(std::move(definitions)) {}

    template <drogon::HttpMethod Method, RoutePath Path, typename... Args>
    auto add_bound(Args... args) const {
        return detail::with_handler_last(
            [this](auto handler,
                   detail::RouteMiddlewareArgument auto... middleware) {
                constexpr bool has_callables =
                    ((!detail::NativeRouteMiddleware<decltype(middleware)>) ||
                     ...);
                detail::Operation op;
                (detail::describe_auth<decltype(middleware)>(op), ...);
                auto chain =
                    detail::route_middleware_chain(std::move(middleware)...);
                auto bound = this->template bind<has_callables>(
                    handler, std::move(chain.callables), op);
                return this->template add<Method, Path>(
                    std::move(bound), std::move(chain.native), {std::move(op)});
            },
            std::move(args)...);
    }

    template <drogon::HttpMethod Method, RoutePath Path, typename Handler>
        requires(detail::DistinctRoute<detail::RouteKey<Method, Prefix, Path>,
                                       Keys...>)
    auto add(Handler handler,
             std::vector<drogon::internal::HttpConstraint> constraints,
             std::vector<detail::Operation> operations = {}) const {
        using Key = detail::RouteKey<Method, Prefix, Path>;
        static_assert(detail::valid_route_path(Key::match.path),
                      "Invalid route path");
        if constexpr (Method != detail::all_route_methods)
            constraints.emplace(constraints.begin(), Method);
        auto definitions = definitions_;
        definitions.push_back(
            {Method, std::string(Key::match.path),
             [handler = std::move(handler),
              constraints = std::move(constraints)](
                 drogon::HttpAppFramework& server, const std::string& path) {
                 // Pass Drogon an owned callable, independent of the registrar.
                 server.registerHandler(path, Handler(handler), constraints);
             },
             std::move(operations)});
        return RouteRegistrar<Prefix, Bindings, Keys..., Key>(
            table_, dependencies_, std::move(definitions));
    }

    template <bool has_callables, typename Result, typename... Args>
        requires(sizeof...(Args) >= std::tuple_size_v<Bindings>)
    auto bind(Result (*handler)(Args...),
              std::vector<detail::RouteMiddleware> middleware,
              detail::Operation& op) const {
        constexpr auto count = std::tuple_size_v<Bindings>;
        using Arguments = std::tuple<Args...>;
        using Output = typename detail::TaskOutput<Result>::type;
        constexpr size_t inputs = []<size_t... I>(std::index_sequence<I...>) {
            return (
                size_t{} + ... +
                detail::injected<std::tuple_element_t<count + I, Arguments>>);
        }(std::make_index_sequence<sizeof...(Args) - count>{});
        if constexpr (requires { Output::describe(op); }) {
            Output::describe(op);
            return [&]<size_t... I, size_t... P>(std::index_sequence<I...>,
                                                 std::index_sequence<P...>) {
                using PathArguments = std::tuple<
                    std::tuple_element_t<count + inputs + P, Arguments>...>;
                auto input = [&]<class T>() {
                    if constexpr (!std::same_as<T, drogon::HttpRequestPtr>)
                        T::describe(op);
                };
                (input.template
                 operator()<std::tuple_element_t<count + I, Arguments>>(),
                 ...);
                (op.paths.append(
                     detail::api_schema<std::tuple_element_t<count + inputs + P,
                                                             Arguments>>()),
                 ...);
                auto bound = std::apply(
                    [handler](const auto&... deps) {
                        return std::bind_front(handler, deps...);
                    },
                    dependencies_);
                return std::function<detail::RouteMiddlewareTask(
                    drogon::HttpRequestPtr,
                    detail::WirePathType<std::tuple_element_t<
                        count + inputs + P, Arguments>>...)>(
                    [bound = std::move(bound),
                     middleware = std::make_shared<
                         const std::vector<detail::RouteMiddleware>>(
                         std::move(middleware))](
                        drogon::HttpRequestPtr request,
                        detail::WirePathType<std::tuple_element_t<
                            count + inputs + P, Arguments>>... path) {
                        const auto invoke_handler =
                            []<typename... Parsed>(
                                std::type_identity<std::tuple<Parsed...>>,
                                decltype(middleware) chain,
                                decltype(bound) handler_fn,
                                drogon::HttpRequestPtr req,
                                auto... segments) static
                            -> detail::RouteMiddlewareTask {
                            if constexpr (has_callables)
                                if (auto response =
                                        co_await detail::run_route_middleware(
                                            *chain, req))
                                    co_return response;
                            auto result = co_await handler_fn(
                                detail::inject<
                                    std::tuple_element_t<count + I, Arguments>>(
                                    req)...,
                                Parsed(std::move(segments))...);
                            co_return result.render(*req);
                        };
                        return invoke_handler(
                            std::type_identity<PathArguments>{}, middleware,
                            bound, std::move(request), std::move(path)...);
                    });
            }(std::make_index_sequence<inputs>{},
                   std::make_index_sequence<sizeof...(Args) - count -
                                            inputs>{});
        } else {
            static_assert(std::same_as<std::tuple_element_t<count, Arguments>,
                                       drogon::HttpRequestPtr>);
            auto bound = std::apply(
                [handler](const auto&... dependencies) {
                    return std::bind_front(handler, dependencies...);
                },
                dependencies_);

            // Preserve the signature Drogon uses to bind URL parameters. Erase
            // the registrar's template arguments from the type Drogon logs.
            return [&]<std::size_t... I>(std::index_sequence<I...>)
                       -> std::function<Result(
                           drogon::HttpRequestPtr,
                           std::tuple_element_t<count + 1 + I, Arguments>...)> {
                if constexpr (has_callables) {
                    static_assert(
                        std::same_as<Result, detail::RouteMiddlewareTask>,
                        "Callable middleware requires a "
                        "Task<HttpResponsePtr> handler");
                    return [bound = std::move(bound),
                            middleware = std::make_shared<
                                const std::vector<detail::RouteMiddleware>>(
                                std::move(middleware))](
                               drogon::HttpRequestPtr request,
                               std::tuple_element_t<count + 1 + I,
                                                    Arguments>... path_args) {
                        const auto invoke_handler =
                            [](decltype(middleware) chain,
                               decltype(bound) handler_fn,
                               drogon::HttpRequestPtr req,
                               auto... segments) static -> Result {
                            if (auto response =
                                    co_await detail::run_route_middleware(
                                        *chain, req))
                                co_return response;
                            co_return co_await handler_fn(
                                std::move(req), std::move(segments)...);
                        };
                        return invoke_handler(middleware, bound,
                                              std::move(request),
                                              std::move(path_args)...);
                    };
                } else {
                    return [bound = std::move(bound)](
                               drogon::HttpRequestPtr request,
                               std::tuple_element_t<count + 1 + I,
                                                    Arguments>... path_args) {
                        return bound(std::move(request),
                                     std::move(path_args)...);
                    };
                }
            }(std::make_index_sequence<sizeof...(Args) - count - 1>{});
        }
    }
    detail::RouteTable& table_;
    Bindings dependencies_{};
    std::vector<detail::RouteDefinition> definitions_;
};

}
