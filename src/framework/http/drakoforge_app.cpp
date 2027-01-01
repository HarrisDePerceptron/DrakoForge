#include "drakoforge_app.h"

#include <CLI/CLI.hpp>

#include <cstdio>
#include <exception>
#include <filesystem>
#include <print>

namespace APP_NAMESPACE::detail {

int run_app_cli(int argc, char* argv[], const StartApp& start,
                const RecoverFiles& recover) {
    CLI::App cli{"Run the server or manage the database schema"};
    cli.require_subcommand(0, 1);
    auto* migrations =
        cli.add_subcommand("migrate", "Apply pending database migrations");
    auto* status =
        migrations->add_subcommand("status", "Show database migration status");

    auto* adopt = migrations->add_subcommand(
        "adopt",
        "Record matching SQL history for an existing local SQLite database");
    migrations->require_subcommand(0, 1);
    RecoveryOptions options;
    auto* restore = migrations->add_subcommand(
        "restore", "Recover applied SQL migration files");
    auto* diff = migrations->add_subcommand(
        "diff", "Compare applied files with local sources");
    auto* trust = migrations->add_subcommand(
        "trust-fingerprints", "Import reviewed legacy baseline fingerprints");
    restore->add_option("selector", options.selector);
    diff->add_option("selector", options.selector);
    restore->add_flag("--force", options.force);
    restore->add_flag("--dry-run", options.dry);
    restore->add_flag("--yes", options.yes);
    restore->add_option("--output", options.output);
    trust->add_flag("--yes", options.yes);
    bool yes = false;
    auto* approve = migrations->add_flag(
        "--yes", yes, "Confirm the reviewed migration batch");
    status->excludes(approve);
    adopt->excludes(approve);

    try {
        cli.parse(argc, argv);
        const auto root = std::filesystem::current_path();
        if (restore->parsed() || diff->parsed() || trust->parsed()) {
            options.action = restore->parsed()
                                 ? RecoveryOptions::Action::restore
                             : diff->parsed() ? RecoveryOptions::Action::diff
                                              : RecoveryOptions::Action::trust;
            return recover(root, options);
        }
        if (status->parsed()) {
            const auto result = recover(root, options);
            if (result != 0)
                return result;
        }
        if (adopt->parsed())
            return start(root, MigrationMode::adopt, false);
        if (migrations->parsed())
            return start(root,
                         status->parsed() ? MigrationMode::status
                                          : MigrationMode::apply,
                         yes);
        return start(root, std::nullopt, false);
    } catch (const CLI::ParseError& error) {
        return cli.exit(error) == 0 ? 0 : 2;
    } catch (const std::exception& error) {
        std::println(stderr, "Startup failed: {}", error.what());
        return 1;
    }
}

}
