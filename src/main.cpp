#include "app/server/server.h"

#include <CLI/CLI.hpp>

#include <cstdio>
#include <exception>
#include <filesystem>
#include <print>

int main(int argc, char* argv[]) {
    CLI::App cli{"Run the server or manage the database schema", "app_server"};
    cli.require_subcommand(0, 1);
    auto* migrations =
        cli.add_subcommand("migrate", "Apply pending database migrations");
    auto* status =
        migrations->add_subcommand("status", "Show database migration status");

    auto* adopt = migrations->add_subcommand(
        "adopt",
        "Record matching SQL history for an existing local SQLite database");
    bool yes = false;
    auto* approve = migrations->add_flag(
        "--yes", yes, "Confirm the reviewed migration batch");
    status->excludes(approve);
    adopt->excludes(approve);

    try {
        cli.parse(argc, argv);
        const auto root = std::filesystem::current_path();
        if (adopt->parsed())
            return APP_NAMESPACE::migrate(root,
                                          APP_NAMESPACE::MigrationMode::adopt);
        if (migrations->parsed())
            return APP_NAMESPACE::migrate(
                root,
                status->parsed() ? APP_NAMESPACE::MigrationMode::status
                                 : APP_NAMESPACE::MigrationMode::apply,
                yes);
        return APP_NAMESPACE::serve(root);
    } catch (const CLI::ParseError& error) {
        return cli.exit(error) == 0 ? 0 : 2;
    } catch (const std::exception& error) {
        std::println(stderr, "Startup failed: {}", error.what());
        return 1;
    }
}
