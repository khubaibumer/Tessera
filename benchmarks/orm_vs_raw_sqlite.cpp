// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

/// @file orm_vs_raw_sqlite.cpp
/// @brief Fair, paired benchmark comparing Tessera ORM against optimized direct sqlite3 C API.

#include "tessera/tessera.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <sqlite3.h>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
    using Clock = std::chrono::steady_clock;

    struct BenchRecord
    {
        int64_t id{};
        std::string code;
        double value{};
        int32_t category{};
    };

    struct WorkloadMetrics
    {
        double ddlUs = 0;
        double openUs = 0;
        double createUs = 0;
        double bulkInsertUs = 0;
        double pkReadUs = 0;
        double textReadUs = 0;
        double fullScanUs = 0;
        double updateUs = 0;
        double countUs = 0;
        double deleteUs = 0;
        double closeUs = 0;
        double endToEndUs = 0;
        uint64_t checksum = 0;
    };

    [[nodiscard]] double ElapsedUs(Clock::time_point start, Clock::time_point end)
    {
        return std::chrono::duration<double, std::micro>(end - start).count();
    }

    void RemoveDbFiles(const std::filesystem::path &path)
    {
        std::error_code ec;
        for (const auto &suffix : {"", "-wal", "-shm", "-journal"})
        {
            std::filesystem::remove(path.string() + suffix, ec);
        }
    }

    [[nodiscard]] std::vector<BenchRecord> GenerateDataset(size_t count)
    {
        std::vector<BenchRecord> rows;
        rows.reserve(count);
        for (size_t i = 0; i < count; ++i)
        {
            const auto id = static_cast<int64_t>(i + 1);
            rows.push_back(BenchRecord{
                id,
                "REC-" + std::to_string(1000000 + i),
                static_cast<double>(i) * 1.25 + 0.5,
                static_cast<int32_t>(i % 16),
            });
        }
        return rows;
    }

    [[nodiscard]] uint64_t HashRow(const BenchRecord &r) noexcept
    {
        uint64_t h = static_cast<uint64_t>(r.id) * 1469598103934665603ULL;
        h ^= static_cast<uint64_t>(r.category) + 0x9e3779b97f4a7c15ULL;
        h ^= static_cast<uint64_t>(r.code.size()) << 7U;
        if (!r.code.empty())
        {
            h ^= static_cast<uint64_t>(static_cast<unsigned char>(r.code.back()));
        }
        return h;
    }

    void CheckRaw(sqlite3 *db, int rc, int expected, const char *ctx)
    {
        if (rc != expected)
        {
            throw std::runtime_error(std::string(ctx) + ": " + (db ? sqlite3_errmsg(db) : sqlite3_errstr(rc)));
        }
    }

    void ExecRawSqlite(sqlite3 *db, const char *sql)
    {
        char *err = nullptr;
        const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
        if (rc != SQLITE_OK)
        {
            const std::string msg = err ? err : sqlite3_errmsg(db);
            sqlite3_free(err);
            throw std::runtime_error(msg);
        }
    }
} // namespace

TESSERA_TABLE(BenchRecord, "bench_records",
              TESSERA_FIELD(&BenchRecord::id, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&BenchRecord::code, tessera::NOT_NULL, tessera::UNIQUE, tessera::INDEXED),
              TESSERA_FIELD(&BenchRecord::value, tessera::NOT_NULL),
              TESSERA_FIELD(&BenchRecord::category, tessera::NOT_NULL))

