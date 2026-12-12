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
| `T field` | Required column. Supported types are `std::string`, signed integers, `bool`, `float`, `double`, `DaoDateTime`, and scoped enums. Scoped enums are stored by enumerator name. |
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
### SQL types

| C++ field | SQLite | PostgreSQL |
|---|---|---|
| Signed 8- or 16-bit integer | INTEGER | SMALLINT |
| Signed 32-bit integer | INTEGER | INTEGER |
| Signed 64-bit integer and generated IDs | INTEGER | BIGINT |
| `float` | REAL | REAL |
| `double` | REAL | DOUBLE PRECISION |
| `bool` | INTEGER constrained to 0 or 1 | BOOLEAN |
| `DaoDateTime` | DATETIME | TIMESTAMP(3) WITH TIME ZONE |
| Strings and scoped enum labels | TEXT | TEXT |

Narrow integer columns use range checks when the SQL type is wider.
SQLite stores DATETIME values as UTC strings with millisecond precision.
PostgreSQL stores instants and may return a local offset in raw SQL.
DAO reads normalize both representations to UTC. Floating-point defaults
must match the field type, for example `Default<float, 1.5f>`.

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

In a development checkout, add a plain optional field to a record and start
the app. The framework generates SQL for the configured database only.
SQLite compares the records against SQL history replayed on an in-memory
database. PostgreSQL compares them against the configured database's accepted
schema after checking that its existing migrations are current.
Commit the record change and its generated SQL file together. Startup only
applies plain nullable additions automatically. For a simple required field
with a declared constant default, startup generates complete SQL for review.
For example, this declaration provides a value for both existing rows and
future inserts that omit the field.

```cpp
Default<std::string, SqlText{""}> new_field_added;
```

For a required field without a default, startup generates a draft with a
backfill task. Fill in a value for existing rows in the generated file. The
PostgreSQL draft adds the column before the backfill and enforces
`NOT NULL` afterward. The SQLite rebuild copies the old rows and fills the
new column in the same operation.

The generator groups changes found on startup into one migration. A draft
may contain SQL for changes the framework can infer alongside comments for
changes that require a decision. Remove the `-- drakoforge:draft` lines after
completing those steps and keep `-- drakoforge:review` at the top. An unfinished
draft blocks the whole batch, including when using `migrate --yes`.

Keep forward migrations in `src/app/migrations/`. Use a sortable 14-digit
sequence followed by a description. Generated files use `.sqlite.sql` or
`.postgres.sql`. A manually written `.sql` file can serve both databases when
the SQL is portable. You can also pair dialect-specific files with the same
stem. A database requires a matching file for every migration in its history.
Keep the original variants of any already-applied migration to preserve its
checksum. For example:

```sql
-- 00000000000002_rename_post_summary.sql
ALTER TABLE "social_posts" RENAME COLUMN "summary" TO "excerpt";
```

Complete the generated drafts with explicit SQL for renames, new tables,
constraints, backfills, and removals with unresolved dependencies. Add or replace a declared `Indexed` index
in the SQL migration.
On SQLite, use the DAO index name `idx_<table-name-length>_<table>_<column>`.
Ordinary multi-column unique indexes on managed tables must match a
`CompositeUnique` declaration, including indexes with custom names. Drop
the previous index in the migration when removing or replacing its declaration.
End statements with semicolons and let the runner control the transaction. A SQLite rebuild can use the `.sqlite.rebuild.sql` suffix on
its SQLite variant. The script must preserve dependent objects and generated
ID state. The runner verifies foreign keys and rejects rebuild batches that
would disable cascading foreign-key actions.

### Remove or rename a field

Removing an ordinary required or nullable field generates a reviewed migration.
For example, removing `new_field` from `TodoListFields` produces this SQLite file.

```sql
-- drakoforge:review
-- WARNING: Dropping todo_lists.new_field permanently removes its data.
ALTER TABLE "todo_lists" DROP COLUMN "new_field";
```

