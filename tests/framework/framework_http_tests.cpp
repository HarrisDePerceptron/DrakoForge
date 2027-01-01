#include "support/http_fixture.h"
#include "app/dao/records/user_records.h"
#include "framework/auth/auth.h"
#include "framework/http/json_response.h"

#include "framework/http/api_docs.h"
#include "framework/http/route_paths.h"
#include <type_traits>

#include <catch2/catch_test_macros.hpp>

using namespace APP_NAMESPACE;
using namespace http_test;

static_assert(APP_NAMESPACE::detail::RouteKey<drogon::Get, "/api",
                                              "/books/{1}">::match.path ==
              "/api/books/{1}");
static_assert(RoutePath{""}.view().empty());
static_assert(RoutePath{"/"}.value[1] == '\0');

static_assert(APP_NAMESPACE::detail::valid_route_path("/books/{1}"));
static_assert(!APP_NAMESPACE::detail::valid_route_path("/books/{01}"));
static_assert(!APP_NAMESPACE::detail::valid_route_path("/books/{x}"));
static_assert(!APP_NAMESPACE::detail::valid_route_path("/books/bad path"));

static_assert(!std::is_convertible_v<std::string, Path<int>>);

TEST_CASE("Typed route segments parse numbers and preserve text", "[http]") {
    const FixtureClient client("");
    const auto data = check_reply(client.get("/fixture/typed/42/widget"), 200);
    CHECK(data[0]["username"].asString() == "42-widget");
}

TEST_CASE("Typed routes reject invalid numeric segments", "[http]") {
    const FixtureClient client("");
    check_reply(client.get("/fixture/typed/invalid/widget"), 400);
}

TEST_CASE("HTTP fixture respects the bounds of borrowed paths", "[http]") {
    const FixtureClient client("");
    static constexpr std::string_view path = "x/fixture/separate/42/extra";
    check_reply(client.get(path.substr(1, path.find("/extra") - 1)), 200);
    static constexpr char busy[]{'/', 'b', 'u', 's', 'y'};
    check_reply(
        FixtureClient("/exceptions").get(std::string_view(busy, sizeof busy)),
        503);
    check_reply(FixtureClient("/exceptions/busy").get({}), 503);
}

TEST_CASE("A bound PATCH route retains its prefix and receives both path "
          "arguments in order",
          "[http]") {
    const FixtureClient client("");
    const auto data =
        check_reply(client.patch("/fixture/bound/42/widget", "{}"), 200);
    CHECK(data[0].asString() == "item-42-widget");
}

TEST_CASE(
    "Separately installed route groups reject clashes before installation",
    "[http]") {
    const FixtureClient client("");
    const auto item = check_reply(client.get("/fixture/separate/42"), 200);
    CHECK(item[0].asInt() == 42);
    CHECK(client.get("/fixture/separate/uninstalled/path")->statusCode() ==
          drogon::k404NotFound);
}

TEST_CASE("A literal route takes precedence over a parameterized route",
          "[http]") {
    const auto client = FixtureClient::member();
    const auto literal =
        check_reply(client.get("/fixture/precedence/search"), 200);
    CHECK(literal[0]["username"].asString() == "fixture-member");
    const auto item =
        check_reply(client.post("/fixture/precedence/42", "{}"), 200);
    CHECK(item[0].asInt() == 42);
    CHECK(client.post("/fixture/precedence/search", "{}")->statusCode() ==
          drogon::k405MethodNotAllowed);
}

TEST_CASE("CRUD route groups merge with custom item subpaths", "[http]") {
    const FixtureClient client("/success");
    const auto history = check_reply(client.get("/widgets/42/history"), 200);
    CHECK(history[0].asInt() == 42);
}

TEST_CASE("CRUD groups chain authenticated custom verbs under their prefix",
          "[http]") {
    const auto details = "/fixture/static-widgets/42/details/first";
    const auto notes = "/fixture/static-widgets/42/notes/second";
    const FixtureClient anonymous("");
    check_reply(anonymous.get("/fixture/static-widgets"), 401);
    check_reply(anonymous.get(details), 401);
    check_reply(anonymous.post(notes, "{}"), 401);

    const auto client = FixtureClient::member();
    check_reply(client.get("/fixture/static-widgets"), 200, {.per_page = 20});
    CHECK(check_reply(client.get(details), 200)[0].asString() ==
          "note-42-first");
    CHECK(check_reply(client.post(notes, "{}"), 200)[0].asString() ==
          "note-42-second");
}

TEST_CASE("Callable route middleware sees path arguments and runs after Auth",
          "[http]") {
    const auto caller = FixtureClient::member();
    const FixtureClient anonymous("");
    const std::string path = "/fixture/callable/";
    check_reply(anonymous.get(path + "first/41/ready"), 401);
    CHECK(check_reply(caller.get(path + "first/41/ready"), 200)[0].asString() ==
          "middleware-41-ready");
    CHECK(
        check_reply(caller.get(path + "second/42/ready"), 200)[0].asString() ==
        "middleware-42-ready");
    check_reply(caller.get(path + "first/42/ready"), 403);
    check_reply(caller.get(path + "second/42/blocked"), 400);
}

TEST_CASE("Suspending middleware retains each concurrent request and its path",
          "[http][coroutine]") {
    const auto caller = FixtureClient::member();
    auto first = caller.get_async("/fixture/callable/first/41/alpha");
    auto second = caller.get_async("/fixture/callable/second/42/beta");
    CHECK(check_reply(second.get(), 200)[0].asString() == "middleware-42-beta");
    CHECK(check_reply(first.get(), 200)[0].asString() == "middleware-41-alpha");
}

