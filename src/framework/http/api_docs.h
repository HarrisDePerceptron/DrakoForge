#pragma once
#include "json_response.h"
#include "route_paths.h"
#include <drogon/drogon.h>
#include <magic_enum/magic_enum.hpp>
#include <variant>

namespace APP_NAMESPACE {
struct ApiDocs {
    std::string name = "Application API", release = "1.0.0", url = "/apidocs";
    std::vector<std::string> prefixes, excluded;
    ApiDocs& title(std::string value) {
        name = std::move(value);
        return *this;
    }
    ApiDocs& version(std::string value) {
        release = std::move(value);
        return *this;
    }
    ApiDocs& path(std::string value) {
        url = std::move(value);
        return *this;
    }
    ApiDocs& include_prefix(std::string value) {
        prefixes.push_back(std::move(value));
        return *this;
    }
    ApiDocs& exclude(std::string value) {
        excluded.push_back(std::move(value));
        return *this;
    }
};
struct ApiDoc {
    std::string summary, group, text;
    std::map<int, std::string> errors;
    explicit ApiDoc(std::string value = "") : summary(std::move(value)) {}
    ApiDoc& tag(std::string value) {
        group = std::move(value);
        return *this;
    }
    ApiDoc& description(std::string value) {
        text = std::move(value);
        return *this;
    }
    ApiDoc& error(int code, std::string value) {
        errors[code] = std::move(value);
        return *this;
    }
};
namespace detail {
struct Operation {
    std::string verb;
    Json::Value body, output, query, paths, roles;
    int status = 200;
    bool per_page = false, auth = false, paged = false, upload = false,
         download = false, empty = false;
    ApiDoc extra;
};
Json::Value schema_type(const char* type);
template <class T> Json::Value api_schema() {
    // Recursive DTOs may refer to themselves through a container.
    static thread_local bool visiting = false;
    if (visiting)
        return Json::Value(Json::objectValue);
    struct Guard {
        bool& flag;
        ~Guard() { flag = false; }
    } guard{visiting};
    visiting = true;
    if constexpr (requires { T::api_schema(); })
        return T::api_schema();
    else if constexpr (requires(T t) {
                           t.has_value();
                           *t;
                       }) {
        auto schema = api_schema<typename T::value_type>();
        Json::Value result;
        result["anyOf"].append(schema);
        result["anyOf"].append(schema_type("null"));
        return result;
    } else if constexpr (std::same_as<T, bool>)
        return schema_type("boolean");
    else if constexpr (std::integral<T>)
        return schema_type("integer");
    else if constexpr (std::floating_point<T>)
        return schema_type("number");
    else if constexpr (std::convertible_to<T, std::string_view>)
        return schema_type("string");
    else if constexpr (std::is_enum_v<T>) {
        Json::Value result;
        for (auto value : magic_enum::enum_values<T>()) {
            auto json = glz::write_json(value);
            if (json) {
                Json::Value item;
                Json::Reader reader;
                if (reader.parse(*json, item))
                    result["enum"].append(item);
            }
        }
        return result;
    } else if constexpr (requires { typename T::mapped_type; }) {
        auto result = schema_type("object");
        result["additionalProperties"] = api_schema<typename T::mapped_type>();
        return result;
    } else if constexpr (std::ranges::range<T>) {
        auto result = schema_type("array");
        result["items"] = api_schema<std::ranges::range_value_t<T>>();
        return result;
    } else if constexpr (std::is_aggregate_v<T>) {
        auto result = schema_type("object");
        auto field = [&]<size_t I>() {
            using V = std::remove_cvref_t<decltype(glz::get<I>(
                glz::to_tie(std::declval<T&>())))>;
            std::string key(glz::reflect<T>::keys[I]);
            result["properties"][key] = api_schema<V>();
            if constexpr (!requires(V v) { v.has_value(); })
                result["required"].append(key);
        };
        [&]<size_t... I>(std::index_sequence<I...>) {
            (field.template operator()<I>(), ...);
        }(std::make_index_sequence<glz::reflect<T>::keys.size()>{});
        return result;
    } else
        return Json::Value(Json::objectValue);
}
template <class M> void describe_auth(Operation& op) {
    if constexpr (requires { M::api_roles; }) {
        op.auth = true;
        for (auto role : M::api_roles)
            op.roles.append(std::string(role));
    }
}
template <class T> struct ResponseType {
    static void describe(Operation& op) { op.output = api_schema<T>(); }
};
template <class T> struct ResponseType<PagedResult<T>> {
    static void describe(Operation& op) {
        op.paged = true;
        op.output = api_schema<T>();
    }
};
}
template <class T, size_t Limit = 8192,
          RoutePath Message = "Send a valid JSON body.">
struct Body {
    T value{};
    explicit Body(const drogon::HttpRequestPtr& request) {
        auto bytes = request->body();
        if (request->contentType() != drogon::CT_APPLICATION_JSON ||
            bytes.size() > Limit || glz::validate_json(bytes) ||
            glz::read<glz::opts{.error_on_missing_keys = true}>(value, bytes))
            throw RequestValidationError(std::string(Message.view()));
    }
    static void describe(detail::Operation& op) {
        op.body = detail::api_schema<T>();
    }
};
template <class T> struct Query {
    T value{};
    explicit Query(const drogon::HttpRequestPtr& request) {
        auto field = [&]<size_t I>() {
            std::string key(glz::reflect<T>::keys[I]);
            auto& target = glz::get<I>(glz::to_tie(value));
            auto& params = request->parameters();
            auto it = params.find(key);
            if (it == params.end()) {
                if constexpr (!requires { target.has_value(); })
                    throw RequestValidationError("Missing " + key);
                return;
            }
            if constexpr (std::same_as<std::remove_cvref_t<decltype(target)>,
                                       std::string> ||
                          std::same_as<std::remove_cvref_t<decltype(target)>,
                                       std::optional<std::string>>)
                target = it->second;
            else if (glz::read_json(target, it->second))
                throw RequestValidationError("Invalid " + key);
        };
        [&]<size_t... I>(std::index_sequence<I...>) {
            (field.template operator()<I>(), ...);
        }(std::make_index_sequence<glz::reflect<T>::keys.size()>{});
    }
    static void describe(detail::Operation& op) {
        op.query = detail::api_schema<T>();
    }
};
template <class T> struct Path {
    T value;
    // cppcheck-suppress noExplicitConstructor
    Path(std::string text) {
        if constexpr (std::same_as<T, std::string>)
            value = std::move(text);
        else if (glz::read_json(value, text))
            throw RequestValidationError("Invalid path parameter.");
    }
    static Json::Value api_schema() { return detail::api_schema<T>(); }
};
namespace detail {
template <class T> struct WirePath {
    using type = T;
};
template <class T> struct WirePath<Path<T>> {
    using type = std::string;
};
template <class T> using WirePathType = typename WirePath<T>::type;
}
struct UploadedFile {
    drogon::HttpRequestPtr request;
    static void describe(detail::Operation& op) { op.upload = true; }
};
struct FileResult {
    drogon::HttpResponsePtr response;
    // cppcheck-suppress noExplicitConstructor
    FileResult(drogon::HttpResponsePtr value) : response(std::move(value)) {}
    static void describe(detail::Operation& op) { op.download = true; }
    auto render(const drogon::HttpRequest&) { return response; }
};
template <class T, int Status = 200> struct Result {
    using Value = std::conditional_t<std::is_void_v<T>, std::monostate, T>;
    std::variant<Value, drogon::HttpResponsePtr> data;
    // cppcheck-suppress noExplicitConstructor
    Result(Value value = {}) : data(std::move(value)) {}
    // cppcheck-suppress noExplicitConstructor
    Result(drogon::HttpResponsePtr response) : data(std::move(response)) {}
    static void describe(detail::Operation& op) {
        op.status = Status;
        if constexpr (std::is_void_v<T>)
            op.empty = true;
        else
            detail::ResponseType<T>::describe(op);
    }
    drogon::HttpResponsePtr render(const drogon::HttpRequest& request) {
        if (auto response = std::get_if<1>(&data))
            return *response;
        if constexpr (std::is_void_v<T>) {
            auto response = api_ok(request);
            response->setStatusCode(
                static_cast<drogon::HttpStatusCode>(Status));
            return response;
        } else
            return api_ok(request, std::move(std::get<0>(data)),
                          static_cast<drogon::HttpStatusCode>(Status));
    }
};
namespace detail {
template <class T> struct TaskOutput {
    using type = void;
};
template <class T> struct TaskOutput<drogon::Task<T>> {
    using type = T;
};
template <class T>
constexpr bool injected = std::same_as<T, drogon::HttpRequestPtr> ||
                          requires(Operation& op) { T::describe(op); };
template <class T> T inject(const drogon::HttpRequestPtr& request) {
    return T(request);
}
}
}
