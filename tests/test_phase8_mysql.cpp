// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include <gtest/gtest.h>

#include "tessera/driver/mock_driver.hpp"
#include "tessera/driver/mysql_driver.hpp"
#include "tessera/tessera.hpp"

#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
    struct MyAccount
    {
        int64_t id{};
        std::string email;
        std::string bio;
        bool active{true};
    };

    struct MySeqEvent
    {
        int64_t seq{};
        std::string tag;
    };
} // namespace

TESSERA_TABLE(MyAccount, "my_accounts",
              TESSERA_FIELD(&MyAccount::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&MyAccount::email, tessera::NOT_NULL, tessera::UNIQUE, tessera::INDEXED),
              TESSERA_FIELD(&MyAccount::bio),
              TESSERA_FIELD(&MyAccount::active, tessera::NOT_NULL))

TESSERA_TABLE(MySeqEvent, "my_seq_events",
              TESSERA_FIELD(&MySeqEvent::seq, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&MySeqEvent::tag, tessera::NOT_NULL))
TESSERA_SHARED_SEQUENCE("mysql_event_seq", &MySeqEvent::seq)

TEST(Phase8MysqlTest, UriParsingAndErrorMapping)
{
    using tessera::ErrorCategory;
    using tessera::detail::MapMysqlErrorCategory;
    using tessera::detail::ParseMysqlUri;

    // mysql:// URI with user, password, port, database, and query string
    const auto c1 = ParseMysqlUri("mysql://admin:s3cr3t@db.local:3307/prod_db?charset=utf8mb4");
    EXPECT_EQ(c1.user, "admin");
    EXPECT_EQ(c1.password, "s3cr3t");
    EXPECT_EQ(c1.host, "db.local");
    EXPECT_EQ(c1.port, 3307U);
    EXPECT_EQ(c1.database, "prod_db");

    // mariadb:// URI with default port and IPv6
    const auto c2 = ParseMysqlUri("mariadb://root@[::1]:3308/app");
    EXPECT_EQ(c2.user, "root");
    EXPECT_TRUE(c2.password.empty());
    EXPECT_EQ(c2.host, "::1");
    EXPECT_EQ(c2.port, 3308U);
    EXPECT_EQ(c2.database, "app");

    // Key-value format
    const auto c3 = ParseMysqlUri("host=127.0.0.1;port=3306;user=tessera;password=pw;db=testdb;socket=/tmp/m.sock");
    EXPECT_EQ(c3.host, "127.0.0.1");
    EXPECT_EQ(c3.port, 3306U);
    EXPECT_EQ(c3.user, "tessera");
    EXPECT_EQ(c3.password, "pw");
    EXPECT_EQ(c3.database, "testdb");
    EXPECT_EQ(c3.unixSocket, "/tmp/m.sock");

    EXPECT_THROW((void)ParseMysqlUri(""), std::invalid_argument);
    EXPECT_THROW((void)ParseMysqlUri("mysql://host:99999/db"), std::invalid_argument);
    EXPECT_THROW((void)ParseMysqlUri("unknown_key=1"), std::invalid_argument);

    // Error categorization
    EXPECT_EQ(MapMysqlErrorCategory(1062, "23000"), ErrorCategory::ConstraintViolation);
    EXPECT_EQ(MapMysqlErrorCategory(1452, "23000"), ErrorCategory::ConstraintViolation);
    EXPECT_EQ(MapMysqlErrorCategory(1205, "HY000"), ErrorCategory::Timeout);
    EXPECT_EQ(MapMysqlErrorCategory(1213, "40001"), ErrorCategory::Locked);
    EXPECT_EQ(MapMysqlErrorCategory(3572, "HY000"), ErrorCategory::Busy);
    EXPECT_EQ(MapMysqlErrorCategory(1064, "42000"), ErrorCategory::SyntaxError);
    EXPECT_EQ(MapMysqlErrorCategory(1792, "25006"), ErrorCategory::ReadOnly);
    EXPECT_EQ(MapMysqlErrorCategory(1264, "22003"), ErrorCategory::Overflow);
    EXPECT_EQ(MapMysqlErrorCategory(2003, "HY000"), ErrorCategory::ConnectionFailed);
    EXPECT_EQ(MapMysqlErrorCategory(1194, "HY000"), ErrorCategory::Corruption);
}

