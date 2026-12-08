// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include <gtest/gtest.h>

#include "tessera/dialect/postgres_dialect.hpp"
#include "tessera/driver/mock_driver.hpp"
#include "tessera/orm/database.hpp"
#include "tessera/orm/table.hpp"

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace
{
    enum class AccountRole
    {
        Viewer,
        Editor,
        Admin
    };

    inline constexpr auto kTagBlobCodec = tessera::Codec(
        [](const std::string &s)
        {
            return std::vector<uint8_t>(s.begin(), s.end());
        },
        [](const std::vector<uint8_t> &b)
        {
            return std::string(b.begin(), b.end());
        });

    struct User
    {
        int64_t id{};
        std::string email;
        std::string name;
        AccountRole role{AccountRole::Viewer};
        std::optional<std::string> bio;
        std::string secretTag;
        std::variant<std::monostate, int64_t, std::string> meta{};
    };

    struct UserNote
    {
        int64_t id{};
        int64_t userId{};
        std::string body;
    };

    struct MetricSample
    {
        int64_t sensorId{};
        int64_t ts{};
        double value{};
        std::string tag;
    };

    struct UniqueByNaturalKey
    {
        int64_t id{};
        std::string code;
        int32_t count{};
    };
} // namespace

TESSERA_ENUM_MAP(AccountRole,
                 {AccountRole::Viewer, "Viewer"},
                 {AccountRole::Editor, "Editor"},
                 {AccountRole::Admin, "Admin"})

TESSERA_TABLE(User, "users",
              TESSERA_FIELD(&User::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&User::email, tessera::NOT_NULL, tessera::UNIQUE),
              TESSERA_FIELD(&User::name, tessera::NOT_NULL),
              TESSERA_FIELD(&User::role, tessera::NOT_NULL, tessera::EnumTextCodec{}),
              TESSERA_FIELD(&User::bio),
              TESSERA_FIELD(&User::secretTag, kTagBlobCodec),
              TESSERA_FIELD(&User::meta))

TESSERA_TABLE(UserNote, "user_notes",
              TESSERA_FIELD(&UserNote::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&UserNote::userId, "user_id", tessera::NOT_NULL, tessera::INDEXED),
              TESSERA_FIELD(&UserNote::body, tessera::NOT_NULL))

TESSERA_CONSTRAINTS(UserNote,
                    TESSERA_FOREIGN_KEY(&UserNote::userId, &User::id, tessera::ReferentialAction::Cascade))

TESSERA_TABLE(MetricSample, "metric_samples",
              TESSERA_FIELD(&MetricSample::sensorId, "sensor_id", tessera::PRIMARY_KEY),
              TESSERA_FIELD(&MetricSample::ts, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&MetricSample::value, tessera::NOT_NULL),
              TESSERA_FIELD(&MetricSample::tag))

TESSERA_CONSTRAINTS(MetricSample,
                    TESSERA_INDEX("idx_metric_tag", &MetricSample::tag))

TESSERA_TABLE(UniqueByNaturalKey, "natural_items",
              TESSERA_FIELD(&UniqueByNaturalKey::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&UniqueByNaturalKey::code, tessera::NOT_NULL, tessera::UNIQUE),
              TESSERA_FIELD(&UniqueByNaturalKey::count, tessera::NOT_NULL))

// =============================================================================
// SQLite Integration Tests (Default Driver Policy)
// =============================================================================

TEST(Phase3CrudTest, DefaultSqliteDatabaseFullCrudAndCodecs)
{
    // Default template argument selects SqliteDriver automatically!
    tessera::Database db(":memory:");
    db.Initialize<User>();
    EXPECT_TRUE(db.TableExists<User>());

    auto users = db.Table<User>();
    EXPECT_EQ(users.Count(), 0);
    EXPECT_FALSE(users.First().has_value());

    User alice{0, "alice@example.com", "Alice", AccountRole::Admin, "Lead", "blob\0tag", std::string("meta-v1")};
    alice.secretTag = std::string("blob\0tag", 8);
    const int64_t rowid = users.Write(alice);
    EXPECT_EQ(rowid, 1);
    EXPECT_EQ(alice.id, 1);

    const auto loaded = users.FindById(alice.id);
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->email, "alice@example.com");
    EXPECT_EQ(loaded->name, "Alice");
    EXPECT_EQ(loaded->role, AccountRole::Admin);
    EXPECT_EQ(loaded->bio, std::optional<std::string>("Lead"));
    EXPECT_EQ(loaded->secretTag, alice.secretTag);
    EXPECT_EQ(std::get<std::string>(loaded->meta), "meta-v1");

    // Update
    alice.name = "Alice Cooper";
    alice.role = AccountRole::Editor;
    alice.bio = std::nullopt;
    alice.meta = int64_t{999};
    EXPECT_TRUE(users.Update(alice));

    const auto updated = users.FindById(alice.id);
    ASSERT_TRUE(updated.has_value());
    EXPECT_EQ(updated->name, "Alice Cooper");
    EXPECT_EQ(updated->role, AccountRole::Editor);
    EXPECT_FALSE(updated->bio.has_value());
    EXPECT_EQ(std::get<int64_t>(updated->meta), 999);

    // Batch write + All + First + Count
    users.Write(std::vector<User>{
        {0, "bob@example.com", "Bob", AccountRole::Viewer, std::nullopt, "b", std::monostate{}},
        {0, "carol@example.com", "Carol", AccountRole::Editor, "Hi", "c", int64_t{7}},
    });
    EXPECT_EQ(users.Count(), 3);
    EXPECT_EQ(users.All().size(), 3U);
    EXPECT_TRUE(users.First().has_value());

    // Remove & Clear
    EXPECT_TRUE(users.Remove(alice));
    EXPECT_FALSE(users.FindById(alice.id).has_value());
    EXPECT_EQ(users.Count(), 2);
    EXPECT_EQ(users.Clear(), 2);
    EXPECT_EQ(users.Count(), 0);

    db.DropTable<User>();
    EXPECT_FALSE(db.TableExists<User>());
}

