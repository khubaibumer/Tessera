// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include <gtest/gtest.h>

#include "tessera/core/type_binding.hpp"
#include "tessera/dialect/mysql_dialect.hpp"
#include "tessera/dialect/postgres_dialect.hpp"
#include "tessera/dialect/sql_builder.hpp"
#include "tessera/dialect/sqlite_dialect.hpp"
#include "tessera/driver/mock_driver.hpp"
#include "tessera/driver/sqlite_driver.hpp"
#include "tessera/driver/statement_pool.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{
    struct TempFileGuard
    {
        std::filesystem::path path;

        explicit TempFileGuard(const std::string &stem)
        {
            const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
            path = std::filesystem::temp_directory_path() / (stem + "_" + std::to_string(nonce) + ".db");
        }

        ~TempFileGuard()
        {
            std::error_code ec;
            for (const auto &suffix : {"", "-wal", "-shm", "-journal", ".corrupt.bak", ".corrupt.bak-wal",
                                       ".corrupt.bak-shm", ".busy.bak", ".recovered.tmp"})
            {
                std::filesystem::remove(path.string() + suffix, ec);
            }
        }
    };
} // namespace

TEST(Phase2DialectTest, SqlBuilderRendersSqliteAndPostgresSyntax)
{
    // SQLite dialect
    {
        tessera::SqlBuilder<tessera::SqliteDialect> b;
        b.Raw("SELECT ")
            .Ident("id")
            .Raw(", ")
            .Ident("name")
            .Raw(" FROM ")
            .QualifiedTable("users", false)
            .Raw(" WHERE ")
            .Ident("age")
            .Raw(" >= ")
            .Param()
            .Raw(" AND ")
            .Ident("active")
            .Raw(" = ")
            .Param()
            .Pagination(std::nullopt, size_t{10})
            .Raw(';');

        EXPECT_EQ(b.ParameterCount(), 2);
        EXPECT_EQ(b.View(),
                  R"(SELECT "id", "name" FROM "main"."users" WHERE "age" >= ? AND "active" = ? LIMIT -1 OFFSET 10;)");
    }

    // PostgreSQL dialect
    {
        tessera::SqlBuilder<tessera::PostgresDialect> b;
        b.Raw("SELECT ")
            .Ident("id")
            .Raw(", ")
            .Ident("name")
            .Raw(" FROM ")
            .QualifiedTable("users", false)
            .Raw(" WHERE ")
            .Ident("age")
            .Raw(" >= ")
            .Param()
            .Raw(" AND ")
            .Ident("active")
            .Raw(" = ")
            .Param()
            .Pagination(std::nullopt, size_t{10})
            .Raw(';');

        EXPECT_EQ(b.ParameterCount(), 2);
        EXPECT_EQ(b.View(),
                  R"(SELECT "id", "name" FROM "public"."users" WHERE "age" >= $1 AND "active" = $2 OFFSET 10;)");
    }

    // Logical SqlType -> Dialect type names
    EXPECT_EQ(tessera::SqliteDialect::TypeName(tessera::SqlType::Boolean), "INTEGER");
    EXPECT_EQ(tessera::SqliteDialect::TypeName(tessera::SqlType::Int64), "INTEGER");
    EXPECT_EQ(tessera::SqliteDialect::TypeName(tessera::SqlType::Float64), "REAL");
    EXPECT_EQ(tessera::SqliteDialect::TypeName(tessera::SqlType::Blob), "BLOB");

    EXPECT_EQ(tessera::PostgresDialect::TypeName(tessera::SqlType::Boolean), "BOOLEAN");
    EXPECT_EQ(tessera::PostgresDialect::TypeName(tessera::SqlType::Int64), "BIGINT");
    EXPECT_EQ(tessera::PostgresDialect::TypeName(tessera::SqlType::Float64), "DOUBLE PRECISION");
    EXPECT_EQ(tessera::PostgresDialect::TypeName(tessera::SqlType::Blob), "BYTEA");

    // Upsert conflict clauses
    {
        std::string pgUpsert;
        tessera::PostgresDialect::AppendUpsertConflict(pgUpsert, {"tenant", "key"}, {"value"});
        EXPECT_EQ(pgUpsert, R"( ON CONFLICT("tenant", "key") DO UPDATE SET "value" = EXCLUDED."value")");

        std::string sqDoNothing;
        tessera::SqliteDialect::AppendUpsertConflict(sqDoNothing, {"id"}, {});
        EXPECT_EQ(sqDoNothing, R"( ON CONFLICT("id") DO NOTHING)");
    }

    // Rejects invalid identifiers
    tessera::SqlBuilder<tessera::SqliteDialect> bad;
    EXPECT_THROW(bad.Ident(""), std::invalid_argument);
    EXPECT_THROW(bad.Ident("bad\"name"), std::invalid_argument);
}

