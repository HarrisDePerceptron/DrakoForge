#include "route_registrar.h"
#include "api_page.h"
#include <algorithm>
namespace APP_NAMESPACE::detail {
using Json::Value;
Value schema_type(const char* type) {
    Value value;
    value["type"] = type;
    return value;
}
namespace {
auto example(const Value& schema, const std::string& key = {}) -> Value {
    if (schema.isMember("const"))
        return schema["const"];
    if (schema.isMember("anyOf"))
        return example(schema["anyOf"][0], key);
    if (schema.isMember("enum"))
        return schema["enum"][0];
    if (schema["type"] == "object") {
        Value object(Json::objectValue);
        for (const auto& name : schema["properties"].getMemberNames())
            object[name] = example(schema["properties"][name], name);
        return object;
    }
    if (schema["type"] == "array") {
        Value items(Json::arrayValue);
        if (schema["maxItems"] != 0)
            items.append(example(schema["items"]));
        return items;
    }
    if (schema["type"] == "boolean")
        return true;
    if (schema["type"] == "integer" || schema["type"] == "number")
        return 1;
    if (key == "timestamp" || key == "created_at")
        return "2026-01-01T00:00:00Z";
    if (key == "password")
        return "example-password";
    if (key == "username")
        return "alex";
    if (key == "token_type")
        return "Bearer";
    if (key == "access_token")
        return "<token>";
    return "example";
}
Value envelope(const Operation& op, bool error) {
    auto schema = schema_type("object");
    auto& fields = schema["properties"];
    fields["success"]["const"] = !error;
    fields["success"]["type"] = "boolean";
    fields["meta"] = api_schema<ApiMeta>();
    if (error)
        fields["error"] = api_schema<ApiError>();
    else {
        fields["data"] = schema_type("array");
        if (op.empty)
            fields["data"]["maxItems"] = 0;
        else
            fields["data"]["items"] = op.output;
    }
    for (auto& name : fields.getMemberNames())
        schema["required"].append(name);
    return schema;
}
void media(Value& entry, const Value& schema) {
    auto& json = entry["content"]["application/json"];
    json["schema"] = schema;
    json["example"] = example(schema);
}
void add_operation(Value& spec, std::string path, Operation op) {
    Value operation;
    auto parameter = [&](const std::string& name, const std::string& location,
                         const Value& schema, bool required) {
        Value field;
        field["name"] = name;
        field["in"] = location;
        field["schema"] = schema;
        field["required"] = required;
        operation["parameters"].append(field);
    };
    for (Json::ArrayIndex index = 0;; ++index) {
        auto marker = "{" + std::to_string(index + 1) + "}";
        auto pos = path.find(marker);
        if (pos == std::string::npos)
            break;
        std::string name = index         ? "id" + std::to_string(index + 1)
                           : op.download ? "filename"
                                         : "id";
        path.replace(pos, marker.size(), "{" + name + "}");
        parameter(name, "path",
                  index < op.paths.size() ? op.paths[index]
                                          : schema_type("string"),
                  true);
    }
    auto start = path.starts_with("/api/") ? 5u : 1u;
    auto group = path.substr(start, path.find('/', start) - start);
    operation["tags"].append(op.extra.group.empty() ? group : op.extra.group);
    operation["summary"] =
        op.extra.summary.empty() ? op.verb + " " + path : op.extra.summary;
    operation["description"] = op.extra.text;
    if (op.auth) {
        for (auto key : {"bearer", "session"}) {
            Value auth;
            auth[key] = Value(Json::arrayValue);
            operation["security"].append(auth);
        }
        op.extra.errors.try_emplace(401, "Authentication required");
        if (!op.roles.empty()) {
            operation["x-roles"] = op.roles;
            op.extra.errors.try_emplace(403, "Insufficient permissions");
        }
    }
    if (op.paged) {
        parameter("page", "query", schema_type("integer"), false);
        if (op.per_page)
            parameter("per_page", "query", schema_type("integer"), false);
    }
    for (auto& name : op.query["properties"].getMemberNames()) {
        auto& required = op.query["required"];
        parameter(name, "query", op.query["properties"][name],
                  std::find(required.begin(), required.end(), Value(name)) !=
                      required.end());
    }
    if (op.upload || !op.body.isNull()) {
        auto& body = operation["requestBody"];
        body["required"] = true;
        if (op.upload) {
            auto& schema = body["content"]["multipart/form-data"]["schema"];
            schema = schema_type("object");
            schema["required"].append("file");
            auto& file = schema["properties"]["file"];
            file = schema_type("string");
            file["format"] = "binary";
        } else
            media(body, op.body);
    }
    if (operation.isMember("parameters") || operation.isMember("requestBody"))
        op.extra.errors.try_emplace(400, "Invalid request");
    auto& responses = operation["responses"];
    auto& success = responses[op.output.isNull() && !op.empty && !op.download
                                  ? "default"
                                  : std::to_string(op.status)];
    success["description"] = op.status == 201 ? "Created" : "Response";
    if (op.download) {
        auto& binary = success["content"]["application/octet-stream"]["schema"];
        binary = schema_type("string");
        binary["format"] = "binary";
    } else if (op.empty || !op.output.isNull())
        media(success, envelope(op, false));
    for (auto& [code, message] : op.extra.errors) {
        auto& error = responses[std::to_string(code)];
        error["description"] = message;
        auto& json = error["content"]["application/json"];
        json["schema"]["$ref"] = "#/components/schemas/Error";
        auto sample = example(spec["components"]["schemas"]["Error"]);
        sample["success"] = false;
        sample["error"]["code"] = code == 400   ? "VALIDATION_FAILED"
                                  : code == 401 ? "UNAUTHORIZED"
                                  : code == 404 ? "NOT_FOUND"
                                                : "ERROR";
        sample["error"]["message"] = message;
        sample["error"].removeMember("fields");
        sample["meta"].removeMember("pagination");
        json["example"] = sample;
    }
    auto& target = spec["paths"][path][op.verb];
    if (!target.isNull())
        throw std::invalid_argument("Duplicate API operation " + path);
    target = std::move(operation);
}
}
void RouteTable::serve(ApiDocs options, bool live_test) {
    if (!valid_route_path(options.url, false) || options.url.ends_with('/'))
        throw std::invalid_argument("Invalid API documentation path");
    Value spec;
    spec["openapi"] = "3.1.0";
    spec["info"]["title"] = options.name;
    spec["info"]["version"] = options.release;
    spec["paths"] = Value(Json::objectValue);
    spec["components"]["schemas"]["Error"] = envelope(Operation(), true);
    auto& schemes = spec["components"]["securitySchemes"];
    schemes["bearer"]["type"] = "http";
    schemes["bearer"]["scheme"] = "bearer";
    schemes["bearer"]["bearerFormat"] = "JWT";
    schemes["session"]["type"] = "apiKey";
    schemes["session"]["in"] = "cookie";
    schemes["session"]["name"] = "app_session";
    for (const auto& route : installed_) {
        if (std::ranges::find(options.excluded, route.path) !=
            options.excluded.end())
            continue;
        if (!options.prefixes.empty() &&
            !std::ranges::any_of(options.prefixes, [&](const auto& prefix) {
                return route.path == prefix ||
                       route.path.starts_with(prefix + "/");
            }))
            continue;
        for (auto op : route.operations) {
            if (op.verb.empty()) {
                op.verb = std::string(magic_enum::enum_name(route.method));
                std::ranges::transform(
                    op.verb, op.verb.begin(),
                    [](unsigned char c) { return std::tolower(c); });
            }
            add_operation(spec, route.path, std::move(op));
        }
    }
    auto resource = [](std::string path, std::string content,
                       drogon::ContentType type) {
        return RouteDefinition{
            drogon::Get,
            std::move(path),
            [content = std::make_shared<const std::string>(std::move(content)),
             type](drogon::HttpAppFramework& server, const std::string& url) {
                server.registerHandler(
                    url,
                    [content,
                     type](const drogon::HttpRequestPtr&,
                           std::function<void(const drogon::HttpResponsePtr&)>&&
                               done) {
                        auto response = drogon::HttpResponse::newHttpResponse();
                        response->setContentTypeCode(type);
                        response->setBody(*content);
                        done(response);
                    },
                    {drogon::Get});
            },
            {}};
    };
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    auto json = Json::writeString(writer, spec);
    this->install({resource(options.url, api_page(options.url, json, live_test),
                            drogon::CT_TEXT_HTML),
                   resource(options.url + "/openapi.json", std::move(json),
                            drogon::CT_APPLICATION_JSON),
                   resource(options.url + "/scalar.js", scalar_bundle(),
                            drogon::CT_TEXT_JAVASCRIPT)});
}
}
