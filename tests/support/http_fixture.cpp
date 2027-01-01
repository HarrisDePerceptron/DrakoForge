#include "database_fixture.h"
#include "http_fixture.h"

#include "app/dao/records/user_records.h"
#include "app/routes/dto/account_dtos.h"
#include "framework/auth/auth.h"
#include "framework/crud/crud_router.h"
#include "framework/http/server_hooks.h"
#include "framework/http/server_runtime.h"
#include "framework/support/workers.h"
#include "widget_fixture.h"

#include <catch2/catch_test_macros.hpp>
#include <drogon/drogon.h>
#include <future>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sodium.h>
#include <unistd.h>

namespace http_test {

using namespace APP_NAMESPACE;

struct Widgets {
    struct Response {
        std::int64_t id{};
        std::string name;
        std::string group;
        std::optional<std::string> note;
    };
    struct Create {
        std::string name, group;
        std::optional<std::string> note;
    };
    struct Patch {
        std::optional<std::string> name;
        std::optional<std::optional<std::string>> note;
    };

    static Response to_response(const WidgetRecord& row) {
        return {*row.id, row.name.value, row.group, row.note};
    }

    static std::string required_text(const Json::Value& value) {
        if (!value.isString() || value.asString().empty())
            throw CrudValidationError("Expected nonempty text.");
        return value.asString();
    }

    static std::optional<std::string> nullable_text(const Json::Value& value) {
        if (value.isNull())
            return std::nullopt;
        return required_text(value);
    }

    static Create parse_create(const Json::Value& body) {
        for (const auto& name : body.getMemberNames()) {
            if (name != "name" && name != "group" && name != "note") {
                throw CrudValidationError("Unknown create field.");
            }
        }
        return {required_text(body["name"]), required_text(body["group"]),
                nullable_text(body["note"])};
    }

    static Patch parse_patch(const Json::Value& body) {
        Patch patch;
        for (const auto& name : body.getMemberNames()) {
            if (name == "name")
                patch.name = required_text(body[name]);
            else if (name == "note")
                patch.note.emplace(nullable_text(body[name]));
            else
                throw CrudValidationError("Unknown patch field.");
        }
        return patch;
    }

    static WidgetRecord make_record(Create input) {
        return {{std::move(input.name), std::move(input.group),
                 std::move(input.note), "private"}};
    }

    static void apply_patch(WidgetRecord& row, Patch input) {
        if (input.name)
            row.name.value = std::move(*input.name);
        if (input.note)
            row.note = std::move(*input.note);
    }

    static void add_filter(WidgetDao::EqualityFilters& filters,
                           std::string_view name, std::string value) {
        if (name == "name")
            filters.equal<&WidgetFields::name>(std::move(value));
        else if (name == "group")
            filters.equal<&WidgetFields::group>(std::move(value));
        else
            throw CrudValidationError("Unknown filter.");
    }
};

class WidgetService final : public CrudService<WidgetDao, Widgets> {
  public:
    using CrudService::CrudService;

    drogon::Task<std::optional<Response>> get(Id id) const override {
        auto item = co_await CrudService::get(id);
        if (item)
            item->group += "-service";
        co_return item;
    }
};

class WidgetRouter final : public CrudRouter<WidgetService> {
  public:
    using CrudRouter::CrudRouter;

