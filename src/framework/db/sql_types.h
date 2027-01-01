#pragma once
#include "schema_field.h"
#include <stdexcept>

namespace APP_NAMESPACE::detail {

constexpr std::string_view sql_type(ColumnType type, bool postgres) {
    switch (type) {
    case ColumnType::text:
        return "TEXT";
    case ColumnType::datetime:
        return postgres ? "TIMESTAMP(3) WITH TIME ZONE" : "DATETIME";
    case ColumnType::int8:
    case ColumnType::int16:
        return postgres ? "SMALLINT" : "INTEGER";
    case ColumnType::int32:
        return "INTEGER";
    case ColumnType::int64:
        return postgres ? "BIGINT" : "INTEGER";
    case ColumnType::boolean:
        return postgres ? "BOOLEAN" : "INTEGER";
    case ColumnType::float32:
        return "REAL";
    case ColumnType::float64:
        return postgres ? "DOUBLE PRECISION" : "REAL";
    }
    throw std::invalid_argument("unsupported SQL type");
}

inline std::string scalar_check(ColumnType type, const std::string& name,
                                bool postgres) {
    if (postgres) {
        if (type == ColumnType::int8)
            return " CHECK ((" + name + " + 128) BETWEEN 0 AND 255)";
        return {};
    }
    std::string bounds;
    switch (type) {
    case ColumnType::boolean:
        bounds = "IN (0, 1)";
        break;
    case ColumnType::int8:
        bounds = "BETWEEN -128 AND 127";
        break;
    case ColumnType::int16:
        bounds = "BETWEEN -32768 AND 32767";
        break;
    case ColumnType::int32:
        bounds = "BETWEEN -2147483648 AND 2147483647";
        break;
    case ColumnType::int64:
    case ColumnType::float32:
    case ColumnType::float64:
    case ColumnType::datetime:
    case ColumnType::text:
    default:
        return {};
    }
    return " CHECK (" + name + " IS NULL OR (typeof(" + name +
           ") = 'integer' AND " + name + " " + bounds + "))";
}
}
