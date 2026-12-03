#include "database_setup.h"

#include <print>
#include <stdexcept>
#include <trantor/net/EventLoopThread.h>

namespace APP_NAMESPACE {

MigrationMode
DatabaseTarget::startup_mode(std::optional<bool> migrate_on_startup) const {
    return migrate_on_startup.value_or(postgres_connection.empty())
               ? MigrationMode::apply
               : MigrationMode::validate;
}

drogon::Task<MigrationResult>
prepare_managed_database(DatabaseTarget target, const ManagedSchema& schema,
                         MigrationMode mode) {
    if (target.postgres_connection.empty() && mode != MigrationMode::apply &&
        !std::filesystem::exists(target.sqlite_path)) {
        if (mode == MigrationMode::validate)
            throw std::runtime_error("Database needs an initial migration. Run "
                                     "the migrate command.");
        MigrationResult result;
        result.report.changes.emplace_back(
            "establish the managed schema baseline");
        co_return result;
    }

    auto database =
        target.postgres_connection.empty()
            ? co_await open_sqlite_database(std::move(target.sqlite_path))
            : co_await open_postgres_database(
                  std::move(target.postgres_connection));

    std::vector<TableSchema> tables;
    tables.reserve(schema.tables.size());
    for (const auto make_table : schema.tables)
        tables.push_back(make_table(database));
    co_return co_await prepare_database(std::move(database), std::move(tables),
                                        schema.migrations, mode);
}

int run_migration_command(DatabaseTarget target, const ManagedSchema& schema,
                          MigrationMode mode) {
    if (mode == MigrationMode::apply && target.postgres_connection.empty() &&
        target.sqlite_path.has_parent_path())
        std::filesystem::create_directories(target.sqlite_path.parent_path());

    trantor::EventLoopThread thread;
    thread.run();
    const auto run = [&]() -> drogon::Task<MigrationResult> {
        co_await drogon::switchThreadCoro(thread.getLoop());
        co_return co_await prepare_managed_database(std::move(target), schema,
                                                    mode);
    };
    const auto result = drogon::sync_wait(run());
    if (result.report.current())
        std::println("Database schema is current.");
    for (const auto& change : result.report.changes)
        std::println("{}", change);
    for (const auto& issue : result.report.issues)
        std::println(stderr, "{}", issue);
    return result.report.issues.empty() ? 0 : 1;
}

}