TEST(Phase8MysqlTest, MysqlDialectGeneratesValidBacktickAndUpsertSql)
{
    using MyMock = tessera::MockDriver<tessera::MysqlDialect>;
    tessera::Database<MyMock> db("mysql://mock/app");

    // 1. CREATE TABLE uses backticks, AUTO_INCREMENT, VARCHAR(255) for keyed string, TEXT for unindexed bio,
    //    TINYINT(1) for bool, and inline INDEX (making Initialize idempotent on MySQL 8!)
    db.Initialize<MyAccount>();
    ASSERT_EQ(db.Backend().History().size(), 1U);
    EXPECT_EQ(
        db.Backend().History()[0].sql,
        "CREATE TABLE IF NOT EXISTS `my_accounts` (`id` BIGINT AUTO_INCREMENT PRIMARY KEY, "
        "`email` VARCHAR(255) NOT NULL UNIQUE, `bio` TEXT, `active` TINYINT(1) NOT NULL, "
        "INDEX `idx_my_accounts_email` (`email`));");

    // 2. AUTO_INCREMENT insert omits id, uses ? placeholders, no RETURNING, reads LastInsertRowId
    db.Backend().ClearHistory();
    db.Backend().SetLastInsertRowId(55);
    auto accounts = db.Table<MyAccount>();
    MyAccount a{0, "alice@example.com", "engineer", true};
    EXPECT_EQ(accounts.Write(a), 55);
    EXPECT_EQ(a.id, 55);
    ASSERT_EQ(db.Backend().History().size(), 3U);
    EXPECT_EQ(db.Backend().History()[0].sql, "START TRANSACTION;");
    EXPECT_EQ(db.Backend().History()[1].sql,
              "INSERT INTO `my_accounts` (`email`, `bio`, `active`) VALUES (?, ?, ?);");
    EXPECT_EQ(db.Backend().History()[2].sql, "COMMIT;");

    // 3. Upsert emits ON DUPLICATE KEY UPDATE ... = VALUES(...)
    db.Backend().ClearHistory();
    db.Backend().SetAffectedRows(1);
    EXPECT_TRUE(accounts.StageUpsert(a, tessera::OnConflict(&MyAccount::email)));
    ASSERT_EQ(db.Backend().History().size(), 1U);
    EXPECT_EQ(
        db.Backend().History()[0].sql,
        "INSERT INTO `my_accounts` (`id`, `email`, `bio`, `active`) VALUES (?, ?, ?, ?) "
        "ON DUPLICATE KEY UPDATE `bio` = VALUES(`bio`), `active` = VALUES(`active`);");

    // 4. OFFSET without LIMIT uses MySQL's 18446744073709551615 limit
    db.Backend().ClearHistory();
    (void)accounts.Where(tessera::Col(&MyAccount::active) == true).Offset(10).All();
    ASSERT_EQ(db.Backend().History().size(), 1U);
    EXPECT_EQ(
        db.Backend().History()[0].sql,
        "SELECT `id`, `email`, `bio`, `active` FROM `my_accounts` WHERE `active` = ? "
        "LIMIT 18446744073709551615 OFFSET 10;");

    // 5. SharedSequence on MySQL uses VARCHAR(255) PK + ON DUPLICATE KEY UPDATE GREATEST(..., VALUES(...))
    db.Backend().ClearHistory();
    db.Initialize<MySeqEvent>();
    bool sawSeqDdl = false;
    bool sawDupKeySeed = false;
    for (const auto &rec : db.Backend().History())
    {
        if (rec.sql.find("`_tessera_sequences`") != std::string::npos &&
            rec.sql.find("VARCHAR(255) PRIMARY KEY") != std::string::npos)
        {
            sawSeqDdl = true;
        }
        if (rec.sql.find("ON DUPLICATE KEY UPDATE `value` = GREATEST(`value`, VALUES(`value`))") != std::string::npos)
        {
            sawDupKeySeed = true;
        }
    }
    EXPECT_TRUE(sawSeqDdl);
    EXPECT_TRUE(sawDupKeySeed);
}

