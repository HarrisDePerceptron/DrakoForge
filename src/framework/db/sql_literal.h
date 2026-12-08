#pragma once

#include "schema_field.h"

#include <charconv>
#include <stdexcept>

namespace APP_NAMESPACE::detail {

template <typename T> std::string sql_literal(const T& value, bool postgres) {
    if constexpr (std::same_as<T, std::string>) {
        std::string literal = postgres ? "E'" : "'";
        for (const char character : value) {
            if (character == '\'' || (postgres && character == '\\'))
                literal += character;
            literal += character;
        }
        return literal + '\'';
    } else if constexpr (std::same_as<T, DaoDateTime>) {
        return sql_literal(format_dao_date_time(value), postgres);
    } else if constexpr (std::same_as<T, double>) {
        char buffer[64];
        const auto result =
            std::to_chars(buffer, buffer + sizeof(buffer), value);
        if (result.ec != std::errc{})
            throw std::runtime_error("could not format SQL real default");
        return {buffer, result.ptr};
    } else if constexpr (std::same_as<T, bool>) {
        if (postgres)
            return value ? "true" : "false";
        return value ? "1" : "0";
    } else {
        return std::to_string(value);
    }
}

}
