#include "migrations.h"

#include <algorithm>
#include <format>
#include <map>
#include <stdexcept>

namespace APP_NAMESPACE {
namespace {

using detail::execute_on;
using detail::quote_identifier;
using detail::SchemaMode;

constexpr std::string_view history_name = "_drakoforge_migrations";
constexpr std::string_view schema_name = "_drakoforge_schema";
constexpr std::string_view changes_name = "_drakoforge_schema_changes";

void append(std::string& output, std::string_view value) {
    output += std::to_string(value.size());
    output += ':';
    output += value;
}

std::string describe(const TableSchema& table) {
    std::string result;
    append(result, table.name);
    std::vector<const DatabaseColumn*> columns;
    for (const auto& column : table.columns)
        columns.push_back(&column);
    std::ranges::sort(columns, {}, &DatabaseColumn::name);
    for (const auto* column : columns) {
        append(result, column->name);
        append(result,
               std::format("{}{}{}{}{}{}{}{}", static_cast<int>(column->type),
                           column->nullable, column->primary, column->unique,
                           column->indexed, column->generated,
                           column->timestamp, column->index_descending));
        if (column->default_value) {
            append(result, std::to_string(column->default_value->index()));
            append(result,
                   std::visit(
                       [](const auto& value) -> std::string {
                           using Value = std::remove_cvref_t<decltype(value)>;
                           if constexpr (std::same_as<Value, DaoDateTime>)
                               return detail::format_dao_date_time(value);
                           else if constexpr (std::same_as<Value, double>)
                               return std::format("{:.17g}", value);
                           else
                               return std::format("{}", value);
                       },
                       *column->default_value));
        } else {
            append(result, "");
        }
        append(result, column->foreign_key ? column->foreign_key->table : "");
        append(result, column->foreign_key ? column->foreign_key->column : "");
        append(result, std::to_string(column->enum_labels.size()));
        for (const auto label : column->enum_labels)
            append(result, label);
    }
    append(result, "");
    auto composite = table.composite;
    std::ranges::sort(composite);
    for (const auto& group : composite) {
        append(result, std::to_string(group.size()));
        for (const auto& column : group)
            append(result, column);
    }
    return result;
}

// The first pass reads history with foreign keys enabled. Only a batch with
// a pending rebuild needs SQLite's different connection settings.
struct RetrySqliteTransaction {
    bool rebuild;
};

struct AcceptedTable {
    std::string desired;
    std::string actual;
};

}

void PreparedDatabase::require_table(const TableSchema& table) const {
    const auto found = std::ranges::find(tables_, table.name,
                                         &decltype(tables_)::value_type::first);
    if (found == tables_.end() || found->second != describe(table))
        throw std::invalid_argument("DAO schema was not prepared: " +
                                    table.name);
}

class SchemaRunner {
  public:
    SchemaRunner(DatabaseBackendPtr database, std::vector<TableSchema> tables,
                 std::span<const Migration> migrations, MigrationMode mode)
        : database_(std::move(database)), tables_(std::move(tables)),
          migrations_(migrations), mode_(mode) {}

    drogon::Task<MigrationResult> run() {
        if (!database_ || tables_.empty())
            throw std::invalid_argument(
                "schema preparation requires a database and managed tables");
        for (const auto& table : tables_) {
            if (table.name.empty() || table.name.contains('\0') ||
                std::string_view(table.name).starts_with("_drakoforge_") ||
                !registered_.try_emplace(table.name, describe(table)).second)
                throw std::invalid_argument(
                    "invalid or duplicate managed table: " + table.name);
        }
        std::string_view previous;
        for (const auto& migration : migrations_) {
            if (migration.id.empty() || migration.id.contains('\0') ||
                !migration.apply || migration.id <= previous)
                throw std::invalid_argument(
                    "migration IDs must be unique and ordered: " +
                    migration.id);
            previous = migration.id;
        }
        const bool write = mode_ == MigrationMode::apply;
        bool rebuild = false;
        for (;;) {
            try {
                co_await database_->migration_transaction(
                    write, rebuild, [&](DaoTransaction& tx) -> drogon::Task<> {
                        const auto& client = tx.client();
                        postgres_ = client->type() ==
                                    drogon::orm::ClientType::PostgreSQL;
                        if (postgres_) {
                            const auto rows = co_await execute_on(
                                client, "SELECT current_schema()");
                            schema_ = rows[0][0].as<std::string>();
                        }
                        co_await this->prepare(tx, rebuild);
                    });
                break;
            } catch (const RetrySqliteTransaction& retry) {
                rebuild = retry.rebuild;
            }
        }
        MigrationResult result{std::nullopt, std::move(report_)};
        if (mode_ == MigrationMode::validate && !result.report.current()) {
            const auto& messages = result.report.issues.empty()
                                       ? result.report.changes
                                       : result.report.issues;
            throw std::runtime_error("Database needs attention (" +
                                     messages.front() +
                                     "); run app_server migrate status");
        }
        if (mode_ != MigrationMode::status) {
            std::vector<std::pair<std::string, std::string>> tables(
                registered_.begin(), registered_.end());
            result.database = PreparedDatabase(database_, std::move(tables));
        }
        co_return result;
    }