  protected:
    drogon::Task<std::optional<Response>> get(const Request& request,
                                              Id id) const override {
        auto item = co_await CrudRouter::get(request, id);
        if (item)
            item->group += "-router";
        co_return item;
    }
};

namespace {

unsigned short free_port() {
    const auto socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_fd < 0)
        throw std::runtime_error("Could not allocate fixture socket");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(address);
    const auto status =
        bind(socket_fd, reinterpret_cast<sockaddr*>(&address), size) == 0
            ? getsockname(socket_fd, reinterpret_cast<sockaddr*>(&address),
                          &size)
            : -1;
    close(socket_fd);
    if (status != 0)
        throw std::runtime_error("Could not reserve fixture port");
    return ntohs(address.sin_port);
}

drogon::Task<drogon::HttpResponsePtr>
inspect_username(drogon::HttpRequestPtr request) {
    co_return api_ok(*request, Identity{get_current_username(*request)});
}

drogon::Task<drogon::HttpResponsePtr>
bound_label(const std::string& prefix, drogon::HttpRequestPtr request, int id,
            std::string name) {
    co_return api_ok(*request, prefix + std::to_string(id) + "-" + name);
}

drogon::Task<drogon::HttpResponsePtr>
bound_history(drogon::HttpRequestPtr request, int id) {
    co_return api_ok(*request, id);
}

auto typed_path(Path<int> id, Path<std::string> name)
    -> drogon::Task<APP_NAMESPACE::Result<Identity>> {
    co_return Identity{std::to_string(id.value) + "-" + name.value};
}

using StaticGroup =
    decltype(std::declval<ServerRuntime&>().routes<"/widgets/">());
using UnprefixedGroup = decltype(std::declval<ServerRuntime&>().routes());
using StaticItem =
    decltype(std::declval<StaticGroup>().get<"/{1}">(bound_history));
using UppercaseItem =
    decltype(std::declval<UnprefixedGroup>().get<"/WIDGETS/{1}">(
        bound_history));
using StaticPost =
    decltype(std::declval<UnprefixedGroup>().post<"/widgets/{1}">(
        bound_history));
using StaticLiteral =
    decltype(std::declval<UnprefixedGroup>().get<"/widgets/search">(
        inspect_username));
using StaticCrud = decltype(CrudRouter<WidgetService>::route<"/widgets/">(
    std::declval<ServerRuntime&>(),
    std::declval<std::shared_ptr<const WidgetService>>(), Auth()));

template <typename Left, typename Right>
concept CanMergeRoutes =
    requires(const Left& left, const Right& right) { left.merge(right); };

template <typename Group>
concept CanAddItem =
    requires(const Group& group) { group.template get<"/{1}">(bound_history); };

template <typename Runtime>
concept CanRegisterRoutes = requires(Runtime& runtime) { runtime.routes(); };

template <typename Runtime>
concept AcceptsRuntimePrefix = requires(
    Runtime& runtime, std::string_view prefix) { runtime.routes(prefix); };

template <typename Group>
concept AcceptsRuntimePath =
    requires(const Group& group, std::string_view path) {
        group.get(path, bound_history);
    };

static_assert(CanRegisterRoutes<ServerRuntime>);
static_assert(!CanRegisterRoutes<const ServerRuntime>);
static_assert(!AcceptsRuntimePrefix<ServerRuntime>);
static_assert(!AcceptsRuntimePath<StaticGroup>);
static_assert(!CanAddItem<StaticItem>);
static_assert(!CanMergeRoutes<StaticItem, UppercaseItem>);
static_assert(CanMergeRoutes<StaticItem, StaticPost>);
static_assert(CanMergeRoutes<StaticItem, StaticLiteral>);
static_assert(!CanMergeRoutes<StaticCrud, StaticPost>);
static_assert(!CanAddItem<StaticCrud>);
static_assert(CanMergeRoutes<StaticLiteral, StaticCrud>);
static_assert(CanMergeRoutes<StaticCrud, StaticLiteral>);
using ParameterizedA =
    decltype(std::declval<StaticGroup>().get<"/{1}/history">(bound_history));
using ParameterizedB =
    decltype(std::declval<StaticGroup>().get<"/active/{1}">(bound_history));
static_assert(!CanMergeRoutes<ParameterizedA, ParameterizedB>);
using StaticPrefixRoot =
    decltype(std::declval<StaticGroup>().get<"">(inspect_username));
using StaticFullRoot =
    decltype(std::declval<UnprefixedGroup>().get<"/widgets">(inspect_username));
static_assert(!CanMergeRoutes<StaticPrefixRoot, StaticFullRoot>);

std::shared_ptr<WidgetService> make_widget_service() {
    auto database = test_support::open_fixture_database();
    return std::make_shared<WidgetService>(
        drogon::sync_wait(WidgetDao::init(database)));
}

class FixtureServer {
  public:
    FixtureServer() : port_(free_port()) {
        auto ready = std::make_shared<std::promise<void>>();
        auto startup = ready->get_future();
        server_ = std::async(std::launch::async, [this, ready] {
            try {
                auto& server = drogon::app();
                server.addListener("127.0.0.1", port_).setThreadNum(1);
                register_exception_handler(server, Logger(LogLevel::error));
                server.registerHandler(
                    "/exceptions/busy",
                    [](drogon::HttpRequestPtr)
                        -> drogon::Task<drogon::HttpResponsePtr> {
                        throw WorkersBusy{};
                        co_return nullptr;
                    },
                    {drogon::Get});
                server.registerHandler(
                    "/exceptions/unexpected",
                    [](drogon::HttpRequestPtr)
                        -> drogon::Task<drogon::HttpResponsePtr> {
                        throw std::runtime_error("private fixture failure");
                        co_return nullptr;
                    },
                    {drogon::Get});
                this->mount_routes(server);
                this->mount_widgets<"/success/widgets", "/success/readonly">();
                this->mount_widgets<"/errors/widgets", "/errors/readonly">();
                this->mount_widgets<"/edges/widgets", "/edges/readonly">();
                const detail::AuthVerifierScope auth_verifier(
                    {runtime_, &runtime_->tokens()});
                server.registerBeginningAdvice([ready] { ready->set_value(); });
                server.run();
            } catch (...) {
                ready->set_exception(std::current_exception());
            }
        });
        startup.get();
    }