Review every statement before running `xmake run app_server migrate`.
Startup leaves these changes pending until you approve them. The generator
groups multiple drops, removes simple framework indexes first and accounts
for managed timestamp triggers. SQLite tests the changes against a replay
of the schema in memory. PostgreSQL inspects dependencies without changing
the target during generation. Generated drops never use `CASCADE`.

A draft marker blocks execution even with `--yes`. Keys, constraints,
custom dependencies or a failed SQLite drop can require handwritten SQL.
Use a reviewed `.sqlite.rebuild.sql` migration when the table must be
reconstructed. If fields disappear and appear on the same table, check
whether this was a rename. For a single pair the draft suggests a commented
`RENAME COLUMN`. Verify the mapping and dependencies, complete the SQL,
remove the draft markers and retain the review marker. The generator leaves
pending drafts intact on subsequent runs.

Run the commands from the app root using the normal database configuration.

```sh
xmake run app_server migrate status
xmake run app_server migrate
```

The status command shows pending files. If the batch includes reviewed SQL,
the migration command asks for confirmation once. Use `migrate --yes` in an
approved noninteractive deployment. Work with a migration role that has
schema write privileges. The serving role needs read access to the schema
and migration history tables in addition to its normal application access.

The deployed app uses the SQL files embedded at build time. PostgreSQL startup
validates the schema by default. Set `server.database.migrate_on_startup` to `false` for shared
SQLite databases.

The framework's `drakoforge.embed_migrations` Xmake rule compiles the embedded
files into the app target. A separate Xmake project that already links the
framework can include the installed
`share/drakoforge/xmake/sql_migrations.lua` from its framework installation
and enable the rule on the app target.

```lua
includes("vendor/drakoforge/share/drakoforge/xmake/sql_migrations.lua")

target("my_app")
    -- Normal app sources and framework dependency go here.
    add_rules("drakoforge.embed_migrations", {directory = "src/app/migrations"})
```

The build generates the migration provider that `DrakoForgeApp` uses by
default. Declare service DAOs in a flat aggregate passed by value to the
named initializer in `.setup(...)`, with parent DAOs first. Individual
by-value DAO parameters also declare tables. Use `.daos(...)` for extra
tables managed only by migrations. To export a CMake project, use the rule’s
export task.

```sh
xmake export_cmake build/cmake-export
cmake -S build/cmake-export -B build/cmake-build -G Ninja
cmake --build build/cmake-build --target app_server
```

The exported build uses Xmake to run the generator. Edit the migration sources
and rebuild with CMake to refresh the embedded list. Re-export the demo app
after editing its CSP views or embedded documentation.

When a development checkout has no migration files and its database is
empty, startup with migrations enabled generates a baseline and fingerprint
for the configured database from the current records. Commit both files.
An existing database with no migration files requires its original baseline
to be restored before startup can proceed.

An existing SQLite database that already contains every routine change can
record its migration history with `xmake run app_server migrate adopt`.
The command replays the SQL history in memory and checks the existing schema
before recording any migration IDs. It leaves application data untouched.
PostgreSQL baselines generated without a PostgreSQL connection carry record
fingerprints. Use the baseline release for first-time adoption of an
existing PostgreSQL database. Applied migration files are immutable. Append a
forward migration for further changes. For rolling deployments, add a
replacement first and remove the old field after every older instance stops.

### Migration history and recovery

When a migration commits, the framework saves its files in the same transaction
as the schema change and history entry. A failed migration rolls back all three.
Pending files remain editable and have no recovery copy until applied.
Adoption also saves the files covered by the adopted history.

| Framework table | Contents |
|---|---|
| `_drakoforge_migrations` | Migration ID, disposition, recording time and combined SQL checksum |
| `_drakoforge_migration_files` | Original filenames, migration IDs, exact file bytes, individual SHA-256 checksums and recording times |
| `_drakoforge_schema` | Accepted table definitions, schema fingerprints and revision |
| `_drakoforge_schema_changes` | Recorded changes to managed tables |

