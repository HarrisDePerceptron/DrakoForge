#include "migrations.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace APP_NAMESPACE {
namespace {

using detail::execute_on;
using detail::quote_identifier;

std::string identifier(std::string_view name) {
    if (name.empty() || name.find('\0') != std::string_view::npos)
        throw std::invalid_argument("invalid migration identifier");
    return quote_identifier(name);
}

std::string_view type_sql(ColumnType type, bool postgres) {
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
    throw std::invalid_argument("invalid migration column type");
}

// Find a delimiter outside SQLite strings, identifiers and nested expressions.
std::size_t delimiter(std::string_view sql, std::size_t start,
                      std::string_view marks) {
    int depth = 0;
    for (std::size_t i = start; i < sql.size(); ++i) {
        const char c = sql[i];
        if (c == '\'' || c == '"' || c == '`' || c == '[') {
            const auto close = c == '[' ? ']' : c;
            for (++i; i < sql.size(); ++i) {
                if (sql[i] != close)
                    continue;
                if (close == ']' || i + 1 == sql.size() || sql[i + 1] != close)
                    break;
                ++i;
            }
            continue;
        }
        if (depth == 0 && marks.contains(c))
            return i;
        if (c == '(')
            ++depth;
        if (c == ')')
            --depth;
    }
    return std::string_view::npos;
}

std::string make_required(const std::string& sql, const std::string& column) {
    auto next = delimiter(sql, 0, "(");
    if (next == std::string::npos)
        throw std::runtime_error("unsupported SQLite table definition");
    const auto end = delimiter(sql, next + 1, ")");
    if (end == std::string::npos ||
        sql.substr(end + 1).find_first_not_of(" \t\r\n") != std::string::npos)
        throw std::runtime_error("unsupported SQLite table options");
    auto fields = sql.substr(next + 1, end - next - 1);
    for (std::size_t start = 0; start < fields.size();) {
        next = delimiter(fields, start, ",");
        if (next == std::string::npos)
            next = fields.size();
        const auto first = fields.find_first_not_of(" \t\r\n", start);
        const auto name = quote_identifier(column);
        if (first < next && fields.compare(first, name.size(), name) == 0 &&
            first + name.size() < next &&
            std::isspace(
                static_cast<unsigned char>(fields[first + name.size()]))) {
            fields.insert(next, " NOT NULL");
            return fields;
        }
        start = next + 1;
    }
    throw std::runtime_error("cannot locate quoted SQLite column " + column);
}

void append(std::string& list, std::string_view value) {
    if (!list.empty())
        list += ", ";
    list += value;
}

}

drogon::orm::ClientType MigrationContext::driver() const {
    return tx_.client()->type();
}

std::string MigrationContext::qualified(std::string_view table) const {
    return identifier(schema_) + "." + identifier(table);
}