  private:
    std::string qualified(std::string_view object) const {
        return quote_identifier(schema_) + "." + quote_identifier(object);
    }

    std::string parameter(std::size_t index) const {
        return database_->parameter(index);
    }

    drogon::Task<bool> exists(const DaoTransaction& tx,
                              std::string_view name) const {
        const auto& client = tx.client();
        if (postgres_) {
            const auto rows = co_await execute_on(
                client, "SELECT to_regclass($1) IS NOT NULL",
                this->qualified(name));
            co_return rows[0][0].as<bool>();
        }
        const auto rows = co_await execute_on(
            client,
            "SELECT 1 FROM main.sqlite_schema WHERE name = ? COLLATE NOCASE "
            "AND type IN ('table', 'view')",
            std::string(name));
        co_return !rows.empty();
    }

    drogon::Task<std::string> snapshot(const DaoTransaction& tx,
                                       std::string_view table) const {
        const auto& client = tx.client();
        if (!co_await this->exists(tx, table))
            co_return "";
        const auto rows =
            postgres_
                ? co_await execute_on(
                      client,
                      "WITH relation AS (SELECT to_regclass($1) AS oid) "
                      "SELECT 'table', c.relkind::text || "
                      "c.relpersistence::text "
                      "FROM pg_class c, relation r WHERE c.oid = r.oid "
                      "UNION ALL SELECT 'column:' || a.attname, "
                      "jsonb_build_array(format_type(a.atttypid, a.atttypmod), "
                      "a.attnotnull, a.attidentity, a.attgenerated, "
                      "a.attcollation, "
                      "pg_get_expr(d.adbin,d.adrelid))::text "
                      "FROM pg_attribute a JOIN relation r ON a.attrelid = "
                      "r.oid "
                      "LEFT JOIN pg_attrdef d ON d.adrelid = a.attrelid AND "
                      "d.adnum = a.attnum "
                      "WHERE a.attnum > 0 AND NOT a.attisdropped "
                      "UNION ALL SELECT 'constraint:' || c.conname, "
                      "jsonb_build_array(pg_get_constraintdef(c.oid), "
                      "c.convalidated, "
                      "c.condeferrable, c.condeferred)::text "
                      "FROM pg_constraint c, relation r WHERE c.conrelid = "
                      "r.oid "
                      "UNION ALL SELECT 'index:' || c.relname, "
                      "jsonb_build_array(pg_get_indexdef(c.oid), i.indisvalid, "
                      "i.indisready, "
                      "i.indimmediate)::text FROM pg_index i "
                      "JOIN pg_class c ON c.oid = i.indexrelid "
                      "JOIN relation r ON i.indrelid = r.oid "
                      "UNION ALL SELECT 'trigger:' || t.tgname, "
                      "jsonb_build_array(pg_get_triggerdef(t.oid), "
                      "t.tgenabled, "
                      "pg_get_functiondef(t.tgfoid))::text FROM pg_trigger t, "
                      "relation r "
                      "WHERE t.tgrelid = r.oid AND NOT t.tgisinternal ORDER BY "
                      "1, 2",
                      this->qualified(table))
                : co_await execute_on(
                      client,
                      "SELECT type || ':' || name, coalesce(sql, '') FROM "
                      "main.sqlite_schema "
                      "WHERE tbl_name = ? ORDER BY 1, 2",
                      std::string(table));
        std::string result;
        for (const auto& row : rows) {
            append(result, row[0].as<std::string>());
            append(result, row[1].as<std::string>());
        }
        co_return result;
    }

    drogon::Task<> create_metadata(const DaoTransaction& tx) const {
        const auto& client = tx.client();
        const auto now = std::string(database_->current_timestamp_sql());
        co_await execute_on(
            client,
            "CREATE TABLE " + this->qualified(history_name) +
                " (id TEXT PRIMARY KEY NOT NULL, disposition TEXT NOT NULL, "
                "recorded_at TEXT NOT NULL DEFAULT (" +
                now + "))");
        co_await execute_on(client,
                            "CREATE TABLE " + this->qualified(schema_name) +
                                " (table_name TEXT PRIMARY KEY NOT NULL, "
                                "desired TEXT NOT NULL, actual TEXT NOT NULL, "
                                "revision TEXT NOT NULL)");
        co_await execute_on(
            client, "CREATE TABLE " + this->qualified(changes_name) +
                        " (table_name TEXT NOT NULL, detail TEXT NOT NULL, "
                        "recorded_at TEXT NOT NULL DEFAULT (" +
                        now + "))");
    }