For each SQL file, the runner concatenates the SHA-256 hex digests of its
filename and contents. It hashes that string for a shared script, or hashes
the concatenated SQLite and PostgreSQL results in that order for paired
scripts. Both variants are saved even when only one executes. Baseline
`.schema` files have independent checksums. Renames, whitespace edits and
line-ending changes can all invalidate an applied migration. Add a new
migration to change a deployed schema.

| Database | Migration files | Startup with migrations enabled |
|---|---|---|
| Empty | Missing | Generate the configured backend's baseline in a development checkout |
| Empty | Present | Apply the baseline and eligible pending changes |
| Existing | Valid | Verify history and apply eligible pending changes |
| Existing | Missing or edited applied files | Stop and investigate with `migrate status` and `migrate diff` |
| Existing | Corrupt stored bytes | Stop and recover a verified backup |

Deleting `.local` destroys the default local database and its recovery copies.
With migration files present, the next startup creates a database from those
files. It does not regenerate the baseline.

### Recover migration files

Run these commands from the project root with the intended database configured.
A deployed executable can run the same subcommands directly. Recovery reads
the database independently of local SQL parsing and the currently embedded
migration list. It never applies SQL or rewrites migration history.

**Missing directory or individual files.** Preview the recovery, then restore
all missing files or select one migration ID or exact filename.

```sh
xmake run app_server migrate status
xmake run app_server migrate restore --dry-run
xmake run app_server migrate restore
xmake run app_server migrate restore 00000000000000_baseline
xmake run app_server migrate restore baseline.sqlite.schema
```

The baseline ID selects the stored SQL variants and fingerprint files.
Recovery creates missing directories and preserves pending and unrelated
files. Default restoration leaves modified files in place and reports a
nonzero exit code if conflicts remain. Each file is published atomically.
If a filesystem operation fails, fix the cause and rerun the command.

**Edited applied SQL.** Inspect the differences first. Save intentional
changes separately for a new forward migration. Force replacement only for
files you have reviewed.

```sh
xmake run app_server migrate diff
xmake run app_server migrate diff 00000000000000_baseline
xmake run app_server migrate restore 00000000000000_baseline --force --dry-run
xmake run app_server migrate restore 00000000000000_baseline --force
```

A diff exits nonzero when it finds differences. Forced replacement asks for
confirmation. For reviewed noninteractive recovery, use `--force --yes`.
Rebuild the executable after recovery to embed the restored sources.
Run `xmake run app_server migrate status` again before deployment.

**Production recovery.** Export into a separate writable directory when
the deployment directory is read-only.

```sh
./app_server migrate restore --output ./recovered-migrations
```

Compare the export with the release in version control. Restore the verified
files to the source checkout and rebuild. Use `migrate` for applying pending
changes, `migrate adopt` for recording matching legacy SQLite history, and
`migrate restore` for recovering source files.

**Upgrading older databases.** With the original release files available,
run `migrate` using a migration role. The first successful writable migration
run backfills SQL files after verifying their combined checksums. Older
databases lack original fingerprint file checksums. Independently verify
those files against the trusted release before importing them explicitly.

```sh
xmake run app_server migrate trust-fingerprints --yes
```

A checksum cannot reconstruct missing bytes. If the database predates file
storage and originals are missing, recover them from source control or the
release artifact. If stored bytes fail verification, stop deployment and
investigate against independent backups. Never edit checksums to bypass
validation.

Commit migration sources with their DAO changes. Review generated SQL before
deployment, run migrations with an administrative role, and give the serving
role read access to migration metadata for validation. Restrict access to
stored SQL and diff output, which may contain data literals. Retain recovery
logs and independent backups of the database and release sources.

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