TEST(Phase2DriverTest, SqliteInMemoryWireRoundTripAndErrorMapping)
{
    tessera::SqliteDriver driver;
    tessera::SqliteOptions opts;
    opts.journalMode = tessera::SqliteJournalMode::Memory;
    driver.Open(":memory:", opts);

    ASSERT_TRUE(driver.IsOpen());
    EXPECT_FALSE(driver.IsReadOnly());
    EXPECT_FALSE(driver.InTransaction());

    driver.ExecuteRaw(
        "CREATE TABLE items ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, "
        "flag INTEGER NOT NULL, "
        "score REAL, "
        "name TEXT UNIQUE NOT NULL, "
        "raw BLOB, "
        "empty_blob BLOB"
        ");");
    EXPECT_TRUE(driver.TableExists("items"));
    EXPECT_FALSE(driver.TableExists("missing_table"));

    // Inspect columns and unique constraints
    const auto cols = driver.InspectTableColumns("items", false);
    ASSERT_EQ(cols.size(), 6U);
    EXPECT_EQ(cols[0].name, "id");
    EXPECT_EQ(cols[0].declaredType, "INTEGER");
    EXPECT_EQ(cols[0].primaryKeyOrder, 1);
    EXPECT_TRUE(cols[0].autoIncrement);
    EXPECT_EQ(cols[1].name, "flag");
    EXPECT_TRUE(cols[1].notNull);
    EXPECT_TRUE(driver.HasUniqueConstraintOn("items", {"id"}, true));
    EXPECT_TRUE(driver.HasUniqueConstraintOn("items", {"name"}, true));
    EXPECT_FALSE(driver.HasUniqueConstraintOn("items", {"score"}, true));

    // Insert with embedded NUL string, non-empty blob, and empty (non-NULL) blob
    const std::string nulText("hi\0there", 8);
    const std::vector<uint8_t> bytes{0x01, 0x00, 0xFE};
    const std::vector<uint8_t> emptyBytes{};

    {
        auto stmt = driver.Prepare(
            "INSERT INTO items (flag, score, name, raw, empty_blob) VALUES (?, ?, ?, ?, ?);");
        tessera::detail::TypeBinding<bool>::Bind(stmt->Binder(), 1, true);
        tessera::detail::TypeBinding<double>::Bind(stmt->Binder(), 2, 42.5);
        tessera::detail::TypeBinding<std::string>::Bind(stmt->Binder(), 3, nulText);
        tessera::detail::TypeBinding<std::vector<uint8_t>>::Bind(stmt->Binder(), 4, bytes);
        tessera::detail::TypeBinding<std::vector<uint8_t>>::Bind(stmt->Binder(), 5, emptyBytes);
        EXPECT_EQ(stmt->Step(), tessera::StepResult::Done);
        EXPECT_EQ(driver.LastInsertRowId(), 1);
        EXPECT_EQ(driver.AffectedRows(), 1);
    }

    // Duplicate UNIQUE insert maps to ErrorCategory::ConstraintViolation
    {
        auto stmt = driver.Prepare("INSERT INTO items (flag, name) VALUES (?, ?);");
        stmt->Binder().BindBool(1, false);
        stmt->Binder().BindText(2, nulText);
        try
        {
            (void)stmt->Step();
            FAIL() << "Expected DatabaseError on UNIQUE violation";
        }
        catch (const tessera::DatabaseError &err)
        {
            EXPECT_EQ(err.Category(), tessera::ErrorCategory::ConstraintViolation);
        }
    }

    // Read back and verify every field
    {
        auto stmt = driver.Prepare("SELECT id, flag, score, name, raw, empty_blob FROM items WHERE id = ?;");
        stmt->Binder().BindInt64(1, 1);
        ASSERT_EQ(stmt->Step(), tessera::StepResult::Row);
        const auto &r = stmt->Reader();
        EXPECT_EQ(r.GetInt64(0), 1);
        EXPECT_TRUE(r.GetBool(1));
        EXPECT_DOUBLE_EQ(r.GetDouble(2), 42.5);
        EXPECT_EQ(tessera::detail::TypeBinding<std::string>::Extract(r, 3), nulText);
        EXPECT_EQ(tessera::detail::TypeBinding<std::vector<uint8_t>>::Extract(r, 4), bytes);
        EXPECT_FALSE(r.IsNull(5));
        EXPECT_TRUE(tessera::detail::TypeBinding<std::vector<uint8_t>>::Extract(r, 5).empty());
        EXPECT_EQ(stmt->Step(), tessera::StepResult::Done);
    }

    // Syntax error mapping
    try
    {
        driver.ExecuteRaw("SELEC BROKEN SQL;");
        FAIL() << "Expected DatabaseError on syntax error";
    }
    catch (const tessera::DatabaseError &err)
    {
        EXPECT_EQ(err.Category(), tessera::ErrorCategory::SyntaxError);
    }

    driver.Close();
    EXPECT_FALSE(driver.IsOpen());
    EXPECT_THROW(driver.ExecuteRaw("SELECT 1;"), tessera::DatabaseError);
}

