// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include <gtest/gtest.h>

#include "tessera/driver/postgres_driver.hpp"
#include "tessera/tessera.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
    struct PgAccount
    {
        int64_t id{};
        std::string email;
        bool active{true};
    };
} // namespace

TESSERA_TABLE(PgAccount, "pg_accounts",
              TESSERA_FIELD(&PgAccount::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&PgAccount::email, tessera::NOT_NULL, tessera::UNIQUE),
              TESSERA_FIELD(&PgAccount::active, tessera::NOT_NULL))

TEST(Phase6PostgresTest, SqlStateMappingCoversAllCategories)
{
    using tessera::ErrorCategory;
    using tessera::detail::MapPostgresSqlState;

    EXPECT_EQ(MapPostgresSqlState("23505"), ErrorCategory::ConstraintViolation);
    EXPECT_EQ(MapPostgresSqlState("23503"), ErrorCategory::ConstraintViolation);
    EXPECT_EQ(MapPostgresSqlState("40001"), ErrorCategory::Locked);
    EXPECT_EQ(MapPostgresSqlState("40P01"), ErrorCategory::Locked);
    EXPECT_EQ(MapPostgresSqlState("55P03"), ErrorCategory::Busy);
    EXPECT_EQ(MapPostgresSqlState("57014"), ErrorCategory::Timeout);
    EXPECT_EQ(MapPostgresSqlState("08006"), ErrorCategory::ConnectionFailed);
    EXPECT_EQ(MapPostgresSqlState("42601"), ErrorCategory::SyntaxError);
    EXPECT_EQ(MapPostgresSqlState("22003"), ErrorCategory::Overflow);
    EXPECT_EQ(MapPostgresSqlState("22P02"), ErrorCategory::TypeMismatch);
    EXPECT_EQ(MapPostgresSqlState("25006"), ErrorCategory::ReadOnly);
    EXPECT_EQ(MapPostgresSqlState("25P02"), ErrorCategory::TransactionError);
    EXPECT_EQ(MapPostgresSqlState("53100"), ErrorCategory::IoError);
    EXPECT_EQ(MapPostgresSqlState("XX001"), ErrorCategory::Corruption);
    EXPECT_EQ(MapPostgresSqlState("00000"), ErrorCategory::Unknown);
}

TEST(Phase6PostgresTest, WireEncodersAndParsersRoundTrip)
{
    using namespace tessera::detail;

    // BYTEA hex round-trip
    const std::vector<std::byte> raw{std::byte{0x00}, std::byte{0xAB}, std::byte{0xFF}, std::byte{0x10}};
    const std::string encoded = EncodePostgresByteaHex(raw);
    EXPECT_EQ(encoded, "\\x00abff10");
    EXPECT_EQ(DecodePostgresByteaHex(encoded), raw);
    EXPECT_TRUE(DecodePostgresByteaHex("\\x").empty());
    EXPECT_THROW((void)DecodePostgresByteaHex("not-hex"), std::invalid_argument);
    EXPECT_THROW((void)DecodePostgresByteaHex("\\xabc"), std::invalid_argument);

    // Boolean / Int64 / Double parsers
    EXPECT_TRUE(ParsePostgresBool("t"));
    EXPECT_TRUE(ParsePostgresBool("true"));
    EXPECT_FALSE(ParsePostgresBool("f"));
    EXPECT_FALSE(ParsePostgresBool("false"));
    EXPECT_THROW((void)ParsePostgresBool("maybe"), std::invalid_argument);

    EXPECT_EQ(ParsePostgresInt64("-9223372036854775807"), -9223372036854775807LL);
    EXPECT_THROW((void)ParsePostgresInt64("12x"), std::invalid_argument);

    EXPECT_DOUBLE_EQ(ParsePostgresDouble("3.14159"), 3.14159);
    EXPECT_THROW((void)ParsePostgresDouble("abc"), std::invalid_argument);

    EXPECT_EQ(QuotePostgresLiteral("app's"), "'app''s'");
}