TEST(Phase3CrudTest, CompositeKeysUpsertAndForeignKeyCascade)
{
    tessera::Database db(":memory:");
    db.Initialize<User>();
    db.Initialize<UserNote>();
    db.Initialize<MetricSample>();
    db.Initialize<UniqueByNaturalKey>();

    // Foreign key ON DELETE CASCADE
    auto users = db.Table<User>();
    auto notes = db.Table<UserNote>();

    User u{0, "fk@example.com", "FK User", AccountRole::Viewer, std::nullopt, "", std::monostate{}};
    users.Write(u);
    notes.Write(UserNote{0, u.id, "first note"});
    notes.Write(UserNote{0, u.id, "second note"});
    EXPECT_EQ(notes.Count(), 2);
    EXPECT_TRUE(users.Remove(u));
    EXPECT_EQ(notes.Count(), 0);

    // Composite PK FindByKey + Upsert
    auto samples = db.Table<MetricSample>();
    EXPECT_TRUE(samples.Upsert(MetricSample{10, 1000, 21.5, "init"}));
    EXPECT_TRUE(samples.Upsert(MetricSample{10, 1000, 22.0, "updated"}));
    EXPECT_EQ(samples.Count(), 1);

    const auto found = samples.FindByKey(int64_t{10}, int64_t{1000});
    ASSERT_TRUE(found.has_value());
    EXPECT_DOUBLE_EQ(found->value, 22.0);
    EXPECT_EQ(found->tag, "updated");

    // Explicit OnConflict target on UNIQUE column
    auto items = db.Table<UniqueByNaturalKey>();
    EXPECT_TRUE(items.Upsert(UniqueByNaturalKey{0, "SKU-1", 5}, tessera::OnConflict(&UniqueByNaturalKey::code)));
    EXPECT_TRUE(items.Upsert(UniqueByNaturalKey{0, "SKU-1", 9}, tessera::OnConflict(&UniqueByNaturalKey::code)));
    EXPECT_EQ(items.Count(), 1);
    const auto item = items.First();
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->count, 9);

    // Non-unique conflict target rejected
    EXPECT_THROW(
        items.Upsert(UniqueByNaturalKey{0, "SKU-2", 1}, tessera::OnConflict(&UniqueByNaturalKey::count)),
        std::invalid_argument);
}

TEST(Phase3CrudTest, NestedTransactionsSavepointsAndTempIsolation)
{
    tessera::Database db(":memory:");
    db.Initialize<UniqueByNaturalKey>();
    db.InitializeTemp<UniqueByNaturalKey>();

    auto mainTbl = db.Table<UniqueByNaturalKey>();
    auto tempTbl = db.TempTable<UniqueByNaturalKey>();

    // Main and Temp schemas do not shadow each other
    mainTbl.Write(UniqueByNaturalKey{0, "MAIN-1", 1});
    tempTbl.Write(UniqueByNaturalKey{0, "TEMP-1", 2});
    EXPECT_EQ(mainTbl.Count(), 1);
    EXPECT_EQ(tempTbl.Count(), 1);
    EXPECT_EQ(mainTbl.First()->code, "MAIN-1");
    EXPECT_EQ(tempTbl.First()->code, "TEMP-1");
    db.DropTempTable<UniqueByNaturalKey>();
    EXPECT_EQ(mainTbl.Count(), 1);

    // Nested savepoint rollback leaves outer work intact
    {
        auto outer = db.ThisTransaction();
        EXPECT_FALSE(outer.IsNested());
        mainTbl.Stage(UniqueByNaturalKey{0, "OUTER", 10});

        {
            auto inner = db.ThisTransaction();
            EXPECT_TRUE(inner.IsNested());
            mainTbl.Stage(UniqueByNaturalKey{0, "INNER-ROLLED-BACK", 20});
            inner.Rollback();
        }

        {
            auto inner2 = db.ThisTransaction();
            mainTbl.Stage(UniqueByNaturalKey{0, "INNER-COMMITTED", 30});
            inner2.Commit();
        }

        outer.Commit();
    }
    EXPECT_EQ(mainTbl.Count(), 3);

    // Uncommitted RAII transaction rolls back automatically
    {
        auto tx = db.ThisTransaction();
        mainTbl.Stage(UniqueByNaturalKey{0, "ABANDONED", 99});
    }
    EXPECT_EQ(mainTbl.Count(), 3);

    // MakeTransaction rolls back on exception
    EXPECT_THROW(
        db.MakeTransaction([&]
        {
            mainTbl.Stage(UniqueByNaturalKey{0, "THROWN", 55});
            throw std::runtime_error("boom");
        }),
        std::runtime_error);
    EXPECT_EQ(mainTbl.Count(), 3);
}

