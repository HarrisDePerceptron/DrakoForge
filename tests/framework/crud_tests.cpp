#include "support/http_fixture.h"
#include "support/widget_fixture.h"
#include "framework/crud/crud_service.h"

#include <catch2/catch_test_macros.hpp>

using namespace APP_NAMESPACE;
using namespace http_test;

namespace {

std::string create_widget(const FixtureClient& client) {
    const auto created = check_reply(
        client.post("/widgets",
                    R"({"name":"alpha","group":"one","note":"keep"})"),
        201);
    REQUIRE(created.size() == 1);
    CHECK_FALSE(created[0].isMember("private_value"));
    return "/widgets/" + std::to_string(created[0]["id"].asInt64());
}

}

TEST_CASE("Reflected CRUD infers JSON fields, filters and nullable updates",
          "[http]") {
    const auto client = FixtureClient::member();
    const std::string collection = "/fixture/static-widgets";
    check_reply(client.post(collection, R"({"name":"reflected"})"), 400);
    check_reply(
        client.post(collection,
                    R"({"id":42,"name":"reflected","group":"generated"})"),
        400);
    const auto created = check_reply(
        client.post(
            collection,
            R"({"name":"reflected","group":"generated","note":"keep"})"),
        201)[0];
    CHECK(created["name"].asString() == "reflected");
    CHECK(created["group"].asString() == "generated");
    CHECK(created["note"].asString() == "keep");
    CHECK(created["active"].isBool());
    CHECK_FALSE(created["active"].asBool());
    CHECK(created.isMember("private_value"));
    CHECK(created["private_value"].isNull());
    const auto id = std::to_string(created["id"].asInt64());
    const auto path = collection + "/" + id;

    CHECK(check_reply(
              client.get(collection + "?group=generated&active=false&id=" + id),
              200, {.per_page = 20})[0] == created);
    check_reply(client.get(collection + "?id=" + id + "bad"), 400);
    CHECK(
        check_reply(client.patch(path, R"({"name":"updated"})"), 200)[0]["note"]
            .asString() == "keep");
    const auto patched =
        check_reply(client.patch(path, R"({"note":null})"), 200)[0];
    CHECK(patched.isMember("note"));
    CHECK(patched["note"].isNull());
    check_reply(client.patch(path, R"({"group":false})"), 400);
    check_reply(client.remove(path), 200);
}

TEST_CASE("Reflected CRUD exclusions apply per operation") {
    using Policy =
        CrudService<WidgetDao,
                    CrudExcludeFromRead<&WidgetRecord::private_value>,
                    CrudExcludeFromCreate<&WidgetRecord::private_value>,
                    CrudExcludeFromPatch<&WidgetRecord::group>,
                    CrudExcludeFromFilters<&WidgetRecord::note>>::Policy;
    Json::Value body(Json::objectValue);
    body["name"] = "example";
    body["group"] = "readonly";
    auto row = Policy::parse_create(body);
    row.id = 1;
    row.private_value = "internal";
    const auto response = glz::write_json(Policy::to_response(row));
    REQUIRE(response);
    CHECK_FALSE(response->contains("private_value"));
    CHECK(response->contains("readonly"));

    body["private_value"] = "client";
    CHECK_THROWS_AS(Policy::parse_create(body), CrudValidationError);
    Json::Value patch(Json::objectValue);
    patch["group"] = "changed";
    CHECK_THROWS_AS(Policy::parse_patch(patch), CrudValidationError);
    WidgetDao::EqualityFilters filters;
    CHECK_THROWS_AS(Policy::add_filter(filters, "note", "private"),
                    CrudValidationError);
    CHECK_NOTHROW(Policy::add_filter(filters, "group", "readonly"));
}

TEST_CASE("CRUD routes create, read, filter, update and delete resources",
          "[crud]") {
    const FixtureClient client("/success");
    const auto path = create_widget(client);
    check_reply(client.post("/widgets", R"({"name":"beta","group":"one"})"),
                201);

    const auto item = check_reply(client.get(path), 200);
    REQUIRE(item.size() == 1);
    CHECK(item[0]["group"].asString() == "one-service-router");
    CHECK_FALSE(item[0].isMember("private_value"));
    CHECK(check_reply(client.get("/widgets?name=alpha&group=one"), 200,
                      {1, 20, false})
              .size() == 1);
    CHECK(check_reply(client.get("/widgets?group=one&per_page=1&page=2"), 200,
                      {2, 1, false})
              .size() == 1);
    CHECK(check_reply(client.get("/widgets?group=one&per_page=1"), 200,
                      {1, 1, true})
              .size() == 1);
    CHECK(check_reply(client.get("/widgets?group=one&per_page=1&page=3"), 200,
                      {3, 1, false})
              .empty());

    const auto updated =
        check_reply(client.patch(path, R"({"name":"gamma"})"), 200);
    REQUIRE(updated.size() == 1);
    CHECK(updated[0]["name"].asString() == "gamma");
    CHECK(updated[0]["note"].asString() == "keep");
    CHECK(check_reply(client.remove(path), 200).empty());
    check_reply(client.get(path), 404);
}

TEST_CASE(
    "CRUD routes reject invalid requests and roll back conflicting patches",
    "[crud]") {
    const FixtureClient client("/errors");
    const auto path = create_widget(client);
    check_reply(client.post("/widgets", R"({"name":"beta","group":"one"})"),
                201);

    check_reply(client.post("/widgets", R"({"name":"alpha","group":"one"})"),
                409);
    check_reply(client.get("/widgets?per_page=101"), 400);
    check_reply(client.get("/widgets?private_value=private"), 400);
    check_reply(client.get("/widgets/not-an-id"), 400);
    check_reply(client.patch(path, R"({"name":null})"), 400);
    check_reply(client.patch(path, R"({"private_value":"leak"})"), 400);
    check_reply(client.patch(path, "{"), 400);
    check_reply(client.patch(path, R"({"name":"beta","note":null})"), 409);

    const auto item = check_reply(client.get(path), 200);
    REQUIRE(item.size() == 1);
    CHECK(item[0]["name"].asString() == "alpha");
    CHECK(item[0]["note"].asString() == "keep");
}

TEST_CASE(
    "CRUD routes handle empty results, explicit null and disabled methods",
    "[crud]") {
    const FixtureClient client("/edges");
    const auto path = create_widget(client);

    CHECK(check_reply(client.get("/widgets?name=alpha&group=two"), 200,
                      {1, 20, false})
              .empty());
    const auto cleared =
        check_reply(client.patch(path, R"({"note":null})"), 200);
    REQUIRE(cleared.size() == 1);
    CHECK(cleared[0]["note"].isNull());

    const auto disabled_post = client.post("/readonly", "{}");
    check_reply(disabled_post, 405);
    CHECK(disabled_post->getHeader("allow") == "GET");

    const auto disabled_patch =
        client.patch("/readonly" + path.substr(path.rfind('/')), "{}");
    check_reply(disabled_patch, 405);
    CHECK(disabled_patch->getHeader("allow") == "GET");

    check_reply(client.remove(path), 200);
    check_reply(client.patch(path, "{}"), 404);
}
