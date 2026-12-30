---
description: Project-wide architecture invariants, coding conventions, and quality gates for the Tessera C++20 multi-engine SQL ORM.
---

# Tessera Agent Guidelines (`AGENTS.md`)

**Tessera** is a pure C++20, header-only, zero-overhead multi-engine SQL ORM (SQLite 3 default; PostgreSQL and MySQL/MariaDB strictly opt-in). Every change made by an agent or contributor MUST preserve the invariants below.

---

## 1. Non-Negotiable Architecture Invariants

1. **Zero-Overhead Static Polymorphism**
   - Use C++20 concepts (`SqlDialect`, `DatabaseDriverConcept`, `ParameterBinder`, `RowReader`, `PreparedStatementConcept`, `MappedTable`), CRTP (`Expression<Derived>`), and TMP.
   - **Never** introduce `virtual` dispatch, `std::function` wrappers, or per-column heap allocations on bind/extract or row-scan hot paths.
   - Use `[[no_unique_address]]` for stateless policies, operator tags, and codecs.
   - Cache static SQL shapes per `<Table, Dialect>` where SQL text is fixed; reuse prepared statements via `StatementPool<Driver>`.

2. **Pure Value-Type Domain Models (No Hidden State)**
   - Structs registered with `TESSERA_TABLE` MUST remain plain C++ value types with zero intrusive base classes, zero `Database*` pointers, and zero lazy-loading proxies.
   - Do **not** add an Identity Map or implicit dirty-tracking session cache. Eager/batched helpers (`FindRelated`, `FindParent`, `Preload`, `LoadGraph`, `PreloadThrough`) and transactional write helpers (`WriteWithChildren`, `WriteGraph`, `Link`, `SyncLinks`) are the standard pattern.

3. **Zero Mandatory Third-Party Headers**
   - Headers under `include/tessera/core/`, `dialect/`, `schema/`, `query/`, and `orm/` MUST depend solely on standard C++20 headers. Never require Boost, Poco, `fmt`, or `magic_enum` (`magic_enum` is auto-detected optionally via `__has_include`).
   - Native C client headers (`sqlite3.h`, `libpq-fe.h`, `mysql/mysql.h`) belong **only** inside their respective driver headers in `include/tessera/driver/`.

4. **Strict Opt-In Engine Policy**
   - SQLite 3 (`TESSERA_ENABLE_SQLITE=ON`) is the default backend.
   - PostgreSQL (`TESSERA_ENABLE_POSTGRES=OFF`) and MySQL/MariaDB (`TESSERA_ENABLE_MYSQL=OFF`) MUST remain strictly opt-in. Default builds and default `find_package(Tessera)` consumers must require only `sqlite3`.
   - Driver headers for opt-in backends must guard with `#if !defined(TESSERA_HAS_POSTGRES)` / `#if !defined(TESSERA_HAS_MYSQL)` (`static_assert` / `#error` unless enabled or under `TESSERA_DOXYGEN`).

5. **Multi-Engine Dialect Hygiene**
   - **Never** hardcode engine-specific SQL (`?`, `$1`, backticks, `LIMIT -1`, `PRAGMA`, `WITHOUT ROWID`, `ON CONFLICT`, `ON DUPLICATE KEY UPDATE`, `AUTO_INCREMENT`, `GENERATED ... AS IDENTITY`) in `core/`, `schema/`, `query/`, or `orm/`.
   - Route all dialect differences through `SqlDialect` and `SqlBuilder<Dialect>`.
   - Validate dynamic identifiers with `ValidateSqlIdentifier`; never concatenate user values into SQL strings—always bind parameters.

---

## 2. File Layout, Includes & Licensing

- **Include Path Rule (Strictly Enforced)**
  - `CMakeLists.txt` exposes both `include/` and `include/tessera/` (build & install interfaces).
  - Every `#include` inside `include/tessera/` MUST be rooted directly under `include/tessera/`:
    - Good: `#include "core/error.hpp"`, `#include "dialect/sql_builder.hpp"`, `#include "orm/database.hpp"`, `#include "query/relations.hpp"`
    - Forbidden: `#include "../core/error.hpp"`, `#include "../../..."`, `#include "error.hpp"` (bare sibling), or `#include "tessera/core/error.hpp"` inside `include/tessera/`.
  - External consumers, examples, and benchmarks include `<tessera/tessera.hpp>` (and `<tessera/driver/postgres_driver.hpp>` / `<tessera/driver/mysql_driver.hpp>` when opt-in engines are enabled).
- **SPDX License Header**
  - Every `.hpp`, `.h`, `.cpp`, and `CMakeLists.txt` / `.cmake` file MUST begin with:
    `// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial` (or `# SPDX-License-Identifier: ...` in CMake).
- **Code Formatting**
  - Follow `.clang-format` (4-space indentation, Allman braces, 120-column limit, sorted includes).

---

## 3. Safety, Concurrency & Error Contracts

- **Read-Only Enforcement**: Any new read-only query/relation method on `Database<Driver>` should be forwarded on `ReadOnlyDatabase<Driver>` when appropriate. Mutating methods (`Write*`, `Stage*`, `Update`, `Delete`, `Clear`, `ExecRaw`, `Link`, `Unlink`, `SyncLinks`, `InsertAsync`) MUST NOT exist on `ReadOnlyDatabase`, `ReadOnlyTable`, or `ReadOnlyQuery` — add a `compile_fail` test for every new write surface.
- **Error Separation**: Throw `DatabaseError` (with accurate `ErrorCategory`, native/extended code, SQL, and `SQLSTATE`) for engine/SQL/schema failures. Throw `CodecError` for field codec encode/decode failures so `AsyncWriter` never suppresses them.
- **Locking & Transactions**: Acquire `LockRead()` / `LockWrite()` via `WriterPreferringSharedMutex`. Preserve strict thread-affine LIFO ordering on nested `Transaction<Driver>` (`SAVEPOINT`) scopes.
- **Compile-Time Guardrails**: Prefer `static_assert` / C++20 `requires` constraints over runtime exceptions whenever invalid usage (column ownership, FK type/arity mismatch, ambiguous inferred FK, duplicate join table, read-only mutation, bad codec signature) can be caught at compile time.

---

## 4. Mandatory Quality Gates Before Finishing Any Task

Run the project skill `tessera-quality-gate` (`.agents/skills/tessera-quality-gate/SKILL.md`) before reporting work complete:

1. **Zero compiler warnings** in Release (`-O3`) under `tessera_warnings` (`-Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wcast-align`; MSVC `/W4 /permissive-`).
2. **100% CTest pass**, including unit, integration, concurrency, stub Postgres/MySQL, and all `compile_fail` tests.
3. **Zero Doxygen warnings** under `-DTESSERA_BUILD_DOCS=ON -DTESSERA_DOCS_WARN_AS_ERROR=ON` (every public class, concept, struct, enum, enumerator, function, member, and macro under `include/tessera/` MUST carry `///` Doxygen comments; wrap internal helpers in `/// @cond INTERNAL` ... `/// @endcond`).
4. **Zero `../` includes** anywhere in `include/`, `tests/`, `examples/`, or `benchmarks/`.
5. **Docs in sync**: Update `docs/features.md`, `docs/best_practices.md`, and `README.md` when adding or changing public capabilities.
6. **Review checklist**: Self-audit against `REVIEW.md` before handing off or opening a PR.
