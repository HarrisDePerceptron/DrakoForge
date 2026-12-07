#include "sql_migrations.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <format>
#include <map>
#include <print>
#include <regex>
#include <sstream>
#include <stdexcept>

#include <fcntl.h>
#include <sqlite3.h>
#include <sys/file.h>
#include <unistd.h>

namespace APP_NAMESPACE {
namespace detail {
std::string render_postgres_baseline(const std::vector<TableSchema>& tables);
}
namespace {

using detail::execute_on;
using detail::quote_identifier;
using detail::SchemaMode;

constexpr std::string_view baseline_id = "00000000000000_baseline";

bool is_word(unsigned char c) { return std::isalnum(c) || c == '_'; }

std::size_t skip_trivia(std::string_view sql, std::size_t pos, bool postgres) {
    while (pos < sql.size()) {
        if (std::isspace(static_cast<unsigned char>(sql[pos]))) {
            ++pos;
        } else if (sql.substr(pos).starts_with("--")) {
            const auto end = sql.find('\n', pos + 2);
            pos = end == sql.npos ? sql.size() : end + 1;
        } else if (sql.substr(pos).starts_with("/*")) {
            unsigned depth = 1;
            pos += 2;
            while (depth != 0 && pos < sql.size()) {
                if (sql.substr(pos).starts_with("*/")) {
                    --depth;
                    pos += 2;
                } else if (postgres && sql.substr(pos).starts_with("/*")) {
                    ++depth;
                    pos += 2;
                } else {
                    ++pos;
                }
            }
            if (depth != 0)
                throw std::runtime_error("unterminated SQL comment");
        } else {
            break;
        }
    }
    return pos;
}

std::size_t quoted_end(std::string_view sql, std::size_t start, bool postgres) {
    const char open = sql[start];
    const char close = open == '[' ? ']' : open;
    const bool escapes = postgres && open == '\'' && start > 0 &&
                         (sql[start - 1] == 'e' || sql[start - 1] == 'E') &&
                         (start == 1 || !is_word(sql[start - 2]));
    for (auto pos = start + 1; pos < sql.size(); ++pos) {
        if (escapes && sql[pos] == '\\') {
            ++pos;
        } else if (sql[pos] == close) {
            if (open != '[' && pos + 1 < sql.size() && sql[pos + 1] == close)
                ++pos;
            else
                return pos + 1;
        }
    }
    throw std::runtime_error("unterminated SQL quotation");
}

std::vector<std::string> statements(std::string_view sql, bool postgres) {
    if (sql.contains('\0'))
        throw std::runtime_error("SQL migration contains a NUL byte");
    std::vector<std::string> result;
    auto start = skip_trivia(sql, 0, postgres);
    for (auto pos = start; pos < sql.size();) {
        const auto next = skip_trivia(sql, pos, postgres);
        if (next != pos) {
            pos = next;
            continue;
        }
        const char c = sql[pos];
        if (c == '\'' || c == '"' || (!postgres && (c == '`' || c == '['))) {
            pos = quoted_end(sql, pos, postgres);
            continue;
        }
        if (postgres && c == '$' && (pos == 0 || !is_word(sql[pos - 1]))) {
            auto end = pos + 1;
            while (end < sql.size() && is_word(sql[end]))
                ++end;
            if (end < sql.size() && sql[end] == '$') {
                const auto marker = sql.substr(pos, end - pos + 1);
                const auto close = sql.find(marker, end + 1);
                if (close == sql.npos)
                    throw std::runtime_error(
                        "unterminated PostgreSQL dollar quotation");
                pos = close + marker.size();
                continue;
            }
        }
        if (c == ';') {
            const std::string candidate(sql.substr(start, pos - start + 1));
            if (postgres || sqlite3_complete(candidate.c_str())) {
                if (pos != start)
                    result.emplace_back(
                        candidate.substr(0, candidate.size() - 1));
                start = skip_trivia(sql, pos + 1, postgres);
                pos = start;
                continue;
            }
        }
        ++pos;
    }
    if (start != sql.size())
        throw std::runtime_error(
            "SQL migration statements must end with a semicolon");
    if (result.empty())
        throw std::runtime_error("empty SQL migration");
    return result;
}

bool automatic_statement(const std::string& sql, bool postgres) {
    static const std::regex sqlite(
        R"sql(ALTER TABLE "[a-zA-Z_][a-zA-Z_0-9]*" ADD COLUMN "[a-zA-Z_][a-zA-Z_0-9]*" (TEXT|INTEGER|REAL))sql");
    static const std::regex pg(
        R"sql(ALTER TABLE "[a-zA-Z_][a-zA-Z_0-9]*" ADD COLUMN "[a-zA-Z_][a-zA-Z_0-9]*" (TEXT|BIGINT|BOOLEAN|DOUBLE PRECISION))sql");
    return std::regex_match(sql, postgres ? pg : sqlite) &&
           !sql.contains("\"_drakoforge_");
}

bool baseline_statement(std::string_view sql) {
    static const std::regex alter(
        R"(^ALTER TABLE (ONLY )?[a-z_][a-z_0-9]*[[:space:]]+(ADD CONSTRAINT |ALTER COLUMN id ADD GENERATED ))");
    return sql.starts_with("CREATE TABLE ") ||
           sql.starts_with("CREATE INDEX ") ||
           sql.starts_with("CREATE UNIQUE INDEX ") ||
           sql.starts_with("CREATE TRIGGER ") ||
           (sql.starts_with("CREATE FUNCTION _drakoforge_ts_") ||
            sql.starts_with("CREATE FUNCTION \"_drakoforge_ts_")) ||
           std::regex_search(sql.begin(), sql.end(), alter);
}

struct Scripts {
    std::optional<MigrationFile> common;
    std::optional<MigrationFile> sqlite;
    std::optional<MigrationFile> postgres;
    bool rebuild = false;
};

std::map<std::string, Scripts>
group_files(std::span<const MigrationFile> files) {
    static const std::regex id_pattern("[0-9]{14}_[a-zA-Z_0-9]+");
    std::map<std::string, Scripts> grouped;
    for (const auto file : files) {
        if (!file.name.ends_with(".sql"))
            continue;
        auto id = file.name;
        const bool rebuild = id.ends_with(".sqlite.rebuild.sql");
        if (rebuild)
            id.remove_suffix(19);
        else if (id.ends_with(".sqlite.sql"))
            id.remove_suffix(11);
        else if (id.ends_with(".postgres.sql"))
            id.remove_suffix(13);
        else
            id.remove_suffix(4);
        if (!std::regex_match(id.begin(), id.end(), id_pattern))
            throw std::runtime_error("invalid SQL migration filename: " +
                                     std::string(file.name));
        auto& group = grouped[std::string(id)];
        auto& slot = (rebuild || file.name.ends_with(".sqlite.sql"))
                         ? group.sqlite
                     : file.name.ends_with(".postgres.sql") ? group.postgres
                                                            : group.common;
        if (slot)
            throw std::runtime_error("duplicate SQL migration variant for " +
                                     std::string(id));
        slot = file;
        group.rebuild |= rebuild;
    }
    return grouped;
}

std::string file_contents(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("could not open migration file " +
                                 path.string());
    return {std::istreambuf_iterator<char>(input), {}};
}

class DirectoryLock {
  public:
    explicit DirectoryLock(const std::filesystem::path& path)
        : descriptor_(open(path.c_str(), O_RDONLY | O_DIRECTORY)) {
        if (descriptor_ == -1)
            throw std::runtime_error("could not open migration directory");
        if (flock(descriptor_, LOCK_EX | LOCK_NB) != 0) {
            close(descriptor_);
            throw std::runtime_error(
                "another local migration generator is using this checkout");
        }
    }
    ~DirectoryLock() { close(descriptor_); }
    DirectoryLock(const DirectoryLock&) = delete;
    DirectoryLock& operator=(const DirectoryLock&) = delete;