namespace
{
    WorkloadMetrics RunRawSqlite(const std::filesystem::path &dbPath, const std::vector<BenchRecord> &data)
    {
        RemoveDbFiles(dbPath);
        WorkloadMetrics m{};
        const auto totalStart = Clock::now();

        // 1. DDL construction
        auto t0 = Clock::now();
        const std::string tableDdl =
            R"(CREATE TABLE IF NOT EXISTS "bench_records" ("id" INTEGER PRIMARY KEY, "code" TEXT NOT NULL UNIQUE, "value" REAL NOT NULL, "category" INTEGER NOT NULL);)";
        const std::string indexDdl =
            R"(CREATE INDEX IF NOT EXISTS "main"."idx_bench_records_code" ON "bench_records" ("code");)";
        m.ddlUs = ElapsedUs(t0, Clock::now());

        // 2. Open + integrity + PRAGMAs
        t0 = Clock::now();
        sqlite3 *db = nullptr;
        const std::string dbPathStr = dbPath.string();
        CheckRaw(db, sqlite3_open(dbPathStr.c_str(), &db), SQLITE_OK, "sqlite3_open");
        ExecRawSqlite(db, "PRAGMA busy_timeout = 5000;");
        {
            sqlite3_stmt *chk = nullptr;
            CheckRaw(db, sqlite3_prepare_v2(db, "PRAGMA quick_check;", -1, &chk, nullptr), SQLITE_OK, "quick_check");
            CheckRaw(db, sqlite3_step(chk), SQLITE_ROW, "quick_check step");
            sqlite3_finalize(chk);
        }
        ExecRawSqlite(db, "PRAGMA page_size = 4096;");
        ExecRawSqlite(db, "PRAGMA journal_mode = WAL;");
        ExecRawSqlite(db, "PRAGMA synchronous = FULL;");
        ExecRawSqlite(db, "PRAGMA foreign_keys = ON;");
        ExecRawSqlite(db, "PRAGMA temp_store = MEMORY;");
        m.openUs = ElapsedUs(t0, Clock::now());

        // 3. Create table + index
        t0 = Clock::now();
        ExecRawSqlite(db, tableDdl.c_str());
        ExecRawSqlite(db, indexDdl.c_str());
        m.createUs = ElapsedUs(t0, Clock::now());

        // Prepare reusable statements
        sqlite3_stmt *insStmt = nullptr;
        sqlite3_stmt *pkStmt = nullptr;
        sqlite3_stmt *codeStmt = nullptr;
        sqlite3_stmt *scanStmt = nullptr;
        sqlite3_stmt *updStmt = nullptr;
        sqlite3_stmt *cntStmt = nullptr;
        sqlite3_stmt *delStmt = nullptr;

        CheckRaw(db,
                 sqlite3_prepare_v3(
                     db, R"(INSERT INTO "main"."bench_records" ("id", "code", "value", "category") VALUES (?, ?, ?, ?);)",
                     -1, SQLITE_PREPARE_PERSISTENT, &insStmt, nullptr),
                 SQLITE_OK, "prep ins");
        CheckRaw(db,
                 sqlite3_prepare_v3(
                     db, R"(SELECT "id", "code", "value", "category" FROM "main"."bench_records" WHERE "id" = ? LIMIT 1;)",
                     -1, SQLITE_PREPARE_PERSISTENT, &pkStmt, nullptr),
                 SQLITE_OK, "prep pk");
        CheckRaw(db,
                 sqlite3_prepare_v3(
                     db, R"(SELECT "id", "code", "value", "category" FROM "main"."bench_records" WHERE "code" = ? LIMIT 1;)",
                     -1, SQLITE_PREPARE_PERSISTENT, &codeStmt, nullptr),
                 SQLITE_OK, "prep code");
        CheckRaw(db,
                 sqlite3_prepare_v3(
                     db, R"(SELECT "id", "code", "value", "category" FROM "main"."bench_records";)",
                     -1, SQLITE_PREPARE_PERSISTENT, &scanStmt, nullptr),
                 SQLITE_OK, "prep scan");
        CheckRaw(db,
                 sqlite3_prepare_v3(
                     db, R"(UPDATE "main"."bench_records" SET "code" = ?, "value" = ?, "category" = ? WHERE "id" = ?;)",
                     -1, SQLITE_PREPARE_PERSISTENT, &updStmt, nullptr),
                 SQLITE_OK, "prep upd");
        CheckRaw(db,
                 sqlite3_prepare_v3(db, R"(SELECT COUNT(*) FROM "main"."bench_records";)", -1,
                                    SQLITE_PREPARE_PERSISTENT, &cntStmt, nullptr),
                 SQLITE_OK, "prep cnt");
        CheckRaw(db,
                 sqlite3_prepare_v3(db, R"(DELETE FROM "main"."bench_records" WHERE "id" = ?;)", -1,
                                    SQLITE_PREPARE_PERSISTENT, &delStmt, nullptr),
                 SQLITE_OK, "prep del");

        // 4. Transactional bulk inserts
        t0 = Clock::now();
        ExecRawSqlite(db, "BEGIN IMMEDIATE TRANSACTION;");
        for (const auto &r : data)
        {
            sqlite3_bind_int64(insStmt, 1, r.id);
            sqlite3_bind_text64(insStmt, 2, r.code.data(), r.code.size(), SQLITE_TRANSIENT, SQLITE_UTF8);
            sqlite3_bind_double(insStmt, 3, r.value);
            sqlite3_bind_int64(insStmt, 4, r.category);
            CheckRaw(db, sqlite3_step(insStmt), SQLITE_DONE, "ins");
            sqlite3_reset(insStmt);
            sqlite3_clear_bindings(insStmt);
        }
        ExecRawSqlite(db, "COMMIT TRANSACTION;");
        m.bulkInsertUs = ElapsedUs(t0, Clock::now()) / static_cast<double>(data.size());

        // 5. Primary-key reads
        t0 = Clock::now();
        for (const auto &r : data)
        {
            sqlite3_bind_int64(pkStmt, 1, r.id);
            CheckRaw(db, sqlite3_step(pkStmt), SQLITE_ROW, "pk");
            BenchRecord out{};
            out.id = sqlite3_column_int64(pkStmt, 0);
            const auto *txt = sqlite3_column_text(pkStmt, 1);
            out.code.assign(reinterpret_cast<const char *>(txt), static_cast<size_t>(sqlite3_column_bytes(pkStmt, 1)));
            out.value = sqlite3_column_double(pkStmt, 2);
            out.category = static_cast<int32_t>(sqlite3_column_int64(pkStmt, 3));
            m.checksum ^= HashRow(out);
            sqlite3_reset(pkStmt);
            sqlite3_clear_bindings(pkStmt);
        }
        m.pkReadUs = ElapsedUs(t0, Clock::now()) / static_cast<double>(data.size());

        // 6. Indexed text reads
        t0 = Clock::now();
        for (const auto &r : data)
        {
            sqlite3_bind_text64(codeStmt, 1, r.code.data(), r.code.size(), SQLITE_TRANSIENT, SQLITE_UTF8);
            CheckRaw(db, sqlite3_step(codeStmt), SQLITE_ROW, "code");
            BenchRecord out{};
            out.id = sqlite3_column_int64(codeStmt, 0);
            const auto *txt = sqlite3_column_text(codeStmt, 1);
            out.code.assign(reinterpret_cast<const char *>(txt), static_cast<size_t>(sqlite3_column_bytes(codeStmt, 1)));
            out.value = sqlite3_column_double(codeStmt, 2);
            out.category = static_cast<int32_t>(sqlite3_column_int64(codeStmt, 3));
            m.checksum ^= HashRow(out);
            sqlite3_reset(codeStmt);
            sqlite3_clear_bindings(codeStmt);
        }
        m.textReadUs = ElapsedUs(t0, Clock::now()) / static_cast<double>(data.size());

        // 7. Full scan + materialization
        t0 = Clock::now();
        std::vector<BenchRecord> scanned;
        scanned.reserve(data.size());
        while (true)
        {
            const int rc = sqlite3_step(scanStmt);
            if (rc == SQLITE_DONE)
            {
                break;
            }
            CheckRaw(db, rc, SQLITE_ROW, "scan");
            BenchRecord out{};
            out.id = sqlite3_column_int64(scanStmt, 0);
            const auto *txt = sqlite3_column_text(scanStmt, 1);
            out.code.assign(reinterpret_cast<const char *>(txt), static_cast<size_t>(sqlite3_column_bytes(scanStmt, 1)));
            out.value = sqlite3_column_double(scanStmt, 2);
            out.category = static_cast<int32_t>(sqlite3_column_int64(scanStmt, 3));
            scanned.push_back(std::move(out));
        }
        sqlite3_reset(scanStmt);
        m.fullScanUs = ElapsedUs(t0, Clock::now()) / static_cast<double>(data.size());
        for (const auto &r : scanned)
        {
            m.checksum ^= HashRow(r);
        }

        // 8. Transactional updates
        t0 = Clock::now();
        ExecRawSqlite(db, "BEGIN IMMEDIATE TRANSACTION;");
        for (const auto &r : data)
        {
            sqlite3_bind_text64(updStmt, 1, r.code.data(), r.code.size(), SQLITE_TRANSIENT, SQLITE_UTF8);
            sqlite3_bind_double(updStmt, 2, r.value + 1.0);
            sqlite3_bind_int64(updStmt, 3, r.category + 1);
            sqlite3_bind_int64(updStmt, 4, r.id);
            CheckRaw(db, sqlite3_step(updStmt), SQLITE_DONE, "upd");
            sqlite3_reset(updStmt);
            sqlite3_clear_bindings(updStmt);
        }
        ExecRawSqlite(db, "COMMIT TRANSACTION;");
        m.updateUs = ElapsedUs(t0, Clock::now()) / static_cast<double>(data.size());

        // 9. Count
        t0 = Clock::now();
        CheckRaw(db, sqlite3_step(cntStmt), SQLITE_ROW, "cnt");
        const int64_t totalCount = sqlite3_column_int64(cntStmt, 0);
        sqlite3_reset(cntStmt);
        m.countUs = ElapsedUs(t0, Clock::now());
        m.checksum ^= static_cast<uint64_t>(totalCount);

        // 10. Transactional deletes
        t0 = Clock::now();
        ExecRawSqlite(db, "BEGIN IMMEDIATE TRANSACTION;");
        for (const auto &r : data)
        {
            sqlite3_bind_int64(delStmt, 1, r.id);
            CheckRaw(db, sqlite3_step(delStmt), SQLITE_DONE, "del");
            sqlite3_reset(delStmt);
            sqlite3_clear_bindings(delStmt);
        }
        ExecRawSqlite(db, "COMMIT TRANSACTION;");
        m.deleteUs = ElapsedUs(t0, Clock::now()) / static_cast<double>(data.size());

        sqlite3_finalize(insStmt);
        sqlite3_finalize(pkStmt);
        sqlite3_finalize(codeStmt);
        sqlite3_finalize(scanStmt);
        sqlite3_finalize(updStmt);
        sqlite3_finalize(cntStmt);
        sqlite3_finalize(delStmt);

        // 11. Close
        t0 = Clock::now();
        sqlite3_close_v2(db);
        m.closeUs = ElapsedUs(t0, Clock::now());
        m.endToEndUs = ElapsedUs(totalStart, Clock::now());

        RemoveDbFiles(dbPath);
        return m;
    }

