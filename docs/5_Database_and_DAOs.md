# Database & DAOs

A record describes a table. The migration runner prepares the schema before DAOs expose coroutine-based queries and writes.

## Define a record

Use `framework/db/base_dao.h` and define the records in your app namespace.
Each fields aggregate declares its table name and persistent fields.

```cpp
struct ProjectFields {
    static constexpr std::string_view table_name = "projects";

    Unique<std::string> name;
};

using Project = DaoRecord<ProjectFields>;
using ProjectDao = BaseDao<Project>;

enum class TaskStatus { open, done };

struct TaskFields {
    static constexpr std::string_view table_name = "tasks";

    Primary<std::string> task_key;
    Indexed<RequiredForeign<Project>> project_id;
    Foreign<Project> source_project_id;
    int number;
    std::string title;
    std::optional<DaoDateTime> due_at;
    Indexed<Default<TaskStatus, TaskStatus::open>> status;
    Default<bool, false> pinned;
    Default<int, 0> priority;
    Default<double, 0.0> estimated_hours;
    Default<std::string, SqlText{"general"}> category;

    static constexpr auto constraints = CompositeUnique<
        &TaskFields::project_id, &TaskFields::number>{};
};

using Task = DaoRecord<TaskFields>;
using TaskDao = BaseDao<Task>;
```

Projects get generated IDs. Tasks use an assigned `task_key`. The composite
constraint lets each project have its own task number `1` and prevents two
tasks in the same project from sharing a number.

For custom queries, derive from `BaseDao<Record, YourDao>` and privately inherit the base constructor with `using BaseDao::BaseDao`. The inherited `init()` binds the concrete DAO to a prepared database.

## Field definition reference

| Declaration | Behavior |
| --- | --- |
| `T field` | Required column. Supported types are `std::string`, signed integers, `bool`, `double`, `DaoDateTime`, and scoped enums. Scoped enums are stored by enumerator name. |
| `std::optional<T> field` | Nullable column. `std::nullopt` maps to SQL `NULL`. |
| `Primary<T> field` | Declares an explicit primary key. Use at most one per record and supply its value when inserting. The field must be non-nullable and cannot be a foreign field. |
| `Unique<T> field` | Enforces uniqueness on one column. For nullable SQLite columns, multiple rows can have `NULL`. |
| `Indexed<T> field` | Requests a non-unique index. Primary and unique fields already have key or index support. |
| `Default<T, value> field` | Sets the C++ field's initial value and the SQL column default. Pass a field value to override it on insert. |
| `SqlText{"general"}` | Supplies a string literal to `Default`. For `DaoDateTime`, use a UTC literal such as `Default<DaoDateTime, SqlText{"2027-04-01T12:34:56.789Z"}>`. |
| `Foreign<Target> field` | Nullable foreign key to the target record's primary key. |
| `RequiredForeign<Target> field` | Non-nullable foreign key to the target record's primary key. |
| `CompositeUnique<Members...>` | Enforces uniqueness across two or more distinct members of the fields aggregate. Declare it as `static constexpr auto constraints`. Use `std::tuple{...}` to declare multiple constraints. |

Wrap a default in `Indexed` or `Unique`, for example
`Unique<Default<std::string, SqlText{"general"}>>`. Foreign fields can also
be indexed or unique. They cannot declare a default.

With no explicit primary field, `DaoRecord` adds an `std::optional<std::int64_t>`
member named `id`. Leave it empty on insert so the database generates the key.
The DAO manages `deleted_at` for soft deletion and maintains `created_at` and
`updated_at` by default. To omit the creation and update timestamp columns, use
`BaseDao<Task, void, DaoOptions{.timestamps = false}>`.

## Initialize and query

Register managed DAOs in startup code with `framework/db/database_setup.h`, placing referenced tables before tables with foreign keys. The framework opens the configured database and prepares the schema before DAO initialization.