  private:
    int descriptor_;
};

std::string_view sql_type(ColumnType type, bool postgres) {
    switch (type) {
    case ColumnType::text:
    case ColumnType::datetime:
        return "TEXT";
    case ColumnType::integer:
        return postgres ? "BIGINT" : "INTEGER";
    case ColumnType::boolean:
        return postgres ? "BOOLEAN" : "INTEGER";
    case ColumnType::real:
        return postgres ? "DOUBLE PRECISION" : "REAL";
    }
    throw std::invalid_argument("invalid SQL type");
}

bool plain_nullable(const DatabaseColumn& column) {
    return column.nullable && !column.unique && !column.primary &&
           !column.indexed && !column.default_value && !column.foreign_key &&
           !column.timestamp && !column.generated && column.enum_labels.empty();
}

std::string add_column(std::string_view table, const DatabaseColumn& column,
                       bool postgres) {
    return "ALTER TABLE " + quote_identifier(table) + " ADD COLUMN " +
           quote_identifier(column.name) + " " +
           std::string(sql_type(column.type, postgres));
}

void write_files(
    const std::filesystem::path& directory,
    const std::vector<std::pair<std::string, std::string>>& files) {
    std::vector<std::filesystem::path> published;
    try {
        for (const auto& [name, contents] : files) {
            const auto target = directory / name;
            const auto temporary = directory / (name + ".tmp");
            if (std::filesystem::exists(target))
                throw std::runtime_error("migration file already exists: " +
                                         name);
            std::ofstream output(temporary, std::ios::binary);
            output << contents;
            output.close();
            if (!output)
                throw std::runtime_error("could not write migration file " +
                                         name);
            std::filesystem::rename(temporary, target);
            published.push_back(target);
        }
    } catch (...) {
        for (const auto& path : published) {
            std::error_code error;
            std::filesystem::remove(path, error);
        }
        throw;
    }
}

drogon::Task<> require_empty_database(const DatabaseBackendPtr& db) {
    const bool postgres =
        db->client()->type() == drogon::orm::ClientType::PostgreSQL;
    bool empty = false;
    co_await db->migration_transaction(
        false, false, [&](DaoTransaction& tx) -> drogon::Task<> {
            const auto rows = co_await execute_on(
                tx.client(),
                postgres
                    ? "SELECT 1 FROM pg_class c JOIN pg_namespace n ON "
                      "n.oid = c.relnamespace "
                      "WHERE n.nspname = current_schema() AND c.relkind "
                      "IN ('r', 'p', 'S', 'v', 'm', 'f') "
                      "UNION ALL SELECT 1 FROM pg_proc p JOIN pg_namespace n "
                      "ON n.oid = p.pronamespace WHERE n.nspname = "
                      "current_schema() LIMIT 1"
                    : "SELECT 1 FROM main.sqlite_schema WHERE name NOT "
                      "GLOB 'sqlite_*' LIMIT 1");
            empty = rows.empty();
        });
    if (!empty)
        throw std::runtime_error(
            "SQL migration baseline is missing for an existing database. "
            "Restore its migration files before starting the app.");
}

drogon::Task<std::vector<std::pair<std::string, std::string>>>
bootstrap_files(const std::vector<TableSchema>& tables) {
    const auto scratch = co_await open_sqlite_database(":memory:");
    co_await prepare_database(scratch, tables, {}, MigrationMode::apply);
    const auto ddl = co_await execute_on(
        scratch->client(),
        "SELECT sql FROM main.sqlite_schema WHERE sql IS NOT NULL "
        "AND tbl_name NOT GLOB 'sqlite_*' AND tbl_name NOT GLOB "
        "'_drakoforge_*' ORDER BY rowid");
    std::string sqlite;
    for (const auto& row : ddl)
        sqlite += row[0].as<std::string>() + ";\n\n";

    const auto models = co_await execute_on(
        scratch->client(), "SELECT table_name, actual FROM _drakoforge_schema "
                           "ORDER BY table_name");
    std::string sqlite_baseline, logical = "records-v1\n";
    for (const auto& row : models) {
        const auto name = row[0].as<std::string>();
        sqlite_baseline +=
            name + " " + migration_checksum(row[1].as<std::string>()) + "\n";
    }
    for (const auto& table : tables)
        logical += table.name + " " + table_schema_fingerprint(table) + "\n";

    std::vector<std::pair<std::string, std::string>> files;
    files.emplace_back(std::string(baseline_id) + ".sqlite.sql",
                       std::move(sqlite));
    files.emplace_back(std::string(baseline_id) + ".postgres.sql",
                       detail::render_postgres_baseline(tables));
    files.emplace_back("baseline.sqlite.schema", std::move(sqlite_baseline));
    files.emplace_back("baseline.postgres.schema", std::move(logical));
    co_return files;
}

}

SqlMigrationBatch load_sql_migrations(std::span<const MigrationFile> files,
                                      bool postgres) {
    SqlMigrationBatch batch;
    const auto grouped = group_files(files);
    if (grouped.empty() || grouped.begin()->first != baseline_id)
        throw std::runtime_error("missing SQL migration baseline");
    std::string_view previous_number;
    for (const auto& [id, scripts] : grouped) {
        const auto number = std::string_view(id).substr(0, 14);
        if (number == previous_number)
            throw std::runtime_error("duplicate migration sequence number: " +
                                     id);
        previous_number = number;
        if ((scripts.common && (scripts.sqlite || scripts.postgres)) ||
            (!scripts.common && !(scripts.sqlite && scripts.postgres)))
            throw std::runtime_error(
                "provide a common SQL file or both variants for " + id);
        const auto sqlite = statements(
            (scripts.common ? scripts.common : scripts.sqlite)->contents,
            false);
        const auto pg = statements(
            (scripts.common ? scripts.common : scripts.postgres)->contents,
            true);
        const bool automatic =
            std::ranges::all_of(sqlite,
                                [](const auto& sql) {
                                    return automatic_statement(sql, false);
                                }) &&
            std::ranges::all_of(pg, [](const auto& sql) {
                return automatic_statement(sql, true);
            });
        const bool routine_baseline =
            id == baseline_id &&
            std::ranges::all_of(sqlite, baseline_statement) &&
            std::ranges::all_of(pg, baseline_statement);
        const auto fingerprint = [](MigrationFile file) {
            return migration_checksum(file.name) +
                   migration_checksum(file.contents);
        };
        auto checksum = migration_checksum(
            scripts.common ? fingerprint(*scripts.common)
                           : fingerprint(*scripts.sqlite) +
                                 fingerprint(*scripts.postgres));
        batch.migrations.push_back(
            {id,
             [script = postgres ? pg : sqlite,
              postgres](MigrationContext& context) -> drogon::Task<> {
                 for (const auto& sql : script) {
                     auto lowered = sql;
                     std::ranges::transform(
                         lowered, lowered.begin(), [](unsigned char c) {
                             return static_cast<char>(std::tolower(c));
                         });
                     if (lowered.contains("_drakoforge_migrations") ||
                         lowered.contains("_drakoforge_schema"))
                         throw std::runtime_error("migration SQL references "
                                                  "reserved history tables");
                     co_await context.execute(sql);
                     if (automatic_statement(sql, postgres)) {
                         constexpr auto table_start =
                             std::string_view("ALTER TABLE \"").size();
                         const auto table_end = sql.find('"', table_start);
                         co_await context.refresh_timestamps(
                             sql.substr(table_start, table_end - table_start));
                     }
                 }
             },
             scripts.rebuild, std::move(checksum),
             (!automatic && !routine_baseline) || scripts.rebuild});
    }
    const auto name =
        postgres ? "baseline.postgres.schema" : "baseline.sqlite.schema";
    const auto baseline = std::ranges::find(files, name, &MigrationFile::name);
    if (baseline == files.end())
        throw std::runtime_error("missing SQL baseline fingerprints");
    auto metadata = baseline->contents;
    constexpr std::string_view logical_header = "records-v1\n";
    if (metadata.starts_with(logical_header)) {
        batch.policy.logical_baseline = true;
        metadata.remove_prefix(logical_header.size());
    }
    std::istringstream input{std::string(metadata)};
    for (std::string table, checksum; input >> table >> checksum;)
        batch.policy.baseline.emplace_back(std::move(table),
                                           std::move(checksum));
    if (batch.policy.baseline.empty())
        throw std::runtime_error("empty SQL baseline fingerprints");
    return batch;
}

drogon::Task<SqlMigrationBatch>
generate_local_sql_migrations(const std::filesystem::path& directory,
                              std::span<const MigrationFile> embedded,
                              const std::vector<TableSchema>& tables,
                              bool postgres, DatabaseBackendPtr target) {
    if (!std::filesystem::exists(directory)) {
        if (!target || !embedded.empty())
            throw std::runtime_error(
                "SQL migration source directory is missing");
        co_await require_empty_database(target);
        std::filesystem::create_directories(directory);
    }
    const DirectoryLock lock(directory);
    std::map<std::string, std::string> source;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const auto name = entry.path().filename().string();
        if (entry.is_regular_file() &&
            (name.ends_with(".sql") || name.ends_with(".schema")))
            source.emplace(name, file_contents(entry.path()));
    }
    std::vector<MigrationFile> files;
    for (const auto& [name, contents] : source)
        files.push_back({name, contents});
    for (const auto file : embedded) {
        const auto match = source.find(std::string(file.name));
        if (match == source.end() || match->second != file.contents)
            throw std::runtime_error(
                "migration sources differ from the built app; rebuild the app");
    }
    if (files.empty()) {
        if (!target)
            throw std::runtime_error("missing SQL migration baseline");
        co_await require_empty_database(target);
        const auto generated = co_await bootstrap_files(tables);
        write_files(directory, generated);
        for (const auto& [name, contents] : generated) {
            std::println("Generated {}", (directory / name).string());
            files.push_back({name, contents});
        }
        co_return load_sql_migrations(files, postgres);
    }

