# Contributing to Tessera

Thanks for your interest in contributing to **Tessera**! Bug reports, driver adapters, benchmarks, and pull requests are welcome.

## Ground Rules

- **Zero-overhead static polymorphism.** Core ORM, query builders, dialects, and driver contracts must use C++20 concepts, CRTP, and TMP—never introduce virtual dispatch on per-column bind/extract hot paths.
- **Zero mandatory third-party headers.** Nothing under `include/tessera/core/`, `include/tessera/dialect/`, `include/tessera/query/`, `include/tessera/schema/`, or `include/tessera/orm/` may require Boost, Poco, `fmt`, or `magic_enum`. Only driver backends include their native C client header (`sqlite3.h` for SQLite, opt-in `libpq-fe.h` for PostgreSQL).
- **Multi-engine cleanliness.** Never hardcode engine-specific SQL syntax (`?`, `LIMIT -1`, `PRAGMA`, `WITHOUT ROWID`) in core query/table/schema headers—route every dialect difference through `SqlDialect` and `SqlBuilder<Dialect>`.
- **Keep PostgreSQL opt-in.** `TESSERA_ENABLE_POSTGRES` defaults to `OFF`; default builds must require only `sqlite3`.
- **SPDX headers.** Every source and header file carries:
  `// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial`

## Building & Testing

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DTESSERA_BUILD_TESTS=ON -DTESSERA_BUILD_EXAMPLES=ON -DTESSERA_BUILD_BENCHMARKS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

### Code Coverage

```bash
cmake -B build-cov -DCMAKE_BUILD_TYPE=Debug -DTESSERA_ENABLE_COVERAGE=ON
cmake --build build-cov --target tessera_coverage
# HTML report: build-cov/coverage/index.html
```

### Documentation (Doxygen)

Every public class, concept, struct, enum, function, member, and macro under `include/tessera/` must carry `///` Doxygen comments. Build locally with warnings treated as errors:

```bash
cmake -B build-docs -DTESSERA_BUILD_DOCS=ON -DTESSERA_DOCS_WARN_AS_ERROR=ON -DTESSERA_BUILD_TESTS=OFF
cmake --build build-docs --target tessera_docs
# Output: build-docs/docs/html/index.html
```

### Paired Benchmark

```bash
./build/benchmarks/tessera_benchmark 20000 5
```

### Opt-In PostgreSQL & MySQL Testing

```bash
# PostgreSQL (requires libpq-dev)
cmake -B build-pg -DCMAKE_BUILD_TYPE=Release -DTESSERA_ENABLE_POSTGRES=ON -DTESSERA_BUILD_TESTS=ON
cmake --build build-pg --parallel
TESSERA_PG_TEST_DSN="postgresql://user:pass@localhost/db" ctest --test-dir build-pg --output-on-failure

# MySQL / MariaDB (requires libmysqlclient-dev or libmariadb-dev)
cmake -B build-mysql -DCMAKE_BUILD_TYPE=Release -DTESSERA_ENABLE_MYSQL=ON -DTESSERA_BUILD_TESTS=ON
cmake --build build-mysql --parallel
TESSERA_MYSQL_TEST_DSN="mysql://user:pass@127.0.0.1:3306/db" ctest --test-dir build-mysql --output-on-failure
```

## Licensing

Tessera is dual-licensed under **GNU GPL-3.0** (Community Edition) and a **Commercial/Enterprise License**. See [LICENSING.md](LICENSING.md) for details.