    ~FixtureServer() {
        drogon::app().quit();
        server_.wait();
    }

    std::string base_url() const {
        return "http://127.0.0.1:" + std::to_string(port_);
    }

  private:
    template <RoutePath Widgets, RoutePath Readonly> void mount_widgets() {
        auto service = make_widget_service();
        auto router = std::make_shared<WidgetRouter>(service);
        auto extra = runtime_->routes<Widgets>().template get<"/{1}/history">(
            bound_history);
        router->template route<Widgets>(*runtime_).merge(extra).build();

        auto readonly = std::make_shared<WidgetRouter>(
            service,
            CrudMethods{.create = false, .patch = false, .remove = false});
        readonly->template route<Readonly>(*runtime_).build();
    }

    void mount_routes(drogon::HttpAppFramework& server) {
        if (sodium_init() < 0)
            throw std::runtime_error("Could not initialize libsodium");
        auto database = test_support::open_fixture_database();
        runtime_ = std::make_shared<ServerRuntime>(
            server,
            ResolvedServerConfig{
                .public_url_prefix = "/public/",
                .api_docs = {.enabled = true, .live_test = false}},
            Logger(LogLevel::error),
            Tokens(fixture_signing_key, std::chrono::seconds(1800)));
        using ReflectedWidgetService = CrudService<WidgetDao>;
        auto widgets = std::make_shared<ReflectedWidgetService>(
            drogon::sync_wait(WidgetDao::init(database)));
        CrudRouter<ReflectedWidgetService>::route<"/fixture/static-widgets">(
            *runtime_, widgets, Auth())
            .with(std::string("note-"))
            .get<"/{1}/details/{2}">(Auth(), bound_label)
            .post<"/{1}/notes/{2}">(Auth(), bound_label)
            .build();
        server.registerHandler("/fixture/auth/public",
                               [](drogon::HttpRequestPtr request)
                                   -> drogon::Task<drogon::HttpResponsePtr> {
                                   co_return api_ok(*request);
                               },
                               {drogon::Get});
        auto routes = runtime_->routes<"/fixture">();
        routes.get<"/auth/any">(Auth(), inspect_username)
            .get<"/auth/admin">(Auth<Role::admin>(), inspect_username)
            .get<"/auth/either">(Auth<Role::member, Role::admin>(),
                                 inspect_username)
            .with(std::string("item-"))
            .patch<"/bound/{1}/{2}">(bound_label)
            .build();

        const auto require_id = [](std::string expected) {
            return [expected = std::move(expected)](
                       const drogon::HttpRequestPtr& request)
                       -> drogon::HttpResponsePtr {
                if (get_current_username(*request) != "fixture-member" ||
                    request->getRoutingParameters().at(0) != expected)
                    return api_error(*request, drogon::k403Forbidden,
                                     "FORBIDDEN", "Unexpected caller or ID.");
                request->attributes()->insert("fixture.middleware", true);
                return nullptr;
            };
        };
        const auto require_label = [](drogon::HttpRequestPtr request)
            -> drogon::Task<drogon::HttpResponsePtr> {
            co_await drogon::queueInLoopCoro(
                trantor::EventLoop::getEventLoopOfCurrentThread(), [] {});
            if (!request->attributes()->get<bool>("fixture.middleware"))
                throw std::logic_error("Callable middleware ran out of order");
            if (request->getRoutingParameters().at(1) == "blocked")
                throw RequestValidationError("Blocked label.");
            co_return nullptr;
        };
        auto callable_routes = runtime_->routes<"/fixture/callable">();
        callable_routes.with(std::string("middleware-"))
            .get<"/first/{1}/{2}">(Auth(), require_id("41"), require_label,
                                   bound_label)
            .get<"/second/{1}/{2}">(Auth(), require_id("42"), require_label,
                                    bound_label)
            .build();
        try {
            auto invalid = callable_routes.get<"/invalid">(
                require_label, Auth(), inspect_username);
            (void)invalid;
            throw std::logic_error("Expected middleware order to be rejected");
        } catch (const std::invalid_argument&) {
        }

        auto precedence = runtime_->routes<"/fixture/precedence">();
        precedence.get<"/search">(Auth(), inspect_username)
            .get<"/{1}">(bound_history)
            .post<"/{1}">(bound_history)
            .build();

        runtime_->routes<"/fixture/typed">()
            .get<"/{1}/{2}">(typed_path)
            .build();
        auto separate = runtime_->routes<"/fixture/separate">();
        separate.get<"/{1}">(bound_history).build();
        bool clash_rejected = false;
        try {
            separate.get<"/uninstalled/path">(inspect_username)
                .get<"/{1}">(bound_history)
                .build();
        } catch (const std::invalid_argument&) {
            clash_rejected = true;
        }
        if (!clash_rejected)
            throw std::logic_error(
                "Expected the separate route group clash to be rejected");

        runtime_->api_docs(
            ApiDocs().path("/fixture/reference").include_prefix("/fixture"));
    }

