#include "database_setup.h"

#include <ranges>
#include <iostream>
#include <print>
#include <unistd.h>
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
prepare_managed_database(DatabaseTarget target, ManagedSchema schema,
                         MigrationMode mode,
                         std::filesystem::path source_migrations,
                         std::optional<std::vector<std::string>> approved) {
    const bool postgres = !target.postgres_connection.empty();
    const bool generate =
        mode == MigrationMode::apply && !source_migrations.empty();
    if (mode == MigrationMode::adopt &&
        (postgres || !schema.uses_sql() ||
         !std::filesystem::is_regular_file(target.sqlite_path)))
        throw std::runtime_error("migrate adopt requires an existing SQLite "
                                 "database and SQL migration files");

    if (schema.uses_sql() && schema.files.empty() && !generate)
        throw std::runtime_error(
            "SQL migration baseline is missing. Restore the migration files "
            "and rebuild, or start an empty database from a development "
            "checkout.");

    if (!postgres && mode != MigrationMode::apply &&
        !std::filesystem::exists(target.sqlite_path)) {
        if (mode == MigrationMode::validate)
            throw std::runtime_error("Database needs an initial migration. Run "
                                     "the migrate command.");
        MigrationResult result;
        if (schema.files.empty()) {
            result.report.changes.emplace_back(
                "establish the managed schema baseline");
        } else {
            auto batch = load_sql_migrations(schema.files, false);
            for (const auto& migration : batch.migrations) {
                result.report.changes.push_back(
                    "pending migration " + migration.id +
                    (migration.requires_confirmation
                         ? " (requires confirmation)"
                         : ""));
                result.report.pending.push_back(migration.id + " " +
                                                migration.checksum);
                result.report.confirmation_required |=
                    migration.requires_confirmation;
            }
        }
        co_return result;
    }

    auto database = co_await (
        target.postgres_connection.empty()
            ? open_sqlite_database(std::move(target.sqlite_path))
            : open_postgres_database(std::move(target.postgres_connection)));

    auto tables = schema.tables |
                  std::views::transform([&database](const auto make_table) {
                      return make_table(database);
                  }) |
                  std::ranges::to<std::vector<TableSchema>>();
    if (schema.uses_sql()) {
        auto batch = generate ? (co_await generate_local_sql_migrations(
                                    source_migrations, schema.files, tables,
                                    postgres, database))
                              : load_sql_migrations(schema.files, postgres);
        if (mode == MigrationMode::adopt) {
            co_await reconcile_local_sql_history(batch, tables);
            mode = MigrationMode::apply;
        }
        batch.policy.approved = std::move(approved);
        co_return co_await prepare_database(std::move(database),
                                            std::move(tables), batch.migrations,
                                            mode, std::move(batch.policy));
    }
    co_return co_await prepare_database(std::move(database), std::move(tables),
                                        schema.migrations, mode);
}

int run_migration_command(DatabaseTarget target, const ManagedSchema& schema,
                          MigrationMode mode, bool yes) {
    trantor::EventLoopThread thread;
    thread.run();

    const auto run = [&](MigrationMode requested,
                         std::optional<std::vector<std::string>> approved) {
        const auto execute =
            [](std::reference_wrapper<trantor::EventLoopThread> thread_arg,
               decltype(std::ref(target)) target_arg,
               decltype(std::ref(schema)) schema_arg,
               decltype(requested) requested_arg,
               decltype(approved) approved_arg) static
            -> drogon::Task<MigrationResult> {
            co_await drogon::switchThreadCoro(thread_arg.get().getLoop());
            co_return co_await prepare_managed_database(
                target_arg.get(), schema_arg.get(), requested_arg, {},
                std::move(approved_arg));
        };
        return execute(std::ref(thread), std::ref(target), std::ref(schema),
                       requested, std::move(approved));
    };
    const auto print = [](const MigrationReport& report) {
        if (report.current())
            std::println("Database schema is current.");
        for (const auto& change : report.changes)
            std::println("{}", change);
        for (const auto& issue : report.issues)
            std::println(stderr, "{}", issue);
    };

    std::optional<std::vector<std::string>> approved;
    if (mode == MigrationMode::apply && !schema.files.empty()) {
        auto preview =
            drogon::sync_wait(run(MigrationMode::status, std::nullopt));
        if (!preview.report.issues.empty()) {
            print(preview.report);
            return 1;
        }
        if (preview.report.confirmation_required) {
            if (target.postgres_connection.empty()) {
                std::println("Database: {}", target.sqlite_path.string());
            } else {
                const auto identify =
                    [](std::reference_wrapper<trantor::EventLoopThread>
                           thread_arg,
                       decltype(std::ref(target)) target_arg) static
                    -> drogon::Task<std::string> {
                    co_await drogon::switchThreadCoro(
                        thread_arg.get().getLoop());
                    const auto database = co_await open_postgres_database(
                        target_arg.get().postgres_connection);
                    const auto rows = co_await detail::execute_on(
                        database->client(),
                        "SELECT current_database(), current_schema()");
                    if (rows[0][1].isNull())
                        throw std::runtime_error(
                            "PostgreSQL connection has no current schema");
                    co_return rows[0][0].as<std::string>() + "." +
                        rows[0][1].as<std::string>();
                };
                std::println("PostgreSQL database/schema: {}",
                             drogon::sync_wait(
                                 identify(std::ref(thread), std::ref(target))));
            }
            print(preview.report);
            if (!yes) {
                if (!isatty(STDIN_FILENO)) {
                    std::println(stderr, "Confirmation required. Review the "
                                         "batch and run migrate --yes.");
                    return 1;
                }
                std::print("Apply these migrations? [y/N] ");
                std::cout.flush();
                std::string answer;
                if (!std::getline(std::cin, answer) ||
                    (answer != "y" && answer != "yes"))
                    return 1;
            }
            approved.emplace(std::move(preview.report.pending));
        }
    }
    if (mode == MigrationMode::apply && target.postgres_connection.empty() &&
        target.sqlite_path.has_parent_path())
        std::filesystem::create_directories(target.sqlite_path.parent_path());

    const auto result = drogon::sync_wait(run(mode, std::move(approved)));
    print(result.report);
    return result.report.issues.empty() ? 0 : 1;
}

}
