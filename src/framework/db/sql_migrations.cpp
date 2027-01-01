#include "migration_files.h"
#include "sql_types.h"
#include "sql_migrations.h"
#include "sql_literal.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <format>
#include <map>
#include <print>
#include <regex>
#include <ranges>
#include <sstream>
#include <stdexcept>

#include <fcntl.h>
#include <sqlite3.h>
#include <sys/file.h>
#include <unistd.h>

namespace APP_NAMESPACE {
namespace {

using detail::execute_on;
using detail::quote_identifier;
using detail::SchemaMode;

constexpr std::string_view baseline_id = "00000000000000_baseline";
constexpr std::string_view review_marker = "-- drakoforge:review";
constexpr std::string_view draft_marker = "-- drakoforge:draft";

struct MigrationHeader {
    bool review = false;
    std::string draft;
};

MigrationHeader migration_header(std::string_view sql) {
    MigrationHeader header;
    while (!sql.empty()) {
        const auto end = sql.find('\n');
        auto line = sql.substr(0, end);
        sql.remove_prefix(end == sql.npos ? sql.size() : end + 1);
        while (!line.empty() &&
               std::isspace(static_cast<unsigned char>(line.front())))
            line.remove_prefix(1);
        if (line.empty())
            continue;
        if (!line.starts_with("--"))
            break;
        while (!line.empty() &&
               std::isspace(static_cast<unsigned char>(line.back())))
            line.remove_suffix(1);
        if (line == review_marker)
            header.review = true;
        if (line == draft_marker || (line.starts_with(draft_marker) &&
                                     line[draft_marker.size()] == ' ')) {
            if (!header.draft.empty())
                header.draft += "; ";
            header.draft += line == draft_marker
                                ? "complete the draft"
                                : line.substr(draft_marker.size() + 1);
        }
    }
    return header;
}

auto is_word(const char c) -> bool {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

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

auto automatic_statement(const std::string_view sql, bool postgres) -> bool {
    static const std::regex addition(
        R"sql(ALTER TABLE "[a-zA-Z_][a-zA-Z_0-9]*" ADD COLUMN ("[a-zA-Z_][a-zA-Z_0-9]*") (.+))sql");
    std::match_results<std::string_view::const_iterator> match;
    if (sql.contains("\"_drakoforge_") ||
        !std::regex_match(sql.begin(), sql.end(), match, addition))
        return false;
    const auto name = match[1].str();
    const auto definition = match[2].str();
    return std::ranges::any_of(
        magic_enum::enum_values<ColumnType>(), [&](const auto type) {
            return definition == std::string(detail::sql_type(type, postgres)) +
                                     detail::scalar_check(type, name, postgres);
        });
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

bool plain_column(const DatabaseColumn& column) {
    return !column.unique && !column.primary && !column.indexed &&
           !column.foreign_key && !column.timestamp && !column.generated &&
           column.enum_labels.empty();
}

bool supported_default(const ColumnDefault& value) {
    if (const auto* text = std::get_if<std::string>(&value)) {
        auto lower = *text;
        std::ranges::transform(lower, lower.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return !text->contains('\0') &&
               !lower.contains("_drakoforge_migration") &&
               !lower.contains("_drakoforge_schema");
    }
    if (const auto* number = std::get_if<double>(&value))
        return std::isfinite(*number);
    return true;
}

std::string add_column(std::string_view table, const DatabaseColumn& column,
                       bool postgres) {
    return "ALTER TABLE " + quote_identifier(table) + " ADD COLUMN " +
           quote_identifier(column.name) + " " +
           std::string(detail::sql_type(column.type, postgres)) +
           detail::scalar_check(column.type, quote_identifier(column.name),
                                postgres);
}

std::string add_required_with_default(const std::string& sql,
                                      const ColumnDefault& value,
                                      bool postgres) {
    return sql + " NOT NULL DEFAULT " +
           std::visit(
               [postgres](const auto& literal) {
                   // Standard string literals are portable unless PostgreSQL
                   // needs explicit backslash escaping.
                   if constexpr (std::same_as<std::decay_t<decltype(literal)>,
                                              std::string>)
                       return detail::sql_literal(
                           literal, postgres && literal.contains('\\'));
                   return detail::sql_literal(literal, postgres);
               },
               value) +
           ";\n";
}

struct GeneratedSql {
    std::string body;
    std::vector<std::string> draft_notes;
    bool review = false;
    bool sqlite_rebuild = false;

    std::string header() const {
        std::string result;
        if (review || !draft_notes.empty())
            result += std::string(review_marker) + '\n';
        for (auto note : draft_notes) {
            std::replace_if(
                note.begin(), note.end(),
                [](char c) { return c == '\r' || c == '\n' || c == '\0'; },
                ' ');
            result += std::string(draft_marker) + ' ' + note + '\n';
        }
        if (!draft_notes.empty())
            result += "-- Complete the SQL and remove the draft markers before "
                      "applying.\n\n";
        return result;
    }
};

void generate_column(GeneratedSql& sql, std::string_view table,
                     const DatabaseColumn& column, bool postgres) {
    const auto field = std::string(table) + "." + column.name;
    const auto add = add_column(table, column, postgres);
    if (!plain_column(column) || !automatic_statement(add, postgres)) {
        sql.draft_notes.push_back("new field " + field +
                                  ": write its column and constraints");
    } else if (column.nullable && !column.default_value) {
        sql.body += add + ";\n";
    } else if (!column.nullable && column.default_value &&
               supported_default(*column.default_value)) {
        sql.review = true;
        sql.body +=
            add_required_with_default(add, *column.default_value, postgres);
    } else if (!column.nullable && !column.default_value) {
        sql.draft_notes.push_back("new field " + field +
                                  ": choose a backfill for existing rows");
        if (postgres) {
            sql.body += add + ";\n-- TODO: Backfill " + field +
                        " before enforcing NOT NULL.\nALTER TABLE " +
                        quote_identifier(table) + " ALTER COLUMN " +
                        quote_identifier(column.name) + " SET NOT NULL;\n";
        } else {
            sql.sqlite_rebuild = true;
            sql.body +=
                "-- Rebuild " + quote_identifier(table) + " with " +
                quote_identifier(column.name) + " " +
                std::string(detail::sql_type(column.type, false)) +
                " NOT NULL.\n"
                "-- Fill the new column while copying the rows. Preserve "
                "keys, indexes, triggers, and generated ID state.\n";
        }
    } else {
        sql.draft_notes.push_back("new field " + field +
                                  ": write its column and default");
    }
}

// PostgreSQL generation is read-only. Reconstruct the old column for
// validation so a simultaneous change to another field still blocks review.
// The backend awaits this operation before ending the transaction.
drogon::Task<std::string> postgres_drop(const DaoTransaction& tx,
                                        TableSchema& prior,
                                        const std::string& name,
                                        std::size_t position) {
    const auto rows = co_await execute_on(
        tx.client(),
        "SELECT upper(format_type(a.atttypid,a.atttypmod)), NOT a.attnotnull,"
        " a.atthasdef OR a.attidentity<>'' OR a.attgenerated<>'', "
        " coalesce(i.relname,''), "
        " CASE WHEN d.objid IS NULL THEN true "
        " WHEN t.tgname='_drakoforge_timestamps' AND t.tgrelid=a.attrelid THEN "
        "true "
        " ELSE coalesce(ix.indrelid=a.attrelid AND NOT ix.indisunique AND "
        "ix.indnatts=1 "
        " AND ix.indkey[0]=a.attnum AND ix.indpred IS NULL AND ix.indexprs IS "
        "NULL "
        " AND i.relname=$3,false) END "
        "FROM pg_attribute a LEFT JOIN pg_depend d ON "
        "d.refclassid='pg_class'::regclass "
        "AND d.refobjid=a.attrelid AND d.refobjsubid=a.attnum "
        "LEFT JOIN pg_trigger t ON d.classid='pg_trigger'::regclass AND "
        "t.oid=d.objid "
        "LEFT JOIN pg_class i ON d.classid='pg_class'::regclass AND "
        "i.oid=d.objid "
        "LEFT JOIN pg_index ix ON ix.indexrelid=i.oid "
        "WHERE a.attrelid=to_regclass(quote_ident($1)) AND a.attname=$2 AND "
        "NOT a.attisdropped",
        prior.name, name, prior.name + "_" + name + "_idx");
    if (rows.empty() || rows[0][2].as<bool>())
        throw std::runtime_error("default or generated column");
    const auto type = rows[0][0].as<std::string>();
    const auto types = magic_enum::enum_values<ColumnType>();
    auto match = std::ranges::find_if(types, [&](ColumnType candidate) {
        return candidate != ColumnType::int8 &&
               detail::sql_type(candidate, true) == type;
    });
    if (match == types.end())
        throw std::runtime_error("unsupported column type");
    std::string index;
    for (const auto& row : rows) {
        if (!row[4].as<bool>())
            throw std::runtime_error(
                "dependent constraint, index or database object");
        if (!row[3].as<std::string>().empty())
            index = row[3].as<std::string>();
    }
    prior.columns.insert(prior.columns.begin() +
                             static_cast<std::ptrdiff_t>(position),
                         DatabaseColumn{name,
                                        *match,
                                        rows[0][1].as<bool>(),
                                        false,
                                        false,
                                        !index.empty(),
                                        {},
                                        false,
                                        false,
                                        {},
                                        {}});
    co_return index;
}

drogon::Task<std::string> sqlite_drop(const DaoTransaction& tx,
                                      std::string table, std::string name) {
    const auto columns = co_await execute_on(
        tx.client(),
        "SELECT x.type,[notnull],pk,hidden,dflt_value,sql FROM "
        "pragma_table_xinfo(?) x "
        "JOIN sqlite_schema s ON s.name=? AND s.type='table' WHERE x.name=?",
        table, table, name);
    const auto row = columns[0];
    if (row[2].as<int>() || row[3].as<int>() || !row[4].isNull())
        throw std::runtime_error("primary key, generated column or default");
    const auto declaration = quote_identifier(name) + " " +
                             row[0].as<std::string>() +
                             (row[1].as<int>() ? " NOT NULL" : "");
    const auto definition = row[5].as<std::string>();
    if (!definition.contains(declaration + ",") &&
        !definition.contains(declaration + ")"))
        throw std::runtime_error(
            "constraint, foreign key or custom column definition");
    const auto indexes =
        co_await execute_on(tx.client(),
                            "SELECT i.name,i.[unique],i.partial,(SELECT "
                            "count(*) FROM pragma_index_info(i.name)) "
                            "FROM pragma_index_list(?) i JOIN "
                            "pragma_index_info(i.name) c WHERE c.name=?",
                            table, name);
    std::string index;
    for (const auto& item : indexes) {
        index = item[0].as<std::string>();
        if (index != "idx_" + std::to_string(table.size()) + "_" + table + "_" +
                         name ||
            item[1].as<int>() || item[2].as<int>() || item[3].as<int>() != 1)
            throw std::runtime_error("dependent index " + index);
    }
    const auto refs = co_await execute_on(
        tx.client(),
        "SELECT s.name FROM sqlite_schema s JOIN "
        "pragma_foreign_key_list(s.name) f "
        "WHERE s.type='table' AND f.[table]=? AND f.[to]=? LIMIT 1",
        table, name);
    if (!refs.empty())
        throw std::runtime_error("referenced by " +
                                 refs[0][0].as<std::string>());
    co_return index;
}

// The backend awaits this operation before ending the transaction.
drogon::Task<> generate_drops(GeneratedSql& sql, const DaoTransaction& tx,
                              DatabaseBackendPtr database,
                              const TableSchema& table,
                              const std::vector<std::string>& physical,
                              bool postgres) {
    const auto target = quote_identifier(table.name);
    const bool timestamps =
        std::ranges::any_of(table.columns, &DatabaseColumn::timestamp);
    std::string body;
    if (postgres && timestamps)
        body = "DROP TRIGGER _drakoforge_timestamps ON " + target + ";\n";
    std::string context;
    try {
        auto prior = table;
        for (std::size_t i = 0; i < physical.size(); ++i) {
            const auto& name = physical[i];
            if (std::ranges::find(table.columns, name, &DatabaseColumn::name) !=
                table.columns.end())
                continue;
            context = "removed column " + name + " from " + table.name;
            if (name == "created_at" || name == "updated_at" ||
                name == "deleted_at" || name == "id" ||
                name.find_first_of("\r\n") != std::string::npos)
                throw std::runtime_error(
                    "managed field or key requires explicit migration");
            std::string index;
            if (postgres)
                index = co_await postgres_drop(tx, prior, name, i);
            else
                index = co_await sqlite_drop(tx, table.name, name);
            body += "-- WARNING: Dropping " + table.name + "." + name +
                    " permanently removes its data.\n";
            if (!index.empty()) {
                auto drop = "DROP INDEX " + quote_identifier(index);
                body += drop + ";\n";
                if (!postgres)
                    co_await execute_on(tx.client(), drop);
            }
            auto drop = "ALTER TABLE " + target + " DROP COLUMN " +
                        quote_identifier(name);
            body += drop + ";\n";
            if (!postgres)
                co_await execute_on(tx.client(), drop);
        }
        co_await database->reconcile_table(tx, prior,
                                           postgres ? SchemaMode::validate
                                                    : SchemaMode::finish_sql);
    } catch (const std::exception& error) {
        sql.draft_notes.push_back(
            context + ": " + error.what() +
            "; review dependencies and supply explicit SQL");
        co_return;
    }
    if (postgres && timestamps) {
        std::string fields;
        for (const auto& column : table.columns) {
            if (column.timestamp)
                continue;
            if (!fields.empty())
                fields += ", ";
            fields += quote_identifier(column.name);
        }
        body += "CREATE TRIGGER _drakoforge_timestamps BEFORE INSERT OR UPDATE "
                "OF " +
                fields + " ON " + target + " FOR EACH ROW EXECUTE FUNCTION " +
                quote_identifier("_drakoforge_ts_" + table.name) + "();\n";
    }
    sql.review = true;
    sql.body += body;
}

drogon::Task<GeneratedSql>
detect_changes(DatabaseBackendPtr database,
               const std::vector<TableSchema>& tables, bool postgres) {
    GeneratedSql sql;
    co_await database->migration_transaction(
        !postgres, false, [&](DaoTransaction& tx) {
            const auto execute =
                [](std::reference_wrapper<const DaoTransaction> tx_arg,
                   bool postgres_arg, DatabaseBackendPtr database_arg,
                   decltype(std::ref(tables)) tables_arg,
                   decltype(std::ref(sql)) sql_arg) static -> drogon::Task<> {
                if (postgres_arg) {
                    const auto schema = co_await execute_on(
                        tx_arg.get().client(), "SELECT current_schema()");
                    co_await execute_on(
                        tx_arg.get().client(),
                        "SET LOCAL search_path TO " +
                            quote_identifier(schema[0][0].as<std::string>()));
                }
                const auto physical_tables = co_await execute_on(
                    tx_arg.get().client(),
                    postgres_arg
                        ? "SELECT table_name FROM _drakoforge_schema ORDER BY "
                          "table_name"
                        : "SELECT name FROM sqlite_schema WHERE type = 'table' "
                          "AND name NOT LIKE 'sqlite_%' ORDER BY name");
                for (const auto& row : physical_tables) {
                    const auto name = row[0].as<std::string>();
                    if (std::ranges::find(tables_arg.get(), name,
                                          &TableSchema::name) ==
                        tables_arg.get().end())
                        sql_arg.get().draft_notes.push_back(
                            "removed table " + name +
                            ": decide whether to rename, archive, or drop it");
                }
                for (const auto& table : tables_arg.get()) {
                    const auto rows = co_await execute_on(
                        tx_arg.get().client(),
                        postgres_arg ? "SELECT attname FROM pg_attribute WHERE "
                                       "attrelid = "
                                       "to_regclass(quote_ident(current_schema("
                                       ")) || '.' || "
                                       "quote_ident($1)) "
                                       "AND attnum > 0 AND NOT attisdropped "
                                       "ORDER BY attnum"
                                     : "SELECT name FROM pragma_table_xinfo(?) "
                                       "ORDER BY cid",
                        table.name);
                    if (rows.empty()) {
                        sql_arg.get().draft_notes.push_back(
                            "new table " + table.name +
                            ": decide whether to create it "
                            "or rename an existing table");
                        continue;
                    }
                    std::vector<std::string> physical, removed;
                    for (const auto& row : rows) {
                        const auto name = row[0].as<std::string>();
                        physical.push_back(name);
                        if (std::ranges::find(table.columns, name,
                                              &DatabaseColumn::name) ==
                            table.columns.end())
                            removed.push_back(name);
                    }
                    if (!removed.empty()) {
                        std::vector<std::string> added;
                        for (const auto& column : table.columns)
                            if (std::ranges::find(physical, column.name) ==
                                physical.end())
                                added.push_back(column.name);
                        if (added.empty()) {
                            co_await generate_drops(sql_arg.get(), tx_arg.get(),
                                                    database_arg, table,
                                                    physical, postgres_arg);
                        } else {
                            const auto names =
                                [](const std::vector<std::string>& columns)
                                -> std::string {
                                std::string result;
                                for (const auto& column : columns) {
                                    if (&column != &columns.front())
                                        result += ", ";
                                    result += column;
                                }
                                return result;
                            };
                            sql_arg.get().draft_notes.push_back(
                                "Possible rename in " + table.name +
                                ": removed " + names(removed) + ", added " +
                                names(added));
                            if (removed.size() == 1 && added.size() == 1)
                                sql_arg.get().body +=
                                    "-- ALTER TABLE " +
                                    quote_identifier(table.name) +
                                    " RENAME COLUMN " +
                                    quote_identifier(removed.front()) + " TO " +
                                    quote_identifier(added.front()) + ";\n";
                        }
                        continue;
                    }
                    auto existing = table;
                    std::erase_if(existing.columns, [&](const auto& column) {
                        if (std::any_of(
                                rows.begin(), rows.end(), [&](const auto& row) {
                                    return row[0].template as<std::string>() ==
                                           column.name;
                                }))
                            return false;
                        generate_column(sql_arg.get(), table.name, column,
                                        postgres_arg);
                        return true;
                    });
                    try {
                        co_await database_arg->reconcile_table(
                            tx_arg.get(), existing,
                            postgres_arg ? SchemaMode::validate
                                         : SchemaMode::finish_sql);
                    } catch (const std::runtime_error& error) {
                        const std::string_view reason = error.what();
                        if (!reason.starts_with(postgres_arg
                                                    ? "PostgreSQL schema for "
                                                    : "Schema mismatch for "))
                            throw;
                        const auto end =
                            reason.find("; explicit migration required");
                        sql_arg.get().draft_notes.emplace_back(
                            reason.substr(0, end));
                    }
                }
            };
            return execute(std::ref(tx), postgres, database, std::ref(tables),
                           std::ref(sql));
        });
    co_return sql;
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

auto check_empty_schema(drogon::orm::DbClientPtr client, const bool postgres)
    -> drogon::Task<> {
    const auto rows = co_await execute_on(
        client, postgres
                    ? "SELECT 1 FROM pg_class c JOIN pg_namespace n ON "
                      "n.oid = c.relnamespace "
                      "WHERE n.nspname = current_schema() AND c.relkind "
                      "IN ('r', 'p', 'S', 'v', 'm', 'f') "
                      "UNION ALL SELECT 1 FROM pg_proc p JOIN pg_namespace "
                      "n "
                      "ON n.oid = p.pronamespace WHERE n.nspname = "
                      "current_schema() LIMIT 1"
                    : "SELECT 1 FROM main.sqlite_schema WHERE name NOT "
                      "GLOB 'sqlite_*' LIMIT 1");
    if (!rows.empty())
        throw std::runtime_error(
            "SQL migration baseline is missing for an existing database. "
            "Run app_server migrate restore or restore its migration files "
            "before starting the app.");
}

auto require_empty_database(DatabaseBackendPtr db) -> drogon::Task<> {
    const bool postgres =
        db->client()->type() == drogon::orm::ClientType::PostgreSQL;
    co_await db->migration_transaction(
        false, false, [postgres](const DaoTransaction& tx) {
            return check_empty_schema(tx.client(), postgres);
        });
}

drogon::Task<std::vector<std::pair<std::string, std::string>>>
bootstrap_files(const std::vector<TableSchema>& tables, bool postgres) {
    if (postgres) {
        std::string logical = "records-v1\n";
        for (const auto& table : tables)
            logical +=
                table.name + " " + table_schema_fingerprint(table) + "\n";
        co_return std::vector<std::pair<std::string, std::string>>{
            {std::string(baseline_id) + ".postgres.sql",
             detail::render_postgres_baseline(tables)},
            {"baseline.postgres.schema", std::move(logical)}};
    }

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
    std::string sqlite_baseline;
    for (const auto& row : models) {
        const auto name = row[0].as<std::string>();
        sqlite_baseline +=
            name + " " + migration_checksum(row[1].as<std::string>()) + "\n";
    }
    co_return std::vector<std::pair<std::string, std::string>>{
        {std::string(baseline_id) + ".sqlite.sql", std::move(sqlite)},
        {"baseline.sqlite.schema", std::move(sqlite_baseline)}};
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
        if (scripts.common && (scripts.sqlite || scripts.postgres))
            throw std::runtime_error(
                "cannot mix common and backend-specific SQL for " + id);
        const auto& sqlite_file =
            scripts.common ? scripts.common : scripts.sqlite;
        const auto& postgres_file =
            scripts.common ? scripts.common : scripts.postgres;
        if (!(postgres ? postgres_file : sqlite_file))
            throw std::runtime_error(
                "No " + std::string(postgres ? "PostgreSQL" : "SQLite") +
                " SQL migration variant for " + id);
        const auto sqlite_header = sqlite_file
                                       ? migration_header(sqlite_file->contents)
                                       : MigrationHeader{};
        const auto postgres_header =
            postgres_file ? migration_header(postgres_file->contents)
                          : MigrationHeader{};
        if (!sqlite_header.draft.empty() || !postgres_header.draft.empty()) {
            std::string message = "Incomplete SQL migration " + id;
            if (!sqlite_header.draft.empty())
                message += "\n  " + std::string(sqlite_file->name) + ": " +
                           sqlite_header.draft;
            if (!scripts.common && !postgres_header.draft.empty())
                message += "\n  " + std::string(postgres_file->name) + ": " +
                           postgres_header.draft;
            throw std::runtime_error(message +
                                     "\nComplete the drafts, then run "
                                     "app_server migrate to review and apply.");
        }
        auto sqlite = sqlite_file ? statements(sqlite_file->contents, false)
                                  : std::vector<std::string>{};
        auto pg = postgres_file ? statements(postgres_file->contents, true)
                                : std::vector<std::string>{};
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
        auto& artifacts = batch.policy.artifacts[id];
        for (const auto& file :
             {scripts.common, scripts.sqlite, scripts.postgres})
            if (file)
                artifacts.emplace(file->name, file->contents);
        auto checksum = detail::sql_checksum(artifacts);
        batch.migrations.push_back(
            {id,
             [script = postgres ? std::move(pg) : std::move(sqlite),
              postgres](const MigrationContext& context) {
                 const auto execute =
                     [](decltype(script) script_arg, bool postgres_arg,
                        std::reference_wrapper<const MigrationContext>
                            context_arg) static -> drogon::Task<> {
                     for (const auto& sql : script_arg) {
                         auto lowered = sql;
                         std::ranges::transform(
                             lowered, lowered.begin(), [](unsigned char c) {
                                 return static_cast<char>(std::tolower(c));
                             });
                         if (lowered.contains("_drakoforge_migration") ||
                             lowered.contains("_drakoforge_schema"))
                             throw std::runtime_error(
                                 "migration SQL references "
                                 "reserved history tables");
                         co_await context_arg.get().execute(sql);
                         if (automatic_statement(sql, postgres_arg)) {
                             constexpr auto table_start =
                                 std::string_view("ALTER TABLE \"").size();
                             const auto table_end = sql.find('"', table_start);
                             co_await context_arg.get().refresh_timestamps(
                                 sql.substr(table_start,
                                            table_end - table_start));
                         }
                     }
                 };
                 return execute(script, postgres, std::ref(context));
             },
             scripts.rebuild, std::move(checksum),
             sqlite_header.review || postgres_header.review ||
                 (!automatic && !routine_baseline) || scripts.rebuild});
    }
    const auto name =
        postgres ? "baseline.postgres.schema" : "baseline.sqlite.schema";
    const auto baseline = std::ranges::find(files, name, &MigrationFile::name);
    if (baseline == files.end())
        throw std::runtime_error("missing SQL baseline fingerprints");
    for (const auto& file : files) {
        if (file.name == "baseline.sqlite.schema" ||
            file.name == "baseline.postgres.schema") {
            if (!batch.policy.artifacts.at(std::string(baseline_id))
                     .emplace(file.name, file.contents)
                     .second)
                throw std::runtime_error("duplicate baseline fingerprint file");
        }
    }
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
generate_local_sql_migrations(std::filesystem::path directory,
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
                "migration sources differ from the built app; run migrate diff "
                "or rebuild the app");
    }
    if (files.empty()) {
        if (!target)
            throw std::runtime_error("missing SQL migration baseline");
        co_await require_empty_database(target);
        const auto generated = co_await bootstrap_files(tables, postgres);
        write_files(directory, generated);
        for (const auto& [name, contents] : generated) {
            std::println("Generated {}", (directory / name).string());
            files.push_back({name, contents});
        }
        co_return load_sql_migrations(files, postgres);
    }

    auto batch = load_sql_migrations(files, postgres);
    DatabaseBackendPtr source_database;
    if (postgres) {
        if (!target)
            throw std::runtime_error("PostgreSQL migration generation requires "
                                     "the configured database");
        // PostgreSQL-only history cannot be replayed on SQLite. Inspect its
        // accepted schema, after checking that all on-disk SQL is already
        // applied.
        const auto status =
            co_await prepare_database(target, tables, batch.migrations,
                                      MigrationMode::status, batch.policy);
        if (!status.report.issues.empty())
            throw std::runtime_error(status.report.issues.front());
        if (!status.report.pending.empty())
            co_return batch;
        source_database = target;
    } else {
        source_database = co_await open_sqlite_database(":memory:");
        auto scratch_policy = batch.policy;
        scratch_policy.scratch = true;
        co_await prepare_database(source_database, {}, batch.migrations,
                                  MigrationMode::apply,
                                  std::move(scratch_policy));
    }
    auto sql = co_await detect_changes(source_database, tables, postgres);
    if (sql.body.empty() && sql.draft_notes.empty())
        co_return batch;

    const auto next = std::stoull(batch.migrations.back().id.substr(0, 14)) + 1;
    if (next > 99999999999999ULL)
        throw std::runtime_error("SQL migration IDs exhausted");
    const auto prefix = std::format("{:014}_{}", next,
                                    sql.review || !sql.draft_notes.empty()
                                        ? "schema_changes"
                                        : "add_nullable_fields");
    const auto suffix = postgres             ? ".postgres.sql"
                        : sql.sqlite_rebuild ? ".sqlite.rebuild.sql"
                                             : ".sqlite.sql";
    const auto name = prefix + suffix;
    const auto contents = sql.header() + sql.body;
    write_files(directory, {{name, contents}});
    std::println("Generated {}", (directory / name).string());
    files.push_back({name, contents});
    co_return load_sql_migrations(files, postgres);
}

drogon::Task<>
// The calling migration awaits completion with its schema and inputs alive.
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
