# Tessera Code Review Guidelines (`REVIEW.md`)

Use this checklist for every Pull Request and automated/human code review in **Tessera**.
Issues are grouped by severity so reviewers can distinguish **blocking defects** from follow-up improvements.

---

## 1. Blocking / Must-Fix Checks

### A. Zero-Overhead & Performance
- [ ] **No virtual dispatch on hot paths**: No `virtual` functions, `std::function` per-column callbacks, or unnecessary heap allocations inside `TypeBinding`, `FieldCodec`, `SqlDialect`, `DatabaseDriverConcept`, `Table`, or query/expression evaluation.
- [ ] **Static SQL caching & statement pooling**: Fixed SQL shapes (CRUD, point lookups, sequence ops) are cached once per `<Table, Dialect>` and executed via `db.AcquireStatement(...)`, never re-preparing raw statements per row.
- [ ] **No N+1 queries**: Batch/graph APIs (`Preload`, `PreloadParents`, `LoadGraph`, `PreloadThrough`) execute O(1) queries per level/branch (chunked for large parameter counts) rather than looping per row.
- [ ] **No intrusive model bloat**: `TESSERA_TABLE` domain structs remain plain value types (no base classes, no `Database*` handles, no lazy-loading proxies, no Identity Map / session caches).
- [ ] **Benchmark parity**: Changes to hot paths do not regress `benchmarks/orm_vs_raw_sqlite` significantly above ~1.0x raw `sqlite3`.

### B. Multi-Engine Correctness & Dialect Isolation
- [ ] **Zero dialect leakage**: No hardcoded `?`, `$1`, backticks, `LIMIT -1`, `PRAGMA`, `WITHOUT ROWID`, `ON CONFLICT`, `ON DUPLICATE KEY UPDATE`, or engine-specific types outside `include/tessera/dialect/` and `include/tessera/driver/`.
- [ ] **Monotonic numbered placeholders**: Multi-clause queries (`UPDATE ... WHERE`, `JOIN ... WHERE`, `UNION ALL`, `Preload`, `PreloadThrough`) share a single `SqlBuilder<Dialect>` so PostgreSQL receives strictly monotonic `$1, $2, ...`.
- [ ] **All 4 drivers satisfy `DatabaseDriverConcept`**: Any concept extension is implemented across `SqliteDriver`, `PostgresDriver`, `MysqlDriver`, and `MockDriver` with `static_assert(DatabaseDriverConcept<...>)`.
- [ ] **Opt-in isolation intact**: Default builds (`TESSERA_ENABLE_POSTGRES=OFF`, `TESSERA_ENABLE_MYSQL=OFF`) require only `sqlite3` and pass `compile_fail_postgres_opt_in_guard` and `compile_fail_mysql_opt_in_guard`.

### C. Compile-Time & Read-Only Safety
- [ ] **Compile-time rejection over runtime failure**: Invalid column ownership, FK type/arity mismatches, ambiguous inferred FKs, duplicate join tables, and invalid codec signatures fail at compile time (`static_assert` / `requires`) and have corresponding `compile_fail` tests in `tests/compile_fail/`.
- [ ] **ReadOnlyDatabase soundness**: Mutating methods are **absent** (not just runtime-guarded) on `ReadOnlyDatabase`, `ReadOnlyTable`, and `ReadOnlyQuery`, backed by `compile_fail` tests. Legitimate read-only methods are forwarded cleanly.
- [ ] **Overflow & NULL safety**: Narrow integer conversions check bounds before casting; `std::optional` unwrapping handles `std::nullopt` cleanly without dereferencing empty optionals.

### D. SQL Injection & Security
- [ ] **Parameterized values**: Every user-supplied value is bound via `ParameterBinder` (never string-interpolated into SQL).
- [ ] **Validated identifiers**: Table, column, index, and sequence identifiers pass `ValidateSqlIdentifier` / `ValidateSharedSequenceName` and dialect quoting.
- [ ] **Safe session configuration**: Any backend session command (`SET ...`, `PRAGMA ...`) quotes literals safely and validates numeric bounds.

### E. Concurrency, Transactions & Error Handling
- [ ] **Locking discipline**: Reads acquire `LockRead()`; writes/DDL acquire `LockWrite()`; nested calls on a transaction-owning thread do not deadlock.
- [ ] **Transaction LIFO & RAII rollback**: `Transaction<Driver>` rolls back automatically on exception and enforces strict thread-affine LIFO completion.
- [ ] **Error taxonomy preserved**: Driver/SQL/schema errors throw `DatabaseError` with an accurate `ErrorCategory` and `SQLSTATE`; codec/application errors throw `CodecError` and are never silently swallowed by `AsyncWriter`.

### F. Build, Include Paths & Licensing
- [ ] **Include-path convention**: Zero `../` or `../../` includes anywhere in the repo; all internal headers under `include/tessera/` include paths directly from the `include/tessera/` root (`"core/..."`, `"dialect/..."`, `"driver/..."`, `"orm/..."`, `"query/..."`, `"schema/..."`).
- [ ] **Zero mandatory third-party headers**: No Boost, Poco, `fmt`, or required `magic_enum` includes in core headers.
- [ ] **SPDX headers**: Every new/modified code and CMake file carries `SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial`.
- [ ] **Zero compiler warnings**: Clean build under GCC, Clang, AppleClang, and MSVC (`-Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wcast-align` / `/W4 /permissive-`) in both C++20 and C++23.
- [ ] **Install & `find_package` clean**: New headers live under `include/tessera/` and are automatically included in `tessera.hpp` (unless opt-in driver) and installed via `CMakeLists.txt`.

---

## 2. High-Priority Verification

- [ ] **Unit + Integration + Multi-dialect tests**: New behavior is tested end-to-end on SQLite AND verified for generated SQL on PostgreSQL and MySQL dialects (via `MockDriver<PostgresDialect>` / `MockDriver<MysqlDialect>` and/or live CI containers).
- [ ] **Edge cases covered**: Empty vectors, `std::nullopt` keys, duplicate keys in batch preloads, composite primary/foreign keys, rollback atomicity on constraint violation, and multi-FK disambiguation.
- [ ] **Memory & lifetime safety**: No dangling `std::string_view` / `BlobView` references outliving the driver statement row or temporary string buffer.

---

## 3. Documentation & Maintainability

- [ ] **Doxygen 0-warning build**: Every new public symbol (including `enum` values, `concept`s, structs, fields, methods, free functions, and macros) has `///` comments, and `cmake --build ... --target tessera_docs` passes with `-DTESSERA_DOCS_WARN_AS_ERROR=ON`.
- [ ] **User docs updated**: `docs/features.md`, `docs/best_practices.md`, and `README.md` accurately reflect any added/changed capabilities or options.
- [ ] **Focused diff**: Changes adhere to `.clang-format` and avoid unrelated reformatting or dead code.
