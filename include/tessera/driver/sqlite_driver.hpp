// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file sqlite_driver.hpp
/// @brief Zero-overhead SQLite 3 storage driver (default Tessera backend).

#include "core/error.hpp"
#include "core/options.hpp"
#include "core/wire_concepts.hpp"
#include "dialect/sqlite_dialect.hpp"
#include "driver/driver_concepts.hpp"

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
        None = 0,       ///< Disable automatic vacuuming (`PRAGMA auto_vacuum = NONE`).
        Full = 1,       ///< Shrink database file on every commit (`PRAGMA auto_vacuum = FULL`).
        Incremental = 2 ///< Reclaim freelist pages on demand (`PRAGMA auto_vacuum = INCREMENTAL`).
    };

    /// @brief SQLite journal_mode options.
    enum class SqliteJournalMode
    {
        Delete,   ///< Delete rollback journal after each transaction.
        Truncate, ///< Truncate rollback journal to zero length instead of unlinking.
        Persist,  ///< Zero out rollback journal header instead of unlinking.
        Memory,   ///< Keep rollback journal in RAM (fast, not crash-safe).
        Wal,      ///< Write-Ahead Logging for concurrent reads and high write throughput.
        Off       ///< Disable rollback journal entirely (unsafe on crash).
    };

    /// @brief SQLite synchronous durability modes.
    enum class SqliteSynchronous
    {
        Off,    ///< Do not sync to disk (fastest, risks corruption on power loss).
        Normal, ///< Sync at critical moments (recommended with WAL mode).
        Full,   ///< Sync before continuing after every critical disk write.
        Extra   ///< Like Full plus directory sync on rollback journal unlink.
    };

    /// @brief SQLite temp_store options.
    enum class SqliteTempStore
    {
        Default, ///< Use SQLite compile-time default temp storage.
        File,    ///< Store temporary tables and indices in files.
        Memory   ///< Store temporary tables and indices in RAM.
    };

    /// @brief SQLite foreign_keys enforcement toggle.
    enum class SqliteForeignKeys
    {
        On,  ///< Enforce FOREIGN KEY constraints (`PRAGMA foreign_keys = ON`).
        Off  ///< Disable FOREIGN KEY constraint enforcement (`PRAGMA foreign_keys = OFF`).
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
        /// @brief SQLite journal_mode PRAGMA setting (defaults to WAL).
        SqliteJournalMode journalMode = SqliteJournalMode::Wal;
        /// @brief SQLite synchronous durability level (defaults to FULL).
        SqliteSynchronous synchronous = SqliteSynchronous::Full;
        /// @brief Storage location for temporary tables and indices (defaults to MEMORY).
        SqliteTempStore tempStore = SqliteTempStore::Memory;
        /// @brief Foreign key constraint enforcement toggle (defaults to ON).
        SqliteForeignKeys foreignKeys = SqliteForeignKeys::On;
        /// @brief Optional auto_vacuum mode applied to new databases (or on explicit Vacuum()).
        std::optional<SqliteAutoVacuum> autoVacuum;
        /// @brief Default page count reclaimed per IncrementalVacuum() call (0 = all possible).
        size_t incrementalVacuumPages = 0;
        /// @brief SQLite busy_timeout duration in milliseconds.
        int busyTimeoutMs = 5000;
        /// @brief Database page size in bytes (power of two in [512, 65536]; applies to new databases only).
        size_t pageSize = 4096;
        /// @brief Optional maximum main-database page count (mutually exclusive with maxSizeBytes).
        std::optional<size_t> maxPageCount;
        /// @brief Optional maximum main-database size in bytes, rounded down to whole pages.
        std::optional<int64_t> maxSizeBytes;
        /// @brief When true, attempts online VACUUM INTO recovery before archiving a corrupt database.
        bool autoRecoverOnCorruption = false;
        /// @brief When true, archives corrupted database files as `.corrupt.bak` instead of deleting them.
        bool archiveCorruptedDatabase = true;
        /// @brief When true, archives a startup-busy database as `.busy.bak` and recreates it.
        bool recoverBusyDatabase = false;
    };

    /// @brief SQLite-specific read-only connection options extending ReadOnlyCoreOptions.
    struct SqliteReadOnlyOptions : ReadOnlyCoreOptions
    {
        /// @brief SQLite busy_timeout duration in milliseconds for the reader connection.
        int busyTimeoutMs = 5000;
        /// @brief Temporary storage used for reader-local temp tables (e.g. WhereInTemp).
        SqliteTempStore tempStore = SqliteTempStore::Memory;
        /// @brief When true, opening throws unless the database is in WAL journal mode.
        bool requireWal = true;
        /// @brief When true, runs `PRAGMA quick_check` at open and throws if corrupt.
        bool verifyIntegrityOnOpen = true;
    };

    /// @brief Zero-overhead SQLite parameter binder satisfying ParameterBinder.
    class SqliteBinder
    {
    public:
        /// @brief Constructs a binder targeting a prepared sqlite3_stmt.
        explicit SqliteBinder(sqlite3 *db, sqlite3_stmt *stmt, std::string_view sql) noexcept
            : db_(db)
            , stmt_(stmt)
            , sql_(sql)
        {
        }

        /// @brief Binds SQL NULL at 1-based parameter index.
        void BindNull(int index)
        {
            CheckBind(sqlite3_bind_null(stmt_, index));
        }

        /// @brief Binds a boolean as SQLite integer 1 or 0.
        void BindBool(int index, bool value)
        {
            CheckBind(sqlite3_bind_int(stmt_, index, value ? 1 : 0));
        }

        /// @brief Binds a signed 64-bit integer.
        void BindInt64(int index, int64_t value)
        {
            CheckBind(sqlite3_bind_int64(stmt_, index, value));
        }

        /// @brief Binds an IEEE-754 double-precision floating-point value.
        void BindDouble(int index, double value)
        {
            CheckBind(sqlite3_bind_double(stmt_, index, value));
        }

        /// @brief Binds a UTF-8 string view (preserving embedded NUL bytes).
        void BindText(int index, std::string_view value)
        {
            const char *ptr = value.empty() ? "" : value.data();
            CheckBind(sqlite3_bind_text64(stmt_, index, ptr, static_cast<sqlite3_uint64>(value.size()),
                                          SQLITE_TRANSIENT, SQLITE_UTF8));
        }

        /// @brief Binds raw binary bytes as a SQLite BLOB (keeping empty BLOBs distinct from NULL).
        void BindBlob(int index, BlobView value)
        {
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
        /// @brief Constructs a reader over an active sqlite3_stmt row.
        explicit SqliteReader(sqlite3_stmt *stmt) noexcept
            : stmt_(stmt)
        {
        }

        /// @brief Returns true when 0-based column `col` is SQL NULL.
        [[nodiscard]] bool IsNull(int col) const noexcept
        {
            return sqlite3_column_type(stmt_, col) == SQLITE_NULL;
        }

        /// @brief Returns the SQLite storage class mapped to WireValueKind.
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

        /// @brief Reads column `col` as a boolean (non-zero integer).
        [[nodiscard]] bool GetBool(int col) const noexcept
        {
            return sqlite3_column_int(stmt_, col) != 0;
        }

        /// @brief Reads column `col` as a signed 64-bit integer.
        [[nodiscard]] int64_t GetInt64(int col) const noexcept
        {
            return sqlite3_column_int64(stmt_, col);
        }

        /// @brief Reads column `col` as a double.
        [[nodiscard]] double GetDouble(int col) const noexcept
        {
            return sqlite3_column_double(stmt_, col);
        }

        /// @brief Returns a non-owning UTF-8 string view over column `col`.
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

        /// @brief Returns a non-owning byte span over BLOB column `col`.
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
        /// @brief Parameter binder type for this statement.
        using binder_type = SqliteBinder;
        /// @brief Row reader type for this statement.
        using reader_type = SqliteReader;

        /// @brief Takes ownership of a prepared sqlite3_stmt handle.
        SqliteStatement(sqlite3 *db, sqlite3_stmt *stmt, std::string sql) noexcept
            : db_(db)
            , stmt_(stmt)
            , sql_(std::move(sql))
            , binder_(db_, stmt_, sql_)
            , reader_(stmt_)
        {
        }

        /// @brief Finalizes the underlying sqlite3_stmt handle.
        ~SqliteStatement()
        {
            if (stmt_)
            {
                sqlite3_finalize(stmt_);
            }
        }

        /// @brief SqliteStatement is non-copyable.
        SqliteStatement(const SqliteStatement &) = delete;
        /// @brief SqliteStatement is non-copy-assignable.
        SqliteStatement &operator=(const SqliteStatement &) = delete;

        /// @brief Returns the parameter binder for this statement.
        [[nodiscard]] binder_type &Binder() noexcept { return binder_; }
        /// @brief Returns the row reader for the current result row.
        [[nodiscard]] const reader_type &Reader() const noexcept { return reader_; }

        /// @brief Advances execution by one row, throwing DatabaseError on SQLite failures.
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

        /// @brief Resets statement execution state and clears bound parameters for reuse.
        void Reset()
        {
            if (stmt_)
            {
                sqlite3_reset(stmt_);
                sqlite3_clear_bindings(stmt_);
            }
        }

        /// @brief Returns the raw underlying sqlite3_stmt pointer.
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
        /// @brief SQL dialect policy used by SqliteDriver.
        using dialect_type = SqliteDialect;
        /// @brief Writable connection options struct.
        using options_type = SqliteOptions;
        /// @brief Read-only connection options struct.
        using read_only_options_type = SqliteReadOnlyOptions;
        /// @brief Prepared statement handle type.
        using statement_type = SqliteStatement;

        /// @brief True because a single SQLite handle requires reader-writer serialization.
        static constexpr bool kRequiresConnectionLock = true;
        /// @brief True because SQLite supports session-local temp tables.
        static constexpr bool kSupportsTempTables = true;
        /// @brief True because SQLite supports PRAGMA schema inspection.
        static constexpr bool kSupportsSchemaInspection = true;

        /// @brief Constructs an unopened SqliteDriver.
        SqliteDriver() = default;
        /// @brief Closes the SQLite connection if still open.
        ~SqliteDriver() { Close(); }

        /// @brief SqliteDriver is non-copyable.
        SqliteDriver(const SqliteDriver &) = delete;
        /// @brief SqliteDriver is non-copy-assignable.
        SqliteDriver &operator=(const SqliteDriver &) = delete;

        /// @brief Opens a writable SQLite database and applies configured PRAGMAs and recovery policy.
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

        /// @brief Opens an existing SQLite file with SQLITE_OPEN_READONLY without modifying it.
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
                if (const int rc = sqlite3_open_v2(
                        uri_.c_str(), &db_, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr);
                    rc != SQLITE_OK)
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

        /// @brief Closes the underlying SQLite connection handle.
        void Close() noexcept { CloseHandle(); }

        /// @brief Reports whether the SQLite connection handle is open.
        [[nodiscard]] bool IsOpen() const noexcept { return db_ != nullptr; }
        /// @brief Reports whether the connection was opened read-only.
        [[nodiscard]] bool IsReadOnly() const noexcept { return readOnly_; }

        /// @brief Reports whether an explicit SQLite transaction is currently active.
        [[nodiscard]] bool InTransaction() const noexcept
        {
            return db_ != nullptr && sqlite3_get_autocommit(db_) == 0;
        }

        /// @brief Executes a raw SQL string via sqlite3_exec.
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

        /// @brief Prepares a persistent SQLite statement for the given SQL text.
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

        /// @brief Returns the last inserted SQLite rowid.
        [[nodiscard]] int64_t LastInsertRowId() const noexcept
        {
            return db_ ? static_cast<int64_t>(sqlite3_last_insert_rowid(db_)) : 0;
        }

        /// @brief Returns the number of rows modified by the most recent SQLite DML statement.
        [[nodiscard]] int64_t AffectedRows() const noexcept
        {
            return db_ ? static_cast<int64_t>(sqlite3_changes64(db_)) : 0;
        }

        /// @brief Reports whether a table exists in the main or temp SQLite schema.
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

        /// @brief Inspects column metadata for an existing table via PRAGMA table_info.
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

        /// @brief Checks whether the main table has a non-partial UNIQUE index covering `columns`.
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

        /// @brief Inspects foreign key constraints declared on `tableName` via pragma_foreign_key_list.
        [[nodiscard]] std::vector<ForeignKeyInfo> InspectForeignKeys(std::string_view tableName) const
        {
            EnsureOpen("InspectForeignKeys");
            const std::string sql =
                "SELECT id, seq, \"table\", \"from\", \"to\", on_update, on_delete "
                "FROM pragma_foreign_key_list(?) ORDER BY id, seq;";

            auto stmt = Prepare(sql);
            stmt->Binder().BindText(1, tableName);

            std::vector<ForeignKeyInfo> result;
            int64_t currentId = -1;
            while (stmt->Step() == StepResult::Row)
            {
                const auto &r = stmt->Reader();
                const int64_t fkId = r.GetInt64(0);
                if (result.empty() || fkId != currentId)
                {
                    currentId = fkId;
                    ForeignKeyInfo info;
                    info.referencedTable = std::string(r.GetText(2));
                    info.onUpdate = detail::ParseReferentialAction(r.GetText(5));
                    info.onDelete = detail::ParseReferentialAction(r.GetText(6));
                    result.push_back(std::move(info));
                }
                result.back().columns.emplace_back(r.GetText(3));
                result.back().referencedColumns.emplace_back(r.IsNull(4) ? std::string{} : std::string(r.GetText(4)));
            }
            return result;
        }

        // ---------------------------------------------------------------------
        // SQLite-specific maintenance & diagnostics (accessed via db.Backend())
        // ---------------------------------------------------------------------

        /// @brief Returns the raw sqlite3 connection handle.
        [[nodiscard]] sqlite3 *RawHandle() const noexcept { return db_; }
        /// @brief Returns the filesystem path or URI used to open this SQLite connection.
        [[nodiscard]] const std::string &Uri() const noexcept { return uri_; }

        /// @brief Triggers a passive WAL checkpoint flushing frames back to the main database file.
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

        /// @brief Rebuilds the SQLite database file and applies any configured auto_vacuum mode.
        void Vacuum()
        {
            EnsureOpen("VACUUM;");
            if (options_.autoVacuum)
            {
                ExecuteRaw("PRAGMA auto_vacuum = " + std::to_string(static_cast<int>(*options_.autoVacuum)) + ";");
            }
            ExecuteRaw("VACUUM;");
        }

        /// @brief Reclaims up to `pages` freelist pages when auto_vacuum is Incremental (0 = all).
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

        /// @brief Releases unused SQLite page-cache memory back to the OS.
        void ReleaseMemory()
        {
            if (db_)
            {
                sqlite3_db_release_memory(db_);
                sqlite3_db_cacheflush(db_);
                ExecuteRaw("PRAGMA shrink_memory;");
            }
        }

        /// @brief Returns the current SQLite auto_vacuum mode.
        [[nodiscard]] SqliteAutoVacuum GetAutoVacuum() const
        {
            return static_cast<SqliteAutoVacuum>(ScalarInt("PRAGMA auto_vacuum;"));
        }

        /// @brief Returns the main database page size in bytes.
        [[nodiscard]] int64_t PageSize() const { return ScalarInt("PRAGMA main.page_size;"); }
        /// @brief Returns the total number of pages in the main database file.
        [[nodiscard]] int64_t PageCount() const { return ScalarInt("PRAGMA main.page_count;"); }
        /// @brief Returns the number of unused freelist pages in the main database file.
        [[nodiscard]] int64_t FreelistCount() const { return ScalarInt("PRAGMA freelist_count;"); }

        /// @brief Returns bytes currently occupied by live pages (excluding freelist and WAL/SHM).
        [[nodiscard]] int64_t UsedSizeBytes() const
        {
            return ScalarInt("SELECT (page_count - freelist_count) * page_size "
                             "FROM pragma_page_count(), pragma_freelist_count(), pragma_page_size();");
        }

        /// @brief Returns this connection's effective maximum main-database byte limit.
        [[nodiscard]] int64_t MaxSizeBytes() const
        {
            return ScalarInt("SELECT max_page_count * page_size FROM pragma_max_page_count(), pragma_page_size();");
        }

        /// @brief Runs `PRAGMA quick_check` (or `integrity_check` when thorough is true).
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

            static constexpr int kWritableOpenFlags =
                SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX;

            if (const int rc = sqlite3_open_v2(uri_.c_str(), &db_, kWritableOpenFlags, nullptr); rc != SQLITE_OK)
            {
                const auto err = detail::MakeSqliteError(db_, rc);
                CloseHandle();
                if (rc == SQLITE_CORRUPT || rc == SQLITE_NOTADB)
                {
                    HandleCorruption();
                    if (const int rc2 = sqlite3_open_v2(uri_.c_str(), &db_, kWritableOpenFlags, nullptr);
                        rc2 != SQLITE_OK)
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
                if (const int rc2 = sqlite3_open_v2(uri_.c_str(), &db_, kWritableOpenFlags, nullptr);
                    rc2 != SQLITE_OK)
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
            if (sqlite3_open_v2(path.c_str(), &srcDb, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr) !=
                SQLITE_OK)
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
                if (sqlite3_open_v2(recoveredPath.c_str(), &recDb,
                                    SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) ==
                    SQLITE_OK)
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