```cpp
const auto schema = managed_schema<ProjectDao, TaskDao>();
auto result = co_await prepare_managed_database(
    {database_path, postgres_connection}, schema, MigrationMode::apply);
auto projects = co_await ProjectDao::init(*result.database);
auto tasks = co_await TaskDao::init(*result.database);
auto page = co_await projects.find()
    .where<&Project::name>("Website")
    .page(PageQuery::numbered(1, 20))
    .collect();
```

`find()` returns a builder. Finish it with `.collect()` to retrieve a `PagedResult<T>`. `find_by_id(id).collect()` returns an optional record. List queries omit soft-deleted records by default.

## Evolve a schema

Edit the C++ record to add a table or plain optional field. SQLite startup
applies these changes by default. PostgreSQL startup validates by default.
Set `migrate_on_startup` to `false` for a shared SQLite database or to `true`
for a disposable PostgreSQL development database.

Run these commands from the app root using the usual database configuration.

```sh
xmake run app_server migrate status
xmake run app_server migrate
```

For deployment, run the same commands with the compiled `app_server` binary.
The migration role needs schema write privileges. A PostgreSQL serving role
needs read access to `_drakoforge_migrations` and `_drakoforge_schema` as well as
its normal privileges on app tables. Apply the first managed baseline to
existing deployments before shipping explicit upgrades.

Register a C++ migration in [the app’s migration list](../src/app/server/server.h)
when a change needs a rename, backfill, removal, or new constraint. For example,
after changing the C++ member from `description` to `summary`, register:

```cpp
Migration{"001_rename_description", [](MigrationContext& db) -> drogon::Task<> {
    co_await db.rename_column("projects", "description", "summary");
}}
```

If the renamed field came from an earlier optional addition, declare it first
with `ensure_nullable_column`. Use `execute` with bound values for backfills.
Mark a migration with `.rebuild_sqlite = true` if it uses `set_not_null` or
`rebuild_sqlite_table`. For an explicit SQLite rebuild, provide the replacement
definitions and a column projection if values need conversion. SQLite rebuilds
reject databases with cascading foreign-key actions because foreign-key
enforcement must be suspended during the copy.

Keep migration definitions in ID order and append new ones after release.
The database records which IDs ran, its accepted schema, and table changes.
All changes in one run commit together. A fresh database creates the current
tables directly and marks earlier IDs as covered by the baseline. Seed
required reference data through the normal app initialization path.

For rolling deployments, add a compatible field first and remove the old
field only after the older instances have stopped.

## Writes and transactions

Use `create(record)` for a new row and `update_by_id(id).set<Member>(value).execute()` for a partial update. Group multiple writes in `transaction()` and pass the transaction to each operation that belongs to it.

```cpp
co_await projects.transaction([&](DaoTransaction& tx) -> drogon::Task<> {
    co_await projects.create(tx, {{std::string("Website")}});
    co_await projects.create(tx, {{std::string("Mobile app")}});
});
```

Pass an existing transaction as the first argument to a bulk write to run the
batch inside a savepoint. A failed batch rolls back its own changes.

A transaction commits when its callback completes and rolls back if the
callback throws. On SQLite the transaction holds the shared connection, so
pass `tx` to each DAO operation in the callback. Keep custom SQL in the DAO
and bind runtime values through `execute_sql(tx, sql, args...)` inside a
transaction or `execute_sql(sql, args...)` for a standalone query.

## Operation reference