TEST(Phase2DriverTest, SqliteFileWalReadOnlyAndCorruptionReset)
{
    TempFileGuard tmp("tessera_p2_wal");

    // Writer creates WAL file with size limit
    {
        tessera::SqliteDriver writer;
        tessera::SqliteOptions opts;
        opts.journalMode = tessera::SqliteJournalMode::Wal;
        opts.autoVacuum = tessera::SqliteAutoVacuum::Incremental;
        opts.maxSizeBytes = 1024 * 1024;
        writer.Open(tmp.path.string(), opts);

        writer.ExecuteRaw("CREATE TABLE kv (k TEXT PRIMARY KEY, v INTEGER);");
        writer.ExecuteRaw("INSERT INTO kv VALUES ('a', 123);");

        EXPECT_EQ(writer.GetAutoVacuum(), tessera::SqliteAutoVacuum::Incremental);
        EXPECT_GE(writer.PageSize(), 512);
        EXPECT_GT(writer.PageCount(), 0);
        EXPECT_LE(writer.MaxSizeBytes(), 1024 * 1024);

        std::vector<std::string> errors;
        EXPECT_TRUE(writer.VerifyIntegrity(errors, false));
        EXPECT_TRUE(errors.empty());
        EXPECT_NO_THROW(writer.Checkpoint());
        EXPECT_NO_THROW(writer.IncrementalVacuum(1));
        EXPECT_NO_THROW(writer.ReleaseMemory());

        // Concurrent ReadOnly open on the same WAL database
        tessera::SqliteDriver reader;
        tessera::SqliteReadOnlyOptions roOpts;
        roOpts.requireWal = true;
        roOpts.verifyIntegrityOnOpen = true;
        reader.OpenReadOnly(tmp.path.string(), roOpts);
        EXPECT_TRUE(reader.IsReadOnly());

        auto q = reader.Prepare("SELECT v FROM kv WHERE k = ?;");
        q->Binder().BindText(1, "a");
        ASSERT_EQ(q->Step(), tessera::StepResult::Row);
        EXPECT_EQ(q->Reader().GetInt64(0), 123);

        // Writes on ReadOnly connection are rejected by SQLite
        try
        {
            reader.ExecuteRaw("INSERT INTO kv VALUES ('b', 456);");
            FAIL() << "Expected ReadOnly DatabaseError";
        }
        catch (const tessera::DatabaseError &err)
        {
            EXPECT_EQ(err.Category(), tessera::ErrorCategory::ReadOnly);
        }
    }

    // Corrupt file header is archived and cleanly recreated on writable Open
    {
        TempFileGuard corruptTmp("tessera_p2_corrupt");
        {
            std::ofstream out(corruptTmp.path, std::ios::binary);
            out << "NOT_A_SQLITE_FILE_HEADER_1234567890";
        }

        std::vector<std::string> logs;
        tessera::SqliteDriver driver;
        tessera::SqliteOptions opts;
        opts.archiveCorruptedDatabase = true;
        opts.logger = [&](std::string_view msg) { logs.emplace_back(msg); };
        driver.Open(corruptTmp.path.string(), opts);

        EXPECT_TRUE(driver.IsOpen());
        EXPECT_TRUE(std::filesystem::exists(corruptTmp.path.string() + ".corrupt.bak"));
        EXPECT_FALSE(logs.empty());
    }

    // ReadOnly rejects :memory:
    {
        tessera::SqliteDriver ro;
        EXPECT_THROW(ro.OpenReadOnly(":memory:", {}), std::invalid_argument);
    }
}

