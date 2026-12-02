#include "migrations.h"

#include <json/json.h>
#include <sodium.h>
#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <format>
#include <fstream>
#include <print>
#include <sstream>
#include <stdexcept>

namespace APP_NAMESPACE {
namespace {

namespace fs = std::filesystem;
using detail::execute_on;

constexpr std::string_view separator = "\n-- drakoforge:statement\n";
constexpr auto history_table = "_drakoforge_migrations";

struct Migration {
    std::string name;
    std::string sqlite;
    std::string postgres;
    SchemaSnapshot snapshot;
    std::string checksum;
};

[[noreturn]] void migration_error(const std::string& message) {
    throw std::runtime_error("Schema migrations: " + message);
}

void canonicalize(SchemaSnapshot& schema) {
    std::ranges::sort(schema, {}, &TableSchema::name);
    for (auto& table : schema) {
        if (table.name == history_table)
            migration_error("reserved table name " + table.name);
        std::ranges::sort(table.columns, {}, &DatabaseColumn::name);
        std::ranges::sort(table.composite);
    }
    if (std::ranges::adjacent_find(schema, {}, &TableSchema::name) !=
        schema.end())
        migration_error("duplicate table in schema");
}

Json::Value encode(const SchemaSnapshot& snapshot) {
    Json::Value tables(Json::arrayValue);
    for (const auto& table : snapshot) {
        Json::Value item(Json::objectValue);
        item["name"] = table.name;
        auto& columns = item["columns"] = Json::Value(Json::arrayValue);
        for (const auto& field : table.columns) {
            Json::Value column(Json::objectValue);
            column["name"] = field.name;
            column["type"] = std::string(magic_enum::enum_name(field.type));
            column["nullable"] = field.nullable;
            column["primary"] = field.primary;
            column["unique"] = field.unique;
            column["indexed"] = field.indexed;
            column["descending"] = field.index_descending;
            column["generated"] = field.generated;
            column["timestamp"] = field.timestamp;
            if (field.default_value) {
                column["default"] = std::visit(
                    [](const auto& value) -> Json::Value {
                        using T = std::decay_t<decltype(value)>;
                        if constexpr (std::same_as<T, DaoDateTime>)
                            return detail::format_dao_date_time(value);
                        else if constexpr (std::same_as<T, std::int64_t>)
                            return Json::Int64(value);
                        else
                            return value;
                    },
                    *field.default_value);
            }
            if (field.foreign_key) {
                column["references"]["table"] = field.foreign_key->table;
                column["references"]["column"] = field.foreign_key->column;
            }
            if (!field.enum_labels.empty()) {
                for (const auto& label : field.enum_labels)
                    column["enum"].append(label);
            }
            columns.append(std::move(column));
        }
        auto& composite = item["composite_unique"] =
            Json::Value(Json::arrayValue);
        for (const auto& fields : table.composite) {
            Json::Value keys(Json::arrayValue);
            for (const auto& key : fields)
                keys.append(key);
            composite.append(std::move(keys));
        }
        tables.append(std::move(item));
    }
    return tables;
}

SchemaSnapshot decode(const std::string& text) {
    Json::CharReaderBuilder parser;
    parser["rejectDupKeys"] = true;
    parser["failIfExtra"] = true;
    Json::Value tables;
    std::string errors;
    std::istringstream input(text);
    if (!Json::parseFromStream(parser, input, &tables, &errors) ||
        !tables.isArray())
        migration_error("invalid schema snapshot: " + errors);
    SchemaSnapshot result;
    for (const auto& item : tables) {
        TableSchema table{item["name"].asString(), {}, {}};
        for (const auto& column : item["columns"]) {
            const auto type =
                magic_enum::enum_cast<ColumnType>(column["type"].asString());
            if (!type)
                migration_error("unknown column type in " + table.name);
            DatabaseColumn field{column["name"].asString(),
                                 *type,
                                 column["nullable"].asBool(),
                                 column["primary"].asBool(),
                                 column["unique"].asBool(),
                                 column["indexed"].asBool(),
                                 {}};
            field.index_descending = column["descending"].asBool();
            field.generated = column["generated"].asBool();
            field.timestamp = column["timestamp"].asBool();
            if (const auto& value = column["default"]; !value.isNull()) {
                switch (*type) {
                case ColumnType::text:
                    field.default_value = value.asString();
                    break;
                case ColumnType::integer:
                    field.default_value = std::int64_t(value.asInt64());
                    break;
                case ColumnType::boolean:
                    field.default_value = value.asBool();
                    break;
                case ColumnType::real:
                    field.default_value = value.asDouble();
                    break;
                case ColumnType::datetime:
                    field.default_value =
                        detail::parse_dao_date_time(value.asString());
                    break;
                }
            }
            if (const auto& target = column["references"]; !target.isNull()) {
                field.foreign_key = ForeignKey{target["table"].asString(),
                                               target["column"].asString()};
            }
            for (const auto& label : column["enum"])
                field.enum_labels.push_back(label.asString());
            table.columns.push_back(std::move(field));
        }
        for (const auto& key : item["composite_unique"]) {
            std::vector<std::string> fields;
            for (const auto& field : key)
                fields.push_back(field.asString());
            table.composite.push_back(std::move(fields));
        }
        result.push_back(std::move(table));
    }
    if (encode(result) != tables)
        migration_error("schema snapshot has invalid or missing fields");
    canonicalize(result);
    return result;
}

std::string read_file(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file)
        migration_error("cannot read " + path.string());
    std::ostringstream out;
    out << file.rdbuf();
    if (file.bad())
        migration_error("cannot read " + path.string());
    return out.str();
}

void write_file(const fs::path& path, std::string_view content) {
    std::ofstream file(path, std::ios::binary);
    file << content;
    file.close();
    if (!file)
        migration_error("cannot write " + path.string());
}

std::string checksum(std::initializer_list<std::string_view> files) {
    crypto_hash_sha256_state state;
    crypto_hash_sha256_init(&state);
    for (const auto file : files) {
        const auto size = std::to_string(file.size()) + ":";
        crypto_hash_sha256_update(
            &state, reinterpret_cast<const unsigned char*>(size.data()),
            size.size());
        crypto_hash_sha256_update(
            &state, reinterpret_cast<const unsigned char*>(file.data()),
            file.size());
    }
    unsigned char bytes[crypto_hash_sha256_BYTES];
    crypto_hash_sha256_final(&state, bytes);
    char hex[2 * sizeof(bytes) + 1];
    sodium_bin2hex(hex, sizeof(hex), bytes, sizeof(bytes));
    return hex;
}

bool valid_name(std::string_view name) {
    const auto lower = [](char c) { return c >= 'a' && c <= 'z'; };
    return !name.empty() && lower(name.front()) &&
           std::ranges::all_of(name, [&](char c) {
               return lower(c) || (c >= '0' && c <= '9') || c == '_';
           });
}

std::vector<Migration> load_migrations(const fs::path& directory) {
    std::vector<fs::path> paths;
    if (fs::exists(directory)) {
        for (const auto& entry : fs::directory_iterator(directory)) {
            if (!entry.path().filename().string().starts_with("."))
                paths.push_back(entry.path());
        }
    }
    std::ranges::sort(paths);
    std::vector<Migration> migrations;
    for (const auto& path : paths) {
        auto name = path.filename().string();
        const auto prefix = std::format("{:04}_", migrations.size() + 1);
        if (migrations.size() == 9999 || !name.starts_with(prefix) ||
            !valid_name(std::string_view(name).substr(prefix.size())) ||
            !fs::is_directory(path))
            migration_error("invalid, duplicate, or out-of-order migration " +
                            name);
        auto sqlite = read_file(path / "sqlite.sql");
        auto postgres = read_file(path / "postgres.sql");
        const auto snapshot = read_file(path / "schema.json");
        auto hash = checksum({sqlite, postgres, snapshot});
        migrations.push_back({std::move(name), std::move(sqlite),
                              std::move(postgres), decode(snapshot),
                              std::move(hash)});
    }
    if (!migrations.empty() && migrations.front().name != "0001_initial")
        migration_error("first migration must be 0001_initial");
    return migrations;
}

std::string differences(const SchemaSnapshot& before,
                        const SchemaSnapshot& after) {
    std::string result;
    for (const auto& table : before) {
        const auto target =
            std::ranges::find(after, table.name, &TableSchema::name);
        if (target == after.end()) {
            result += "\n  remove " + table.name;
            continue;
        }
        for (const auto& column : table.columns) {
            const auto field = std::ranges::find(target->columns, column.name,
                                                 &DatabaseColumn::name);
            if (field == target->columns.end())
                result += "\n  remove " + table.name + "." + column.name;
            else if (*field != column)
                result += "\n  change " + table.name + "." + column.name;
        }
        if (table.composite != target->composite)
            result += "\n  change composite uniqueness on " + table.name;
    }
    for (const auto& table : after) {
        const auto source =
            std::ranges::find(before, table.name, &TableSchema::name);
        if (source == before.end()) {
            result += "\n  add " + table.name;
            continue;
        }
        for (const auto& column : table.columns)
            if (std::ranges::find(source->columns, column.name,
                                  &DatabaseColumn::name) ==
                source->columns.end())
                result += "\n  add " + table.name + "." + column.name;
    }
    return result;
}

void require_current(const std::vector<Migration>& migrations,
                     SchemaSnapshot expected) {
    canonicalize(expected);
    if (migrations.empty())
        migration_error("missing 0001_initial");
    if (migrations.back().snapshot != expected)
        migration_error("latest snapshot differs from compiled records" +
                        differences(migrations.back().snapshot, expected));
}

using Statements = std::vector<std::string>;

void append(Statements& target, Statements extra) {
    target.insert(target.end(), std::make_move_iterator(extra.begin()),
                  std::make_move_iterator(extra.end()));
}

std::string script(const Statements& statements) {
    std::string result;
    for (const auto& statement : statements) {
        if (!result.empty())
            result += separator;
        result += statement + ";";
    }
    return result + "\n";
}

bool ordinary_addition(const DatabaseColumn& column) {
    return column.nullable && !column.primary && !column.unique &&
           !column.indexed && !column.default_value && !column.foreign_key &&
           !column.generated && !column.timestamp && column.enum_labels.empty();
}

std::pair<Statements, Statements> generate_sql(const SchemaSnapshot& before,
                                               const SchemaSnapshot& after) {
    Statements sqlite, postgres;
    auto unsupported = [&] {
        migration_error("manual migration required; rerun with --manual" +
                        differences(before, after));
    };
    for (const auto& table : before)
        if (std::ranges::find(after, table.name, &TableSchema::name) ==
            after.end())
            unsupported();

    std::vector<const TableSchema*> new_tables;
    for (const auto& table : after) {
        const auto old =
            std::ranges::find(before, table.name, &TableSchema::name);
        if (old == before.end()) {
            new_tables.push_back(&table);
            continue;
        }
        for (const auto& column : old->columns) {
            const auto field = std::ranges::find(table.columns, column.name,
                                                 &DatabaseColumn::name);
            if (field == table.columns.end() || *field != column)
                unsupported();
        }
        if (old->composite != table.composite)
            unsupported();
        for (const auto& column : table.columns) {
            if (std::ranges::find(old->columns, column.name,
                                  &DatabaseColumn::name) != old->columns.end())
                continue;
            if (!ordinary_addition(column))
                unsupported();
            sqlite.push_back(detail::sqlite_add_column(table.name, column));
            postgres.push_back(detail::postgres_add_column(table.name, column));
        }
        if (table.columns.size() != old->columns.size()) {
            append(sqlite, detail::sqlite_schema_sql(table, false));
            append(postgres, detail::postgres_schema_sql(table, false));
        }
    }

    while (!new_tables.empty()) {
        const auto ready =
            std::ranges::find_if(new_tables, [&](const TableSchema* table) {
                return std::ranges::none_of(
                    table->columns, [&](const auto& column) {
                        return column.foreign_key &&
                               column.foreign_key->table != table->name &&
                               std::ranges::any_of(
                                   new_tables, [&](const TableSchema* parent) {
                                       return parent->name ==
                                              column.foreign_key->table;
                                   });
                    });
            });
        if (ready == new_tables.end())
            migration_error(
                "new tables have cyclic foreign keys; use --manual");
        append(sqlite, detail::sqlite_schema_sql(**ready, true));
        append(postgres, detail::postgres_schema_sql(**ready, true));
        new_tables.erase(ready);
    }
    return {std::move(sqlite), std::move(postgres)};
}

bool word_char(char character) {
    return (character >= 'a' && character <= 'z') ||
           (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '_';
}

Statements parse_script(std::string_view sql, bool postgres) {
    Statements statements;
    std::size_t start = std::string_view::npos;
    auto emit = [&](std::size_t end) {
        if (start == std::string_view::npos)
            return;
        const auto statement = sql.substr(start, end - start);
        auto length = statement.find_first_not_of(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz");
        auto keyword = std::string(statement.substr(0, length));
        for (auto& character : keyword)
            character = static_cast<char>(
                std::toupper(static_cast<unsigned char>(character)));
        constexpr std::string_view allowed[] = {
            "ALTER", "CREATE", "DROP",    "INSERT", "UPDATE", "DELETE",
            "WITH",  "SELECT", "COMMENT", "DO",     "MERGE",  "REINDEX"};
        if (std::ranges::find(allowed, keyword) == std::end(allowed))
            migration_error("unsupported migration statement " + keyword);
        statements.emplace_back(statement);
        start = std::string_view::npos;
    };
    if (sql.contains('\0'))
        migration_error("SQL script contains NUL");
    std::size_t i = 0;
    while (i < sql.size()) {
        const auto character = sql[i];
        if (sql.substr(i).starts_with("--")) {
            i = sql.find('\n', i);
            if (i == std::string_view::npos)
                break;
            continue;
        }
        if (sql.substr(i).starts_with("/*")) {
            i += 2;
            std::size_t depth = 1;
            while (i < sql.size() && depth) {
                if (sql.substr(i).starts_with("*/")) {
                    --depth;
                    i += 2;
                } else if (postgres && sql.substr(i).starts_with("/*")) {
                    ++depth;
                    i += 2;
                } else {
                    ++i;
                }
            }
            if (depth)
                migration_error("unterminated SQL comment");
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(character))) {
            ++i;
            continue;
        }
        if (character == ';') {
            if (postgres || start == std::string_view::npos ||
                sqlite3_complete(
                    std::string(sql.substr(start, i + 1 - start)).c_str()))
                emit(i + 1);
            ++i;
            continue;
        }
        if (start == std::string_view::npos)
            start = i;
        if (character == '\'' || character == '"' ||
            (!postgres && (character == '`' || character == '['))) {
            const auto close = character == '[' ? ']' : character;
            const bool escape = postgres && character == '\'' && i > 0 &&
                                (sql[i - 1] == 'E' || sql[i - 1] == 'e') &&
                                (i == 1 || !word_char(sql[i - 2]));
            bool closed = false;
            while (++i < sql.size()) {
                if (escape && sql[i] == '\\') {
                    ++i;
                } else if (sql[i] == close) {
                    if (close != ']' && i + 1 < sql.size() &&
                        sql[i + 1] == close) {
                        ++i;
                    } else {
                        ++i;
                        closed = true;
                        break;
                    }
                }
            }
            if (!closed)
                migration_error("unterminated SQL quote");
            continue;
        }
        if (postgres && character == '$' &&
            (i == 0 || (!word_char(sql[i - 1]) && sql[i - 1] != '$'))) {
            auto end = i + 1;
            while (end < sql.size() && word_char(sql[end]))
                ++end;
            if (end < sql.size() && sql[end] == '$') {
                const auto tag = sql.substr(i, end + 1 - i);
                const auto closing = sql.find(tag, end + 1);
                if (closing == std::string_view::npos)
                    migration_error("unterminated PostgreSQL dollar quote");
                i = closing + tag.size();
                continue;
            }
        }
        ++i;
    }
    if (start != std::string_view::npos) {
        if (!postgres &&
            !sqlite3_complete((std::string(sql.substr(start)) + "\n;").c_str()))
            migration_error("incomplete SQLite statement");
        emit(sql.size());
    }
    if (statements.empty())
        migration_error(
            "migration script is empty; use SELECT 1 for an intentional no-op");
    return statements;
}

bool is_postgres(const DaoTransaction& tx) {
    return tx.client()->type() == drogon::orm::ClientType::PostgreSQL;
}

drogon::Task<bool> table_exists(const DaoTransaction& tx, std::string name) {
    if (is_postgres(tx)) {
        const auto result = co_await execute_on(
            tx.client(),
            "SELECT EXISTS(SELECT 1 FROM pg_class c "
            "JOIN pg_namespace n ON n.oid = c.relnamespace "
            "WHERE n.nspname = current_schema() AND c.relname = $1)",
            std::move(name));
        co_return result[0][0].as<bool>();
    }
    const auto result = co_await execute_on(
        tx.client(),
        "SELECT 1 FROM sqlite_schema WHERE name = ? COLLATE NOCASE "
        "AND type IN ('table', 'view')",
        std::move(name));
    co_return !result.empty();
}

drogon::Task<std::size_t>
applied_count(const DaoTransaction& tx,
              const std::vector<Migration>& migrations) {
    if (!co_await table_exists(tx, history_table))
        co_return 0;
    const auto rows = co_await execute_on(
        tx.client(), "SELECT version, name, checksum FROM "
                     "_drakoforge_migrations ORDER BY version");
    if (rows.size() > migrations.size())
        migration_error("database is ahead of this release");
    for (std::size_t index = 0; index < rows.size(); ++index) {
        if (rows[index][0].as<std::int64_t>() !=
                static_cast<std::int64_t>(index + 1) ||
            rows[index][1].as<std::string>() != migrations[index].name ||
            rows[index][2].as<std::string>() != migrations[index].checksum)
            migration_error("history mismatch at " + migrations[index].name);
    }
    co_return rows.size();
}

drogon::Task<> lock_migrations(const DaoTransaction& tx) {
    // SQLite's write transaction begins with BEGIN IMMEDIATE.
    if (is_postgres(tx)) {
        co_await execute_on(tx.client(),
                            "SET TRANSACTION ISOLATION LEVEL READ COMMITTED");
        co_await execute_on(
            tx.client(), "SELECT pg_advisory_xact_lock(hashtextextended("
                         "'drakoforge:migrations:' || current_schema(), 0))");
        co_await execute_on(tx.client(),
                            "SET LOCAL standard_conforming_strings = on");
    }
}

drogon::Task<> record_migration(const DaoTransaction& tx, std::size_t index,
                                const Migration& migration) {
    const auto& backend = tx.backend();
    co_await execute_on(
        tx.client(), "CREATE TABLE IF NOT EXISTS _drakoforge_migrations ("
                     "version BIGINT PRIMARY KEY NOT NULL, name TEXT NOT NULL, "
                     "checksum TEXT NOT NULL, applied_at TEXT NOT NULL)");
    co_await execute_on(tx.client(),
                        "INSERT INTO _drakoforge_migrations (version, name, "
                        "checksum, applied_at) VALUES (" +
                            backend.parameter(1) + ", " + backend.parameter(2) +
                            ", " + backend.parameter(3) + ", " +
                            std::string(backend.current_timestamp_sql()) + ")",
                        static_cast<std::int64_t>(index + 1), migration.name,
                        migration.checksum);
}

drogon::Task<> validate_snapshot(const DaoTransaction& tx,
                                 const SchemaSnapshot& current,
                                 const SchemaSnapshot& previous) {
    for (const auto& table : current)
        co_await tx.backend().validate_table(tx, table);
    for (const auto& table : previous)
        if (std::ranges::find(current, table.name, &TableSchema::name) ==
                current.end() &&
            co_await table_exists(tx, table.name))
            migration_error("removed table still exists: " + table.name);
}

} // namespace

void check_migrations(const std::filesystem::path& directory,
                      SchemaSnapshot expected) {
    const auto migrations = load_migrations(directory);
    require_current(migrations, std::move(expected));
    for (const auto& migration : migrations) {
        parse_script(migration.sqlite, false);
        parse_script(migration.postgres, true);
    }
}

std::optional<std::filesystem::path>
generate_migration(const std::filesystem::path& directory, std::string name,
                   SchemaSnapshot expected, bool manual) {
    if (!valid_name(name))
        migration_error("migration name must be lowercase snake_case");
    const auto migrations = load_migrations(directory);
    if (migrations.empty() && name != "initial")
        migration_error("first migration must be named initial");
    if (migrations.size() == 9999)
        migration_error("migration number exceeds 9999");
    for (const auto& migration : migrations) {
        parse_script(migration.sqlite, false);
        parse_script(migration.postgres, true);
    }
    canonicalize(expected);
    const SchemaSnapshot empty;
    const auto& before =
        migrations.empty() ? empty : migrations.back().snapshot;
    if (before == expected && !manual)
        return std::nullopt;

    constexpr auto draft =
        "-- Replace this comment with reviewed SQL before applying.\n";
    std::string sqlite = draft;
    std::string postgres = draft;
    if (!manual) {
        const auto [sqlite_statements, postgres_statements] =
            generate_sql(before, expected);
        sqlite = script(sqlite_statements);
        postgres = script(postgres_statements);
    }
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "  ";
    const auto snapshot = Json::writeString(writer, encode(expected)) + "\n";
    const auto target =
        directory / std::format("{:04}_{}", migrations.size() + 1, name);
    const auto staging =
        directory / (std::format(".{:04}", migrations.size() + 1) + ".tmp");
    fs::create_directories(directory);
    if (!fs::create_directory(staging))
        migration_error("another generation is using " + staging.string());
    try {
        if (load_migrations(directory).size() != migrations.size())
            migration_error("another migration was generated; rerun generate");
        write_file(staging / "sqlite.sql", sqlite);
        write_file(staging / "postgres.sql", postgres);
        write_file(staging / "schema.json", snapshot);
        fs::rename(staging, target);
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(staging, ignored);
        throw;
    }
    return target;
}

drogon::Task<std::vector<std::string>>
run_migrations(const DatabaseBackendPtr& database,
               const std::filesystem::path& directory, SchemaSnapshot expected,
               MigrationAction action) {
    const auto migrations = load_migrations(directory);
    require_current(migrations, std::move(expected));
    std::vector<std::string> messages;
    if (action == MigrationAction::status ||
        action == MigrationAction::verify) {
        co_await database->read_transaction(
            [&](DaoTransaction& tx) -> drogon::Task<> {
                const auto applied = co_await applied_count(tx, migrations);
                if (action == MigrationAction::verify &&
                    applied != migrations.size())
                    migration_error("pending " + migrations[applied].name +
                                    "; run drakoforge schema apply");
                for (std::size_t i = 0; i < migrations.size(); ++i)
                    messages.push_back(migrations[i].name +
                                       (i < applied ? " applied" : " pending"));
            });
        co_return messages;
    }

    std::vector<std::pair<Statements, Statements>> scripts;
    for (const auto& migration : migrations)
        scripts.emplace_back(parse_script(migration.sqlite, false),
                             parse_script(migration.postgres, true));

    if (action == MigrationAction::baseline) {
        co_await database->transaction([&](DaoTransaction& tx)
                                           -> drogon::Task<> {
            co_await lock_migrations(tx);
            if (co_await table_exists(tx, history_table))
                migration_error(
                    "baseline requires a database without migration history");
            co_await validate_snapshot(tx, migrations.front().snapshot, {});
            co_await record_migration(tx, 0, migrations.front());
        });
        co_return std::vector<std::string>{migrations.front().name +
                                           " baselined"};
    }

    for (std::size_t i = 0; i < migrations.size(); ++i) {
        bool changed = false;
        try {
            co_await database->transaction(
                [&](DaoTransaction& tx) -> drogon::Task<> {
                    co_await lock_migrations(tx);
                    const auto applied = co_await applied_count(tx, migrations);
                    if (i < applied)
                        co_return;
                    if (i == 0) {
                        for (const auto& table : migrations.front().snapshot)
                            if (co_await table_exists(tx, table.name))
                                migration_error(
                                    "existing managed tables have no history; "
                                    "run drakoforge schema baseline");
                    }
                    const auto& [sqlite, postgres] = scripts[i];
                    for (const auto& statement :
                         is_postgres(tx) ? postgres : sqlite)
                        co_await execute_on(tx.client(), statement);
                    const SchemaSnapshot empty;
                    co_await validate_snapshot(tx, migrations[i].snapshot,
                                               i ? migrations[i - 1].snapshot
                                                 : empty);
                    if (co_await applied_count(tx, migrations) != i)
                        migration_error(
                            "migration SQL changed migration history");
                    co_await record_migration(tx, i, migrations[i]);
                    changed = true;
                });
        } catch (const std::exception& error) {
            migration_error(migrations[i].name + ": " + error.what());
        }
        if (changed)
            messages.push_back(migrations[i].name + " applied");
    }
    co_return messages;
}

}
