#include "migration_files.h"
#include "sql_types.h"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <print>
#include <regex>
#include <set>
#include <string_view>
#include <sodium.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include <trantor/net/EventLoopThread.h>

namespace APP_NAMESPACE::detail {
namespace fs = std::filesystem;
using Groups = std::map<std::string, Artifacts>;
constexpr auto baseline = "00000000000000_baseline";

std::string sql_checksum(const Artifacts& files) {
    std::string sqlite, postgres, common;
    for (const auto& [name, bytes] : files) {
        if (!name.ends_with(".sql"))
            continue;
        auto& part = name.ends_with(".postgres.sql") ? postgres
                     : name.ends_with(".sqlite.sql") ||
                             name.ends_with(".sqlite.rebuild.sql")
                         ? sqlite
                         : common;
        if (!part.empty())
            throw std::runtime_error("Duplicate migration variant: " + name);
        part = migration_checksum(name) + migration_checksum(bytes);
    }
    if (!common.empty() && (!sqlite.empty() || !postgres.empty()))
        throw std::runtime_error("Mixed migration variants");
    return migration_checksum(common + sqlite + postgres);
}

namespace {
bool pg(const DaoTransaction& tx) {
    return tx.client()->type() == drogon::orm::ClientType::PostgreSQL;
}
drogon::Task<bool> exists(const DaoTransaction& tx) {
    const auto rows = co_await execute_on(
        tx.client(),
        pg(tx) ? "SELECT 1 FROM pg_class WHERE "
                 "relnamespace=current_schema()::regnamespace AND "
                 "relname='_drakoforge_migration_files'"
               : "SELECT 1 FROM main.sqlite_schema WHERE type='table' AND "
                 "name='_drakoforge_migration_files'");
    co_return !rows.empty();
}
bool fingerprint(std::string_view name) {
    return name == "baseline.sqlite.schema" ||
           name == "baseline.postgres.schema";
}
auto validate_name(const std::string_view id, const std::string_view name)
    -> void {
    static const std::regex pattern(R"([0-9]{14}_[a-zA-Z_0-9]+)");
    if (id == baseline && fingerprint(name))
        return;
    if (std::regex_match(id.begin(), id.end(), pattern))
        for (auto suffix :
             {".sql", ".sqlite.sql", ".sqlite.rebuild.sql", ".postgres.sql"})
            if (name.starts_with(id) && name.substr(id.size()) == suffix)
                return;
    throw std::runtime_error("Invalid stored migration filename");
}
auto unhex(const std::string_view text) -> std::string {
    std::string bytes(text.size() / 2, '\0');
    if (text.size() % 2 ||
        sodium_hex2bin(reinterpret_cast<unsigned char*>(bytes.data()),
                       bytes.size(), text.data(), text.size(), nullptr, nullptr,
                       nullptr))
        throw std::runtime_error("Invalid migration bytes");
    return bytes;
}
drogon::Task<Groups> read_files(const DaoTransaction& tx) {
    Groups groups;
    auto rows = co_await execute_on(
        tx.client(), std::string("SELECT migration_id,filename,checksum,") +
                         (pg(tx) ? "encode(contents,'hex')" : "hex(contents)") +
                         " FROM _drakoforge_migration_files");
    for (const auto& row : rows) {
        auto id = row[0].as<std::string>(), name = row[1].as<std::string>();
        validate_name(id, name);
        auto bytes = unhex(row[3].as<std::string>());
        if (migration_checksum(bytes) != row[2].as<std::string>())
            throw std::runtime_error("Stored migration checksum mismatch: " +
                                     name);
        groups[id].emplace(name, std::move(bytes));
    }
    co_return groups;
}
// The backend awaits this operation before ending the transaction.
drogon::Task<> store_file(const DaoTransaction& tx, std::string id,
                          std::string name, const std::string& bytes) {
    validate_name(id, name);
    const std::string insert =
        "INSERT INTO _drakoforge_migration_files "
        "(migration_id,filename,checksum,contents) VALUES ";
    if (pg(tx)) {
        std::string hex(bytes.size() * 2 + 1, '\0');
        sodium_bin2hex(hex.data(), hex.size(),
                       reinterpret_cast<const unsigned char*>(bytes.data()),
                       bytes.size());
        hex.pop_back();
        co_await execute_on(tx.client(), insert + "($1,$2,$3,decode($4,'hex'))",
                            std::move(id), std::move(name),
                            migration_checksum(bytes), std::move(hex));
    } else {
        co_await execute_on(tx.client(), insert + "(?,?,?,?)", std::move(id),
                            std::move(name), migration_checksum(bytes),
                            std::vector<char>(bytes.begin(), bytes.end()));
    }
}
}

// The backend awaits this operation before ending the transaction.
drogon::Task<> check_files(const DaoTransaction& tx,
                           const SqlMigrationPolicy& policy, bool write,
                           std::size_t applied,
                           std::span<const Migration> migrations) {
    const bool installed = co_await exists(tx);
    Groups saved;
    if (installed)
        saved = co_await read_files(tx);
    else if (!write)
        co_return;
    else {
        const auto sql =
            std::string("CREATE TABLE _drakoforge_migration_files (filename "
                        "TEXT PRIMARY KEY NOT NULL, migration_id TEXT NOT NULL "
                        "REFERENCES _drakoforge_migrations(id), checksum TEXT "
                        "NOT NULL, contents ") +
            (pg(tx) ? "BYTEA" : "BLOB") + " NOT NULL, recorded_at " +
            std::string(sql_type(ColumnType::datetime, pg(tx))) +
            " NOT NULL DEFAULT (" +
            std::string(tx.backend().current_timestamp_sql()) + "))";
        co_await execute_on(tx.client(), sql);
    }
    for (std::size_t i = 0; i < migrations.size(); ++i) {
        const auto& migration = migrations[i];
        if (i >= applied && !write)
            break;
        const auto& files = policy.artifacts.at(migration.id);
        if (sql_checksum(files) != migration.checksum)
            throw std::runtime_error("Migration contents changed: " +
                                     migration.id);
        if (installed && i < applied) {
            const auto stored = saved.find(migration.id);
            if (stored == saved.end() ||
                sql_checksum(stored->second) != migration.checksum)
                throw std::runtime_error("Incomplete migration storage: " +
                                         migration.id);
            for (const auto& [name, bytes] : stored->second) {
                if (!files.contains(name) || files.at(name) != bytes)
                    throw std::runtime_error(
                        "Missing or modified " + name +
                        "; run migrate diff or migrate restore");
            }
            saved.erase(stored);
        } else {
            for (const auto& [name, bytes] : files) {
                if (i < applied && fingerprint(name))
                    continue;
                co_await store_file(tx, migration.id, name, bytes);
            }
        }
    }
    if (!saved.empty())
        throw std::runtime_error("Unexpected stored migration: " +
                                 saved.begin()->first);
}

namespace {
using Action = RecoveryOptions::Action;
struct Snapshot {
    Groups files;
    std::size_t applied = 0;
    bool installed = false;
};

drogon::Task<Snapshot> snapshot(DatabaseTarget target,
                                const Artifacts& trusted) {
    DatabaseBackendPtr db;
    if (target.postgres_connection.empty()) {
        if (!fs::is_regular_file(target.sqlite_path))
            throw std::runtime_error(
                "Recovery requires an existing SQLite database");
        db = co_await open_sqlite_database(std::move(target.sqlite_path));
    } else
        db = co_await open_postgres_database(
            std::move(target.postgres_connection));
    Snapshot result;
    co_await db->migration_transaction(
        !trusted.empty(), false, [&](const DaoTransaction& tx) {
            const auto execute =
                [](std::reference_wrapper<const DaoTransaction> tx_arg,
                   decltype(std::ref(result)) result_arg,
                   decltype(std::ref(
                       trusted)) trusted_arg) static -> drogon::Task<> {
                if (pg(tx_arg.get())) {
                    const auto rows = co_await execute_on(
                        tx_arg.get().client(), "SELECT current_schema()");
                    co_await execute_on(
                        tx_arg.get().client(),
                        "SET LOCAL search_path TO " +
                            quote_identifier(rows[0][0].as<std::string>()));
                }
                result_arg.get().installed = co_await exists(tx_arg.get());
                if (!result_arg.get().installed)
                    co_return;
                result_arg.get().files = co_await read_files(tx_arg.get());
                auto history = co_await execute_on(
                    tx_arg.get().client(),
                    "SELECT id,checksum FROM _drakoforge_migrations");
                for (const auto& row : history) {
                    auto id = row[0].as<std::string>();
                    if (!result_arg.get().files.contains(id) ||
                        sql_checksum(result_arg.get().files.at(id)) !=
                            row[1].as<std::string>())
                        throw std::runtime_error(
                            "Incomplete or corrupted migration storage: " + id);
                    ++result_arg.get().applied;
                }
                if (result_arg.get().files.size() != result_arg.get().applied)
                    throw std::runtime_error(
                        "Stored migration missing from history");
                for (const auto& [name, bytes] : trusted_arg.get()) {
                    auto& files = result_arg.get().files.at(baseline);
                    if (files.contains(name)) {
                        if (files.at(name) != bytes)
                            throw std::runtime_error("Cannot replace stored " +
                                                     name);
                    } else {
                        co_await store_file(tx_arg.get(), baseline, name,
                                            bytes);
                        files.emplace(name, bytes);
                    }
                }
            };
            return execute(std::ref(tx), std::ref(result), std::ref(trusted));
        });
    co_return result;
}
std::string read_local(const fs::path& path) {
    if (fs::is_symlink(path) || !fs::is_regular_file(path))
        throw std::runtime_error("Unsafe migration path: " + path.string());
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("Cannot read " + path.string());
    return {std::istreambuf_iterator<char>(input), {}};
}
auto show_diff(const std::string_view name, const std::string_view original,
               const std::string_view local) -> void {
    const auto lines = [](const std::string_view s) {
        return std::ranges::count(s, '\n') + (!s.empty() && !s.ends_with('\n'));
    };
    std::println("--- database/{}\n+++ local/{}\n@@ -1,{} +1,{} @@", name, name,
                 lines(original), lines(local));
    auto print_lines = [](char prefix, const std::string_view bytes) {
        auto remaining = bytes;
        while (!remaining.empty()) {
            const auto line = remaining.substr(0, remaining.find('\n'));
            remaining.remove_prefix(line.size());
            if (!remaining.empty())
                remaining.remove_prefix(1);
            std::print("{}", prefix);
            for (const char byte : line) {
                const auto c = static_cast<unsigned char>(byte);
                if (c < 32 && c != '\t')
                    std::print("\\x{:02x}", c);
                else
                    std::print("{}", static_cast<char>(c));
            }
            std::println("");
        }
        if (!bytes.empty() && !bytes.ends_with('\n'))
            std::println("\\ No newline at end of file");
    };
    print_lines('-', original);
    print_lines('+', local);
    std::println("First differing byte at offset {}",
                 std::ranges::mismatch(original, local).in1 - original.begin());
}

class LockedDirectory {
    int fd_;