TEST(Phase2DriverTest, StatementPoolReuseEvictionAndSafeShutdown)
{
    tessera::SqliteDriver driver;
    driver.Open(":memory:", {});
    driver.ExecuteRaw("CREATE TABLE t (id INTEGER PRIMARY KEY, v INTEGER);");

    tessera::detail::StatementPool<tessera::SqliteDriver> pool(driver, /*maxSqlEntries=*/2, /*maxIdlePerSql=*/2);

    tessera::SqliteStatement *firstPtr = nullptr;
    {
        auto lease = pool.Acquire("SELECT v FROM t WHERE id = ?;");
        firstPtr = lease.Get();
        ASSERT_NE(firstPtr, nullptr);
    }
    // Second acquire of the same SQL reuses the exact prepared statement
    {
        auto lease = pool.Acquire("SELECT v FROM t WHERE id = ?;");
        EXPECT_EQ(lease.Get(), firstPtr);
    }

    // Bounded eviction when exceeding maxSqlEntries (2)
    {
        auto s1 = pool.Acquire("SELECT 1;");
        auto s2 = pool.Acquire("SELECT 2;");
        EXPECT_LE(pool.CachedEntryCount(), 2U);
    }
    {
        auto s3 = pool.Acquire("SELECT 3;");
        EXPECT_LE(pool.CachedEntryCount(), 2U);
    }

    // Safe shutdown while a lease is still outstanding
    auto activeLease = pool.Acquire("SELECT 1;");
    pool.Shutdown();
    EXPECT_THROW((void)pool.Acquire("SELECT 1;"), tessera::DatabaseError);
    // Destroying activeLease after Shutdown must not crash or touch dead pool entries
}

TEST(Phase2DriverTest, MockDriverWithPostgresDialect)
{
    using PgMock = tessera::MockDriver<tessera::PostgresDialect>;
    static_assert(tessera::DatabaseDriverConcept<PgMock>);

    PgMock driver;
    driver.Open("postgresql://mock/test", {});
    tessera::detail::StatementPool<PgMock> pool(driver);

    driver.EnqueueRows({
        {tessera::MockValue::Int(7), tessera::MockValue::Text("alice")},
    });

    tessera::SqlBuilder<tessera::PostgresDialect> builder;
    builder.Raw("SELECT ")
        .Ident("id")
        .Raw(", ")
        .Ident("name")
        .Raw(" FROM ")
        .QualifiedTable("users", false)
        .Raw(" WHERE ")
        .Ident("id")
        .Raw(" = ")
        .Param()
        .Raw(';');

    auto stmt = pool.Acquire(builder.View());
    stmt.Binder().BindInt64(1, 7);
    ASSERT_EQ(stmt.Step(), tessera::StepResult::Row);
    EXPECT_EQ(stmt.Reader().GetInt64(0), 7);
    EXPECT_EQ(stmt.Reader().GetText(1), "alice");
    EXPECT_EQ(stmt.Step(), tessera::StepResult::Done);

    ASSERT_EQ(driver.History().size(), 1U);
    EXPECT_EQ(driver.History()[0].sql, R"(SELECT "id", "name" FROM "public"."users" WHERE "id" = $1;)");
    ASSERT_EQ(driver.History()[0].boundParams.size(), 1U);
    EXPECT_EQ(driver.History()[0].boundParams[0].intVal, 7);
}