TEST(Phase3CrudTest, SchemaValidationDetectsMismatches)
{
    tessera::SqliteOptions opts;
    opts.strictConstraintValidation = true;
    tessera::Database db(":memory:", opts);

    // Create a table missing UNIQUE on "code"
    db.ExecRaw(R"(CREATE TABLE "natural_items" ("id" INTEGER PRIMARY KEY AUTOINCREMENT, "code" TEXT NOT NULL, "count" INTEGER NOT NULL);)");

    try
    {
        db.Initialize<UniqueByNaturalKey>();
        FAIL() << "Expected SchemaMismatch error when strictConstraintValidation is enabled";
    }
    catch (const tessera::DatabaseError &err)
    {
        EXPECT_EQ(err.Category(), tessera::ErrorCategory::SchemaMismatch);
    }
}

// =============================================================================
// Multi-Engine Proof: Same ORM API targeting PostgresDialect via MockDriver
// =============================================================================

TEST(Phase3CrudTest, SameOrmApiGeneratesValidPostgresSql)
{
    using PgMock = tessera::MockDriver<tessera::PostgresDialect>;
    tessera::Database<PgMock> pgDb("postgresql://mock/app");

    pgDb.Initialize<UniqueByNaturalKey>();
    ASSERT_GE(pgDb.Backend().History().size(), 1U);
    EXPECT_EQ(
        pgDb.Backend().History()[0].sql,
        R"(CREATE TABLE IF NOT EXISTS "natural_items" ("id" BIGINT GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY, "code" TEXT NOT NULL UNIQUE, "count" INTEGER NOT NULL);)");

    pgDb.Backend().ClearHistory();
    auto items = pgDb.Table<UniqueByNaturalKey>();

    // Auto-increment insert on PostgreSQL omits id and uses RETURNING "id"
    pgDb.Backend().EnqueueRows({{tessera::MockValue::Int(42)}});
    UniqueByNaturalKey row{0, "PG-1", 7};
    const int64_t newId = items.Write(row);
    EXPECT_EQ(newId, 42);
    EXPECT_EQ(row.id, 42);

    ASSERT_EQ(pgDb.Backend().History().size(), 3U); // BEGIN, INSERT RETURNING, COMMIT
    EXPECT_EQ(pgDb.Backend().History()[0].sql, "BEGIN;");
    EXPECT_EQ(pgDb.Backend().History()[1].sql,
              R"(INSERT INTO "public"."natural_items" ("code", "count") VALUES ($1, $2) RETURNING "id";)");
    EXPECT_EQ(pgDb.Backend().History()[2].sql, "COMMIT;");

    // Upsert on PostgreSQL emits $1..$3 and EXCLUDED
    pgDb.Backend().ClearHistory();
    pgDb.Backend().SetAffectedRows(1);
    EXPECT_TRUE(items.StageUpsert(row, tessera::OnConflict(&UniqueByNaturalKey::code)));
    ASSERT_EQ(pgDb.Backend().History().size(), 1U);
    EXPECT_EQ(
        pgDb.Backend().History()[0].sql,
        R"(INSERT INTO "public"."natural_items" ("id", "code", "count") VALUES ($1, $2, $3) ON CONFLICT("code") DO UPDATE SET "count" = EXCLUDED."count";)");

    // Update on PostgreSQL emits numbered $1, $2, $3
    pgDb.Backend().ClearHistory();
    EXPECT_TRUE(items.Update(row));
    ASSERT_EQ(pgDb.Backend().History().size(), 1U);
    EXPECT_EQ(pgDb.Backend().History()[0].sql,
              R"(UPDATE "public"."natural_items" SET "code" = $1, "count" = $2 WHERE "id" = $3;)");
}