drogon::Task<drogon::orm::Result>
MigrationContext::execute(std::string sql,
                          std::vector<detail::QueryValue> values) const {
    const auto start = sql.find_first_not_of(" \r\n\t");
    const auto end = sql.find_first_of(" \r\n\t(", start);
    auto command =
        start == std::string::npos ? "" : sql.substr(start, end - start);
    std::ranges::transform(command, command.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    if (command != "SELECT" && command != "WITH" && command != "INSERT" &&
        command != "UPDATE" && command != "DELETE" && command != "ALTER" &&
        command != "CREATE" && command != "DROP")
        throw std::invalid_argument(
            "migration SQL must be a query or DDL statement");
    co_return co_await detail::execute_bound_on(tx_.client(), std::move(sql),
                                                std::move(values));
}

drogon::Task<> MigrationContext::ensure_nullable_column(std::string table,
                                                        std::string column,
                                                        ColumnType type) const {
    const bool postgres = this->driver() == drogon::orm::ClientType::PostgreSQL;
    const auto rows =
        postgres
            ? co_await execute_on(
                  tx_.client(),
                  "SELECT lower(format_type(a.atttypid, a.atttypmod)), "
                  "NOT a.attnotnull AND NOT a.atthasdef AND a.attidentity = '' "
                  "AND a.attgenerated = '' FROM pg_attribute a "
                  "WHERE a.attrelid = to_regclass($1) AND a.attname = $2 "
                  "AND a.attnum > 0 AND NOT a.attisdropped",
                  this->qualified(table), column)
            : co_await execute_on(
                  tx_.client(),
                  "SELECT lower(type), NOT [notnull] AND dflt_value IS NULL "
                  "AND pk = 0 AND hidden = 0 FROM pragma_table_xinfo(?) WHERE "
                  "name = ?",
                  table, column);
    const auto sql_type = type_sql(type, postgres);
    if (!rows.empty()) {
        std::string expected(sql_type);
        std::ranges::transform(expected, expected.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (rows[0][0].as<std::string>() != expected || !rows[0][1].as<bool>())
            throw std::runtime_error("incompatible prerequisite column " +
                                     table + "." + column);
        co_return;
    }
    co_await execute_on(tx_.client(), "ALTER TABLE " + this->qualified(table) +
                                          " ADD COLUMN " + identifier(column) +
                                          " " + std::string(sql_type));
}

drogon::Task<> MigrationContext::rename_column(std::string table,
                                               std::string from,
                                               std::string to) const {
    co_await execute_on(tx_.client(), "ALTER TABLE " + this->qualified(table) +
                                          " RENAME COLUMN " + identifier(from) +
                                          " TO " + identifier(to));
}

drogon::Task<> MigrationContext::set_not_null(std::string table,
                                              std::string column) const {
    if (this->driver() == drogon::orm::ClientType::PostgreSQL) {
        co_await execute_on(tx_.client(),
                            "ALTER TABLE " + this->qualified(table) +
                                " ALTER COLUMN " + identifier(column) +
                                " SET NOT NULL");
        co_return;
    }
    const auto rows = co_await execute_on(
        tx_.client(),
        "SELECT sql FROM main.sqlite_schema WHERE type = 'table' AND name = ?",
        table);
    if (rows.empty())
        throw std::runtime_error("missing table " + table);
    auto definitions = make_required(rows[0][0].as<std::string>(), column);
    co_await this->copy_sqlite_table(std::move(table), std::move(definitions),
                                     {});
}

drogon::Task<> MigrationContext::rebuild_sqlite_table(
    std::string table, std::string definitions,
    std::vector<std::pair<std::string, std::string>> projection) const {
    if (this->driver() != drogon::orm::ClientType::Sqlite3)
        throw std::invalid_argument("SQLite table rebuild requires SQLite");
    co_await this->copy_sqlite_table(std::move(table), std::move(definitions),
                                     std::move(projection));
}

drogon::Task<> MigrationContext::copy_sqlite_table(
    std::string table, std::string definitions,
    std::vector<std::pair<std::string, std::string>> projection) const {
    if (!rebuild_)
        throw std::runtime_error(
            "declare SQLite table rebuilds in the migration");
    const auto& client = tx_.client();
    const auto source =
        co_await execute_on(client,
                            "SELECT type, wr, strict FROM pragma_table_list(?) "
                            "WHERE schema = 'main'",
                            table);
    if (source.size() != 1 || source[0][0].as<std::string>() != "table" ||
        source[0][1].as<int>() != 0 || source[0][2].as<int>() != 0)
        throw std::runtime_error("expected an ordinary SQLite table: " + table);
    const auto objects = co_await execute_on(
        client,
        "SELECT sql FROM main.sqlite_schema WHERE tbl_name = ? "
        "AND type IN ('index', 'trigger') AND sql IS NOT NULL ORDER BY type, "
        "name",
        table);
    const auto original_autoindexes = co_await execute_on(
        client, "SELECT count(*) FROM pragma_index_list(?) WHERE origin = 'u'",
        table);
    const auto has_sequence = co_await execute_on(
        client,
        "SELECT 1 FROM main.sqlite_schema WHERE name = 'sqlite_sequence'");
    std::optional<std::int64_t> sequence;
    if (!has_sequence.empty()) {
        const auto previous = co_await execute_on(
            client, "SELECT seq FROM main.sqlite_sequence WHERE name = ?",
            table);
        if (!previous.empty())
            sequence = previous[0][0].as<std::int64_t>();
    }
    if (projection.empty()) {
        const auto fields =
            co_await execute_on(client,
                                "SELECT name FROM pragma_table_xinfo(?) WHERE "
                                "hidden = 0 ORDER BY cid",
                                table);
        for (const auto& row : fields) {
            auto name = row[0].as<std::string>();
            projection.emplace_back(name, identifier(name));
        }
    }
    if (projection.empty())
        throw std::runtime_error(
            "SQLite table rebuild has no column projection");
    std::string columns, values;
    for (const auto& [column, value] : projection) {
        append(columns, identifier(column));
        append(values, value);
    }
    const std::string replacement = "_drakoforge_rebuild";
    const auto temporary = this->qualified(replacement);
    const auto original = this->qualified(table);
    co_await execute_on(client,
                        "CREATE TABLE " + temporary + " (" + definitions + ")");
    const auto replacement_autoindexes = co_await execute_on(
        client, "SELECT count(*) FROM pragma_index_list(?) WHERE origin = 'u'",
        replacement);
    if (replacement_autoindexes[0][0].as<int>() <
        original_autoindexes[0][0].as<int>())
        throw std::runtime_error(
            "SQLite rebuild would lose an inline unique constraint");
    co_await execute_on(client, "INSERT INTO " + temporary + " (" + columns +
                                    ") SELECT " + values + " FROM " + original);
    const auto replacement_fields = co_await execute_on(
        client,
        "SELECT name, upper(type) FROM pragma_table_xinfo(?) ORDER BY cid",
        replacement);
    for (const auto& field : replacement_fields) {
        const auto type = field[1].as<std::string>();
        std::string storage;
        if (type == "TEXT")
            storage = "text";
        else if (type == "INTEGER")
            storage = "integer";
        else if (type == "REAL")
            storage = "real";
        else
            continue;
        const auto name = field[0].as<std::string>();
        const auto invalid = co_await execute_on(
            client,
            "SELECT 1 FROM " + temporary + " WHERE typeof(" + identifier(name) +
                ") NOT IN ('null', ?) LIMIT 1",
            storage);
        if (!invalid.empty())
            throw std::runtime_error("invalid SQLite value for " + table + "." +
                                     name);
    }
    co_await execute_on(client, "DROP TABLE " + original);
    co_await execute_on(client, "ALTER TABLE " + temporary + " RENAME TO " +
                                    identifier(table));
    for (const auto& row : objects)
        co_await execute_on(client, row[0].as<std::string>());
    if (sequence) {
        const auto current = co_await execute_on(
            client, "SELECT seq FROM main.sqlite_sequence WHERE name = ?",
            table);
        if (current.empty())
            co_await execute_on(
                client,
                "INSERT INTO main.sqlite_sequence(name, seq) VALUES (?, ?)",
                table, *sequence);
        else
            co_await execute_on(client,
                                "UPDATE main.sqlite_sequence SET seq = "
                                "max(seq, ?) WHERE name = ?",
                                *sequence, table);
    }
    const auto views = co_await execute_on(
        client, "SELECT name FROM main.sqlite_schema WHERE type = 'view'");
    for (const auto& view : views)
        co_await execute_on(client,
                            "EXPLAIN SELECT * FROM " +
                                this->qualified(view[0].as<std::string>()));
    const auto triggered_tables = co_await execute_on(
        client, "SELECT DISTINCT t.tbl_name FROM main.sqlite_schema t "
                "JOIN main.sqlite_schema m ON m.name = t.tbl_name "
                "WHERE t.type = 'trigger' AND m.type = 'table'");
    for (const auto& row : triggered_tables) {
        const auto target = row[0].as<std::string>();
        const auto qualified = this->qualified(target);
        co_await execute_on(client, "EXPLAIN INSERT INTO " + qualified +
                                        " DEFAULT VALUES");
        co_await execute_on(client, "EXPLAIN DELETE FROM " + qualified);
        const auto fields = co_await execute_on(
            client, "SELECT name FROM pragma_table_xinfo(?) WHERE hidden = 0",
            target);
        std::string assignments;
        for (const auto& field : fields) {
            const auto name = identifier(field[0].as<std::string>());
            append(assignments, name + " = " + name);
        }
        co_await execute_on(client, "EXPLAIN UPDATE " + qualified + " SET " +
                                        assignments);
    }
}

}
