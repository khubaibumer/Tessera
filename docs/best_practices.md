# Best Practices for Tessera

A practical architectural guide for organizing, scaling, and maintaining production C++20 applications built on **Tessera**.

---

## 1. Project & Repository Organization

Keep persistence concerns isolated from domain logic. Rather than passing `tessera::Database<>` directly through business services, encapsulate connection ownership, schema initialization, transactions, and query composition inside a dedicated `database/` layer.

### Recommended Layout

```text
my_app/
├── CMakeLists.txt
├── include/
│   └── my_app/
├── src/
│   ├── database/
│   │   ├── Schema.hpp           # Pure entities, DTOs, TESSERA_TABLE / TESSERA_CONSTRAINTS mappings
│   │   ├── DatabaseManager.hpp  # High-level repository / unit-of-work facade
│   │   └── DatabaseManager.cpp
│   ├── services/
│   │   └── TelemetryService.cpp # Pure domain logic calling DatabaseManager
│   └── main.cpp
└── tests/
    └── DatabaseTest.cpp
```

### Why Encapsulate Behind a `DatabaseManager`?

- **Single ownership & lifecycle**: `tessera::Database<Driver>` is non-copyable and non-movable. Owning it via `std::unique_ptr` inside `DatabaseManager` guarantees background async workers flush and stop cleanly before teardown.
- **Engine portability**: Making `DatabaseManager` templated on `Driver` (or typedef'ing `using Db = tessera::Database<tessera::SqliteDriver>` in one header) lets you switch between SQLite, PostgreSQL, MySQL, or `MockDriver` without touching business services.
- **Fast unit tests**: Inject a `:memory:` SQLite `Database` (or `MockDriver<PostgresDialect>`) into `DatabaseManager` so service tests execute in milliseconds with zero disk I/O.

---

## 2. Clean Schema Design (`Schema.hpp`)

Keep all table structs, projection DTOs, enum maps, codecs, and registration macros in a dedicated `Schema.hpp` header.

### Guidelines

1. **Keep entities pure data**: Avoid embedding business methods or service references inside table structs. Default-initialize numeric fields (`int64_t id{};`) so `AUTOINCREMENT` and `SharedSequence` keys cleanly start at `0`.
2. **Use `std::optional<T>` for nullable columns**: Never combine `NOT_NULL` or `PRIMARY_KEY` with `std::optional<T>` (Tessera rejects this in DDL generation).
3. **Register table-level constraints separately**: Declare composite `UNIQUE` keys, multi-column indexes, and `FOREIGN KEY` references via `TESSERA_CONSTRAINTS(...)`.
4. **Separate projection DTOs**: Register lightweight DTO structs with `TESSERA_TABLE(...)` solely for `.Select(...).As<DTO>()` and `Join(...).Select(...).As<DTO>()`. You never need to call `db.Initialize<MyDTO>()` for projection-only types.
5. **Prefer `TESSERA_ENUM_MAP` for stable wire labels**: Enum values default to integer storage (`std::underlying_type_t<E>`). When human-readable or order-independent text storage is desired, attach `tessera::EnumTextCodec{}` and declare `TESSERA_ENUM_MAP(MyEnum, ...)` so persisted labels remain stable even if enumerators are reordered.

```cpp
#pragma once

#include <tessera/tessera.hpp>
#include <cstdint>
#include <optional>
#include <string>

namespace my_app::db::schema
{
    enum class DeviceStatus { Online, Degraded, Offline };

    struct Device
    {
        int64_t id{};
        std::string serial;
        std::string name;
        DeviceStatus status{DeviceStatus::Online};
        std::optional<std::string> location;
    };

    struct DeviceSummaryDTO
    {
        std::string serial;
        DeviceStatus status{DeviceStatus::Online};
    };
} // namespace my_app::db::schema

TESSERA_ENUM_MAP(my_app::db::schema::DeviceStatus,
                 {my_app::db::schema::DeviceStatus::Online, "Online"},
                 {my_app::db::schema::DeviceStatus::Degraded, "Degraded"},
                 {my_app::db::schema::DeviceStatus::Offline, "Offline"})

TESSERA_TABLE(my_app::db::schema::Device, "devices",
              TESSERA_FIELD(&my_app::db::schema::Device::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&my_app::db::schema::Device::serial, tessera::NOT_NULL, tessera::UNIQUE, tessera::INDEXED),
              TESSERA_FIELD(&my_app::db::schema::Device::name, tessera::NOT_NULL),
              TESSERA_FIELD(&my_app::db::schema::Device::status, tessera::NOT_NULL, tessera::EnumTextCodec{}),
              TESSERA_FIELD(&my_app::db::schema::Device::location))

TESSERA_TABLE(my_app::db::schema::DeviceSummaryDTO, "device_summary_dto",
              TESSERA_FIELD(&my_app::db::schema::DeviceSummaryDTO::serial),
              TESSERA_FIELD(&my_app::db::schema::DeviceSummaryDTO::status))
```

---

## 3. Multi-Engine Portability Rules (SQLite, PostgreSQL, MySQL)

Tessera's compile-time `SqlDialect` and `DatabaseDriverConcept` policies automatically adapt quoting, parameter numbering (`?` vs `$1..$N`), auto-increment DDL, pagination, upsert clauses, and shared sequences. To keep your application 100% engine-portable:

- **Avoid engine-specific raw SQL**: Use the fluent `Table`, `QueryBuilder`, `Join`, `LeftJoin`, and `UnionAll` APIs rather than `ExecRaw` with dialect-specific SQL (`PRAGMA`, `INSERT OR IGNORE`, `WITHOUT ROWID`, etc.).
- **Isolate backend maintenance behind `db.Backend()`**: Engine-specific operations such as SQLite's `Checkpoint()`, `Vacuum()`, `IncrementalVacuum()`, and `VerifyIntegrity()` live explicitly on `db.Backend()`. Guard them with `if constexpr (std::is_same_v<Driver, tessera::SqliteDriver>)` in generic repository code.
- **Keep keyed string columns reasonably bounded**: MySQL/MariaDB maps `PRIMARY KEY`, `UNIQUE`, and `INDEXED` `std::string` columns to `VARCHAR(255)` automatically because MySQL rejects unbounded `TEXT` keys. Keep natural keys (emails, UUIDs, SKUs) within 255 bytes when targeting MySQL.
- **Use `ErrorCategory` instead of raw native error codes**: Catch `tessera::DatabaseError` and branch on `err.Category()` (`ConstraintViolation`, `Busy`, `Locked`, `Timeout`, `ReadOnly`, `ConnectionFailed`) rather than comparing against `SQLITE_CONSTRAINT` or MySQL errno `1062`.

---

## 4. Choosing the Right Write Strategy

| Pattern | API | Latency / Throughput | Best Used For |
|---|---|---|---|
| **Single Durable Write** | `table.Write(row)` | 1 transaction + sync per call | Low-frequency critical writes (user signup, config updates) |
| **Batched Synchronous** | `db.MakeTransaction([&]{ table.Stage(r); ... })` | 1 transaction for N rows (~460k rows/s on SQLite) | Bulk imports, transactional multi-table updates |
| **Fire-and-Forget Async** | `table.InsertAsync(row)` + `FlushAsync()` | Non-blocking producer; adaptive MPSC batching | High-frequency telemetry, metrics, audit logs |

### Avoid Per-Row `Write()` Inside Loops

Calling `table.Write(row)` in a loop commits and fsyncs on every iteration (`synchronous = FULL`). Wrap bulk writes in a single transaction with `Stage()`:

```cpp
db.MakeTransaction([&]
{
    for (const auto &sample : batch)
    {
        samples.Stage(sample);
    }
});
```

### Async Writer Best Practices

- Size `CoreOptions::maxAsyncQueueSize` to bound RAM during disk stalls or producer bursts.
- Always call `db.FlushAsync()` at application checkpoints or before querying back data that was just ingested asynchronously.
- `CoreOptions::asyncSuppressDriverErrors` only suppresses transient `DatabaseError` batch failures; `CodecError` and application exceptions always halt the async worker and surface on `FlushAsync()`.

---

## 5. Nested Transactions & Savepoints

`Database::ThisTransaction()` is thread-affine and strictly LIFO. Nested calls transparently issue SQL `SAVEPOINT`, `RELEASE SAVEPOINT`, and `ROLLBACK TO SAVEPOINT`:

```cpp
auto outer = db.ThisTransaction();
accounts.Update(account);

{
    auto sp = db.ThisTransaction(); // Nested savepoint
    invoices.Stage(draftInvoice);
    if (!CheckCreditLimit(account, draftInvoice))
    {
        sp.Rollback(); // Reverts only draftInvoice; account update remains staged
    }
    else
    {
        sp.Commit();
    }
}

outer.Commit();
```

Uncommitted `Transaction` guards automatically roll back on scope exit (e.g., early returns or exceptions).

---

## 6. Per-Field Codecs & Query Semantics

- Codecs (`Codec(enc, dec)` and `EnumTextCodec{}`) operate transparently on `Write`, `Stage`, `Update`, `Upsert`, `FindByKey`, `Where` (`==`, `!=`, `In`, `NotIn`), `WhereInTemp`, `Count(col)`, and projections.
- For `std::optional<T>`, SQL `NULL` bypasses both encoder and decoder. Empty strings and empty BLOBs remain distinct from `NULL`.
- Because encoded wire representations do not generally preserve C++ ordering semantics, Tessera enforces a conservative guard and rejects `<`, `<=`, `>`, `>=`, `BETWEEN`, `LIKE`, `ORDER BY`, `SUM`/`AVG`/`MIN`/`MAX`, column-to-column comparisons, and `JOIN` keys on codec-bearing columns with `std::invalid_argument` before SQL execution.
- Always ensure encoders used in lookups (`==`, `In`, `WhereInTemp`) are deterministic.

---

## 7. Heterogeneous Event Streams (`SharedSequence` + `UnionAll`)

When merging ordered events from multiple distinct tables (e.g., sensor readings, alarms, audit logs):

1. Bind each table's `int64_t` `PRIMARY_KEY` to a single named counter via `TESSERA_SHARED_SEQUENCE("event_seq", &Model::seq)` instead of per-table `AUTOINCREMENT`.
2. Call `db.Initialize<T>()` for every participating table during startup so the counter seeds from existing data.
3. Query the combined stream with `db.UnionAll(...)` ordered by position `<0>` (the shared sequence column) and materialize directly into `std::variant<DtoA, DtoB, ...>`:

```cpp
using Event = std::variant<AlarmDTO, AuditDTO, ReadingDTO>;

auto events = db.UnionAll(
    db.Table<Alarm>().Where(Col(&Alarm::severity) >= 2).Select(&Alarm::seq, &Alarm::severity, &Alarm::code),
    db.Table<Audit>().Select(&Audit::seq, &Audit::actor, &Audit::detail),
    db.Table<Reading>().Select(&Reading::seq, &Reading::sensor, &Reading::value)
)
.OrderBy<0>(tessera::SortOrder::Descending)
.Limit(50)
.As<Event>();
```

---

## 8. Multi-Process Read-Only Access (`ReadOnlyDatabase`)

When one process owns writes to a SQLite database and other processes need concurrent read access on the same host:

- Keep the writer on `SqliteJournalMode::Wal` (the default).
- Open reader processes exclusively through `tessera::ReadOnlyDatabase` rather than `tessera::Database`:
  - **Compile-time safety**: `ReadOnlyDatabase`, `ReadOnlyTable`, and `ReadOnlyQuery` omit all mutating methods (`Write`, `Stage`, `Update`, `Delete`, `Upsert`, `InsertAsync`, `ExecRaw`).
  - **Runtime safety**: SQLite opens with `SQLITE_OPEN_READONLY` (PostgreSQL sets `SET SESSION CHARACTERISTICS AS TRANSACTION READ ONLY`; MySQL sets `SET SESSION TRANSACTION READ ONLY`).
- Wrap multi-query reads in `reader.MakeReadTransaction([&] { ... })` so every query sees one consistent snapshot without blocking the writer.

---

## 9. Memory Conservation & Large Key Lookups

- **Large `IN` lists**: Avoid passing thousands of keys to `Col(&T::id).In(vec)` (which can hit `SQLITE_MAX_VARIABLE_NUMBER` or bloat the statement cache with distinct SQL shapes). Use `table.WhereInTemp(Col(&T::id), keys)` instead—it stages keys into a temporary table and runs an indexed `INNER JOIN`.
- **In-memory staging**: For transient burst processing on SQLite, use `db.InitializeTemp<T>()` + `db.TempTable<T>()` (in RAM under `SqliteTempStore::Memory`), then reclaim pages with `db.DropTempTable<T>()`, `db.ClearStatementPool()`, and `db.Backend().ReleaseMemory()`.
- **Bounded statement pool**: Tune `CoreOptions::statementPoolMaxEntries` (default `128`) and `statementPoolMaxIdlePerSql` (default `4`) to match your distinct query working set and thread count.
