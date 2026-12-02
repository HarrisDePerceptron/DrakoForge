#include "app/config.h"
#include "app/dao/app_schema.h"
#include "framework/support/base_config.h"

#include <CLI/CLI.hpp>

#include <cstdio>
#include <filesystem>
#include <print>
#include <string>

namespace {

using namespace APP_NAMESPACE;
namespace fs = std::filesystem;

drogon::Task<DatabaseBackendPtr> open_database(const fs::path& root,
                                               MigrationAction action) {
    const auto config = load_config<Config>(root);
    const auto path = resolve_server_config(root, config.server).database_path;
    if (!config.postgres_connection.empty())
        co_return co_await open_postgres_database(config.postgres_connection);
    if (action == MigrationAction::apply) {
        fs::create_directories(path.parent_path());
    } else if (!fs::exists(path)) {
        if (action == MigrationAction::status)
            co_return co_await open_sqlite_database(":memory:");
        throw std::runtime_error("SQLite database does not exist: " +
                                 path.string());
    }
    co_return co_await open_sqlite_database(path);
}

void generate(const std::string& name, bool manual) {
    const auto root = fs::current_path();
    const auto path =
        generate_migration(root / "migrations", name, app_schema(), manual);
    if (path)
        std::println("Created {}", path->lexically_relative(root).string());
    else
        std::println("No schema changes");
}

void check() {
    check_migrations(fs::current_path() / "migrations", app_schema());
    std::println("Migration files match the compiled schema");
}

void run(MigrationAction action) {
    const auto root = fs::current_path();
    const auto database = drogon::sync_wait(open_database(root, action));
    for (const auto& line : drogon::sync_wait(run_migrations(
             database, root / "migrations", app_schema(), action)))
        std::println("{}", line);
}

int cli(int argc, char** argv) {
    std::string name;
    bool manual = false;
    CLI::App app{"Drakoforge application commands", "drakoforge"};
    app.require_subcommand(1);
    auto& schema = *app.add_subcommand("schema", "Manage database migrations");
    schema.require_subcommand(1);

    auto& generator = *schema.add_subcommand("generate", "Draft a migration");
    generator
        .add_option("name", name, "Migration name in lowercase snake_case")
        ->required();
    generator.add_flag("--manual", manual,
                       "Draft migration files for handwritten SQL");
    generator.callback([&] { generate(name, manual); });
    schema
        .add_subcommand("check",
                        "Check migration files against the compiled schema")
        ->callback(check);
    schema.add_subcommand("status", "Show applied and pending migrations")
        ->callback([] { run(MigrationAction::status); });
    schema.add_subcommand("apply", "Apply pending migrations")->callback([] {
        run(MigrationAction::apply);
    });
    schema
        .add_subcommand("baseline",
                        "Record the initial version of an existing database")
        ->callback([] { run(MigrationAction::baseline); });

    if (argc == 1) {
        std::print("{}", app.help());
        return 0;
    }
    try {
        app.parse(argc, argv);
        return 0;
    } catch (const CLI::ParseError& error) {
        return app.exit(error) == 0 ? 0 : 2;
    }
}

}

int main(int argc, char** argv) {
    try {
        return cli(argc, argv);
    } catch (const std::exception& error) {
        std::println(stderr, "{}", error.what());
        return 1;
    }
}
