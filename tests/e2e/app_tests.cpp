#include "support/app_http.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("GET /status reports that the app is ready", "[e2e]") {
    CHECK(e2e_response_item(e2e_get("/status"), drogon::k200OK)["ok"].asBool());
}

#ifdef APP_INCLUDE_APIDOCS
TEST_CASE("API documentation follows typed routes and CRUD policies",
          "[e2e][apidocs]") {
    auto page = e2e_get("/apidocs");
    REQUIRE(page->statusCode() == drogon::k200OK);
    CHECK(page->body().contains("Download OpenAPI"));
    CHECK_FALSE(page->body().contains(R"(id="api-reference")"));
    CHECK(page->body().contains(R"(id="drakoforge-reference")"));
    CHECK(page->body().contains(
        "Scalar.createApiReference('#drakoforge-reference'"));
    CHECK(page->body().contains("hideTestRequestButton: false"));
    CHECK(page->body().contains("preferredSecurityScheme: 'bearer'"));
    CHECK(page->body().contains("persistAuth: false"));
    CHECK(page->body().contains(
        "url: window.location.origin, description: 'Current server'"));
    CHECK(page->body().contains("/apidocs/openapi.json"));
    auto bundle = e2e_get("/apidocs/scalar.js");
    REQUIRE(bundle->statusCode() == drogon::k200OK);
    CHECK(bundle->contentType() == drogon::CT_TEXT_JAVASCRIPT);
    CHECK(bundle->body().contains("createApiReference"));
    auto response = e2e_get("/apidocs/openapi.json");
    REQUIRE(response->statusCode() == drogon::k200OK);
    const auto spec = response->getJsonObject();
    REQUIRE(spec);
    CHECK(page->body().contains(R"("openapi":"3.1.0")"));
    CHECK(page->body().contains("documentDownloadType: 'json'"));
    const auto& paths = (*spec)["paths"];
    CHECK_FALSE(paths.isMember("/docs"));
    CHECK_FALSE(paths.isMember("/social"));
    CHECK(paths["/status"]["get"]["responses"]["200"]["content"]
               ["application/json"]["example"]["data"][0]["ok"]
                   .asBool());
    auto& post = paths["/api/posts"]["post"];
    CHECK(post.isMember("security"));
    CHECK(post["requestBody"]["content"]["application/json"]["schema"]
              ["properties"]["text"]["type"] == "string");
    CHECK(post["responses"].isMember("201"));
    auto& lists = paths["/api/todo-lists"]["post"]["requestBody"]["content"]
                       ["application/json"]["schema"]["properties"];
    CHECK(lists.isMember("title"));
    CHECK_FALSE(lists.isMember("owner_id"));
    CHECK_FALSE(paths["/api/todo-items/{id}"].isMember("put"));
    CHECK(paths["/api/uploads"]["post"]["requestBody"]["content"].isMember(
        "multipart/form-data"));
}
#else
TEST_CASE("Disabling API documentation removes its routes", "[e2e][apidocs]") {
    CHECK(e2e_get("/apidocs")->statusCode() == drogon::k404NotFound);
    CHECK(e2e_get("/apidocs/scalar.js")->statusCode() == drogon::k404NotFound);
    CHECK(e2e_get("/apidocs/openapi.json")->statusCode() ==
          drogon::k404NotFound);
}
#endif
