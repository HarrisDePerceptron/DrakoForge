#include "framework/db/base_dao.h"
#include "framework/db/sql_types.h"
#include "support/database_fixture.h"
#include <array>
#include <catch2/catch_test_macros.hpp>

namespace APP_NAMESPACE::test_support {
struct ScalarFields {
    static constexpr std::string_view table_name = "scalars";
    std::int8_t tiny{};
    std::int16_t small_value{};
    std::int32_t normal{};
    std::int64_t wide{};
    Default<float, 1.25f> ratio;
    double amount{};
    std::optional<bool> enabled;
    std::optional<double> extra;
};
}

namespace {
using namespace APP_NAMESPACE;
using ScalarRecord = DaoRecord<test_support::ScalarFields>;
using ScalarDao = BaseDao<ScalarRecord>;

TEST_CASE("DAO schema maps scalar widths and timestamps for both backends",
          "[dao][scalars]") {
    const auto db = test_support::open_test_database(":memory:");
    const auto schema = ScalarDao::schema(db);
    const std::array<std::string_view, 12> sqlite{
        "INTEGER", "INTEGER", "INTEGER", "INTEGER",  "REAL",     "REAL",
        "INTEGER", "REAL",    "INTEGER", "DATETIME", "DATETIME", "DATETIME"};
    const std::array<std::string_view, 12> pg{"SMALLINT",
                                              "SMALLINT",
                                              "INTEGER",
                                              "BIGINT",
                                              "REAL",
                                              "DOUBLE PRECISION",
                                              "BOOLEAN",
                                              "DOUBLE PRECISION",
                                              "BIGINT",
                                              "TIMESTAMP(3) WITH TIME ZONE",
                                              "TIMESTAMP(3) WITH TIME ZONE",
                                              "TIMESTAMP(3) WITH TIME ZONE"};
    REQUIRE(schema.columns.size() == sqlite.size());
    for (std::size_t i = 0; i < schema.columns.size(); ++i) {
        CAPTURE(schema.columns[i].name);
        CHECK(detail::sql_type(schema.columns[i].type, false) == sqlite[i]);
        CHECK(detail::sql_type(schema.columns[i].type, true) == pg[i]);
    }
}

TEST_CASE("DAO scalars retain their widths and floating values",
          "[dao][scalars]") {
    auto db = test_support::open_fixture_database();
    auto dao = drogon::sync_wait(ScalarDao::init(db));
    ScalarRecord record{};
    record.tiny = -128;
    record.small_value = 32767;
    record.normal = 2147483647;
    record.wide = std::numeric_limits<std::int64_t>::min();
    record.amount = 1.23456789;
    auto id = drogon::sync_wait(dao.create(record));
    auto row = drogon::sync_wait(dao.find_by_id(id).collect());
    REQUIRE(row);
    CHECK(row->tiny == record.tiny);
    CHECK(row->small_value == record.small_value);
    CHECK(row->normal == record.normal);
    CHECK(row->wide == record.wide);
    CHECK(row->ratio.value == 1.25f);
    CHECK(db->client()
              ->execSqlSync("SELECT amount=1.23456789 FROM scalars")[0][0]
              .as<bool>());
    CHECK(row->amount == record.amount);
    CHECK_FALSE(row->enabled);
    CHECK(drogon::sync_wait(
              dao.find().where_gt<&ScalarRecord::ratio>(1.0f).collect())
              .items.size() == 1);
    CHECK_FALSE(row->extra);
    record.amount = 10.0;
    record.extra = 0.000000012345;
    drogon::sync_wait(dao.create(record));
    record.amount = 2.0;
    drogon::sync_wait(dao.create(record));
    const auto page = drogon::sync_wait(dao.find()
                                            .select<&ScalarRecord::extra>()
                                            .order_by<&ScalarRecord::amount>()
                                            .collect());
    REQUIRE(page.items.size() == 3);
    CHECK(page.items[1].amount == 2.0);
    CHECK(page.items[2].extra == record.extra);
    CHECK_THROWS(db->client()->execSqlSync("UPDATE scalars SET tiny=128"));
    CHECK_THROWS(db->client()->execSqlSync("UPDATE scalars SET enabled=2"));
}
TEST_CASE("PostgreSQL timestamps normalize offsets and fractional seconds",
          "[scalars]") {
    CHECK(detail::read_dao_date_time("2026-01-01 00:30:00.1+05:30") ==
          detail::parse_dao_date_time("2025-12-31T19:00:00.100Z"));
    CHECK(detail::read_dao_date_time("2026-01-01 00:00:00-03") ==
          detail::parse_dao_date_time("2026-01-01T03:00:00.000Z"));
    CHECK_THROWS(detail::read_dao_date_time("2026-01-01 00:00:00+05:60"));
}
}

TEST_CASE("SQLite preserves signed narrow parameters and NULL across writes",
          "[dao][scalars]") {
    static_assert(std::same_as<decltype(detail::sqlite_argument(std::int8_t{})),
                               std::int64_t>);
    static_assert(std::same_as<decltype(detail::sqlite_argument(
                                   std::optional<std::int16_t>{})),
                               std::optional<std::int64_t>>);
    auto db = test_support::open_test_database(":memory:");
    auto dao = drogon::sync_wait(ScalarDao::init(db));
    ScalarRecord record{};
    for (int number : {-128, -1, 0, 127}) {
        CAPTURE(number);
        record.tiny = static_cast<std::int8_t>(number);
        record.small_value = number < 0 ? -32768 : 32767;
        auto id = drogon::sync_wait(dao.create(record));
        auto row = drogon::sync_wait(dao.find_by_id(id).collect());
        REQUIRE(row);
        CHECK(row->tiny == record.tiny);
        CHECK(row->small_value == record.small_value);
        CHECK(drogon::sync_wait(dao.count()
                                    .where<&ScalarRecord::tiny>(record.tiny)
                                    .collect()) == 1);
    }
    CHECK(drogon::sync_wait(dao.update_by_id(4)
                                .set<&ScalarRecord::tiny>(std::int8_t{-128})
                                .execute()));
    CHECK(drogon::sync_wait(
              dao.count().where<&ScalarRecord::tiny>(-128).collect()) == 2);
    auto result = drogon::sync_wait(detail::execute_on(
        db->client(), "SELECT ?, ?, ?", std::optional<std::int8_t>{-1},
        std::optional<std::int16_t>{-32768}, std::optional<std::int8_t>{}));
    CHECK(result[0][0].as<int>() == -1);
    CHECK(result[0][1].as<int>() == -32768);
    CHECK(result[0][2].isNull());
}