    WorkloadMetrics RunTesseraOrm(const std::filesystem::path &dbPath, const std::vector<BenchRecord> &data)
    {
        RemoveDbFiles(dbPath);
        WorkloadMetrics m{};
        const auto totalStart = Clock::now();

        // 1. DDL construction
        auto t0 = Clock::now();
        const auto ddl = tessera::detail::SchemaGenerator<BenchRecord, tessera::SqliteDialect>::CreateTableDdl();
        const auto idxs = tessera::detail::SchemaGenerator<BenchRecord, tessera::SqliteDialect>::CreateIndexesDdl();
        (void)ddl;
        (void)idxs;
        m.ddlUs = ElapsedUs(t0, Clock::now());

        // 2. Open + integrity + PRAGMAs
        t0 = Clock::now();
        tessera::SqliteOptions opts;
        opts.journalMode = tessera::SqliteJournalMode::Wal;
        opts.synchronous = tessera::SqliteSynchronous::Full;
        opts.tempStore = tessera::SqliteTempStore::Memory;
        opts.foreignKeys = tessera::SqliteForeignKeys::On;
        opts.busyTimeoutMs = 5000;
        auto db = std::make_unique<tessera::Database<>>(dbPath.string(), opts);
        m.openUs = ElapsedUs(t0, Clock::now());

        // 3. Create table + index
        t0 = Clock::now();
        db->Initialize<BenchRecord>();
        m.createUs = ElapsedUs(t0, Clock::now());

        auto tbl = db->Table<BenchRecord>();

        // 4. Transactional bulk inserts
        t0 = Clock::now();
        db->MakeTransaction([&] { tbl.Stage(data); });
        m.bulkInsertUs = ElapsedUs(t0, Clock::now()) / static_cast<double>(data.size());

        // 5. Primary-key reads
        t0 = Clock::now();
        for (const auto &r : data)
        {
            const auto out = tbl.FindById(r.id);
            m.checksum ^= HashRow(*out);
        }
        m.pkReadUs = ElapsedUs(t0, Clock::now()) / static_cast<double>(data.size());

        // 6. Indexed text reads
        t0 = Clock::now();
        for (const auto &r : data)
        {
            const auto out = tbl.Where(tessera::Col(&BenchRecord::code) == r.code).First();
            m.checksum ^= HashRow(*out);
        }
        m.textReadUs = ElapsedUs(t0, Clock::now()) / static_cast<double>(data.size());

        // 7. Full scan + materialization
        t0 = Clock::now();
        const auto scanned = tbl.All();
        m.fullScanUs = ElapsedUs(t0, Clock::now()) / static_cast<double>(data.size());
        for (const auto &r : scanned)
        {
            m.checksum ^= HashRow(r);
        }

        // 8. Transactional updates
        t0 = Clock::now();
        db->MakeTransaction([&]
        {
            for (auto r : data)
            {
                r.value += 1.0;
                r.category += 1;
                (void)tbl.Update(r);
            }
        });
        m.updateUs = ElapsedUs(t0, Clock::now()) / static_cast<double>(data.size());

        // 9. Count
        t0 = Clock::now();
        const int64_t totalCount = tbl.Count();
        m.countUs = ElapsedUs(t0, Clock::now());
        m.checksum ^= static_cast<uint64_t>(totalCount);

        // 10. Transactional deletes
        t0 = Clock::now();
        db->MakeTransaction([&]
        {
            for (const auto &r : data)
            {
                (void)tbl.Remove(r);
            }
        });
        m.deleteUs = ElapsedUs(t0, Clock::now()) / static_cast<double>(data.size());

        // 11. Close
        t0 = Clock::now();
        db->Close();
        db.reset();
        m.closeUs = ElapsedUs(t0, Clock::now());
        m.endToEndUs = ElapsedUs(totalStart, Clock::now());

        RemoveDbFiles(dbPath);
        return m;
    }