    auto scratch_batch = load_sql_migrations(files, false);
    const auto scratch = co_await open_sqlite_database(":memory:");
    scratch_batch.policy.scratch = true;
    co_await prepare_database(scratch, {}, scratch_batch.migrations,
                              MigrationMode::apply,
                              std::move(scratch_batch.policy));

    std::string sqlite_sql, postgres_sql;
    const auto physical_tables = co_await execute_on(
        scratch->client(), "SELECT name FROM sqlite_schema WHERE type = "
                           "'table' AND name NOT LIKE 'sqlite_%'");
    for (const auto& row : physical_tables) {
        const auto name = row[0].as<std::string>();
        if (std::ranges::find(tables, name, &TableSchema::name) == tables.end())
            throw std::runtime_error("removed table " + name +
                                     "; write an explicit SQL migration");
    }
    co_await scratch->transaction([&](DaoTransaction& tx) -> drogon::Task<> {
        for (const auto& table : tables) {
            const auto rows = co_await execute_on(
                tx.client(), "SELECT name FROM pragma_table_xinfo(?)",
                table.name);
            if (rows.empty())
                throw std::runtime_error("new table " + table.name +
                                         "; write an explicit SQL migration");
            auto existing = table;
            std::erase_if(existing.columns, [&](const auto& column) {
                if (std::any_of(rows.begin(), rows.end(), [&](const auto& row) {
                        return row[0].template as<std::string>() == column.name;
                    }))
                    return false;
                if (!plain_nullable(column))
                    throw std::runtime_error(
                        "new field " + table.name + "." + column.name +
                        "; write an explicit SQL migration");
                const auto sqlite = add_column(table.name, column, false);
                const auto pg = add_column(table.name, column, true);
                if (!automatic_statement(sqlite, false) ||
                    !automatic_statement(pg, true))
                    throw std::runtime_error(
                        "unsupported automatically generated SQL identifier");
                sqlite_sql += sqlite + ";\n";
                postgres_sql += pg + ";\n";
                return true;
            });
            co_await scratch->reconcile_table(tx, existing,
                                              SchemaMode::finish_sql);
        }
    });
    if (sqlite_sql.empty())
        co_return load_sql_migrations(files, postgres);

