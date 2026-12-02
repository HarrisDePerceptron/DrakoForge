#pragma once

#include "framework/db/database_backend.h"

#include <atomic>
#include <chrono>
#include <cstdlib>

namespace APP_NAMESPACE::test_support {

template <typename Dao>
drogon::Task<Dao> provision_dao(DatabaseBackendPtr database) {
    co_await database->provision_table(Dao::describe_table());
    co_return co_await Dao::init(std::move(database));
}

inline DatabaseBackendPtr
open_test_database(const std::filesystem::path& path) {
    return drogon::sync_wait(open_sqlite_database(path));
}

inline std::string fixture_sql(std::string_view sql) {
    const auto* connection = std::getenv("TEST_POSTGRES_CONNECTION");
    if (!connection || !*connection)
        return std::string(sql);
    std::string result;
    unsigned parameter = 0;
    for (const char character : sql) {
        if (character == '?')
            result += "$" + std::to_string(++parameter);
        else
            result += character;
    }
    return result;
}

inline drogon::Task<DatabaseBackendPtr> open_fixture_database_async(
    const std::filesystem::path& sqlite_path = ":memory:") {
    const auto* connection = std::getenv("TEST_POSTGRES_CONNECTION");
    if (!connection || !*connection)
        co_return co_await open_sqlite_database(sqlite_path);

    static std::atomic<unsigned> sequence{0};
    const auto suffix =
        std::chrono::steady_clock::now().time_since_epoch().count();
    const auto schema =
        "dao_test_" + std::to_string(suffix) + "_" + std::to_string(sequence++);
    auto admin = co_await open_postgres_database(connection);
    co_await detail::execute_on(
        admin->client(), "CREATE SCHEMA " + detail::quote_identifier(schema));
    co_return co_await open_postgres_database(
        std::string(connection) + " options='-c search_path=" + schema + "'");
}

inline DatabaseBackendPtr
open_fixture_database(const std::filesystem::path& sqlite_path = ":memory:") {
    return drogon::sync_wait(open_fixture_database_async(sqlite_path));
}

}
