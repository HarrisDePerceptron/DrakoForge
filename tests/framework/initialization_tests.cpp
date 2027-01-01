#include "framework/db/base_dao.h"
#include "framework/http/json_response.h"
#include "framework/http/server.h"

#include <catch2/catch_test_macros.hpp>

using namespace APP_NAMESPACE;

TEST_CASE("Default API responses do not signal success", "[http]") {
    const ApiResponse<int> response;
    CHECK_FALSE(response.success);
}

TEST_CASE("Unresolved server byte limits start at zero", "[config]") {
    const ResolvedServerConfig config;
    CHECK(config.max_upload_bytes == 0);
    CHECK(config.max_request_bytes == 0);
}

TEST_CASE("Default columns have text type and no constraint flags", "[dao]") {
    const DatabaseColumn column;
    CHECK(column.type == ColumnType::text);
    CHECK_FALSE(column.nullable);
    CHECK_FALSE(column.primary);
    CHECK_FALSE(column.unique);
    CHECK_FALSE(column.indexed);
}

TEST_CASE("Query defaults use equality and ascending order", "[dao]") {
    struct Row {
        int id{};
    };
    const APP_NAMESPACE::detail::OrderBy<&Row::id> order;
    const APP_NAMESPACE::detail::DaoPredicate<&Row::id> predicate;
    CHECK(order.direction == SortDirection::asc);
    CHECK(predicate.operation == APP_NAMESPACE::detail::PredicateOp::eq);
}