#if defined(TESSERA_USING_STUB_LIBPQ)
TEST(Phase6PostgresTest, PostgresDriverContractAndOrmIntegrationWithStubLibpq)
{
    static_assert(tessera::DatabaseDriverConcept<tessera::PostgresDriver>);

    // Connection failure maps to ConnectionFailed
    {
        tessera::PostgresDriver bad;
        try
        {
            bad.Open("fail://localhost/db", {});
            FAIL() << "Expected ConnectionFailed DatabaseError";
        }
        catch (const tessera::DatabaseError &err)
        {
            EXPECT_EQ(err.Category(), tessera::ErrorCategory::ConnectionFailed);
        }
    }

    // Full Database<PostgresDriver> instantiation with session options
    tessera::PostgresOptions opts;
    opts.applicationName = "tessera_test";
    opts.statementTimeoutMs = 3000;
    tessera::Database<tessera::PostgresDriver> db("postgresql://localhost/test", opts);
    EXPECT_TRUE(db.IsOpen());
    EXPECT_FALSE(db.IsReadOnly());

    auto *conn = db.Backend().RawHandle();
    ASSERT_NE(conn, nullptr);
    ASSERT_GE(conn->executedSql.size(), 2U);
    EXPECT_EQ(conn->executedSql[0], "SET application_name = 'tessera_test';");
    EXPECT_EQ(conn->executedSql[1], "SET statement_timeout = 3000;");

    // Unique SQLSTATE mapping via ExecuteRaw
    try
    {
        db.ExecRaw("INSERT FAIL_UNIQUE;");
        FAIL() << "Expected ConstraintViolation";
    }
    catch (const tessera::DatabaseError &err)
    {
        EXPECT_EQ(err.Category(), tessera::ErrorCategory::ConstraintViolation);
        EXPECT_EQ(err.SqlState(), "23505");
    }

    // Table<PgAccount, PostgresDriver> auto-inc insert uses RETURNING "id"
    auto accounts = db.Table<PgAccount>();
    PgAccount a{0, "pg@example.com", true};
    EXPECT_EQ(accounts.Write(a), 77);
    EXPECT_EQ(a.id, 77);
    EXPECT_EQ(accounts.Count(), 77);

    // ReadOnlyDatabase<PostgresDriver> sets READ ONLY transaction characteristics
    tessera::ReadOnlyDatabase<tessera::PostgresDriver> ro("postgresql://localhost/test");
    EXPECT_TRUE(ro.IsReadOnly());
    const auto &roSql = ro.Backend().RawHandle()->executedSql;
    bool sawReadOnlySet = false;
    for (const auto &s : roSql)
    {
        if (s.find("SET SESSION CHARACTERISTICS AS TRANSACTION READ ONLY;") != std::string::npos)
        {
            sawReadOnlySet = true;
        }
    }
    EXPECT_TRUE(sawReadOnlySet);

    // Negative statementTimeoutMs rejected cleanly
    {
        tessera::PostgresDriver badTimeout;
        tessera::PostgresOptions badOpts;
        badOpts.statementTimeoutMs = -10;
        EXPECT_THROW(badTimeout.Open("postgresql://localhost/test", badOpts), std::invalid_argument);
    }

    // searchPath session setting
    {
        tessera::PostgresDriver sp;
        tessera::PostgresOptions spOpts;
        spOpts.searchPath = "app_schema, public";
        sp.Open("postgresql://localhost/test", spOpts);
        EXPECT_TRUE(sp.IsOpen());
    }

    // Wire round-trip across all binder & reader column types
    {
        auto stmt = db.Backend().Prepare("SELECT * FROM wire_probe WHERE a=$1 AND b=$2 AND c=$3 AND d=$4 AND e=$5 AND f=$6;");
        const std::vector<std::byte> blob{std::byte{0xAA}, std::byte{0xBB}};
        stmt->Binder().BindNull(1);
        stmt->Binder().BindBool(2, true);
        stmt->Binder().BindInt64(3, 42);
        stmt->Binder().BindDouble(4, 3.5);
        stmt->Binder().BindText(5, "hello");
        stmt->Binder().BindBlob(6, blob);

        ASSERT_EQ(stmt->Step(), tessera::StepResult::Row);
        const auto &r = stmt->Reader();
        EXPECT_EQ(r.ColumnKind(0), tessera::WireValueKind::Boolean);
        EXPECT_TRUE(r.GetBool(0));
        EXPECT_EQ(r.ColumnKind(1), tessera::WireValueKind::Integer);
        EXPECT_EQ(r.GetInt64(1), 42);
        EXPECT_EQ(r.ColumnKind(2), tessera::WireValueKind::Real);
        EXPECT_DOUBLE_EQ(r.GetDouble(2), 3.5);
        EXPECT_EQ(r.ColumnKind(3), tessera::WireValueKind::Text);
        EXPECT_EQ(r.GetText(3), "hello");
        EXPECT_EQ(r.ColumnKind(4), tessera::WireValueKind::Blob);
        EXPECT_EQ(r.GetBlob(4).size(), 2U);
        EXPECT_TRUE(r.IsNull(5));
        EXPECT_EQ(r.ColumnKind(5), tessera::WireValueKind::Null);
        EXPECT_EQ(stmt->Step(), tessera::StepResult::Done);
        stmt->Reset();
    }

    // Schema inspection methods against stub catalog responses
    EXPECT_TRUE(db.Backend().TableExists("pg_accounts"));
    const auto cols = db.Backend().InspectTableColumns("pg_accounts", false);
    ASSERT_EQ(cols.size(), 1U);
    EXPECT_EQ(cols[0].name, "id");
    EXPECT_EQ(cols[0].declaredType, "BIGINT");
    EXPECT_TRUE(cols[0].notNull);
    EXPECT_EQ(cols[0].primaryKeyOrder, 1);
    EXPECT_TRUE(cols[0].autoIncrement);
    EXPECT_EQ(db.Backend().InspectTableColumns("pg_accounts", true).size(), 1U);

    EXPECT_FALSE(db.Backend().HasUniqueConstraintOn("pg_accounts", {}, true));
    EXPECT_TRUE(db.Backend().HasUniqueConstraintOn("pg_accounts", {"email"}, true));

    const auto fks = db.Backend().InspectForeignKeys("pg_accounts");
    ASSERT_EQ(fks.size(), 1U);
    EXPECT_EQ(fks[0].referencedTable, "parents");
    EXPECT_EQ(fks[0].onDelete, tessera::ReferentialAction::Cascade);
    EXPECT_EQ(fks[0].onUpdate, tessera::ReferentialAction::Restrict);

    // Closed connection throws Misuse
    db.Close();
    EXPECT_THROW(db.Backend().ExecuteRaw("SELECT 1;"), tessera::DatabaseError);
}
#else
TEST(Phase6PostgresTest, LivePostgresSmokeTestWhenDsnProvided)
{
    const char *dsn = std::getenv("TESSERA_PG_TEST_DSN");
    if (!dsn || *dsn == '\0')
    {
        GTEST_SKIP() << "Set TESSERA_PG_TEST_DSN to run live PostgreSQL integration tests";
    }
    tessera::Database<tessera::PostgresDriver> db(dsn);
    EXPECT_TRUE(db.IsOpen());
    db.InitializeTemp<PgAccount>();
    auto accounts = db.TempTable<PgAccount>();
    PgAccount row{0, "live@example.com", true};
    accounts.Write(row);
    EXPECT_GT(row.id, 0);
    const auto loaded = accounts.FindById(row.id);
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->email, "live@example.com");
}
#endif
