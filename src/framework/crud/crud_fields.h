#pragma once

#include "framework/db/dao_record.h"
#include "framework/http/request_validation.h"
#include "framework/http/api_docs.h"

#include <glaze/glaze.hpp>
#include <glaze/reflection/get_name.hpp>
#include <json/json.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <tuple>
#include <utility>
#include <variant>

namespace APP_NAMESPACE {

namespace detail {

enum class CrudOperation : unsigned {
    read = 1,
    create = 2,
    patch = 4,
    filter = 8,
    all = 15
};

template <CrudOperation operations, auto... members> struct CrudExclusion {
    static constexpr bool excludes(CrudOperation operation,
                                   std::string_view name) {
        return (static_cast<unsigned>(operations) &
                static_cast<unsigned>(operation)) != 0 &&
               ((name == glz::get_name<members>()) || ...);
    }

    template <typename Record>
    static constexpr bool applies_to =
        (requires(Record& row) { row.*members; } && ...);
};

}

template <auto... members>
using CrudExcludeFromRead =
    detail::CrudExclusion<detail::CrudOperation::read, members...>;
template <auto... members>
using CrudExcludeFromCreate =
    detail::CrudExclusion<detail::CrudOperation::create, members...>;
template <auto... members>
using CrudExcludeFromPatch =
    detail::CrudExclusion<detail::CrudOperation::patch, members...>;
template <auto... members>
using CrudExcludeFromFilters =
    detail::CrudExclusion<detail::CrudOperation::filter, members...>;
template <auto... members>
using CrudExcludeEverywhere =
    detail::CrudExclusion<detail::CrudOperation::all, members...>;

namespace detail {

[[noreturn]] inline void invalid_crud_field(std::string_view name) {
    throw RequestValidationError("Invalid value for " + std::string(name) +
                                 ".");
}

template <typename T>
T read_crud_value(const Json::Value& value, std::string_view name) {
    if constexpr (Nullable<T>::nullable) {
        if (value.isNull())
            return std::nullopt;
        return read_crud_value<typename Nullable<T>::Type>(value, name);
    } else if constexpr (std::same_as<T, std::string>) {
        if (value.isString())
            return value.asString();
    } else if constexpr (std::same_as<T, bool>) {
        if (value.isBool())
            return value.asBool();
    } else if constexpr (std::signed_integral<T>) {
        if ((value.type() == Json::intValue ||
             value.type() == Json::uintValue) &&
            value.isInt64() && std::in_range<T>(value.asInt64()))
            return static_cast<T>(value.asInt64());
    } else if constexpr (std::same_as<T, double>) {
        if (value.isNumeric() && std::isfinite(value.asDouble()))
            return value.asDouble();
    } else if constexpr (std::is_scoped_enum_v<T>) {
        if (value.isString()) {
            if (const auto label = magic_enum::enum_cast<T>(value.asString()))
                return *label;
        }
    } else if constexpr (std::same_as<T, DaoDateTime>) {
        if (value.isString()) {
            try {
                return parse_dao_date_time(value.asString());
            } catch (const std::runtime_error&) {
                invalid_crud_field(name);
            }
        }
    }
    invalid_crud_field(name);
}

template <typename T>
T read_crud_filter(const std::string& value, std::string_view name) {
    using Scalar = typename Nullable<T>::Type;
    if constexpr (std::same_as<Scalar, std::string> ||
                  std::is_scoped_enum_v<Scalar> ||
                  std::same_as<Scalar, DaoDateTime>) {
        return read_crud_value<T>(Json::Value(value), name);
    } else {
        if (!glz::validate_json(value)) {
            if (auto parsed = glz::read_json<Scalar>(value)) {
                if constexpr (std::same_as<Scalar, double>) {
                    if (!std::isfinite(*parsed))
                        invalid_crud_field(name);
                }
                return *parsed;
            }
        }
        invalid_crud_field(name);
    }
}

template <typename T> auto crud_json_value(const T& value) {
    if constexpr (Nullable<T>::nullable) {
        using Scalar = typename Nullable<T>::Type;
        using JsonScalar =
            decltype(crud_json_value(std::declval<const Scalar&>()));
        using JsonValue = std::variant<std::nullptr_t, JsonScalar>;
        return value ? JsonValue(crud_json_value(*value)) : JsonValue(nullptr);
    } else if constexpr (std::is_scoped_enum_v<T>) {
        return std::string(enum_label(value));
    } else if constexpr (std::same_as<T, DaoDateTime>) {
        return format_dao_date_time(value);
    } else {
        return value;
    }
}

template <typename Dao, typename... Exclusions> struct ReflectedCrudFields {
    using Record = typename Dao::RecordType;
    using Fields = typename Record::FieldRecord;
    using Create = Record;
    using Filters = typename Dao::EqualityFilters;
    static_assert((Exclusions::template applies_to<Record> && ...),
                  "CRUD exclusions must use members of the DAO record");

    static constexpr auto names = glz::reflect<Fields>::keys;
    static constexpr auto indices = std::make_index_sequence<names.size()>{};

    template <std::size_t index> using Traits = DaoFieldTraits<Fields, index>;
    template <std::size_t index> using Value = typename Traits<index>::Value;

    static constexpr bool includes(CrudOperation operation,
                                   std::string_view name) {
        return !(Exclusions::excludes(operation, name) || ...);
    }

    template <std::size_t index>
    static constexpr bool writable(CrudOperation operation) {
        return !Traits<index>::primary && includes(operation, names[index]);
    }

    template <std::size_t index, typename Row>
    static decltype(auto) field(Row& row) {
        using FieldRecord =
            std::conditional_t<std::is_const_v<Row>, const Fields, Fields>;
        return glz::get<index>(glz::to_tie(static_cast<FieldRecord&>(row)));
    }

    template <std::size_t index> static auto response_field(const Record& row) {
        if constexpr (includes(CrudOperation::read, names[index])) {
            auto value = field<index>(row);
            return std::tuple{names[index],
                              crud_json_value(Traits<index>::unwrap(value))};
        } else {
            return std::tuple{};
        }
    }

    static auto generated_id(const Record& row) {
        if constexpr (Record::generated_id &&
                      includes(CrudOperation::read, Record::key_column))
            return std::tuple{Record::key_column, row.id.value()};
        else
            return std::tuple{};
    }

    template <std::size_t... index>
    static auto response(const Record& row, std::index_sequence<index...>) {
        return std::apply(
            []<typename... Entry>(Entry... entries) {
                return glz::obj_copy<Entry...>{
                    glz::tuple{std::move(entries)...}};
            },
            std::tuple_cat(generated_id(row), response_field<index>(row)...));
    }

    using Response = decltype(response(std::declval<const Record&>(), indices));

    template <std::size_t... index>
    static auto patch_type(std::index_sequence<index...>)
        -> std::tuple<std::optional<Value<index>>...>;
    using Patch = decltype(patch_type(indices));

    static Json::Value schema(CrudOperation operation) {
        auto result = schema_type("object");
        auto add = [&]<size_t I>() {
            const std::string key(names[I]);
            if (!includes(operation, key))
                return;
            if ((operation == CrudOperation::create ||
                 operation == CrudOperation::patch) &&
                Traits<I>::primary)
                return;
            result["properties"][key] = api_schema<Value<I>>();
            if (operation == CrudOperation::create &&
                !Nullable<Value<I>>::nullable && !Traits<I>::default_metadata())
                result["required"].append(key);
        };
        [&]<size_t... I>(std::index_sequence<I...>) {
            (add.template operator()<I>(), ...);
        }(indices);
        if constexpr (Record::generated_id) {
            if ((operation == CrudOperation::read ||
                 operation == CrudOperation::filter) &&
                includes(operation, Record::key_column))
                result["properties"][std::string(Record::key_column)] =
                    api_schema<typename Record::Id>();
        }
        return result;
    }
    static Response to_response(const Record& row) {
        return response(row, indices);
    }

    template <std::size_t index>
    static void assign(Record& row, Value<index> value) {
        auto& target = field<index>(row);
        if constexpr (Traits<index>::foreign_key().has_value())
            Traits<index>::set_key(target, std::move(value));
        else
            Traits<index>::unwrap(target) = std::move(value);
    }

    template <typename Apply>
    static void for_input(const Json::Value& body, CrudOperation operation,
                          Apply apply) {
        for (const auto& name : body.getMemberNames()) {
            const bool matched = [&]<std::size_t... index>(
                                     std::index_sequence<index...>) {
                return (
                    (name == names[index] && writable<index>(operation) &&
                     (apply.template operator()<index>(body[name]), true)) ||
                    ...);
            }(indices);
            if (!matched)
                throw RequestValidationError(
                    "Unknown or read-only field: " + name + ".");
        }
    }

    static Create parse_create(const Json::Value& body) {
        Create row(Fields{});
        for_input(body, CrudOperation::create,
                  [&]<std::size_t index>(const Json::Value& value) {
                      assign<index>(row, read_crud_value<Value<index>>(
                                             value, names[index]));
                  });
        [&]<std::size_t... index>(std::index_sequence<index...>) {
            const auto require_field = [&]<std::size_t field_index>() {
                if constexpr (writable<field_index>(CrudOperation::create) &&
                              !Nullable<Value<field_index>>::nullable) {
                    const std::string name(names[field_index]);
                    if (!body.isMember(name) &&
                        !Traits<field_index>::default_metadata())
                        throw RequestValidationError(
                            "Missing required field: " + name + ".");
                }
            };
            (require_field.template operator()<index>(), ...);
        }(indices);
        return row;
    }

    static Patch parse_patch(const Json::Value& body) {
        if (body.empty())
            throw RequestValidationError("Send at least one field to update.");
        Patch patch;
        for_input(body, CrudOperation::patch,
                  [&]<std::size_t index>(const Json::Value& value) {
                      std::get<index>(patch).emplace(
                          read_crud_value<Value<index>>(value, names[index]));
                  });
        return patch;
    }

    static Record make_record(Create input) { return input; }

    static void apply_patch(Record& row, Patch input) {
        [&]<std::size_t... index>(std::index_sequence<index...>) {
            const auto apply = [&]<std::size_t field_index>() {
                if (auto& value = std::get<field_index>(input); value)
                    assign<field_index>(row, std::move(*value));
            };
            (apply.template operator()<index>(), ...);
        }(indices);
    }

    template <auto member> static auto& patch_value(Patch& patch) {
        constexpr auto name = glz::get_name<member>();
        constexpr auto index = static_cast<std::size_t>(
            std::ranges::find(names, name) - names.begin());
        static_assert(index < names.size() &&
                      writable<index>(CrudOperation::patch));
        return std::get<index>(patch);
    }

    static void add_filter(Filters& filters, std::string_view name,
                           const std::string& value) {
        if constexpr (Record::generated_id &&
                      includes(CrudOperation::filter, Record::key_column)) {
            if (name == Record::key_column) {
                filters.template equal<&Record::id>(
                    read_crud_filter<typename Record::Id>(value, name));
                return;
            }
        }
        const bool matched =
            [&]<std::size_t... index>(std::index_sequence<index...>) {
                return ((name == names[index] &&
                         includes(CrudOperation::filter, names[index]) &&
                         (filters.template equal_field<index>(
                              read_crud_filter<Value<index>>(value, name)),
                          true)) ||
                        ...);
            }(indices);
        if (!matched)
            throw RequestValidationError(
                "Unknown filter: " + std::string(name) + ".");
    }
};

template <typename Dao, typename... Options> struct CrudPolicyFor {
    using Type = ReflectedCrudFields<Dao, Options...>;
    static constexpr bool reflected = true;
};

template <typename Dao, typename Policy>
    requires requires {
        typename Policy::Response;
        typename Policy::Create;
        typename Policy::Patch;
    }
struct CrudPolicyFor<Dao, Policy> {
    using Type = Policy;
    static constexpr bool reflected = false;
};

}

}