    double Median(std::vector<double> values)
    {
        std::sort(values.begin(), values.end());
        const size_t mid = values.size() / 2;
        if ((values.size() % 2) == 1)
        {
            return values[mid];
        }
        return (values[mid - 1] + values[mid]) * 0.5;
    }

    void PrintRow(const char *label, const std::vector<double> &rawVals, const std::vector<double> &ormVals)
    {
        const double rawMed = Median(rawVals);
        const double ormMed = Median(ormVals);
        const double ratio = rawMed > 0.0 ? ormMed / rawMed : 1.0;
        const double rawOps = rawMed > 0.0 ? 1e6 / rawMed : 0.0;
        const double ormOps = ormMed > 0.0 ? 1e6 / ormMed : 0.0;

        std::cout << std::left << std::setw(32) << label
                  << std::right << std::fixed << std::setprecision(3)
                  << std::setw(12) << rawMed
                  << std::setw(12) << ormMed
                  << std::setw(10) << ratio << "x"
                  << std::setprecision(0)
                  << std::setw(13) << rawOps
                  << std::setw(13) << ormOps << '\n';
    }
} // namespace

int main(int argc, char **argv)
{
    const size_t rows = (argc >= 2) ? static_cast<size_t>(std::stoull(argv[1])) : 20000;
    const size_t reps = (argc >= 3) ? static_cast<size_t>(std::stoull(argv[2])) : 5;

    const auto data = GenerateDataset(rows);
    const auto base = std::filesystem::temp_directory_path();
    const auto rawPath = base / "tessera_bench_raw.db";
    const auto ormPath = base / "tessera_bench_orm.db";

    std::cout << "Tessera ORM vs. Direct SQLite " << sqlite3_libversion()
              << " | rows=" << rows << " | repetitions=" << reps << "\n"
              << "Fairness: fresh files, identical DDL/PRAGMAs/data, FULL sync + WAL, alternating order,\n"
              << "persistent raw prepared statements, and checksum verification.\n";

    std::vector<WorkloadMetrics> rawRuns;
    std::vector<WorkloadMetrics> ormRuns;
    rawRuns.reserve(reps);
    ormRuns.reserve(reps);

    for (size_t i = 0; i < reps; ++i)
    {
        WorkloadMetrics r{};
        WorkloadMetrics o{};
        if ((i % 2) == 0)
        {
            r = RunRawSqlite(rawPath, data);
            o = RunTesseraOrm(ormPath, data);
        }
        else
        {
            o = RunTesseraOrm(ormPath, data);
            r = RunRawSqlite(rawPath, data);
        }
        if (r.checksum != o.checksum)
        {
            std::cerr << "ERROR: checksum mismatch on repetition " << (i + 1) << "!\n";
            return 1;
        }
        rawRuns.push_back(r);
        ormRuns.push_back(o);
        std::cout << "  repetition " << (i + 1) << "/" << reps << "... verified\n";
    }

    auto extract = [](const std::vector<WorkloadMetrics> &runs, double WorkloadMetrics::*member)
    {
        std::vector<double> out;
        out.reserve(runs.size());
        for (const auto &run : runs)
        {
            out.push_back(run.*member);
        }
        return out;
    };

    std::cout << "\nMedian of " << reps << " repetitions (lower us/op is better; 1.00x = parity with raw C)\n"
              << std::left << std::setw(32) << "Workload"
              << std::right << std::setw(12) << "Raw us/op"
              << std::setw(12) << "ORM us/op"
              << std::setw(11) << "ORM/raw"
              << std::setw(13) << "Raw ops/s"
              << std::setw(13) << "ORM ops/s" << "\n"
              << std::string(93, '-') << "\n";

    PrintRow("DDL SQL construction", extract(rawRuns, &WorkloadMetrics::ddlUs), extract(ormRuns, &WorkloadMetrics::ddlUs));
    PrintRow("open + integrity + PRAGMAs", extract(rawRuns, &WorkloadMetrics::openUs), extract(ormRuns, &WorkloadMetrics::openUs));
    PrintRow("create table + index", extract(rawRuns, &WorkloadMetrics::createUs), extract(ormRuns, &WorkloadMetrics::createUs));
    PrintRow("transactional inserts", extract(rawRuns, &WorkloadMetrics::bulkInsertUs), extract(ormRuns, &WorkloadMetrics::bulkInsertUs));
    PrintRow("primary-key reads", extract(rawRuns, &WorkloadMetrics::pkReadUs), extract(ormRuns, &WorkloadMetrics::pkReadUs));
    PrintRow("indexed text reads", extract(rawRuns, &WorkloadMetrics::textReadUs), extract(ormRuns, &WorkloadMetrics::textReadUs));
    PrintRow("full scan + materialization", extract(rawRuns, &WorkloadMetrics::fullScanUs), extract(ormRuns, &WorkloadMetrics::fullScanUs));
    PrintRow("updates by primary key", extract(rawRuns, &WorkloadMetrics::updateUs), extract(ormRuns, &WorkloadMetrics::updateUs));
    PrintRow("count all rows", extract(rawRuns, &WorkloadMetrics::countUs), extract(ormRuns, &WorkloadMetrics::countUs));
    PrintRow("deletes by primary key", extract(rawRuns, &WorkloadMetrics::deleteUs), extract(ormRuns, &WorkloadMetrics::deleteUs));
    PrintRow("close", extract(rawRuns, &WorkloadMetrics::closeUs), extract(ormRuns, &WorkloadMetrics::closeUs));
    PrintRow("end-to-end", extract(rawRuns, &WorkloadMetrics::endToEndUs), extract(ormRuns, &WorkloadMetrics::endToEndUs));
    return 0;
}
