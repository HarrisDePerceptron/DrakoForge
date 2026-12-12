#pragma once

#include "server.h"
#include "route_registrar.h"
#include "framework/auth/tokens.h"
#include "framework/support/log.h"
#include "framework/support/workers.h"

#include <concepts>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <typeindex>
#include <unordered_map>
#include <utility>

namespace APP_NAMESPACE {

class ServerRuntime;

namespace detail {

class RouteDependencies {
  public:
    template <typename T> void add(const T& value) {
        auto [entry, inserted] = fields_.try_emplace(std::type_index(typeid(T)),
                                                     std::addressof(value));
        if (!inserted)
            entry->second = nullptr;
    }

    template <typename T> const T& get() const {
        const auto type = std::type_index(typeid(T));
        const auto entry = fields_.find(type);
        if (entry == fields_.end())
            throw std::invalid_argument("Missing route dependency: " +
                                        std::string(type.name()));
        if (!entry->second)
            throw std::invalid_argument("Ambiguous route dependency: " +
                                        std::string(type.name()));
        return *static_cast<const T*>(entry->second);
    }

    void run(ServerRuntime& runtime, void (*group)(ServerRuntime&)) const;

  private:
    std::unordered_map<std::type_index, const void*> fields_;
};

template <typename Arg, typename Value = std::remove_cvref_t<Arg>>
concept RuntimeRouteArgument =
    std::same_as<Arg, ServerRuntime&> || std::same_as<Arg, const Value&> ||
    (std::same_as<Arg, Value> && std::is_convertible_v<const Value&, Arg>);

}

class ServerRuntime {
  public:
    ServerRuntime(drogon::HttpAppFramework& server, ResolvedServerConfig config,
                  Logger log, Tokens tokens)
        : server_(server), config_(std::move(config)), log_(std::move(log)),
          tokens_(std::move(tokens)),
          uploads_(config_.uploads_directory, config_.max_upload_bytes),
          routes_(server),
          workers_(config_.worker_threads, config_.worker_queue_capacity) {}

    drogon::HttpAppFramework& server() { return server_; }
    template <RoutePath Prefix = ""> auto routes() {
        return RouteRegistrar<Prefix>(routes_);
    }

    template <detail::RuntimeRouteArgument... Args>
    void route(void (*module)(Args...)) {
        if (!route_dependencies_)
            throw std::logic_error(
                "Route modules require an active route group");
        module(this->route_argument<Args>()...);
    }

    const ResolvedServerConfig& config() const { return config_; }
    const Logger& log() const { return log_; }
    const Tokens& tokens() const { return tokens_; }
    const Uploads& uploads() const { return uploads_; }
    template <typename Work> auto run_blocking(Work work) const {
        return workers_.run_blocking(std::move(work));
    }

    void api_docs(ApiDocs options = {}) {
        if (config_.api_docs.enabled)
            routes_.serve(std::move(options), config_.api_docs.live_test);
    }
    Workers& workers() const { return workers_; }

  private:
    friend class detail::RouteDependencies;

    template <typename Arg> decltype(auto) route_argument() {
        if constexpr (std::same_as<Arg, ServerRuntime&>)
            return (*this);
        else if constexpr (std::same_as<Arg, const Tokens&>)
            return this->tokens();
        else
            return route_dependencies_->get<std::remove_cvref_t<Arg>>();
    }

    drogon::HttpAppFramework& server_;
    ResolvedServerConfig config_;
    Logger log_;
    Tokens tokens_;
    Uploads uploads_;
    detail::RouteTable routes_;
    mutable Workers workers_;
    const detail::RouteDependencies* route_dependencies_ = nullptr;
};

inline void
detail::RouteDependencies::run(ServerRuntime& runtime,
                               void (*group)(ServerRuntime&)) const {
    struct RestoreDependencies {
        const RouteDependencies*& slot;
        const RouteDependencies* previous;
        ~RestoreDependencies() { slot = previous; }
    } restore{runtime.route_dependencies_,
              std::exchange(runtime.route_dependencies_, this)};
    group(runtime);
}

}