| Operation | Behavior |
| --- | --- |
| `init(prepared_database)` | Binds a DAO to its registered schema without running DDL. |
| `init(database)` | Standalone single-table setup for callers outside the managed startup workflow. |
| `create(record)` | Inserts a row and returns its primary key. Leave generated IDs empty on insert. |
| `find().collect()` | Returns `PagedResult<Record>` with `.items`, `.query`, and `.has_more`. Defaults to 100 rows at offset 0. Returns the key and required fields, sorted by newest update when timestamps are enabled and by primary key otherwise. Use `.select<...>()` or `.select_all()` for nullable fields, and `.order_by<Member>(SortDirection::desc)` for descending order. |
| `find_by_id(id).collect()` | Returns an optional full record. Chain `.with_foreign<Member>(target_dao)` to load selected related records. |
| `update(record)` | Updates by primary key and preserves fields that the query omitted. A loaded nullable field set to `std::nullopt` clears the value. |
| `update_by_id(id).set<Member>(value).execute()` | Updates only assigned fields. Use `std::nullopt` to clear a nullable field. Returns false for missing and soft-deleted rows. |
| `create_many(records)` | Inserts the batch atomically and returns keys in input order. |
| `update_many(records)` | Updates the batch atomically. Returns false and rolls back if a row is missing or soft-deleted. |
| `delete_by_id(id)` | Deletes by primary key and reports whether a row was deleted. |
| `delete_many(ids)`, `soft_delete_many(ids)` | Delete by primary key atomically and return the number of rows changed. |
| `insert_if_absent<Key>(record)`, `upsert<Key, Members...>(record)` | Handle conflicts on a declared unique field or explicit primary key. Insert-if-absent returns whether it inserted. Upsert updates only the listed fields on conflict and returns the row's key. |
| `count().where<Member>(value).collect()` | Counts matches across all pages. Omit filters to count all active rows. |
| `execute_sql(sql, args...)` | Runs custom, backend-specific SQL with bound arguments. |

`.where<Member>(value)` means equality. Both `find()` and `count()` support
`.where_gt`, `.where_gte`, `.where_lt`, `.where_lte`, `.where_in`, and
`.where_contains`. For example, use `.where_in<&Project::id>({1, 2})` for
membership. Separate filters combine with `AND`. Contains matches literal,
case-sensitive text. Pass a reusable or negated predicate to `.where(predicate)`.

On `find()`, add `.search_text<Member>(term)` once to match a literal,
case-insensitive substring in a text field. Results rank exact matches first,
then prefixes, then other substrings. Existing ordering breaks ties within
each rank. Use `.order_by_case_insensitive<Member>()` to sort by a text field
using the database's lowercase conversion.

## Declare a unique pair

The `TaskFields` example creates or reuses a unique index on
`(project_id, number)`. You can also declare `CompositeUnique` on a record
with a generated ID, such as a membership record with a unique
`(project_id, user_id)` pair.

## Foreign loading and pagination

List queries can load multiple direct foreign fields alongside pagination,
filters, and ordering.

```cpp
auto page = co_await tasks.find()
    .limit(20)
    .with_foreign<&Task::project_id>(projects)
    .with_foreign<&Task::source_project_id>(projects)
    .collect();
```

The DAO loads targets in batches for each selected field. Access a loaded
target through `record()` on its foreign field. Null keys and missing targets
leave `record()` empty. Use `find(tx)` to read the page and its targets in
the same transaction. Finish the builder with `.collect()` and await the result.

Use `.page(PageQuery::numbered(2, 20))` to request page 2 of a numbered list.
`.limit()` and `.offset()` also support raw query windows. For an unaligned
offset, `page.query.page_number()` is empty. Use `std::move(page).map(mapper)` to
convert each item while keeping the paging metadata.

## Soft-delete and restore records

Every DAO table has a managed, nullable `deleted_at` column. Existing rows
start active. Use `soft_delete_by_id(id)` to mark a row deleted and
`restore_by_id(id)` to make it active again. Both accept a transaction as their
first argument and return whether the row changed state. Timestamp-enabled
tables refresh `updated_at` for both operations. `delete_by_id(id)` physically
removes either an active or a deleted row.

Normal reads, counts, and foreign loading use active rows. Chain
`.include_deleted()` on a `find()`, `find_by_id(id)`, or `count()` builder to
include deleted rows for that query. Foreign targets still use active rows. Use
`.select<&Record::deleted_at>()` or `.select_all()`
to read the timestamp in a list query. Deleted rows retain their foreign
references and unique values until physically removed.
