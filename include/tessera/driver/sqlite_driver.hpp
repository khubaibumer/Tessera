// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file sqlite_driver.hpp
/// @brief Zero-overhead SQLite 3 storage driver (default Tessera backend).

#include "../core/error.hpp"
#include "../core/options.hpp"
#include "../core/wire_concepts.hpp"
#include "../dialect/sqlite_dialect.hpp"
#include "driver_concepts.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <sqlite3.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tessera
{
    /// @brief SQLite auto_vacuum modes.
    enum class SqliteAutoVacuum : int
    {
        None = 0,
        Full = 1,
        Incremental = 2
    };

    /// @brief SQLite journal_mode options.
    enum class SqliteJournalMode
    {
        Delete,
        Truncate,
        Persist,
        Memory,
        Wal,
        Off
    };

    /// @brief SQLite synchronous durability modes.
    enum class SqliteSynchronous
    {
        Off,
        Normal,
        Full,
        Extra
    };

    /// @brief SQLite temp_store options.
    enum class SqliteTempStore
    {
        Default,
        File,
        Memory
    };

    /// @brief SQLite foreign_keys enforcement toggle.
    enum class SqliteForeignKeys
    {
        On,
        Off
    };

    namespace detail
    {
        [[nodiscard]] constexpr std::string_view ToPragmaString(SqliteJournalMode mode) noexcept
        {
            switch (mode)
            {
                case SqliteJournalMode::Delete:   return "DELETE";
                case SqliteJournalMode::Truncate: return "TRUNCATE";
                case SqliteJournalMode::Persist:  return "PERSIST";
                case SqliteJournalMode::Memory:   return "MEMORY";
                case SqliteJournalMode::Wal:      return "WAL";
                case SqliteJournalMode::Off:      return "OFF";
            }
            return "WAL";
        }

        [[nodiscard]] constexpr std::string_view ToPragmaString(SqliteSynchronous sync) noexcept
        {
            switch (sync)
            {
                case SqliteSynchronous::Off:    return "OFF";
                case SqliteSynchronous::Normal: return "NORMAL";
                case SqliteSynchronous::Full:   return "FULL";
                case SqliteSynchronous::Extra:  return "EXTRA";
            }
            return "FULL";
        }

        [[nodiscard]] constexpr std::string_view ToPragmaString(SqliteTempStore store) noexcept
        {
            switch (store)
            {
                case SqliteTempStore::Default: return "DEFAULT";
                case SqliteTempStore::File:    return "FILE";
                case SqliteTempStore::Memory:  return "MEMORY";
            }
            return "MEMORY";
        }

        [[nodiscard]] constexpr std::string_view ToPragmaString(SqliteForeignKeys fk) noexcept
        {
            return fk == SqliteForeignKeys::On ? "ON" : "OFF";
        }

        [[nodiscard]] constexpr ErrorCategory MapSqliteErrorCategory(int rc) noexcept
        {
            switch (rc & 0xFF)
            {
                case SQLITE_CONSTRAINT: return ErrorCategory::ConstraintViolation;
                case SQLITE_BUSY:       return ErrorCategory::Busy;
                case SQLITE_LOCKED:     return ErrorCategory::Locked;
                case SQLITE_CORRUPT:
                case SQLITE_NOTADB:     return ErrorCategory::Corruption;
                case SQLITE_READONLY:   return ErrorCategory::ReadOnly;
                case SQLITE_FULL:
                case SQLITE_IOERR:
                case SQLITE_CANTOPEN:   return ErrorCategory::IoError;
                case SQLITE_MISUSE:     return ErrorCategory::Misuse;
                case SQLITE_ERROR:      return ErrorCategory::SyntaxError;
                case SQLITE_MISMATCH:   return ErrorCategory::TypeMismatch;
                case SQLITE_RANGE:      return ErrorCategory::Overflow;
                default:                return ErrorCategory::Unknown;
            }
        }

        [[nodiscard]] inline DatabaseError MakeSqliteError(sqlite3 *db, int rc, std::string_view sql = {})
        {
            const int ext = db ? sqlite3_extended_errcode(db) : 0;
            const char *msg = db ? sqlite3_errmsg(db) : sqlite3_errstr(rc);
            return DatabaseError(MapSqliteErrorCategory(rc), rc, ext,
                                 msg ? std::string(msg) : std::string("Unknown SQLite error"),
                                 std::string(sql));
        }

        [[nodiscard]] inline bool IsSqliteMemoryUri(std::string_view uri) noexcept
        {
            return uri.empty() || uri == ":memory:" || uri.find("mode=memory") != std::string_view::npos;
        }
    } // namespace detail

    /// @brief SQLite-specific connection options extending CoreOptions.
    struct SqliteOptions : CoreOptions
    {
        SqliteJournalMode journalMode = SqliteJournalMode::Wal;
        SqliteSynchronous synchronous = SqliteSynchronous::Full;
        SqliteTempStore tempStore = SqliteTempStore::Memory;
        SqliteForeignKeys foreignKeys = SqliteForeignKeys::On;
        std::optional<SqliteAutoVacuum> autoVacuum;
        size_t incrementalVacuumPages = 0;
        int busyTimeoutMs = 5000;
        size_t pageSize = 4096;
        std::optional<size_t> maxPageCount;
        std::optional<int64_t> maxSizeBytes;
        bool autoRecoverOnCorruption = false;
        bool archiveCorruptedDatabase = true;
        bool recoverBusyDatabase = false;
    };

    /// @brief SQLite-specific read-only connection options extending ReadOnlyCoreOptions.
    struct SqliteReadOnlyOptions : ReadOnlyCoreOptions
    {
        int busyTimeoutMs = 5000;
        SqliteTempStore tempStore = SqliteTempStore::Memory;
        bool requireWal = true;
        bool verifyIntegrityOnOpen = true;
    };

    /// @brief Zero-overhead SQLite parameter binder satisfying ParameterBinder.
    class SqliteBinder
    {
    public:
        explicit SqliteBinder(sqlite3 *db, sqlite3_stmt *stmt, std::string_view sql) noexcept
            : db_(db)
            , stmt_(stmt)
            , sql_(sql)
        {
        }

        void BindNull(int index)
        {
            CheckBind(sqlite3_bind_null(stmt_, index));
        }

        void BindBool(int index, bool value)
        {
            CheckBind(sqlite3_bind_int(stmt_, index, value ? 1 : 0));
        }

        void BindInt64(int index, int64_t value)
        {
            CheckBind(sqlite3_bind_int64(stmt_, index, value));
        }

        void BindDouble(int index, double value)
        {
            CheckBind(sqlite3_bind_double(stmt_, index, value));
        }

        void BindText(int index, std::string_view value)
        {
            const char *ptr = value.empty() ? "" : value.data();
            CheckBind(sqlite3_bind_text64(stmt_, index, ptr, static_cast<sqlite3_uint64>(value.size()),
                                          SQLITE_TRANSIENT, SQLITE_UTF8));
        }

        void BindBlob(int index, BlobView value)
        {
            // Non-null empty pointer ensures SQLite binds an empty BLOB rather than SQL NULL.
            const void *ptr = value.empty() ? static_cast<const void *>("") : static_cast<const void *>(value.data());
            CheckBind(sqlite3_bind_blob64(stmt_, index, ptr, static_cast<sqlite3_uint64>(value.size()),
                                          SQLITE_TRANSIENT));
        }

    private:
        void CheckBind(int rc) const
        {
            if (rc != SQLITE_OK)
            {
                throw detail::MakeSqliteError(db_, rc, sql_);
            }
        }

        sqlite3 *db_;
        sqlite3_stmt *stmt_;
        std::string_view sql_;
    };

    /// @brief Zero-overhead SQLite row reader satisfying RowReader.
    class SqliteReader
    {
    public:
        explicit SqliteReader(sqlite3_stmt *stmt) noexcept
            : stmt_(stmt)
        {
        }

        [[nodiscard]] bool IsNull(int col) const noexcept
        {
            return sqlite3_column_type(stmt_, col) == SQLITE_NULL;
        }

        [[nodiscard]] WireValueKind ColumnKind(int col) const noexcept
        {
            switch (sqlite3_column_type(stmt_, col))
            {
                case SQLITE_INTEGER: return WireValueKind::Integer;
                case SQLITE_FLOAT:   return WireValueKind::Real;
                case SQLITE_TEXT:    return WireValueKind::Text;
                case SQLITE_BLOB:    return WireValueKind::Blob;
                case SQLITE_NULL:
                default:             return WireValueKind::Null;
            }
        }

        [[nodiscard]] bool GetBool(int col) const noexcept
        {
            return sqlite3_column_int(stmt_, col) != 0;
        }

        [[nodiscard]] int64_t GetInt64(int col) const noexcept
        {
            return sqlite3_column_int64(stmt_, col);
        }

        [[nodiscard]] double GetDouble(int col) const noexcept
        {
            return sqlite3_column_double(stmt_, col);
        }

        [[nodiscard]] std::string_view GetText(int col) const noexcept
        {
            const unsigned char *text = sqlite3_column_text(stmt_, col);
            const int bytes = sqlite3_column_bytes(stmt_, col);
            if (!text || bytes <= 0)
            {
                return {};
            }
            return std::string_view(reinterpret_cast<const char *>(text), static_cast<size_t>(bytes));
        }

        [[nodiscard]] BlobView GetBlob(int col) const noexcept
        {
            const void *blob = sqlite3_column_blob(stmt_, col);
            const int bytes = sqlite3_column_bytes(stmt_, col);
            if (!blob || bytes <= 0)
            {
                return {};
            }
            return BlobView(static_cast<const std::byte *>(blob), static_cast<size_t>(bytes));
        }

    private:
        sqlite3_stmt *stmt_;
    };

    static_assert(ParameterBinder<SqliteBinder>);
    static_assert(RowReader<SqliteReader>);

    /// @brief RAII prepared SQLite statement satisfying PreparedStatementConcept.
    class SqliteStatement
    {
    public:
        using binder_type = SqliteBinder;
        using reader_type = SqliteReader;

        SqliteStatement(sqlite3 *db, sqlite3_stmt *stmt, std::string sql) noexcept
            : db_(db)
            , stmt_(stmt)
            , sql_(std::move(sql))
            , binder_(db_, stmt_, sql_)
            , reader_(stmt_)
        {
        }

        ~SqliteStatement()
        {
            if (stmt_)
            {
                sqlite3_finalize(stmt_);
            }
        }

        SqliteStatement(const SqliteStatement &) = delete;
        SqliteStatement &operator=(const SqliteStatement &) = delete;

        [[nodiscard]] binder_type &Binder() noexcept { return binder_; }
        [[nodiscard]] const reader_type &Reader() const noexcept { return reader_; }

        [[nodiscard]] StepResult Step()
        {
            const int rc = sqlite3_step(stmt_);
            if (rc == SQLITE_ROW)
            {
                return StepResult::Row;
            }
            if (rc == SQLITE_DONE)
            {
                return StepResult::Done;
            }
            throw detail::MakeSqliteError(db_, rc, sql_);
        }

        void Reset()
        {
            if (stmt_)
            {
                sqlite3_reset(stmt_);
                sqlite3_clear_bindings(stmt_);
            }
        }

        [[nodiscard]] sqlite3_stmt *RawHandle() const noexcept { return stmt_; }

    private:
        sqlite3 *db_;
        sqlite3_stmt *stmt_;
        std::string sql_;
        SqliteBinder binder_;
        SqliteReader reader_;
    };

    static_assert(PreparedStatementConcept<SqliteStatement>);

    /// @brief Production SQLite 3 storage driver satisfying DatabaseDriverConcept.
    class SqliteDriver
    {
    public:
        using dialect_type = SqliteDialect;
        using options_type = SqliteOptions;
        using read_only_options_type = SqliteReadOnlyOptions;
        using statement_type = SqliteStatement;

        static constexpr bool kRequiresConnectionLock = true;
        static constexpr bool kSupportsTempTables = true;
        static constexpr bool kSupportsSchemaInspection = true;

        SqliteDriver() = default;
        ~SqliteDriver() { Close(); }

        SqliteDriver(const SqliteDriver &) = delete;
        SqliteDriver &operator=(const SqliteDriver &) = delete;

        void Open(const std::string &uri, const SqliteOptions &options)
        {
            Close();
            uri_ = uri;
            options_ = options;
            readOnly_ = false;
            logger_ = options.logger;

            ValidateOptions(options_);

            try
            {
                try
                {
                    OpenAndInitialize();
                }
                catch (const DatabaseError &err)
                {
                    if (!options_.recoverBusyDatabase ||
                        (err.Category() != ErrorCategory::Busy && err.Category() != ErrorCategory::Locked))
                    {
                        throw;
                    }
                    Log("[DATABASE BUSY] Database '" + uri_ + "' is busy; archiving and recreating.");
                    CloseHandle();
                    BackupAndReset(uri_, true);
                    OpenAndInitialize();
                }
            }
            catch (...)
            {
                CloseHandle();
                throw;
            }
        }

        void OpenReadOnly(const std::string &uri, const SqliteReadOnlyOptions &options)
        {
            Close();
            uri_ = uri;
            readOnly_ = true;
            logger_ = options.logger;

            if (detail::IsSqliteMemoryUri(uri_))
            {
                Log("A read-only SQLite database requires a filesystem path");
                throw std::invalid_argument("A read-only SQLite database requires a filesystem path");
            }
            if (options.busyTimeoutMs < 0)
            {
                Log("busyTimeoutMs must be non-negative");
                throw std::invalid_argument("busyTimeoutMs must be non-negative");
            }

            try
            {
                if (const int rc = sqlite3_open_v2(uri_.c_str(), &db_, SQLITE_OPEN_READONLY, nullptr); rc != SQLITE_OK)
                {
                    const auto err = detail::MakeSqliteError(db_, rc);
                    CloseHandle();
                    Log("Failed to open read-only SQLite DB '" + uri_ + "': " + err.Message());
                    throw err;
                }

                ExecuteRaw("PRAGMA busy_timeout = " + std::to_string(options.busyTimeoutMs) + ";");
                ExecuteRaw("PRAGMA temp_store = " + std::string(detail::ToPragmaString(options.tempStore)) + ";");

                // Validate header through SQLite itself to preserve POSIX file locks on other handles.
                try
                {
                    (void)ScalarInt("PRAGMA schema_version;");
                }
                catch (const DatabaseError &err)
                {
                    Log("Failed to read read-only SQLite DB '" + uri_ + "': " + err.Message());
                    throw;
                }

                if (options.requireWal)
                {
                    auto stmt = Prepare("PRAGMA main.journal_mode;");
                    if (stmt->Step() != StepResult::Row)
                    {
                        throw DatabaseError(ErrorCategory::Unknown, 0, 0,
                                            "Failed to inspect SQLite journal_mode", "PRAGMA main.journal_mode;");
                    }
                    const std::string_view mode = stmt->Reader().GetText(0);
                    if (sqlite3_strnicmp(mode.data(), "wal", 3) != 0 || mode.size() != 3)
                    {
                        const std::string msg = "Read-only SQLite database '" + uri_ +
                                                "' is not in WAL journal mode (found '" + std::string(mode) + "')";
                        Log(msg);
                        throw std::runtime_error(msg);
                    }
                }

                if (options.verifyIntegrityOnOpen)
                {
                    std::vector<std::string> errors;
                    if (!VerifyIntegrity(errors, false))
                    {
                        const int rc = sqlite3_errcode(db_);
                        std::string details;
                        for (const auto &e : errors)
                        {
                            if (!details.empty())
                            {
                                details += "; ";
                            }
                            details += e;
                        }
                        const int effectiveRc = rc != SQLITE_OK ? rc : SQLITE_CORRUPT;
                        Log("Read-only SQLite database '" + uri_ + "' failed integrity check: " + details);
                        throw DatabaseError(detail::MapSqliteErrorCategory(effectiveRc), effectiveRc,
                                            sqlite3_extended_errcode(db_),
                                            "Read-only database failed integrity check: " + details,
                                            "PRAGMA quick_check;");
                    }
                }
            }
            catch (...)
            {
                CloseHandle();
                throw;
            }
        }

        void Close() noexcept { CloseHandle(); }

        [[nodiscard]] bool IsOpen() const noexcept { return db_ != nullptr; }
        [[nodiscard]] bool IsReadOnly() const noexcept { return readOnly_; }

        [[nodiscard]] bool InTransaction() const noexcept
        {
            return db_ != nullptr && sqlite3_get_autocommit(db_) == 0;
        }

        void ExecuteRaw(std::string_view sql)
        {
            EnsureOpen(sql);
            const std::string owned(sql);
            char *errMsg = nullptr;
            if (const int rc = sqlite3_exec(db_, owned.c_str(), nullptr, nullptr, &errMsg); rc != SQLITE_OK)
            {
                const std::string errText = errMsg ? errMsg : sqlite3_errmsg(db_);
                sqlite3_free(errMsg);
                Log("SQLite error (" + std::to_string(rc) + "): " + errText + " | SQL: " + owned);
                throw DatabaseError(detail::MapSqliteErrorCategory(rc), rc,
                                    sqlite3_extended_errcode(db_), errText, owned);
            }
        }

        [[nodiscard]] std::unique_ptr<SqliteStatement> Prepare(std::string_view sql) const
        {
            EnsureOpen(sql);
            sqlite3_stmt *raw = nullptr;
            const int rc = sqlite3_prepare_v3(db_, sql.data(), static_cast<int>(sql.size()),
                                              SQLITE_PREPARE_PERSISTENT, &raw, nullptr);
            if (rc != SQLITE_OK)
            {
                throw detail::MakeSqliteError(db_, rc, sql);
            }
            return std::make_unique<SqliteStatement>(db_, raw, std::string(sql));
        }

        [[nodiscard]] int64_t LastInsertRowId() const noexcept
        {
            return db_ ? static_cast<int64_t>(sqlite3_last_insert_rowid(db_)) : 0;
        }

        [[nodiscard]] int64_t AffectedRows() const noexcept
        {
            return db_ ? static_cast<int64_t>(sqlite3_changes64(db_)) : 0;
        }

        [[nodiscard]] bool TableExists(std::string_view tableName) const
        {
            if (!db_)
            {
                return false;
            }
            constexpr std::string_view sql =
                "SELECT 1 FROM ("
                "SELECT name FROM sqlite_master WHERE type='table' "
                "UNION ALL "
                "SELECT name FROM sqlite_temp_master WHERE type='table'"
                ") WHERE name = ? LIMIT 1;";
            auto stmt = Prepare(sql);
            stmt->Binder().BindText(1, tableName);
            return stmt->Step() == StepResult::Row;
        }

        [[nodiscard]] std::vector<ColumnInfo> InspectTableColumns(std::string_view tableName, bool isTemp) const
        {
            EnsureOpen("InspectTableColumns");
            const std::string sql = std::string(isTemp ? "PRAGMA temp.table_info(\"" : "PRAGMA main.table_info(\"") +
                                    std::string(tableName) + "\");";
            auto stmt = Prepare(sql);
            std::vector<ColumnInfo> columns;
            const std::string tableOwned(tableName);
            const char *schemaName = isTemp ? "temp" : "main";

            while (stmt->Step() == StepResult::Row)
            {
                const auto &r = stmt->Reader();
                ColumnInfo info;
                info.name = std::string(r.GetText(1));
                info.declaredType = std::string(r.GetText(2));
                info.notNull = r.GetInt64(3) != 0;
                info.primaryKeyOrder = static_cast<int>(r.GetInt64(5));

#if defined(SQLITE_ENABLE_COLUMN_METADATA) || !defined(TESSERA_NO_SQLITE_COLUMN_METADATA)
                int autoInc = 0;
                const char *collation = nullptr;
                if (const int metaRc = sqlite3_table_column_metadata(
                        db_, schemaName, tableOwned.c_str(), info.name.c_str(),
                        nullptr, &collation, nullptr, nullptr, &autoInc);
                    metaRc == SQLITE_OK)
                {
                    info.autoIncrement = (autoInc != 0);
                    info.collation = collation ? std::string(collation) : std::string("BINARY");
                }
#endif
                columns.push_back(std::move(info));
            }
            return columns;
        }

        [[nodiscard]] bool HasUniqueConstraintOn(std::string_view tableName,
                                                 const std::vector<std::string> &columns,
                                                 bool requireBinaryCollation) const
        {
            EnsureOpen("HasUniqueConstraintOn");
            if (columns.empty())
            {
                return false;
            }
            // Single INTEGER PRIMARY KEY is an implicit unique rowid alias in SQLite without a separate index row.
            if (columns.size() == 1)
            {
                constexpr std::string_view pkSql =
                    "SELECT COUNT(*) FROM pragma_table_info(?) WHERE name = ? COLLATE NOCASE "
                    "AND type = 'INTEGER' COLLATE NOCASE AND pk = 1 "
                    "AND (SELECT COUNT(*) FROM pragma_table_info(?) WHERE pk > 0) = 1;";
                auto stmt = Prepare(pkSql);
                stmt->Binder().BindText(1, tableName);
                stmt->Binder().BindText(2, columns.front());
                stmt->Binder().BindText(3, tableName);
                if (stmt->Step() == StepResult::Row && stmt->Reader().GetInt64(0) != 0)
                {
                    return true;
                }
            }

            std::string placeholders = "(?)";
            for (size_t i = 1; i < columns.size(); ++i)
            {
                placeholders += ",(?)";
            }

            const std::string collationFilter = requireBinaryCollation
                                                    ? " OR coll COLLATE NOCASE IS NOT 'BINARY'"
                                                    : "";
            const std::string sql =
                "WITH expected(name) AS (VALUES " + placeholders +
                ") SELECT COUNT(*) FROM pragma_index_list(?, 'main') AS il "
                "WHERE il.\"unique\" = 1 AND il.partial = 0 "
                "AND NOT EXISTS (SELECT name FROM expected EXCEPT "
                "SELECT name FROM pragma_index_xinfo(il.name, 'main') WHERE key = 1) "
                "AND NOT EXISTS (SELECT 1 FROM pragma_index_xinfo(il.name, 'main') WHERE key = 1 "
                "AND (name IS NULL" +
                collationFilter + " OR name NOT IN (SELECT name FROM expected)));";

            auto stmt = Prepare(sql);
            int idx = 1;
            for (const auto &col : columns)
            {
                stmt->Binder().BindText(idx++, col);
            }
            stmt->Binder().BindText(idx, tableName);
            return stmt->Step() == StepResult::Row && stmt->Reader().GetInt64(0) != 0;
        }

        // ---------------------------------------------------------------------
        // SQLite-specific maintenance & diagnostics (accessed via db.Backend())
        // ---------------------------------------------------------------------

        [[nodiscard]] sqlite3 *RawHandle() const noexcept { return db_; }
        [[nodiscard]] const std::string &Uri() const noexcept { return uri_; }

        void Checkpoint() const
        {
            EnsureOpen("WAL Checkpoint");
            if (const int rc = sqlite3_wal_checkpoint_v2(db_, nullptr, SQLITE_CHECKPOINT_PASSIVE, nullptr, nullptr);
                rc != SQLITE_OK)
            {
                const auto err = detail::MakeSqliteError(db_, rc, "WAL Checkpoint");
                Log("WAL Checkpoint error: " + err.Message());
                throw err;
            }
        }

        void Vacuum()
        {
            EnsureOpen("VACUUM;");
            if (options_.autoVacuum)
            {
                ExecuteRaw("PRAGMA auto_vacuum = " + std::to_string(static_cast<int>(*options_.autoVacuum)) + ";");
            }
            ExecuteRaw("VACUUM;");
        }

        void IncrementalVacuum(size_t pages = 0)
        {
            EnsureOpen("PRAGMA incremental_vacuum;");
            if (GetAutoVacuum() != SqliteAutoVacuum::Incremental)
            {
                Log("IncrementalVacuum requested while auto_vacuum is not Incremental");
                return;
            }
            if (pages == 0)
            {
                pages = options_.incrementalVacuumPages;
            }
            ExecuteRaw(pages == 0 ? "PRAGMA incremental_vacuum;"
                                  : "PRAGMA incremental_vacuum(" + std::to_string(pages) + ");");
        }

        void ReleaseMemory()
        {
            if (db_)
            {
                sqlite3_db_release_memory(db_);
                sqlite3_db_cacheflush(db_);
                ExecuteRaw("PRAGMA shrink_memory;");
            }
        }

        [[nodiscard]] SqliteAutoVacuum GetAutoVacuum() const
        {
            return static_cast<SqliteAutoVacuum>(ScalarInt("PRAGMA auto_vacuum;"));
        }

        [[nodiscard]] int64_t PageSize() const { return ScalarInt("PRAGMA main.page_size;"); }
        [[nodiscard]] int64_t PageCount() const { return ScalarInt("PRAGMA main.page_count;"); }
        [[nodiscard]] int64_t FreelistCount() const { return ScalarInt("PRAGMA freelist_count;"); }

        [[nodiscard]] int64_t UsedSizeBytes() const
        {
            return ScalarInt("SELECT (page_count - freelist_count) * page_size "
                             "FROM pragma_page_count(), pragma_freelist_count(), pragma_page_size();");
        }

        [[nodiscard]] int64_t MaxSizeBytes() const
        {
            return ScalarInt("SELECT max_page_count * page_size FROM pragma_max_page_count(), pragma_page_size();");
        }

        [[nodiscard]] bool VerifyIntegrity(std::vector<std::string> &errors, bool thorough = false) const
        {
            errors.clear();
            if (!db_)
            {
                errors.emplace_back("Database connection is closed");
                return false;
            }
            const std::string_view sql = thorough ? "PRAGMA integrity_check;" : "PRAGMA quick_check;";
            sqlite3_stmt *raw = nullptr;
            if (sqlite3_prepare_v2(db_, sql.data(), static_cast<int>(sql.size()), &raw, nullptr) != SQLITE_OK)
            {
                errors.push_back(std::string("Failed to prepare integrity check: ") + sqlite3_errmsg(db_));
                return false;
            }
            bool ok = true;
            bool sawRow = false;
            int rc = SQLITE_OK;
            while ((rc = sqlite3_step(raw)) == SQLITE_ROW)
            {
                sawRow = true;
                const auto *txt = sqlite3_column_text(raw, 0);
                const std::string line = txt ? reinterpret_cast<const char *>(txt) : "";
                if (line != "ok")
                {
                    ok = false;
                    errors.push_back(line);
                }
            }
            sqlite3_finalize(raw);
            if (rc != SQLITE_DONE)
            {
                ok = false;
                errors.push_back(std::string("Integrity check failed: ") + sqlite3_errmsg(db_));
            }
            return ok && sawRow;
        }

    private:
        static constexpr size_t kMinPageSize = 512;
        static constexpr size_t kMaxPageSize = 65536;
        static constexpr uint32_t kMaxPageCount = std::numeric_limits<uint32_t>::max() - uint32_t{1};

        void EnsureOpen(std::string_view contextSql) const
        {
            if (!db_)
            {
                throw DatabaseError(ErrorCategory::Misuse, SQLITE_MISUSE, 0,
                                    "SQLite database connection is closed", std::string(contextSql));
            }
        }

        void CloseHandle() noexcept
        {
            if (db_)
            {
                sqlite3_close_v2(db_);
                db_ = nullptr;
            }
        }

        void Log(std::string_view msg) const noexcept
        {
            try
            {
                if (logger_)
                {
                    logger_(msg);
                }
                else
                {
                    std::cerr << "[TESSERA SQLITE] " << msg << '\n';
                }
            }
            catch (...)
            {
            }
        }

        void ValidateOptions(const SqliteOptions &opts) const
        {
            std::string error;
            if (opts.busyTimeoutMs < 0)
            {
                error = "busyTimeoutMs must be non-negative";
            }
            else if (opts.pageSize < kMinPageSize || opts.pageSize > kMaxPageSize ||
                     (opts.pageSize & (opts.pageSize - 1)) != 0)
            {
                error = "pageSize must be a power of two between 512 and 65536";
            }
            else if (opts.maxPageCount && (*opts.maxPageCount == 0 || *opts.maxPageCount > kMaxPageCount))
            {
                error = "maxPageCount is out of valid SQLite range";
            }
            else if (opts.maxSizeBytes &&
                     (*opts.maxSizeBytes < static_cast<int64_t>(kMinPageSize) || opts.maxPageCount.has_value()))
            {
                error = "maxSizeBytes must allow at least one page and cannot be combined with maxPageCount";
            }
            if (!error.empty())
            {
                Log(error);
                throw std::invalid_argument(error);
            }
        }

        [[nodiscard]] int64_t ScalarInt(std::string_view sql) const
        {
            auto stmt = Prepare(sql);
            if (stmt->Step() != StepResult::Row)
            {
                throw DatabaseError(ErrorCategory::Unknown, 0, 0, "Expected scalar integer result", std::string(sql));
            }
            return stmt->Reader().GetInt64(0);
        }

        [[nodiscard]] static bool IsHeaderValid(const std::string &path)
        {
            std::ifstream file(path, std::ios::binary);
            if (!file)
            {
                return true;
            }
            std::array<char, 16> header{};
            file.read(header.data(), static_cast<std::streamsize>(header.size()));
            if (file.gcount() == 0)
            {
                return true;
            }
            if (file.gcount() < 16)
            {
                return false;
            }
            return std::string_view(header.data(), 15) == "SQLite format 3" && header[15] == '\0';
        }

        void OpenAndInitialize()
        {
            if (!detail::IsSqliteMemoryUri(uri_) && std::filesystem::exists(uri_))
            {
                if (!IsHeaderValid(uri_))
                {
                    HandleCorruption();
                }
            }

            if (const int rc = sqlite3_open(uri_.c_str(), &db_); rc != SQLITE_OK)
            {
                const auto err = detail::MakeSqliteError(db_, rc);
                CloseHandle();
                if (rc == SQLITE_CORRUPT || rc == SQLITE_NOTADB)
                {
                    HandleCorruption();
                    if (const int rc2 = sqlite3_open(uri_.c_str(), &db_); rc2 != SQLITE_OK)
                    {
                        throw detail::MakeSqliteError(db_, rc2);
                    }
                }
                else
                {
                    throw err;
                }
            }

            const std::string busySql = "PRAGMA busy_timeout = " + std::to_string(options_.busyTimeoutMs) + ";";
            ExecuteRaw(busySql);

            if (std::vector<std::string> errors; !VerifyIntegrity(errors, false))
            {
                const int rc = sqlite3_errcode(db_);
                if (rc != SQLITE_OK && rc != SQLITE_CORRUPT && rc != SQLITE_NOTADB)
                {
                    throw detail::MakeSqliteError(db_, rc, "PRAGMA quick_check;");
                }
                HandleCorruption();
                if (const int rc2 = sqlite3_open(uri_.c_str(), &db_); rc2 != SQLITE_OK)
                {
                    throw detail::MakeSqliteError(db_, rc2);
                }
                ExecuteRaw(busySql);
            }

            if (ScalarInt("PRAGMA main.page_count;") == 0)
            {
                ExecuteRaw("PRAGMA page_size = " + std::to_string(options_.pageSize) + ";");
            }

            if (options_.autoVacuum)
            {
                if (GetAutoVacuum() != *options_.autoVacuum)
                {
                    const bool hasTables =
                        ScalarInt("SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%';") != 0;
                    if (hasTables)
                    {
                        Log("Requested auto_vacuum differs from populated database; call Vacuum() explicitly to apply");
                    }
                    else
                    {
                        ExecuteRaw("PRAGMA auto_vacuum = " + std::to_string(static_cast<int>(*options_.autoVacuum)) + ";");
                    }
                }
            }

            if (options_.maxPageCount || options_.maxSizeBytes)
            {
                const int64_t pages = options_.maxSizeBytes
                                          ? (*options_.maxSizeBytes / ScalarInt("PRAGMA main.page_size;"))
                                          : static_cast<int64_t>(*options_.maxPageCount);
                if (pages < 1 || pages > static_cast<int64_t>(kMaxPageCount) ||
                    pages < ScalarInt("PRAGMA main.page_count;"))
                {
                    Log("Database size limit is unsupported or smaller than existing database");
                    throw std::invalid_argument("Database size limit is unsupported or smaller than existing database");
                }
                const int64_t effective = ScalarInt("PRAGMA main.max_page_count = " + std::to_string(pages) + ";");
                if (effective != pages)
                {
                    Log("SQLite did not apply the requested max_page_count");
                    throw std::runtime_error("SQLite did not apply the requested max_page_count");
                }
            }

            ExecuteRaw("PRAGMA journal_mode = " + std::string(detail::ToPragmaString(options_.journalMode)) + ";");
            ExecuteRaw("PRAGMA synchronous = " + std::string(detail::ToPragmaString(options_.synchronous)) + ";");
            ExecuteRaw("PRAGMA foreign_keys = " + std::string(detail::ToPragmaString(options_.foreignKeys)) + ";");
            ExecuteRaw("PRAGMA temp_store = " + std::string(detail::ToPragmaString(options_.tempStore)) + ";");
        }

        void HandleCorruption()
        {
            Log("[DATABASE CORRUPTED] Corruption detected on '" + uri_ + "'.");
            CloseHandle();

            if (options_.autoRecoverOnCorruption && AttemptRecovery(uri_))
            {
                Log("[DATABASE RECOVERY] Recovery succeeded for '" + uri_ + "'.");
                return;
            }
            BackupAndReset(uri_, false);
        }

        [[nodiscard]] bool AttemptRecovery(const std::string &path) const
        {
            const std::string recoveredPath = path + ".recovered.tmp";
            std::error_code rmEc;
            std::filesystem::remove(recoveredPath, rmEc);

            sqlite3 *srcDb = nullptr;
            if (sqlite3_open_v2(path.c_str(), &srcDb, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK)
            {
                if (srcDb)
                {
                    sqlite3_close_v2(srcDb);
                }
                return false;
            }

            char *quoted = sqlite3_mprintf("%Q", recoveredPath.c_str());
            if (!quoted)
            {
                sqlite3_close_v2(srcDb);
                return false;
            }
            const std::string vacuumSql = std::string("VACUUM INTO ") + quoted + ";";
            sqlite3_free(quoted);

            char *err = nullptr;
            const int rc = sqlite3_exec(srcDb, vacuumSql.c_str(), nullptr, nullptr, &err);
            if (err)
            {
                sqlite3_free(err);
            }
            sqlite3_close_v2(srcDb);

            if (rc == SQLITE_OK && std::filesystem::exists(recoveredPath))
            {
                sqlite3 *recDb = nullptr;
                bool ok = false;
                if (sqlite3_open(recoveredPath.c_str(), &recDb) == SQLITE_OK)
                {
                    sqlite3_stmt *stmt = nullptr;
                    if (sqlite3_prepare_v2(recDb, "PRAGMA quick_check;", -1, &stmt, nullptr) == SQLITE_OK)
                    {
                        if (sqlite3_step(stmt) == SQLITE_ROW)
                        {
                            const auto *txt = sqlite3_column_text(stmt, 0);
                            ok = txt && std::string_view(reinterpret_cast<const char *>(txt)) == "ok";
                        }
                        sqlite3_finalize(stmt);
                    }
                    sqlite3_close_v2(recDb);
                }
                if (ok)
                {
                    BackupAndReset(path, false);
                    std::error_code ec;
                    std::filesystem::rename(recoveredPath, path, ec);
                    if (ec)
                    {
                        throw std::filesystem::filesystem_error("Failed to install recovered SQLite database",
                                                                recoveredPath, path, ec);
                    }
                    return true;
                }
            }

            std::filesystem::remove(recoveredPath, rmEc);
            return false;
        }

        void BackupAndReset(const std::string &path, bool busy) const
        {
            const bool archive = busy || options_.archiveCorruptedDatabase;
            const std::string reason = busy ? "busy" : "corrupt";
            std::vector<std::pair<std::string, std::string>> renamed;

            auto moveOrRemove = [&](const std::string &from, const std::string &to)
            {
                if (!std::filesystem::exists(from))
                {
                    return;
                }
                std::error_code ec;
                if (archive)
                {
                    std::filesystem::rename(from, to, ec);
                    if (!ec && busy)
                    {
                        renamed.emplace_back(from, to);
                    }
                }
                else
                {
                    std::filesystem::remove(from, ec);
                }
                if (ec)
                {
                    Log("Failed to archive/remove SQLite file '" + from + "': " + ec.message());
                    if (busy)
                    {
                        for (auto it = renamed.rbegin(); it != renamed.rend(); ++it)
                        {
                            std::error_code rbEc;
                            std::filesystem::rename(it->second, it->first, rbEc);
                        }
                        throw std::filesystem::filesystem_error("Failed to archive busy SQLite database", from, to, ec);
                    }
                }
            };

            std::string backupPath = path + "." + reason + ".bak";
            if (std::filesystem::exists(backupPath))
            {
                const auto ts = std::chrono::system_clock::now().time_since_epoch().count();
                backupPath = path + "." + reason + "." + std::to_string(ts) + ".bak";
            }

            moveOrRemove(path, backupPath);
            moveOrRemove(path + "-wal", backupPath + "-wal");
            moveOrRemove(path + "-shm", backupPath + "-shm");
            if (busy)
            {
                moveOrRemove(path + "-journal", backupPath + "-journal");
            }
        }

        sqlite3 *db_ = nullptr;
        std::string uri_;
        SqliteOptions options_;
        std::function<void(std::string_view)> logger_;
        bool readOnly_ = false;
    };

    static_assert(DatabaseDriverConcept<SqliteDriver>);
} // namespace tessera