    const auto next =
        std::stoull(scratch_batch.migrations.back().id.substr(0, 14)) + 1;
    if (next > 99999999999999ULL)
        throw std::runtime_error("SQL migration IDs exhausted");
    const auto prefix = std::format("{:014}_add_nullable_fields", next);
    std::vector<std::pair<std::string, std::string>> generated;
    if (sqlite_sql == postgres_sql) {
        generated.emplace_back(prefix + ".sql", std::move(sqlite_sql));
    } else {
        generated.emplace_back(prefix + ".sqlite.sql", std::move(sqlite_sql));
        generated.emplace_back(prefix + ".postgres.sql",
                               std::move(postgres_sql));
    }
    write_files(directory, generated);
    for (const auto& [name, contents] : generated) {
        std::println("Generated {}", (directory / name).string());
        files.push_back({name, contents});
    }
    co_return load_sql_migrations(files, postgres);
}

drogon::Task<>
reconcile_local_sql_history(SqlMigrationBatch& batch,
                            const std::vector<TableSchema>& tables) {
    if (std::ranges::any_of(batch.migrations,
                            &Migration::requires_confirmation))
        throw std::runtime_error("adopt cannot mark reviewed SQL as applied");
    const auto scratch = co_await open_sqlite_database(":memory:");
    co_await prepare_database(scratch, tables, batch.migrations,
                              MigrationMode::apply, batch.policy);
    const auto rows = co_await execute_on(
        scratch->client(), "SELECT table_name, actual FROM _drakoforge_schema "
                           "ORDER BY table_name");
    batch.policy.baseline.clear();
    for (const auto& row : rows)
        batch.policy.baseline.emplace_back(
            row[0].as<std::string>(),
            migration_checksum(row[1].as<std::string>()));
    batch.policy.logical_baseline = false;
    batch.policy.reconcile_history = true;
}

}
