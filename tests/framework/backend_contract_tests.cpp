#include "framework/http/drakoforge_app.h"
#include "framework/db/database_backend.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

namespace {
using namespace APP_NAMESPACE;

struct EmptySetup {};
struct RequiredSetup {
    std::reference_wrapper<int> first;
    std::reference_wrapper<int> second;
};

static_assert(APP_NAMESPACE::detail::aggregate_field_count<EmptySetup>() == 0);
static_assert(APP_NAMESPACE::detail::aggregate_field_count<RequiredSetup>() ==
              2);

#ifndef DRAKOFORGE_POSTGRESQL
TEST_CASE("Disabled PostgreSQL reports failure only when awaited",
          "[postgres]") {
    auto task = open_postgres_database("");
    CHECK_THROWS_WITH(
        drogon::sync_wait(std::move(task)),
        Catch::Matchers::ContainsSubstring("PostgreSQL support is disabled"));
}
#endif
}
