// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

#include <gtest/gtest.h>

#include "tessera/driver/mock_driver.hpp"
#include "tessera/tessera.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace
{
    struct TempDbFile
    {
        std::filesystem::path path;

        explicit TempDbFile(const std::string &stem)
        {
            const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
            path = std::filesystem::temp_directory_path() / (stem + "_" + std::to_string(nonce) + ".db");
        }

        ~TempDbFile()
        {
            std::error_code ec;
            for (const auto &suffix : {"", "-wal", "-shm", "-journal"})
            {
                std::filesystem::remove(path.string() + suffix, ec);
            }
        }
    };

    struct AlarmEvent
    {
        int64_t seq{};
        std::string code;
        int32_t level{};
    };

    struct AuditEvent
    {
        int64_t seq{};
        std::string actor;
    };

    struct TinySeqEvent
    {
        int8_t seq{};
        std::string tag;
    };

    inline constexpr auto kStrictPositiveCodec = tessera::Codec(
        [](const int &v) -> int
        {
            if (v < 0)
            {
                throw tessera::DatabaseError(tessera::ErrorCategory::IoError, 1, 0, "codec rejected negative");
            }
            return v;
        },
        [](const int &v) -> int { return v; });

    struct AsyncMetric
    {
        int64_t id{};
        std::string key;
        int value{};
    };

    struct AlarmEventDTO
    {
        int64_t seq{};
        std::string code;
    };

    struct AuditEventDTO
    {
        int64_t seq{};
        std::string actor;
    };
} // namespace

TESSERA_TABLE(AlarmEvent, "alarm_events",
              TESSERA_FIELD(&AlarmEvent::seq, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&AlarmEvent::code, tessera::NOT_NULL, tessera::UNIQUE),
              TESSERA_FIELD(&AlarmEvent::level, tessera::NOT_NULL))

TESSERA_SHARED_SEQUENCE("event_seq", &AlarmEvent::seq)

TESSERA_TABLE(AuditEvent, "audit_events",
              TESSERA_FIELD(&AuditEvent::seq, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&AuditEvent::actor, tessera::NOT_NULL))

TESSERA_SHARED_SEQUENCE("event_seq", &AuditEvent::seq)

TESSERA_TABLE(TinySeqEvent, "tiny_seq_events",
              TESSERA_FIELD(&TinySeqEvent::seq, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&TinySeqEvent::tag, tessera::NOT_NULL))

TESSERA_SHARED_SEQUENCE("tiny_seq", &TinySeqEvent::seq)

TESSERA_TABLE(AsyncMetric, "async_metrics",
              TESSERA_FIELD(&AsyncMetric::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&AsyncMetric::key, tessera::NOT_NULL, tessera::UNIQUE),
              TESSERA_FIELD(&AsyncMetric::value, kStrictPositiveCodec))

TESSERA_TABLE(AlarmEventDTO, "alarm_event_dto",
              TESSERA_FIELD(&AlarmEventDTO::seq),
              TESSERA_FIELD(&AlarmEventDTO::code))

TESSERA_TABLE(AuditEventDTO, "audit_event_dto",
              TESSERA_FIELD(&AuditEventDTO::seq),
              TESSERA_FIELD(&AuditEventDTO::actor))

// =============================================================================
// 1. Cross-Table SharedSequence Tests
// =============================================================================