#if defined(TESSERA_USING_STUB_MYSQL)
TEST(Phase8MysqlTest, MysqlDriverContractAndOrmIntegrationWithStubClient)
{
    static_assert(tessera::DatabaseDriverConcept<tessera::MysqlDriver>);

    // Connection error maps to ConnectionFailed
    {
        tessera::MysqlDriver bad;
        try
        {
            bad.Open("mysql://u:p@badhost:3306/db", {});
            FAIL() << "Expected ConnectionFailed DatabaseError";
        }
        catch (const tessera::DatabaseError &err)
        {
            EXPECT_EQ(err.Category(), tessera::ErrorCategory::ConnectionFailed);
        }
    }

    // Full Database<MysqlDriver> lifecycle
    tessera::Database<tessera::MysqlDriver> db("mysql://tessera:pw@127.0.0.1:3306/app");
    EXPECT_TRUE(db.IsOpen());
    EXPECT_FALSE(db.IsReadOnly());

    // Duplicate entry error maps to ConstraintViolation
    try
    {
        db.ExecRaw("INSERT FAIL_DUP;");
        FAIL() << "Expected ConstraintViolation";
    }
    catch (const tessera::DatabaseError &err)
    {
        EXPECT_EQ(err.Category(), tessera::ErrorCategory::ConstraintViolation);
        EXPECT_EQ(err.NativeCode(), 1062);
    }

    // Table<MyAccount, MysqlDriver> auto-inc insert populates id via mysql_stmt_insert_id()
    auto accounts = db.Table<MyAccount>();
    MyAccount row{0, "mysql@example.com", "hello", true};
    EXPECT_EQ(accounts.Write(row), 88);
    EXPECT_EQ(row.id, 88);
    EXPECT_EQ(accounts.Count(), 88);

    // ReadOnlyDatabase<MysqlDriver> enforces server-side READ ONLY session
    tessera::ReadOnlyDatabase<tessera::MysqlDriver> ro("mysql://tessera:pw@127.0.0.1:3306/app");
    EXPECT_TRUE(ro.IsReadOnly());
    bool sawReadOnly = false;
    for (const auto &sql : ro.Backend().RawHandle()->executedSql)
    {
        if (sql.find("SET SESSION TRANSACTION READ ONLY;") != std::string::npos)
        {
            sawReadOnly = true;
        }
    }
    EXPECT_TRUE(sawReadOnly);

    // Wire round-trip across all binder/reader types including truncated TEXT re-fetch
    {
        auto stmt = db.Backend().Prepare("SELECT * FROM wire_probe WHERE a=? AND b=? AND c=? AND d=? AND e=? AND f=?;");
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
        EXPECT_EQ(r.GetText(3).size(), 300U);
        EXPECT_EQ(r.ColumnKind(4), tessera::WireValueKind::Blob);
        EXPECT_EQ(r.GetBlob(4).size(), 2U);
        EXPECT_TRUE(r.IsNull(5));
        EXPECT_EQ(r.ColumnKind(5), tessera::WireValueKind::Null);
        EXPECT_EQ(stmt->Step(), tessera::StepResult::Done);
        stmt->Reset();
    }

    // Schema inspection methods against stub INFORMATION_SCHEMA responses
    EXPECT_TRUE(db.Backend().TableExists("my_accounts"));
    EXPECT_TRUE(db.Backend().InspectTableColumns("my_accounts", true).empty());
    const auto cols = db.Backend().InspectTableColumns("my_accounts", false);
    ASSERT_EQ(cols.size(), 1U);
    EXPECT_EQ(cols[0].name, "id");
    EXPECT_EQ(cols[0].declaredType, "BIGINT");
    EXPECT_TRUE(cols[0].notNull);
    EXPECT_EQ(cols[0].primaryKeyOrder, 1);
    EXPECT_TRUE(cols[0].autoIncrement);

    EXPECT_FALSE(db.Backend().HasUniqueConstraintOn("my_accounts", {}, true));
    EXPECT_TRUE(db.Backend().HasUniqueConstraintOn("my_accounts", {"email"}, true));

    const auto fks = db.Backend().InspectForeignKeys("my_accounts");
    ASSERT_EQ(fks.size(), 1U);
    EXPECT_EQ(fks[0].referencedTable, "parents");
    EXPECT_EQ(fks[0].onDelete, tessera::ReferentialAction::Cascade);
    EXPECT_EQ(fks[0].onUpdate, tessera::ReferentialAction::Restrict);

    // Closed connection throws Misuse
    db.Close();
    EXPECT_THROW(db.Backend().ExecuteRaw("SELECT 1;"), tessera::DatabaseError);
}
#else
TEST(Phase8MysqlTest, LiveMysqlSmokeTestWhenDsnProvided)
{
    const char *dsn = std::getenv("TESSERA_MYSQL_TEST_DSN");
    if (!dsn || *dsn == '\0')
    {
        GTEST_SKIP() << "Set TESSERA_MYSQL_TEST_DSN to run live MySQL integration tests";
    }
    tessera::Database<tessera::MysqlDriver> db(dsn);
    EXPECT_TRUE(db.IsOpen());
    db.DropTable<MyAccount>();
    db.Initialize<MyAccount>();

    auto accounts = db.Table<MyAccount>();
    MyAccount row{0, "live@example.com", "from mysql", true};
    accounts.Write(row);
    EXPECT_GT(row.id, 0);

    const auto loaded = accounts.FindById(row.id);
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->email, "live@example.com");
    EXPECT_EQ(loaded->bio, "from mysql");
    EXPECT_TRUE(loaded->active);

    db.DropTable<MyAccount>();
}
#endif
