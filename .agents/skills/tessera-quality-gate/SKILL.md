---
name: tessera-quality-gate
description: >-
  Runbook for implementing, verifying, and gating changes in the Tessera C++20
  multi-engine SQL ORM repository. Use this skill before completing any feature,
  driver, dialect, query builder, or bugfix change in Tessera to verify zero
  warnings, include hygiene, multi-dialect SQL correctness, compile-fail guards,
  Doxygen warnings-as-errors, install packaging, and benchmark parity.
---

# Tessera Quality Gate Skill

Follow this checklist whenever modifying code, CMake configuration, or documentation in **Tessera**.

---

## 1. Static Hygiene Audit

Run the bundled hygiene check script before building:

```bash
bash .agents/skills/tessera-quality-gate/scripts/check_hygiene.sh
```

See [check_hygiene.sh](./scripts/check_hygiene.sh). It verifies:
1. **No relative parent includes (`../`)** anywhere in `include/`, `tests/`, `examples/`, or `benchmarks/`.
2. **No redundant `tessera/` prefix** inside `include/tessera/` (internal headers include `"core/..."`, `"dialect/..."`, `"driver/..."`, `"orm/..."`, `"query/..."`, `"schema/..."`).
3. **No `virtual` keyword** in `include/tessera/`.
4. **No third-party or native driver headers** (`sqlite3`, `libpq`, `mysql`, `boost/`, `Poco/`, `fmt/`) in `core/`, `dialect/`, `schema/`, `query/`, or `orm/`.
5. **SPDX header present** on every source, header, and CMake file.

---

## 2. Release Build & Full CTest Suite

Configure and build with strict warnings, all test suites, examples, benchmarks, and Doxygen docs enabled:

```bash
cmake -S . -B build-verify \
  -DCMAKE_BUILD_TYPE=Release \
  -DTESSERA_BUILD_TESTS=ON \
  -DTESSERA_BUILD_EXAMPLES=ON \
  -DTESSERA_BUILD_BENCHMARKS=ON \
  -DTESSERA_BUILD_DOCS=ON \
  -DTESSERA_DOCS_WARN_AS_ERROR=ON

cmake --build build-verify --parallel
ctest --test-dir build-verify --output-on-failure
```

**Pass criteria:**
- **0 compiler warnings** across all targets.
- **100% of CTest cases pass**, including all `compile_fail` tests.
- Smoke-run examples:
  ```bash
  ./build-verify/examples/tessera_example_quickstart
  ./build-verify/examples/tessera_example_telemetry_stream
  ```

---

## 3. Doxygen Documentation Gate (Warnings as Errors)

```bash
cmake --build build-verify --target tessera_docs
test ! -s build-verify/docs/doxygen-warnings.log
```

**Reminders for Doxygen 1.15.0 (CI):**
- Document **every** public `enum` and every individual enumerator (`///< ...`), every C++20 `concept`, class/struct, member variable, public method, free function, and macro.
- Wrap implementation-only `tessera::detail` blocks (especially partial specializations with C++20 `requires` clauses) in `/// @cond INTERNAL` ... `/// @endcond`.
- Avoid unescaped pipes inside angle brackets in Markdown docs (e.g., write `std::vector` of `uint8_t`, `char`, or `std::byte`).

---

## 4. Multi-Dialect Verification

When adding or changing SQL generation, schema DDL, query builders, joins, or relation/graph helpers:

1. Verify SQL output against **all three dialects** using `MockDriver`:
   - `MockDriver<SqliteDialect>` (`?`, `"ident"`, `ON CONFLICT`)
   - `MockDriver<PostgresDialect>` (`$1, $2, ...` monotonic numbering, `"public"."table"`, `ON CONFLICT`)
   - `MockDriver<MysqlDialect>` (`?`, backtick `` `ident` ``, `VARCHAR(255)` keyed text, `ON DUPLICATE KEY UPDATE`)
2. If touching `DatabaseDriverConcept`, update **all four drivers**:
   - `include/tessera/driver/sqlite_driver.hpp`
   - `include/tessera/driver/postgres_driver.hpp`
   - `include/tessera/driver/mysql_driver.hpp`
   - `include/tessera/driver/mock_driver.hpp`
3. If `libpq-dev` / `libmysqlclient-dev` are available locally, also test opt-in builds with `-DTESSERA_ENABLE_POSTGRES=ON` and `-DTESSERA_ENABLE_MYSQL=ON`.

---

## 5. Install & Downstream `find_package` Verification

Whenever changing `CMakeLists.txt`, include paths, exported targets, or adding new headers:

```bash
cmake --install build-verify --prefix /tmp/tessera-stage
mkdir -p /tmp/tessera-consumer
cat <<'EOF' > /tmp/tessera-consumer/CMakeLists.txt
cmake_minimum_required(VERSION 3.22)
project(consumer CXX)
find_package(Tessera CONFIG REQUIRED)
add_executable(app main.cpp)
target_link_libraries(app PRIVATE Tessera::tessera)
EOF
cat <<'EOF' > /tmp/tessera-consumer/main.cpp
#include <tessera/tessera.hpp>
int main() {
    tessera::Database db(":memory:");
    return db.IsOpen() ? 0 : 1;
}
EOF
cmake -S /tmp/tessera-consumer -B /tmp/tessera-consumer/build -DCMAKE_PREFIX_PATH=/tmp/tessera-stage
cmake --build /tmp/tessera-consumer/build
/tmp/tessera-consumer/build/app
rm -rf /tmp/tessera-stage /tmp/tessera-consumer
```

---

## 6. Performance Parity Check (When Touching Hot Paths)

If changes touch `TypeBinding`, `FieldCodec`, `StatementPool`, `SqliteDriver`, `Table`, `QueryBuilder`, or `WriterPreferringSharedMutex`:

```bash
./build-verify/benchmarks/tessera_benchmark 20000 5
```

Confirm transactional inserts, full scan, updates, deletes, and end-to-end stay near **~1.0x vs. raw `sqlite3`** with no regressions.

---

## 7. Cleanup & Documentation Sync

1. Remove temporary build directories (`rm -rf build-verify`).
2. Update `docs/features.md`, `docs/best_practices.md`, and `README.md` if public APIs or capabilities changed.
3. Perform a final pass against `REVIEW.md`.