TEST(Phase5AdvancedTest, SharedSequenceAllocationRollbackUpsertAndOverflow)
{
    tessera::Database db(":memory:");
    db.Initialize<AlarmEvent>();
    db.Initialize<AuditEvent>();

    auto alarms = db.Table<AlarmEvent>();
    auto audits = db.Table<AuditEvent>();

    AlarmEvent a1{0, "ALM-1", 2};
    alarms.Write(a1);
    EXPECT_EQ(a1.seq, 1);

    AuditEvent u1{0, "admin"};
    audits.Write(u1);
    EXPECT_EQ(u1.seq, 2);

    // Rolled-back transaction releases reserved sequence number
    {
        auto tx = db.ThisTransaction();
        AlarmEvent rolled{0, "ALM-RB", 1};
        alarms.Stage(rolled);
        EXPECT_EQ(rolled.seq, 3);
        tx.Rollback();
    }

    AuditEvent u2{0, "ops"};
    audits.Write(u2);
    EXPECT_EQ(u2.seq, 3);

    // Explicit higher key advances counter
    AuditEvent explicitRow{10, "explicit"};
    audits.Write(explicitRow);
    AlarmEvent afterExplicit{0, "ALM-AFTER", 3};
    alarms.Write(afterExplicit);
    EXPECT_EQ(afterExplicit.seq, 11);

    // Mutable alternate-target upsert writes back existing key on conflict
    AlarmEvent upsertConflict{0, "ALM-1", 99};
    EXPECT_TRUE(alarms.Upsert(upsertConflict, tessera::OnConflict(&AlarmEvent::code)));
    EXPECT_EQ(upsertConflict.seq, 1);
    EXPECT_EQ(alarms.FindById(int64_t{1})->level, 99);

    // Filtered Update rejects assigning to shared-sequence PK
    EXPECT_THROW(
        (void)alarms.Where(tessera::Col(&AlarmEvent::code) == "ALM-1").Update(tessera::Set(&AlarmEvent::seq, int64_t{500})),
        std::invalid_argument);

    // Overflow protection on int8_t key at max (127)
    db.Initialize<TinySeqEvent>();
    auto tiny = db.Table<TinySeqEvent>();
    tiny.Write(TinySeqEvent{std::numeric_limits<int8_t>::max(), "at-max"});
    EXPECT_THROW(tiny.Write(TinySeqEvent{0, "overflow"}), std::overflow_error);

    // PostgreSQL dialect SharedSequence SQL emits GREATEST and $1/$2 without WITHOUT ROWID
    using PgMock = tessera::MockDriver<tessera::PostgresDialect>;
    tessera::Database<PgMock> pgDb("postgresql://mock/seq");
    pgDb.Initialize<AuditEvent>();
    bool sawCreateSeqTable = false;
    bool sawSeedGreatest = false;
    for (const auto &rec : pgDb.Backend().History())
    {
        if (rec.sql.find(R"("_tessera_sequences")") != std::string::npos &&
            rec.sql.find("CREATE TABLE") != std::string::npos)
        {
            sawCreateSeqTable = true;
            EXPECT_EQ(rec.sql.find("WITHOUT ROWID"), std::string::npos);
        }
        if (rec.sql.find("GREATEST") != std::string::npos && rec.sql.find("$1") != std::string::npos)
        {
            sawSeedGreatest = true;
        }
    }
    EXPECT_TRUE(sawCreateSeqTable);
    EXPECT_TRUE(sawSeedGreatest);
}

// =============================================================================
// 2. AsyncWriter & Error-Handling Semantics Tests
// =============================================================================

TEST(Phase5AdvancedTest, AsyncWriterBatchingBackpressureAndErrorPolicy)
{
    // Happy path + AsyncWriter wrapper + no-op FlushAsync
    {
        tessera::SqliteOptions opts;
        opts.asyncBatchSize = 25;
        opts.asyncFlushInterval = std::chrono::milliseconds(5);
        tessera::Database db(":memory:", opts);
        db.Initialize<AuditEvent>();

        // Idle FlushAsync returns immediately
        EXPECT_NO_THROW(db.FlushAsync());

        tessera::AsyncWriter<AuditEvent> writer(db);
        for (int i = 0; i < 60; ++i)
        {
            writer.Push(AuditEvent{0, "actor-" + std::to_string(i)});
        }
        writer.Flush();
        EXPECT_EQ(writer.PendingCount(), 0U);
        EXPECT_EQ(db.Table<AuditEvent>().Count(), 60);
    }

    // Driver DatabaseError suppression when asyncSuppressDriverErrors = true
    {
        std::vector<std::string> logs;
        tessera::SqliteOptions opts;
        opts.asyncBatchSize = 1;
        opts.asyncFlushInterval = std::chrono::milliseconds(2);
        opts.asyncSuppressDriverErrors = true;
        opts.logger = [&](std::string_view m) { logs.emplace_back(m); };

        tessera::Database db(":memory:", opts);
        db.Initialize<AsyncMetric>();
        auto metrics = db.Table<AsyncMetric>();

        metrics.InsertAsync(AsyncMetric{0, "dup-key", 10});
        metrics.FlushAsync();
        // Duplicate UNIQUE key -> DatabaseError, suppressed because asyncSuppressDriverErrors = true
        metrics.InsertAsync(AsyncMetric{0, "dup-key", 20});
        metrics.FlushAsync();
        // Subsequent valid write still succeeds
        metrics.InsertAsync(AsyncMetric{0, "ok-key", 30});
        metrics.FlushAsync();
        EXPECT_EQ(metrics.Count(), 2);
        EXPECT_FALSE(logs.empty());

        // CodecError is NEVER suppressed even when asyncSuppressDriverErrors = true
        metrics.InsertAsync(AsyncMetric{0, "bad-codec", -5});
        EXPECT_THROW(metrics.FlushAsync(), tessera::CodecError);
    }

    // Default (asyncSuppressDriverErrors = false) rethrows DatabaseError on FlushAsync
    {
        tessera::SqliteOptions opts;
        opts.asyncFlushInterval = std::chrono::milliseconds(2);
        opts.logger = [](std::string_view) {};
        tessera::Database db(":memory:", opts);
        db.Initialize<AsyncMetric>();
        auto metrics = db.Table<AsyncMetric>();
        metrics.Write(AsyncMetric{0, "k1", 1});

        metrics.InsertAsync(AsyncMetric{0, "k1", 2});
        EXPECT_THROW(metrics.FlushAsync(), tessera::DatabaseError);
    }
}

// =============================================================================
// 3. ReadOnlyDatabase Facade Tests
// =============================================================================

