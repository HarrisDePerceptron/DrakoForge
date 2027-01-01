#include "framework/support/pagination.h"

#include <catch2/catch_test_macros.hpp>
#include <memory>

using namespace APP_NAMESPACE;

TEST_CASE(
    "Mapping a page consumes move-only items in order and preserves paging",
    "[pagination]") {
    std::vector<std::unique_ptr<int>> items;
    for (const int value : {4, 2, 7})
        items.push_back(std::make_unique<int>(value));
    auto page = PageQuery::window(2, 6).finish(std::move(items));
    const auto result =
        std::move(page).map([](std::unique_ptr<int> item) { return *item; });
    CHECK(result.items == std::vector{4, 2});
    CHECK(result.query.limit() == 2);
    CHECK(result.query.offset() == 6);
    CHECK(result.has_more);
}

TEST_CASE("Mapping an empty page skips the mapper", "[pagination]") {
    const auto result =
        PageQuery::window(2, 0).finish(std::vector<int>{}).map([](int value) {
            FAIL("unexpected item");
            return value;
        });
    CHECK(result.items.empty());
    CHECK_FALSE(result.has_more);
}