TEST(Phase2DialectTest, AllDialectsCompleteSurfaceAndReferentialActions)
{
    using tessera::ReferentialAction;
    using tessera::SqlType;

    const std::vector<SqlType> allTypes{
        SqlType::Boolean, SqlType::Int8,      SqlType::Int16,   SqlType::Int32,  SqlType::Int64,
        SqlType::UInt8,   SqlType::UInt16,    SqlType::UInt32,  SqlType::UInt64, SqlType::Float32,
        SqlType::Float64, SqlType::Text,      SqlType::Blob,    SqlType::Timestamp,
    };

    auto exerciseDialect = [&]<tessera::SqlDialect D>()
    {
        for (const auto t : allTypes)
        {
            EXPECT_FALSE(D::TypeName(t).empty());
        }
        EXPECT_FALSE(D::KeyedTextTypeName().empty());
        EXPECT_FALSE(D::AutoIncrementClause().empty());
        EXPECT_FALSE(D::ScalarMaxFunc().empty());
        EXPECT_FALSE(D::AlwaysTrueSql().empty());
        EXPECT_FALSE(D::AlwaysFalseSql().empty());
        EXPECT_FALSE(D::BeginWriteTransactionSql().empty());
        EXPECT_FALSE(D::BeginReadTransactionSql().empty());
        EXPECT_FALSE(D::CommitTransactionSql().empty());
        EXPECT_FALSE(D::RollbackTransactionSql().empty());
        EXPECT_NE(D::SavepointSql("sp1").find("sp1"), std::string::npos);
        EXPECT_NE(D::ReleaseSavepointSql("sp1").find("sp1"), std::string::npos);
        EXPECT_NE(D::RollbackToSavepointSql("sp1").find("sp1"), std::string::npos);
        EXPECT_NE(D::DropTableSql("tbl", false).find("tbl"), std::string::npos);
        EXPECT_NE(D::DropTableSql("tbl", true).find("tbl"), std::string::npos);

        EXPECT_EQ(D::ReferentialActionSql(ReferentialAction::NoAction), "NO ACTION");
        EXPECT_EQ(D::ReferentialActionSql(ReferentialAction::Restrict), "RESTRICT");
        EXPECT_EQ(D::ReferentialActionSql(ReferentialAction::Cascade), "CASCADE");
        EXPECT_EQ(D::ReferentialActionSql(ReferentialAction::SetNull), "SET NULL");
        EXPECT_EQ(D::ReferentialActionSql(ReferentialAction::SetDefault), "SET DEFAULT");

        std::string idxSql;
        D::AppendCreateIndex(idxSql, "idx_u", "tbl", {"a", "b"}, true, false);
        EXPECT_FALSE(idxSql.empty());
        idxSql.clear();
        D::AppendCreateIndex(idxSql, "idx_t", "tbl", {"a"}, false, true);
        EXPECT_FALSE(idxSql.empty());

        std::string upsert;
        D::AppendUpsertConflict(upsert, {"k1", "k2"}, {});
        EXPECT_FALSE(upsert.empty());
        upsert.clear();
        D::AppendUpsertConflict(upsert, {"k1"}, {"v1", "v2"});
        EXPECT_FALSE(upsert.empty());

        std::string pg;
        D::AppendPagination(pg, std::nullopt, std::nullopt);
        EXPECT_TRUE(pg.empty());
        D::AppendPagination(pg, size_t{10}, std::nullopt);
        EXPECT_NE(pg.find("LIMIT 10"), std::string::npos);
        pg.clear();
        D::AppendPagination(pg, std::nullopt, size_t{5});
        EXPECT_NE(pg.find("OFFSET 5"), std::string::npos);
        pg.clear();
        D::AppendPagination(pg, size_t{10}, size_t{5});
        EXPECT_NE(pg.find("OFFSET 5"), std::string::npos);
    };

    exerciseDialect.template operator()<tessera::SqliteDialect>();
    exerciseDialect.template operator()<tessera::PostgresDialect>();
    exerciseDialect.template operator()<tessera::MysqlDialect>();

    // ParseReferentialAction across ANSI strings & PostgreSQL single-char codes
    using tessera::detail::ParseReferentialAction;
    EXPECT_EQ(ParseReferentialAction("CASCADE"), ReferentialAction::Cascade);
    EXPECT_EQ(ParseReferentialAction("c"), ReferentialAction::Cascade);
    EXPECT_EQ(ParseReferentialAction("restrict"), ReferentialAction::Restrict);
    EXPECT_EQ(ParseReferentialAction("r"), ReferentialAction::Restrict);
    EXPECT_EQ(ParseReferentialAction("SET NULL"), ReferentialAction::SetNull);
    EXPECT_EQ(ParseReferentialAction("n"), ReferentialAction::SetNull);
    EXPECT_EQ(ParseReferentialAction("SET DEFAULT"), ReferentialAction::SetDefault);
    EXPECT_EQ(ParseReferentialAction("d"), ReferentialAction::SetDefault);
    EXPECT_EQ(ParseReferentialAction("NO ACTION"), ReferentialAction::NoAction);
    EXPECT_EQ(ParseReferentialAction("a"), ReferentialAction::NoAction);
}