TEST(Phase5AdvancedTest, ReadOnlyDatabaseSharesWalSnapshotWithWriter)
{
    TempDbFile tmp("tessera_p5_ro");

    tessera::SqliteOptions writerOpts;
    writerOpts.journalMode = tessera::SqliteJournalMode::Wal;
    tessera::Database writer(tmp.path.string(), writerOpts);
    writer.Initialize<AlarmEvent>();
    writer.Initialize<AuditEvent>();

    writer.Table<AlarmEvent>().Write(AlarmEvent{0, "A1", 5});
    writer.Table<AuditEvent>().InsertAsync(AuditEvent{0, "service"});
    writer.FlushAsync();

    tessera::ReadOnlyDatabase reader(tmp.path.string());
    EXPECT_TRUE(reader.IsOpen());
    EXPECT_TRUE(reader.IsReadOnly());
    EXPECT_TRUE(reader.TableExists<AlarmEvent>());

    // Consistent snapshot via MakeReadTransaction + UnionAll + WhereInTemp
    using Event = std::variant<AlarmEventDTO, AuditEventDTO>;
    std::vector<Event> combined;
    reader.MakeReadTransaction([&]
    {
        auto roAlarms = reader.Table<AlarmEvent>();
        auto roAudits = reader.Table<AuditEvent>();
        EXPECT_EQ(roAlarms.Count(), 1);
        EXPECT_EQ(roAlarms.WhereInTemp(tessera::Col(&AlarmEvent::code), std::vector<std::string>{"A1"}).size(), 1U);

        combined = reader.UnionAll(
                             roAlarms.Select(&AlarmEvent::seq, &AlarmEvent::code),
                             roAudits.Select(&AuditEvent::seq, &AuditEvent::actor))
                       .OrderBy<0>()
                       .As<Event>();
    });

    ASSERT_EQ(combined.size(), 2U);
    EXPECT_EQ(std::get<AlarmEventDTO>(combined[0]).seq, 1);
    EXPECT_EQ(std::get<AuditEventDTO>(combined[1]).seq, 2);

    std::vector<std::string> integrityErrors;
    EXPECT_TRUE(reader.Backend().VerifyIntegrity(integrityErrors, false));
    EXPECT_TRUE(integrityErrors.empty());
}

// =============================================================================
// 4. Multithreaded Concurrency Stress Test
// =============================================================================

TEST(Phase5AdvancedTest, MultithreadedReadersSyncWritersAndAsyncWriters)
{
    TempDbFile tmp("tessera_p5_conc");

    tessera::SqliteOptions opts;
    opts.journalMode = tessera::SqliteJournalMode::Wal;
    opts.asyncBatchSize = 50;
    opts.asyncFlushInterval = std::chrono::milliseconds(5);
    tessera::Database db(tmp.path.string(), opts);
    db.Initialize<AuditEvent>();

    constexpr int kSyncPerWriter = 100;
    constexpr int kAsyncItems = 150;
    std::atomic<bool> writersDone{false};
    std::atomic<int> readChecks{0};
    std::atomic<bool> readerFailed{false};

    // 4 concurrent reader threads
    std::vector<std::thread> readers;
    for (int r = 0; r < 4; ++r)
    {
        readers.emplace_back([&]
        {
            try
            {
                auto tbl = db.Table<AuditEvent>();
                while (!writersDone.load())
                {
                    const auto c = tbl.Count();
                    if (c < 0)
                    {
                        readerFailed.store(true);
                    }
                    (void)tbl.OrderBy(&AuditEvent::seq, tessera::SortOrder::Descending).Limit(5).All();
                    ++readChecks;
                }
            }
            catch (...)
            {
                readerFailed.store(true);
            }
        });
    }

    // 2 sync writer threads + 1 async producer thread
    std::thread w1([&]
    {
        auto tbl = db.Table<AuditEvent>();
        for (int i = 0; i < kSyncPerWriter; ++i)
        {
            tbl.Write(AuditEvent{0, "sync1-" + std::to_string(i)});
        }
    });

    std::thread w2([&]
    {
        auto tbl = db.Table<AuditEvent>();
        for (int i = 0; i < kSyncPerWriter; ++i)
        {
            tbl.Write(AuditEvent{0, "sync2-" + std::to_string(i)});
        }
    });

    std::thread wAsync([&]
    {
        auto tbl = db.Table<AuditEvent>();
        for (int i = 0; i < kAsyncItems; ++i)
        {
            tbl.InsertAsync(AuditEvent{0, "async-" + std::to_string(i)});
        }
    });

    w1.join();
    w2.join();
    wAsync.join();
    db.FlushAsync();

    writersDone.store(true);
    for (auto &t : readers)
    {
        t.join();
    }

    EXPECT_FALSE(readerFailed.load());
    EXPECT_GT(readChecks.load(), 0);
    EXPECT_EQ(db.Table<AuditEvent>().Count(), 2 * kSyncPerWriter + kAsyncItems);
}