TEST_CASE("The exception hook returns a 503 for a busy worker pool", "[http]") {
    const FixtureClient client("/exceptions");
    const auto response = client.get("/busy");
    check_reply(response, 503);
    const auto json = response->getJsonObject();
    CHECK((*json)["error"]["code"].asString() == "SERVICE_UNAVAILABLE");
}

TEST_CASE("The exception hook returns a generic 500 for unexpected errors",
          "[http]") {
    const FixtureClient client("/exceptions");
    const auto response = client.get("/unexpected");
    check_reply(response, 500);
    const auto json = response->getJsonObject();
    CHECK((*json)["error"]["code"].asString() == "INTERNAL_ERROR");
    CHECK((*json)["error"]["message"].asString() == "Internal server error.");
}

TEST_CASE("The current username helper requires authenticated request context",
          "[http][jwt]") {
    const auto request = drogon::HttpRequest::newHttpRequest();
    CHECK_THROWS_AS(get_current_username(*request), std::logic_error);
}

TEST_CASE("A protected route fails closed without a configured verifier",
          "[http][jwt]") {
    const auto client = FixtureClient::member();
    {
        const detail::AuthVerifierScope without_verifier(nullptr);
        check_reply(FixtureClient("").get("/fixture/auth/public"), 200);
        check_reply(client.get("/fixture/auth/any"), 500);
    }
    check_reply(client.get("/fixture/auth/any"), 200);
}

TEST_CASE("Auth rejects missing credentials and checks roles before invoking "
          "the handler",
          "[http][jwt]") {
    const FixtureClient public_client("");
    const auto missing = public_client.get("/fixture/auth/any");
    check_reply(missing, 401);
    CHECK(missing->getHeader("WWW-Authenticate") == "Bearer");
    check_reply(FixtureClient("", "bad-token").get("/fixture/auth/admin"), 401);

    const auto account = FixtureClient::member();
    const auto authenticated = account.get("/fixture/auth/any");
    const auto identity = check_reply(authenticated, 200);
    CHECK(authenticated->getHeader("Cache-Control") == "no-store");
    REQUIRE(identity.size() == 1);
    CHECK(identity[0]["username"].asString() == "fixture-member");
    const auto forbidden = account.get("/fixture/auth/either");
    check_reply(forbidden, 403);
    CHECK((*forbidden->getJsonObject())["error"]["code"].asString() ==
          "FORBIDDEN");
}

TEST_CASE("Role-gated routes accept session cookies and prioritize bearer "
          "credentials",
          "[http][jwt]") {
    const Tokens tokens(fixture_signing_key, std::chrono::seconds(1800));
    const auto admin_token =
        tokens.issue("fixture-admin", std::vector<std::string>{"admin"});
    const auto member_token =
        tokens.issue("fixture-member", std::vector<std::string>{"member"});
    check_reply(FixtureClient("", member_token).get("/fixture/auth/either"),
                200);
    check_reply(FixtureClient("", member_token).get("/fixture/auth/admin"),
                403);

    const FixtureClient admin("", "", admin_token);
    const auto identity = check_reply(admin.get("/fixture/auth/admin"), 200);
    REQUIRE(identity.size() == 1);
    CHECK(identity[0]["username"].asString() == "fixture-admin");
    check_reply(admin.get("/fixture/auth/either"), 200);
    check_reply(
        FixtureClient("", "bad-token", admin_token).get("/fixture/auth/admin"),
        401);
}

TEST_CASE("API exception handling preserves field validation and hides "
          "internal failures",
          "[http]") {
    const auto request = drogon::HttpRequest::newHttpRequest();
    const auto response = api_exception(
        *request, RequestValidationError("The given data was invalid.",
                                         {{"email", {"Invalid email."}}}));
    CHECK(response->statusCode() == drogon::k400BadRequest);
    CHECK(response->getContentType() == drogon::CT_APPLICATION_JSON);
    CHECK(response->body().find(R"("email":["Invalid email."])") !=
          std::string_view::npos);
    CHECK(response->body().find("VALIDATION_FAILED") != std::string_view::npos);

    const auto failure =
        api_exception(*request, std::runtime_error("private failure"));
    CHECK(failure->statusCode() == drogon::k500InternalServerError);
    CHECK(failure->body().find("private failure") == std::string_view::npos);
    CHECK(failure->getHeader("X-Request-ID") ==
          response->getHeader("X-Request-ID"));
}

TEST_CASE("Scalar loads the bundle and specification from the configured path",
          "[http][apidocs]") {
    const FixtureClient client("");
    auto page = client.get("/fixture/reference");
    REQUIRE(page->statusCode() == drogon::k200OK);
    CHECK(page->body().contains("hideTestRequestButton: true"));
    CHECK(page->body().contains("/fixture/reference/scalar.js"));
    CHECK(page->body().contains("/fixture/reference/openapi.json"));
    CHECK(client.get("/fixture/reference/scalar.js")->statusCode() ==
          drogon::k200OK);
    auto spec = client.get("/fixture/reference/openapi.json");
    REQUIRE(spec->statusCode() == drogon::k200OK);
    REQUIRE(spec->getJsonObject());
    CHECK((*spec->getJsonObject())["paths"].isMember("/fixture/separate/{id}"));
}