TEST(Phase2DriverTest, SqliteOptionsValidationMaintenanceAndRecoveryPaths)
{
    // Exercise all PRAGMA enum string conversions
    using tessera::detail::ToPragmaString;
    EXPECT_EQ(ToPragmaString(tessera::SqliteJournalMode::Delete), "DELETE");
    EXPECT_EQ(ToPragmaString(tessera::SqliteJournalMode::Truncate), "TRUNCATE");
    EXPECT_EQ(ToPragmaString(tessera::SqliteJournalMode::Persist), "PERSIST");
    EXPECT_EQ(ToPragmaString(tessera::SqliteJournalMode::Memory), "MEMORY");
    EXPECT_EQ(ToPragmaString(tessera::SqliteJournalMode::Wal), "WAL");
    EXPECT_EQ(ToPragmaString(tessera::SqliteJournalMode::Off), "OFF");

    EXPECT_EQ(ToPragmaString(tessera::SqliteSynchronous::Off), "OFF");
    EXPECT_EQ(ToPragmaString(tessera::SqliteSynchronous::Normal), "NORMAL");
    EXPECT_EQ(ToPragmaString(tessera::SqliteSynchronous::Full), "FULL");
    EXPECT_EQ(ToPragmaString(tessera::SqliteSynchronous::Extra), "EXTRA");

    EXPECT_EQ(ToPragmaString(tessera::SqliteTempStore::Default), "DEFAULT");
    EXPECT_EQ(ToPragmaString(tessera::SqliteTempStore::File), "FILE");
    EXPECT_EQ(ToPragmaString(tessera::SqliteTempStore::Memory), "MEMORY");

    EXPECT_EQ(ToPragmaString(tessera::SqliteForeignKeys::On), "ON");
    EXPECT_EQ(ToPragmaString(tessera::SqliteForeignKeys::Off), "OFF");

    // Exercise MapSqliteErrorCategory across SQLite result codes
    using tessera::ErrorCategory;
    using tessera::detail::MapSqliteErrorCategory;
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_CONSTRAINT), ErrorCategory::ConstraintViolation);
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_BUSY), ErrorCategory::Busy);
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_LOCKED), ErrorCategory::Locked);
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_CORRUPT), ErrorCategory::Corruption);
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_NOTADB), ErrorCategory::Corruption);
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_READONLY), ErrorCategory::ReadOnly);
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_FULL), ErrorCategory::IoError);
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_IOERR), ErrorCategory::IoError);
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_CANTOPEN), ErrorCategory::IoError);
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_MISUSE), ErrorCategory::Misuse);
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_ERROR), ErrorCategory::SyntaxError);
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_MISMATCH), ErrorCategory::TypeMismatch);
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_RANGE), ErrorCategory::Overflow);
    EXPECT_EQ(MapSqliteErrorCategory(SQLITE_PERM), ErrorCategory::Unknown);

    // Invalid SqliteOptions validation errors
    {
        tessera::SqliteDriver d;
        tessera::SqliteOptions bad;
        bad.logger = [](std::string_view) {};

        bad.busyTimeoutMs = -1;
        EXPECT_THROW(d.Open(":memory:", bad), std::invalid_argument);
        bad.busyTimeoutMs = 1000;

        bad.pageSize = 3000; // not power of two
        EXPECT_THROW(d.Open(":memory:", bad), std::invalid_argument);
        bad.pageSize = 4096;

        bad.maxPageCount = 0;
        EXPECT_THROW(d.Open(":memory:", bad), std::invalid_argument);

        bad.maxPageCount = 100;
        bad.maxSizeBytes = 65536; // mutually exclusive
        EXPECT_THROW(d.Open(":memory:", bad), std::invalid_argument);

        bad.maxPageCount = std::nullopt;
        bad.maxSizeBytes = 100; // smaller than min page size
        EXPECT_THROW(d.Open(":memory:", bad), std::invalid_argument);
    }

    // Maintenance: Vacuum, IncrementalVacuum on non-incremental DB, FreelistCount, UsedSizeBytes, thorough integrity,
    // BindNull/BindDouble/ColumnKind for all wire kinds
    {
        TempFileGuard tmp("tessera_p2_maint");
        std::vector<std::string> logs;

        tessera::SqliteDriver d;
        tessera::SqliteOptions opts;
        opts.journalMode = tessera::SqliteJournalMode::Delete;
        opts.synchronous = tessera::SqliteSynchronous::Normal;
        opts.autoVacuum = tessera::SqliteAutoVacuum::None;
        opts.logger = [&](std::string_view m) { logs.emplace_back(m); };
        d.Open(tmp.path.string(), opts);

        d.ExecuteRaw("CREATE TABLE m (a INTEGER, b REAL, c TEXT, d BLOB, e TEXT);");
        {
            auto ins = d.Prepare("INSERT INTO m VALUES (?, ?, ?, ?, ?);");
            const std::vector<std::byte> blob{std::byte{0x42}};
            ins->Binder().BindInt64(1, 9);
            ins->Binder().BindDouble(2, 2.5);
            ins->Binder().BindText(3, "hi");
            ins->Binder().BindBlob(4, blob);
            ins->Binder().BindNull(5);
            EXPECT_EQ(ins->Step(), tessera::StepResult::Done);
        }
        {
            auto sel = d.Prepare("SELECT a, b, c, d, e FROM m;");
            ASSERT_EQ(sel->Step(), tessera::StepResult::Row);
            const auto &r = sel->Reader();
            EXPECT_EQ(r.ColumnKind(0), tessera::WireValueKind::Integer);
            EXPECT_EQ(r.ColumnKind(1), tessera::WireValueKind::Real);
            EXPECT_EQ(r.ColumnKind(2), tessera::WireValueKind::Text);
            EXPECT_EQ(r.ColumnKind(3), tessera::WireValueKind::Blob);
            EXPECT_EQ(r.ColumnKind(4), tessera::WireValueKind::Null);
            EXPECT_TRUE(r.IsNull(4));
        }

        // IncrementalVacuum logs & returns safely when auto_vacuum != Incremental
        EXPECT_NO_THROW(d.IncrementalVacuum(1));
        EXPECT_FALSE(logs.empty());
        EXPECT_GE(d.FreelistCount(), 0);
        EXPECT_GT(d.UsedSizeBytes(), 0);

        std::vector<std::string> errors;
        EXPECT_TRUE(d.VerifyIntegrity(errors, /*thorough=*/true));
        EXPECT_TRUE(errors.empty());
        EXPECT_NO_THROW(d.Vacuum());
        d.Close();

        // Reopen populated DB with different requested autoVacuum logs warning cleanly
        logs.clear();
        opts.autoVacuum = tessera::SqliteAutoVacuum::Full;
        d.Open(tmp.path.string(), opts);
        EXPECT_FALSE(logs.empty());
        d.Close();

        // OpenReadOnly with requireWal = true fails on DELETE-mode DB
        tessera::SqliteDriver ro;
        tessera::SqliteReadOnlyOptions roOpts;
        roOpts.requireWal = true;
        roOpts.logger = [](std::string_view) {};
        EXPECT_THROW(ro.OpenReadOnly(tmp.path.string(), roOpts), std::runtime_error);

        // OpenReadOnly with negative busyTimeoutMs fails
        roOpts.busyTimeoutMs = -5;
        EXPECT_THROW(ro.OpenReadOnly(tmp.path.string(), roOpts), std::invalid_argument);
    }

    // Corrupt file with autoRecoverOnCorruption=true & archiveCorruptedDatabase=false removes corrupt file cleanly
    {
        TempFileGuard corruptTmp("tessera_p2_norecover");
        {
            std::ofstream out(corruptTmp.path, std::ios::binary);
            out << "BAD_HEADER_BYTES_1234567890";
        }
        tessera::SqliteDriver d;
        tessera::SqliteOptions opts;
        opts.autoRecoverOnCorruption = true;
        opts.archiveCorruptedDatabase = false;
        opts.logger = [](std::string_view) {};
        d.Open(corruptTmp.path.string(), opts);
        EXPECT_TRUE(d.IsOpen());
        EXPECT_FALSE(std::filesystem::exists(corruptTmp.path.string() + ".corrupt.bak"));
    }
}