    unsigned short port_;
    std::shared_ptr<ServerRuntime> runtime_;
    std::future<void> server_;
};

const FixtureServer& server() {
    static const FixtureServer fixture;
    return fixture;
}

}

FixtureClient::FixtureClient(std::string prefix, std::string bearer,
                             std::string session)
    : prefix_(std::move(prefix)), bearer_(std::move(bearer)),
      session_(std::move(session)),
      client_(drogon::HttpClient::newHttpClient(server().base_url())) {}

FixtureClient FixtureClient::member() {
    const Tokens tokens(fixture_signing_key, std::chrono::seconds(1800));
    return FixtureClient("", tokens.issue("fixture-member"));
}

auto FixtureClient::get_async(std::string path) const
    -> std::future<drogon::HttpResponsePtr> {
    auto done = std::make_shared<std::promise<drogon::HttpResponsePtr>>();
    auto future = done->get_future();
    const auto request = drogon::HttpRequest::newHttpRequest();
    request->setPath(prefix_ + path);
    request->setMethod(drogon::Get);
    if (!bearer_.empty())
        request->addHeader("Authorization", "Bearer " + bearer_);
    if (!session_.empty())
        request->addCookie(session_cookie_name, session_);
    client_->sendRequest(
        request,
        [done](drogon::ReqResult result,
               const drogon::HttpResponsePtr& response) {
            if (result == drogon::ReqResult::Ok)
                done->set_value(response);
            else
                done->set_exception(std::make_exception_ptr(
                    std::runtime_error("Fixture GET failed")));
        },
        2.0);
    return future;
}

auto FixtureClient::get(const std::string_view path) const
    -> drogon::HttpResponsePtr {
    return this->send(drogon::Get, path);
}

auto FixtureClient::post(const std::string_view path,
                         const std::string_view body,
                         double timeout_seconds) const
    -> drogon::HttpResponsePtr {
    return this->send(drogon::Post, path, body, timeout_seconds);
}

auto FixtureClient::patch(const std::string_view path,
                          const std::string_view body) const
    -> drogon::HttpResponsePtr {
    return this->send(drogon::Patch, path, body);
}

auto FixtureClient::remove(const std::string_view path) const
    -> drogon::HttpResponsePtr {
    return this->send(drogon::Delete, path);
}

auto FixtureClient::send(drogon::HttpMethod method, const std::string_view path,
                         const std::string_view body,
                         double timeout_seconds) const
    -> drogon::HttpResponsePtr {
    CAPTURE(path);
    const auto request = drogon::HttpRequest::newHttpRequest();
    request->setMethod(method);
    request->setPath(std::string(prefix_).append(path));
    request->setPathEncode(false);
    if (!bearer_.empty())
        request->addHeader("Authorization", "Bearer " + bearer_);
    if (!session_.empty())
        request->addCookie(session_cookie_name, session_);
    if (method == drogon::Post || method == drogon::Patch) {
        request->setContentTypeCode(drogon::CT_APPLICATION_JSON);
        request->setBody(std::string(body));
    }
    auto [result, response] = client_->sendRequest(request, timeout_seconds);
    REQUIRE(result == drogon::ReqResult::Ok);
    return response;
}

}