  public:
    explicit LockedDirectory(const fs::path& dir)
        : fd_(open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW)) {
        if (fd_ < 0 || flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            if (fd_ >= 0)
                close(fd_);
            throw std::runtime_error("Cannot lock migration directory");
        }
    }
    ~LockedDirectory() { close(fd_); }
    LockedDirectory(const LockedDirectory&) = delete;
    auto publish(const std::string& name, const std::string_view bytes,
                 bool replace) const -> void {
        const auto tmp = ".restore-" + std::to_string(randombytes_random());
        auto fd = openat(fd_, tmp.c_str(),
                         O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        if (fd < 0)
            throw std::runtime_error("Cannot stage " + name);
        std::size_t pos = 0;
        while (pos < bytes.size()) {
            auto n = write(fd, bytes.data() + pos, bytes.size() - pos);
            if (n <= 0)
                break;
            pos += static_cast<std::size_t>(n);
        }
        bool ready = pos == bytes.size() && fsync(fd) == 0;
        if (close(fd) != 0)
            ready = false;
        bool done =
            ready &&
            (replace ? renameat(fd_, tmp.c_str(), fd_, name.c_str())
                     : linkat(fd_, tmp.c_str(), fd_, name.c_str(), 0)) == 0;
        if (!done || !replace)
            unlinkat(fd_, tmp.c_str(), 0);
        if (!done)
            throw std::runtime_error("Failed restoring " + name +
                                     "; earlier files may have been restored. "
                                     "Retry migrate restore.");
        std::println("Restored {}", name);
    }
};
}

int recover_files(const DatabaseTarget& target, const fs::path& root,
                  const RecoveryOptions& options) {
    const auto action = options.action;
    const bool status = action == Action::status;
    const auto dir = options.output.empty() ? root / "src/app/migrations"
                                            : fs::absolute(options.output);
    if (status && target.postgres_connection.empty() &&
        !fs::exists(target.sqlite_path))
        return 0;
    fs::path prefix;
    for (const auto& part : dir) {
        prefix /= part;
        if (fs::is_symlink(prefix))
            throw std::runtime_error("Refusing symlink: " + prefix.string());
    }
    Artifacts trusted;
    if (action == Action::trust) {
        if (!options.yes)
            throw std::runtime_error(
                "Review legacy baseline fingerprints and confirm with --yes");
        for (auto name : {"baseline.sqlite.schema", "baseline.postgres.schema"})
            if (fs::exists(dir / name))
                trusted.emplace(name, read_local(dir / name));
        if (trusted.empty())
            throw std::runtime_error("No baseline fingerprints found");
    }
    trantor::EventLoopThread thread;
    thread.run();
    auto run = [](std::reference_wrapper<trantor::EventLoopThread> thread_arg,
                  decltype(std::ref(target)) target_arg,
                  decltype(std::ref(
                      trusted)) trusted_arg) static -> drogon::Task<Snapshot> {
        co_await drogon::switchThreadCoro(thread_arg.get().getLoop());
        co_return co_await snapshot(target_arg.get(), trusted_arg.get());
    };
    auto archive = drogon::sync_wait(
        run(std::ref(thread), std::ref(target), std::ref(trusted)));
    if (!archive.installed) {
        std::println("No stored migration files. Recovery unavailable until "
                     "verified SQL is imported by migrate.");
        return status ? 0 : 1;
    }
    if (action == Action::trust) {
        std::println("Verified and imported legacy fingerprints.");
        return 0;
    }
    Artifacts selected;
    for (const auto& [id, files] : archive.files)
        for (const auto& [name, bytes] : files)
            if (options.selector.empty() || options.selector == id ||
                options.selector == name)
                selected.emplace(name, bytes);
    if (selected.empty())
        throw std::runtime_error("No matching stored migration files");
    std::println("{} applied migrations, {} selected files", archive.applied,
                 selected.size());
    // A deployed executable validates its embedded files in the normal
    // status runner. It need not have a checkout alongside it.
    if (status && !fs::is_regular_file(root / "xmake.lua") && !fs::exists(dir))
        return 0;
    const bool restore = action == Action::restore;
    std::optional<LockedDirectory> lock;
    if (restore && !options.dry) {
        fs::create_directories(dir);
        lock.emplace(dir);
    }
    std::set<std::string> missing, modified;
    for (const auto& [name, bytes] : selected) {
        const auto path = dir / name;
        if (fs::is_symlink(path))
            throw std::runtime_error("Refusing symlink: " + name);
        if (!fs::exists(path)) {
            missing.insert(name);
            std::println("Missing: {}", name);
            if (action == Action::diff)
                show_diff(name, bytes, {});
        } else if (auto local = read_local(path); local != bytes) {
            modified.insert(name);
            std::println("Modified: {}", name);
            if (action == Action::diff)
                show_diff(name, bytes, local);
        } else if (restore)
            std::println("Unchanged: {}", name);
    }
    bool incomplete = false;
    if (options.selector.empty() || options.selector == baseline) {
        for (auto name :
             {"baseline.sqlite.schema", "baseline.postgres.schema"}) {
            const auto variant =
                std::string(baseline) +
                (std::string_view(name).contains("sqlite") ? ".sqlite.sql"
                                                           : ".postgres.sql");
            if (!selected.contains(name) &&
                (selected.contains(variant) || fs::exists(dir / name) ||
                 (target.postgres_connection.empty()
                      ? std::string_view(name).contains("sqlite")
                      : std::string_view(name).contains("postgres")))) {
                incomplete = true;
                std::println("Unrecoverable: {} (legacy fingerprints require "
                             "explicit trust)",
                             name);
            }
        }
    }
    if (!restore) {
        if (missing.empty() && modified.empty())
            return 0;
        std::println("Run migrate restore for missing files or migrate restore "
                     "--force after review.");
        return 1;
    }
    std::println("{} to create, {} to replace, {} modified files preserved",
                 missing.size(), options.force ? modified.size() : 0,
                 options.force ? 0 : modified.size());
    if (options.dry)
        return 0;
    if (options.force && !modified.empty() && !options.yes) {
        if (!isatty(STDIN_FILENO))
            throw std::runtime_error(
                "Confirmation required. Review and use --force --yes.");
        std::print("Replace modified files? [y/N] ");
        std::cout.flush();
        std::string answer;
        if (!std::getline(std::cin, answer) ||
            (answer != "yes" && answer != "y"))
            return 1;
    }
    for (const auto& name : missing)
        lock->publish(name, selected.at(name), false);
    if (options.force)
        for (const auto& name : modified)
            lock->publish(name, selected.at(name), true);
    return incomplete || (!options.force && !modified.empty()) ? 1 : 0;
}
}