    void issue(std::string text) {
        if (mode_ == MigrationMode::apply)
            throw std::runtime_error(std::move(text));
        report_.issues.push_back(std::move(text));
    }

    drogon::Task<> prepare(const DaoTransaction& tx, bool sqlite_rebuild) {
        const auto& client = tx.client();
        const bool history = co_await this->exists(tx, history_name);
        const bool accepted = co_await this->exists(tx, schema_name);
        const bool changes = co_await this->exists(tx, changes_name);
        if (history != accepted || history != changes) {
            this->issue("incomplete migration metadata");
            co_return;
        }
        std::size_t applied = 0;
        std::map<std::string, AcceptedTable> previous;
        if (history) {
            const auto rows = co_await execute_on(
                client, "SELECT id, disposition FROM " +
                            this->qualified(history_name) +
                            (postgres_ ? " ORDER BY id COLLATE \"C\""
                                       : " ORDER BY id COLLATE BINARY"));
            for (const auto& row : rows) {
                const auto id = row[0].as<std::string>();
                const auto disposition = row[1].as<std::string>();
                if (applied == migrations_.size() ||
                    migrations_[applied].id != id ||
                    (disposition != "applied" && disposition != "baseline")) {
                    this->issue("unknown or out-of-order migration: " + id);
                    co_return;
                }
                ++applied;
            }
            const auto recorded = co_await execute_on(
                client, "SELECT table_name, desired, actual, revision FROM " +
                            this->qualified(schema_name));
            const auto recorded_revision =
                applied == 0 ? std::string() : migrations_[applied - 1].id;
            for (const auto& row : recorded) {
                if (row[3].as<std::string>() != recorded_revision) {
                    this->issue("migration history disagrees with the accepted "
                                "schema revision");
                    co_return;
                }
                previous.emplace(row[0].as<std::string>(),
                                 AcceptedTable{row[1].as<std::string>(),
                                               row[2].as<std::string>()});
            }
            if (previous.empty()) {
                this->issue("migration metadata has no managed schema");
                co_return;
            }
            for (const auto& [table, saved] : previous) {
                if (postgres_ && co_await this->exists(tx, table))
                    co_await execute_on(client, "LOCK TABLE " +
                                                    this->qualified(table) +
                                                    " IN ACCESS SHARE MODE");
                if (co_await this->snapshot(tx, table) != saved.actual)
                    this->issue("unexpected database schema drift for " +
                                table);
            }
            for (const auto& table : tables_) {
                if (!previous.contains(table.name) &&
                    co_await this->exists(tx, table.name))
                    this->issue("new managed table already exists: " +
                                table.name);
            }
        }
        if (!report_.issues.empty())
            co_return;

        bool fresh = !history;
        if (!history) {
            for (const auto& table : tables_) {
                if (co_await this->exists(tx, table.name))
                    fresh = false;
            }
            if (!fresh && !migrations_.empty()) {
                this->issue(
                    "existing database requires the initial migration baseline "
                    "before running explicit upgrades");
                co_return;
            }
        }

        if (mode_ != MigrationMode::apply) {
            if (!history)
                report_.changes.emplace_back(
                    "establish the managed schema baseline");
            for (auto i = applied; i < migrations_.size(); ++i)
                report_.changes.push_back("pending migration " +
                                          migrations_[i].id);
            for (const auto& [name, saved] : previous) {
                if (!registered_.contains(name))
                    report_.changes.push_back(
                        "managed table removed from records: " + name);
            }
            for (const auto& table : tables_) {
                const auto old = previous.find(table.name);
                const bool pending =
                    old == previous.end() ||
                    old->second.desired != registered_.at(table.name);
                try {
                    co_await database_->reconcile_table(tx, table,
                                                        SchemaMode::validate);
                    if (pending)
                        report_.changes.push_back("record schema differs for " +
                                                  table.name);
                } catch (const std::exception& error) {
                    if (pending)
                        report_.changes.push_back(error.what());
                    else
                        this->issue(error.what());
                }
            }
            co_return;
        }

        const bool rebuild = !postgres_ && !fresh &&
                             std::ranges::any_of(migrations_.subspan(applied),
                                                 &Migration::rebuild_sqlite);
        if (rebuild != sqlite_rebuild)
            throw RetrySqliteTransaction{rebuild};
        if (!history)
            co_await this->create_metadata(tx);
        if (rebuild) {
            const auto actions = co_await execute_on(
                client,
                "SELECT m.name FROM main.sqlite_schema m "
                "JOIN pragma_foreign_key_list(m.name) f WHERE m.type = 'table' "
                "AND (f.on_update NOT IN ('NO ACTION','RESTRICT') "
                "OR f.on_delete NOT IN ('NO ACTION','RESTRICT')) LIMIT 1");
            if (!actions.empty())
                this->issue(
                    "SQLite rebuild would disable foreign key actions on " +
                    actions[0][0].as<std::string>());
        }
        for (auto i = applied; i < migrations_.size(); ++i) {
            const auto& migration = migrations_[i];
            if (!fresh) {
                MigrationContext context(tx, schema_, migration.rebuild_sqlite);
                try {
                    co_await migration.apply(context);
                } catch (const std::exception& error) {
                    throw std::runtime_error("Migration " + migration.id +
                                             ": " + error.what());
                }
            }
            co_await execute_on(
                client,
                "INSERT INTO " + this->qualified(history_name) +
                    " (id, disposition) VALUES (" + this->parameter(1) + ", " +
                    this->parameter(2) + ")",
                migration.id, std::string(fresh ? "baseline" : "applied"));
            report_.changes.push_back(
                std::string(fresh ? "Baseline covers " : "Applied ") +
                migration.id);
        }
        for (const auto& [name, saved] : previous) {
            if (registered_.contains(name))
                continue;
            if (co_await this->exists(tx, name))
                this->issue("removed managed table " + name +
                            "; explicit migration required");
            co_await execute_on(client,
                                "DELETE FROM " + this->qualified(schema_name) +
                                    " WHERE table_name = " + this->parameter(1),
                                name);
            co_await this->record_change(tx, name, "removed table");
        }
        const auto revision =
            migrations_.empty() ? std::string() : migrations_.back().id;
        for (const auto& table : tables_) {
            co_await database_->reconcile_table(tx, table, SchemaMode::apply);
            const auto actual = co_await this->snapshot(tx, table.name);
            const auto& desired = registered_.at(table.name);
            const auto old = previous.find(table.name);
            if (old != previous.end() && old->second.actual == actual &&
                old->second.desired == desired)
                continue;
            co_await execute_on(
                client,
                "INSERT INTO " + this->qualified(schema_name) +
                    " (table_name, desired, actual, revision) VALUES (" +
                    this->parameter(1) + ", " + this->parameter(2) + ", " +
                    this->parameter(3) + ", " + this->parameter(4) +
                    ") "
                    "ON CONFLICT (table_name) DO UPDATE SET desired = "
                    "excluded.desired, "
                    "actual = excluded.actual, revision = excluded.revision",
                table.name, desired, actual, revision);
            co_await this->record_change(tx, table.name,
                                         old == previous.end()
                                             ? "established table schema"
                                             : "updated table schema");
        }
        if (applied != migrations_.size())
            co_await execute_on(client,
                                "UPDATE " + this->qualified(schema_name) +
                                    " SET revision = " + this->parameter(1) +
                                    " WHERE revision <> " + this->parameter(2),
                                revision, revision);
        if (!postgres_) {
            const auto violations = co_await execute_on(
                client, "SELECT [table] FROM pragma_foreign_key_check LIMIT 1");
            if (!violations.empty())
                this->issue("foreign key violation on " +
                            violations[0][0].as<std::string>());
        }
    }

    drogon::Task<> record_change(const DaoTransaction& tx, std::string table,
                                 std::string reason) {
        co_await execute_on(tx.client(),
                            "INSERT INTO " + this->qualified(changes_name) +
                                " (table_name, detail) VALUES (" +
                                this->parameter(1) + ", " + this->parameter(2) +
                                ")",
                            table, reason);
        report_.changes.push_back(reason + " for " + table);
    }

    DatabaseBackendPtr database_;
    std::vector<TableSchema> tables_;
    std::span<const Migration> migrations_;
    MigrationMode mode_;
    MigrationReport report_;
    std::map<std::string, std::string> registered_;
    std::string schema_ = "main";
    bool postgres_ = false;
};

drogon::Task<MigrationResult>
prepare_database(DatabaseBackendPtr database, std::vector<TableSchema> tables,
                 std::span<const Migration> migrations, MigrationMode mode) {
    SchemaRunner runner(std::move(database), std::move(tables), migrations,
                        mode);
    co_return co_await runner.run();
}

}
