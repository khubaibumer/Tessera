// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file mysql_driver.hpp
/// @brief Opt-in MySQL / MariaDB storage driver built on libmysqlclient (enable with -DTESSERA_ENABLE_MYSQL=ON).

#if !defined(TESSERA_HAS_MYSQL)
#    error "MysqlDriver is opt-in. Enable CMake option -DTESSERA_ENABLE_MYSQL=ON (and link MySQL/MariaDB client library)."
#endif

#include "core/error.hpp"
#include "core/wire_concepts.hpp"
#include "dialect/mysql_dialect.hpp"
#include "driver/driver_concepts.hpp"
#include "driver/mysql_wire.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(__has_include)
#    if __has_include(<mysql/mysql.h>)
#        include <mysql/mysql.h>
#    else
#        include <mysql.h>
#    endif
#else
#    include <mysql/mysql.h>
#endif

namespace tessera
{
    namespace detail
    {
        // MySQL 8 replaced my_bool with bool; MariaDB still uses my_bool (char).
        using MysqlBoolFlag = decltype(MYSQL_BIND{}.is_null_value);

        [[nodiscard]] inline DatabaseError MakeMysqlConnError(MYSQL *conn, std::string_view sql = {})
        {
            const unsigned int errNo = conn ? mysql_errno(conn) : 0;
            const char *state = conn ? mysql_sqlstate(conn) : "";
            const char *msg = conn ? mysql_error(conn) : "Unknown MySQL error";
            return DatabaseError(MapMysqlErrorCategory(errNo, state ? state : ""),
                                 static_cast<int>(errNo),
                                 0,
                                 msg ? std::string(msg) : std::string("Unknown MySQL error"),
                                 std::string(sql),
                                 state ? std::string(state) : std::string{});
        }

        [[nodiscard]] inline DatabaseError MakeMysqlStmtError(MYSQL_STMT *stmt, std::string_view sql = {})
        {
            const unsigned int errNo = stmt ? mysql_stmt_errno(stmt) : 0;
            const char *state = stmt ? mysql_stmt_sqlstate(stmt) : "";
            const char *msg = stmt ? mysql_stmt_error(stmt) : "Unknown MySQL statement error";
            return DatabaseError(MapMysqlErrorCategory(errNo, state ? state : ""),
                                 static_cast<int>(errNo),
                                 0,
                                 msg ? std::string(msg) : std::string("Unknown MySQL statement error"),
                                 std::string(sql),
                                 state ? std::string(state) : std::string{});
        }
    } // namespace detail

    /// @brief Native binary-protocol MySQL parameter binder satisfying ParameterBinder.
    class MysqlBinder
    {
    public:
        /// @brief Storage backing one bound MYSQL_BIND parameter slot.
        struct ParamSlot
        {
            /// @brief MySQL binary protocol field type.
            enum_field_types fieldType = MYSQL_TYPE_NULL;
            /// @brief Non-zero when SQL NULL is bound.
            detail::MysqlBoolFlag isNull = 1;
            /// @brief Storage for boolean parameter values.
            int8_t boolVal = 0;
            /// @brief Storage for 64-bit integer parameter values.
            int64_t intVal = 0;
            /// @brief Storage for double-precision floating-point values.
            double doubleVal = 0.0;
            /// @brief Owned byte storage for string and BLOB parameter values.
            std::string buffer;
            /// @brief Byte length pointed to by MYSQL_BIND::length.
            unsigned long length = 0;
        };

        /// @brief Binds SQL NULL at 1-based parameter index.
        void BindNull(int index)
        {
            auto &s = At(index);
            s.fieldType = MYSQL_TYPE_NULL;
            s.isNull = 1;
            s.length = 0;
            s.buffer.clear();
        }

        /// @brief Binds a boolean as MYSQL_TYPE_TINY.
        void BindBool(int index, bool value)
        {
            auto &s = At(index);
            s.fieldType = MYSQL_TYPE_TINY;
            s.isNull = 0;
            s.boolVal = value ? 1 : 0;
            s.length = sizeof(int8_t);
        }

        /// @brief Binds a signed 64-bit integer as MYSQL_TYPE_LONGLONG.
        void BindInt64(int index, int64_t value)
        {
            auto &s = At(index);
            s.fieldType = MYSQL_TYPE_LONGLONG;
            s.isNull = 0;
            s.intVal = value;
            s.length = sizeof(int64_t);
        }

        /// @brief Binds a double as MYSQL_TYPE_DOUBLE.
        void BindDouble(int index, double value)
        {
            auto &s = At(index);
            s.fieldType = MYSQL_TYPE_DOUBLE;
            s.isNull = 0;
            s.doubleVal = value;
            s.length = sizeof(double);
        }

        /// @brief Binds a UTF-8 string view as MYSQL_TYPE_STRING.
        void BindText(int index, std::string_view value)
        {
            auto &s = At(index);
            s.fieldType = MYSQL_TYPE_STRING;
            s.isNull = 0;
            s.buffer.assign(value.data(), value.size());
            s.length = static_cast<unsigned long>(s.buffer.size());
        }

        /// @brief Binds raw binary bytes as MYSQL_TYPE_BLOB.
        void BindBlob(int index, BlobView value)
        {
            auto &s = At(index);
            s.fieldType = MYSQL_TYPE_BLOB;
            s.isNull = 0;
            s.buffer.assign(reinterpret_cast<const char *>(value.data()), value.size());
            s.length = static_cast<unsigned long>(s.buffer.size());
        }

        /// @brief Clears all bound parameter slots.
        void Clear() noexcept { slots_.clear(); }

        /// @brief Materializes the MYSQL_BIND array pointing to internal slot storage.
        [[nodiscard]] std::vector<MYSQL_BIND> BuildBindings()
        {
            std::vector<MYSQL_BIND> binds(slots_.size());
            for (size_t i = 0; i < slots_.size(); ++i)
            {
                auto &s = slots_[i];
                auto &b = binds[i];
                b = MYSQL_BIND{};
                b.buffer_type = s.fieldType;
                b.is_null = &s.isNull;
                b.length = &s.length;

                switch (s.fieldType)
                {
                    case MYSQL_TYPE_NULL:
                        break;
                    case MYSQL_TYPE_TINY:
                        b.buffer = &s.boolVal;
                        b.buffer_length = sizeof(int8_t);
                        break;
                    case MYSQL_TYPE_LONGLONG:
                        b.buffer = &s.intVal;
                        b.buffer_length = sizeof(int64_t);
                        break;
                    case MYSQL_TYPE_DOUBLE:
                        b.buffer = &s.doubleVal;
                        b.buffer_length = sizeof(double);
                        break;
                    case MYSQL_TYPE_STRING:
                    case MYSQL_TYPE_BLOB:
                        b.buffer = s.buffer.empty() ? const_cast<char *>("") : s.buffer.data();
                        b.buffer_length = static_cast<unsigned long>(s.buffer.size());
                        break;
                    default:
                        break;
                }
            }
            return binds;
        }

    private:
        ParamSlot &At(int oneBased)
        {
            const auto idx = static_cast<size_t>(oneBased - 1);
            if (slots_.size() <= idx)
            {
                slots_.resize(idx + 1);
            }
            return slots_[idx];
        }

        std::vector<ParamSlot> slots_;
    };

    /// @brief Binary-protocol MySQL result-set row reader satisfying RowReader.
    class MysqlReader
    {
    public:
        /// @brief Per-column output buffer bound via mysql_stmt_bind_result.
        struct ColumnBuffer
        {
            /// @brief Logical wire value kind derived from result metadata.
            WireValueKind kind = WireValueKind::Text;
            /// @brief MySQL bind buffer type used for fetching this column.
            enum_field_types mysqlType = MYSQL_TYPE_STRING;
            /// @brief Non-zero when the current row contains SQL NULL in this column.
            detail::MysqlBoolFlag isNull = 0;
            /// @brief Truncation/error flag populated by libmysqlclient.
            detail::MysqlBoolFlag error = 0;
            /// @brief Actual byte length of the fetched column value.
            unsigned long length = 0;
            /// @brief Integer output storage.
            int64_t intVal = 0;
            /// @brief Floating-point output storage.
            double doubleVal = 0.0;
            /// @brief Variable-length byte buffer for TEXT/BLOB values.
            std::vector<char> bytes;
        };

        /// @brief Allocates and binds result buffers matching the statement's MYSQL_RES metadata.
        void PrepareMetadata(MYSQL_STMT *stmt, MYSQL_RES *meta)
        {
            columns_.clear();
            binds_.clear();
            if (!meta)
            {
                return;
            }
            const unsigned int numFields = mysql_num_fields(meta);
            MYSQL_FIELD *fields = mysql_fetch_fields(meta);
            columns_.resize(numFields);
            binds_.resize(numFields);

            for (unsigned int i = 0; i < numFields; ++i)
            {
                auto &c = columns_[i];
                auto &b = binds_[i];
                b = MYSQL_BIND{};
                b.is_null = &c.isNull;
                b.length = &c.length;
                b.error = &c.error;

                const enum_field_types ft = fields[i].type;
                switch (ft)
                {
                    case MYSQL_TYPE_TINY:
                    case MYSQL_TYPE_SHORT:
                    case MYSQL_TYPE_INT24:
                    case MYSQL_TYPE_LONG:
                    case MYSQL_TYPE_LONGLONG:
                    case MYSQL_TYPE_YEAR:
                        c.kind = (ft == MYSQL_TYPE_TINY && fields[i].length == 1) ? WireValueKind::Boolean
                                                                                  : WireValueKind::Integer;
                        c.mysqlType = MYSQL_TYPE_LONGLONG;
                        b.buffer_type = MYSQL_TYPE_LONGLONG;
                        b.buffer = &c.intVal;
                        b.buffer_length = sizeof(int64_t);
                        break;
                    case MYSQL_TYPE_FLOAT:
                    case MYSQL_TYPE_DOUBLE:
                    case MYSQL_TYPE_DECIMAL:
                    case MYSQL_TYPE_NEWDECIMAL:
                        c.kind = WireValueKind::Real;
                        c.mysqlType = MYSQL_TYPE_DOUBLE;
                        b.buffer_type = MYSQL_TYPE_DOUBLE;
                        b.buffer = &c.doubleVal;
                        b.buffer_length = sizeof(double);
                        break;
                    case MYSQL_TYPE_TINY_BLOB:
                    case MYSQL_TYPE_MEDIUM_BLOB:
                    case MYSQL_TYPE_LONG_BLOB:
                    case MYSQL_TYPE_BLOB:
                        c.kind = (fields[i].charsetnr == 63) ? WireValueKind::Blob : WireValueKind::Text;
                        c.mysqlType = (c.kind == WireValueKind::Blob) ? MYSQL_TYPE_BLOB : MYSQL_TYPE_STRING;
                        c.bytes.resize(256);
                        b.buffer_type = c.mysqlType;
                        b.buffer = c.bytes.data();
                        b.buffer_length = static_cast<unsigned long>(c.bytes.size());
                        break;
                    default:
                        c.kind = WireValueKind::Text;
                        c.mysqlType = MYSQL_TYPE_STRING;
                        c.bytes.resize(256);
                        b.buffer_type = MYSQL_TYPE_STRING;
                        b.buffer = c.bytes.data();
                        b.buffer_length = static_cast<unsigned long>(c.bytes.size());
                        break;
                }
            }

            if (numFields > 0 && mysql_stmt_bind_result(stmt, binds_.data()) != 0)
            {
                throw detail::MakeMysqlStmtError(stmt, "mysql_stmt_bind_result");
            }
        }

        /// @brief Re-fetches any truncated variable-length TEXT/BLOB columns into right-sized buffers.
        void FetchTruncatedColumns(MYSQL_STMT *stmt)
        {
            for (unsigned int i = 0; i < columns_.size(); ++i)
            {
                auto &c = columns_[i];
                if (!c.isNull && (c.mysqlType == MYSQL_TYPE_STRING || c.mysqlType == MYSQL_TYPE_BLOB) &&
                    c.length > c.bytes.size())
                {
                    c.bytes.resize(c.length);
                    MYSQL_BIND colBind{};
                    colBind.buffer_type = c.mysqlType;
                    colBind.buffer = c.bytes.data();
                    colBind.buffer_length = static_cast<unsigned long>(c.bytes.size());
                    colBind.length = &c.length;
                    colBind.is_null = &c.isNull;
                    if (mysql_stmt_fetch_column(stmt, &colBind, i, 0) != 0)
                    {
                        throw detail::MakeMysqlStmtError(stmt, "mysql_stmt_fetch_column");
                    }
                    // Keep the main bind pointing to the enlarged buffer for subsequent rows.
                    binds_[i].buffer = c.bytes.data();
                    binds_[i].buffer_length = static_cast<unsigned long>(c.bytes.size());
                }
            }
        }

        /// @brief Releases allocated result column buffers.
        void Clear() noexcept
        {
            columns_.clear();
            binds_.clear();
        }

        /// @brief Returns true when column `col` is SQL NULL.
        [[nodiscard]] bool IsNull(int col) const noexcept
        {
            return columns_[static_cast<size_t>(col)].isNull != 0;
        }

        /// @brief Returns the WireValueKind of column `col`.
        [[nodiscard]] WireValueKind ColumnKind(int col) const noexcept
        {
            const auto &c = columns_[static_cast<size_t>(col)];
            return c.isNull ? WireValueKind::Null : c.kind;
        }

        /// @brief Reads column `col` as a boolean.
        [[nodiscard]] bool GetBool(int col) const noexcept
        {
            return columns_[static_cast<size_t>(col)].intVal != 0;
        }

        /// @brief Reads column `col` as a signed 64-bit integer.
        [[nodiscard]] int64_t GetInt64(int col) const noexcept
        {
            return columns_[static_cast<size_t>(col)].intVal;
        }

        /// @brief Reads column `col` as a double.
        [[nodiscard]] double GetDouble(int col) const noexcept
        {
            return columns_[static_cast<size_t>(col)].doubleVal;
        }

        /// @brief Returns a non-owning string view over column `col`.
        [[nodiscard]] std::string_view GetText(int col) const noexcept
        {
            const auto &c = columns_[static_cast<size_t>(col)];
            if (c.isNull || c.length == 0)
            {
                return {};
            }
            return std::string_view(c.bytes.data(), static_cast<size_t>(c.length));
        }

        /// @brief Returns a non-owning byte span over BLOB column `col`.
        [[nodiscard]] BlobView GetBlob(int col) const noexcept
        {
            const auto &c = columns_[static_cast<size_t>(col)];
            if (c.isNull || c.length == 0)
            {
                return {};
            }
            return BlobView(reinterpret_cast<const std::byte *>(c.bytes.data()), static_cast<size_t>(c.length));
        }

    private:
        std::vector<ColumnBuffer> columns_;
        std::vector<MYSQL_BIND> binds_;
    };

    static_assert(ParameterBinder<MysqlBinder>);
    static_assert(RowReader<MysqlReader>);

    /// @brief RAII prepared MYSQL_STMT satisfying PreparedStatementConcept.
    class MysqlStatement
    {
    public:
        /// @brief Parameter binder type for this statement.
        using binder_type = MysqlBinder;
        /// @brief Row reader type for this statement.
        using reader_type = MysqlReader;

        /// @brief Takes ownership of a prepared MYSQL_STMT handle.
        MysqlStatement(MYSQL_STMT *stmt, std::string sql, int64_t &lastInsertIdOut, int64_t &affectedRowsOut)
            : stmt_(stmt)
            , sql_(std::move(sql))
            , lastInsertIdOut_(lastInsertIdOut)
            , affectedRowsOut_(affectedRowsOut)
        {
        }

        /// @brief Closes the underlying MYSQL_STMT handle.
        ~MysqlStatement()
        {
            if (stmt_)
            {
                mysql_stmt_close(stmt_);
            }
        }

        /// @brief MysqlStatement is non-copyable.
        MysqlStatement(const MysqlStatement &) = delete;
        /// @brief MysqlStatement is non-copy-assignable.
        MysqlStatement &operator=(const MysqlStatement &) = delete;

        /// @brief Returns the parameter binder for this statement.
        [[nodiscard]] binder_type &Binder() noexcept { return binder_; }
        /// @brief Returns the row reader for the currently fetched row.
        [[nodiscard]] const reader_type &Reader() const noexcept { return reader_; }

        /// @brief Executes on first call and fetches the next result row (re-fetching truncated columns if needed).
        [[nodiscard]] StepResult Step()
        {
            if (!executed_)
            {
                Execute();
            }
            if (!hasResultSet_)
            {
                return StepResult::Done;
            }
            const int rc = mysql_stmt_fetch(stmt_);
            if (rc == 0)
            {
                return StepResult::Row;
            }
            if (rc == MYSQL_DATA_TRUNCATED)
            {
                reader_.FetchTruncatedColumns(stmt_);
                return StepResult::Row;
            }
            if (rc == MYSQL_NO_DATA)
            {
                return StepResult::Done;
            }
            throw detail::MakeMysqlStmtError(stmt_, sql_);
        }

        /// @brief Frees stored results and resets the statement for pool reuse.
        void Reset()
        {
            if (stmt_)
            {
                mysql_stmt_free_result(stmt_);
                mysql_stmt_reset(stmt_);
            }
            binder_.Clear();
            reader_.Clear();
            executed_ = false;
            hasResultSet_ = false;
        }

    private:
        void Execute()
        {
            executed_ = true;
            auto binds = binder_.BuildBindings();
            if (!binds.empty() && mysql_stmt_bind_param(stmt_, binds.data()) != 0)
            {
                throw detail::MakeMysqlStmtError(stmt_, sql_);
            }
            if (mysql_stmt_execute(stmt_) != 0)
            {
                throw detail::MakeMysqlStmtError(stmt_, sql_);
            }

            if (const my_ulonglong insId = mysql_stmt_insert_id(stmt_); insId != 0)
            {
                lastInsertIdOut_ = static_cast<int64_t>(insId);
            }
            const my_ulonglong aff = mysql_stmt_affected_rows(stmt_);
            affectedRowsOut_ = (aff == static_cast<my_ulonglong>(-1)) ? 0 : static_cast<int64_t>(aff);

            MYSQL_RES *meta = mysql_stmt_result_metadata(stmt_);
            if (meta)
            {
                hasResultSet_ = true;
                try
                {
                    reader_.PrepareMetadata(stmt_, meta);
                    mysql_free_result(meta);
                }
                catch (...)
                {
                    mysql_free_result(meta);
                    throw;
                }
                if (mysql_stmt_store_result(stmt_) != 0)
                {
                    throw detail::MakeMysqlStmtError(stmt_, sql_);
                }
            }
        }

        MYSQL_STMT *stmt_ = nullptr;
        std::string sql_;
        int64_t &lastInsertIdOut_;
        int64_t &affectedRowsOut_;
        MysqlBinder binder_;
        MysqlReader reader_;
        bool executed_ = false;
        bool hasResultSet_ = false;
    };

    static_assert(PreparedStatementConcept<MysqlStatement>);

    /// @brief Opt-in MySQL / MariaDB storage driver satisfying DatabaseDriverConcept.
    class MysqlDriver
    {
    public:
        /// @brief SQL dialect policy used by MysqlDriver.
        using dialect_type = MysqlDialect;
        /// @brief Writable connection options struct.
        using options_type = MysqlOptions;
        /// @brief Read-only connection options struct.
        using read_only_options_type = MysqlReadOnlyOptions;
        /// @brief Prepared statement handle type.
        using statement_type = MysqlStatement;

        /// @brief True because a single MYSQL connection handle requires serialization.
        static constexpr bool kRequiresConnectionLock = true;
        /// @brief True because MySQL supports session-local TEMPORARY tables.
        static constexpr bool kSupportsTempTables = true;
        /// @brief True because MySQL supports information_schema column/index inspection.
        static constexpr bool kSupportsSchemaInspection = true;

        /// @brief Constructs an unopened MysqlDriver.
        MysqlDriver() = default;
        /// @brief Closes the MySQL connection if open.
        ~MysqlDriver() { Close(); }

        /// @brief MysqlDriver is non-copyable.
        MysqlDriver(const MysqlDriver &) = delete;
        /// @brief MysqlDriver is non-copy-assignable.
        MysqlDriver &operator=(const MysqlDriver &) = delete;

        /// @brief Opens a writable MySQL/MariaDB connection from a URI or key-value string.
        void Open(const std::string &uri, const MysqlOptions &options)
        {
            Close();
            uri_ = uri;
            readOnly_ = false;
            logger_ = options.logger;
            Connect(detail::ParseMysqlUri(uri), options.connectTimeoutSec, options.readTimeoutSec,
                    options.writeTimeoutSec, options.charset);
            if (options.strictSqlMode)
            {
                ExecuteRaw("SET SESSION sql_mode = CONCAT(@@sql_mode, ',STRICT_TRANS_TABLES');");
            }
        }

        /// @brief Opens a MySQL/MariaDB connection configured with server-side READ ONLY transactions.
        void OpenReadOnly(const std::string &uri, const MysqlReadOnlyOptions &options)
        {
            Close();
            uri_ = uri;
            readOnly_ = true;
            logger_ = options.logger;
            Connect(detail::ParseMysqlUri(uri), options.connectTimeoutSec, 0, 0, options.charset);
            ExecuteRaw("SET SESSION TRANSACTION READ ONLY;");
        }

        /// @brief Closes the underlying MYSQL connection handle.
        void Close() noexcept
        {
            if (conn_)
            {
                mysql_close(conn_);
                conn_ = nullptr;
            }
            inTransaction_ = false;
        }

        /// @brief Returns true when the MYSQL connection handle is open.
        [[nodiscard]] bool IsOpen() const noexcept { return conn_ != nullptr; }
        /// @brief Returns true when the session was opened read-only.
        [[nodiscard]] bool IsReadOnly() const noexcept { return readOnly_; }

        /// @brief Returns true when a MySQL transaction is currently active.
        [[nodiscard]] bool InTransaction() const noexcept
        {
            if (!conn_)
            {
                return false;
            }
#if defined(SERVER_STATUS_IN_TRANS)
            return inTransaction_ || ((conn_->server_status & SERVER_STATUS_IN_TRANS) != 0);
#else
            return inTransaction_;
#endif
        }

        /// @brief Executes a raw SQL command via mysql_real_query.
        void ExecuteRaw(std::string_view sql)
        {
            EnsureOpen(sql);
            if (mysql_real_query(conn_, sql.data(), static_cast<unsigned long>(sql.size())) != 0)
            {
                const auto err = detail::MakeMysqlConnError(conn_, sql);
                Log("MySQL error (" + std::to_string(err.NativeCode()) + "): " + err.Message());
                throw err;
            }
            if (MYSQL_RES *res = mysql_store_result(conn_))
            {
                mysql_free_result(res);
            }
            if (sql.starts_with("START TRANSACTION") || sql.starts_with("BEGIN"))
            {
                inTransaction_ = true;
            }
            else if (sql.starts_with("COMMIT") || sql == "ROLLBACK;")
            {
                inTransaction_ = false;
            }
        }

        /// @brief Prepares a binary-protocol MYSQL_STMT for the given SQL string.
        [[nodiscard]] std::unique_ptr<MysqlStatement> Prepare(std::string_view sql) const
        {
            EnsureOpen(sql);
            MYSQL_STMT *raw = mysql_stmt_init(conn_);
            if (!raw)
            {
                throw detail::MakeMysqlConnError(conn_, sql);
            }
            if (mysql_stmt_prepare(raw, sql.data(), static_cast<unsigned long>(sql.size())) != 0)
            {
                const auto err = detail::MakeMysqlStmtError(raw, sql);
                mysql_stmt_close(raw);
                throw err;
            }
            return std::make_unique<MysqlStatement>(raw, std::string(sql), lastInsertRowId_, affectedRows_);
        }

        /// @brief Returns the last generated AUTO_INCREMENT identifier.
        [[nodiscard]] int64_t LastInsertRowId() const noexcept { return lastInsertRowId_; }
        /// @brief Returns the number of rows affected by the most recent prepared statement.
        [[nodiscard]] int64_t AffectedRows() const noexcept { return affectedRows_; }

        /// @brief Checks whether a table exists in the currently selected database.
        [[nodiscard]] bool TableExists(std::string_view tableName) const
        {
            EnsureOpen("TableExists");
            constexpr std::string_view sql =
                "SELECT 1 FROM information_schema.TABLES "
                "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ? LIMIT 1;";
            auto stmt = Prepare(sql);
            stmt->Binder().BindText(1, tableName);
            return stmt->Step() == StepResult::Row;
        }

        /// @brief Inspects table column definitions via information_schema.COLUMNS.
        [[nodiscard]] std::vector<ColumnInfo> InspectTableColumns(std::string_view tableName, bool isTemp) const
        {
            EnsureOpen("InspectTableColumns");
            if (isTemp)
            {
                // MySQL TEMPORARY tables are not listed in information_schema.COLUMNS.
                return {};
            }
            constexpr std::string_view sql =
                "SELECT COLUMN_NAME, UPPER(COLUMN_TYPE), (IS_NULLABLE = 'NO'), "
                "COALESCE((SELECT SEQ_IN_INDEX FROM information_schema.STATISTICS s "
                "          WHERE s.TABLE_SCHEMA = c.TABLE_SCHEMA AND s.TABLE_NAME = c.TABLE_NAME "
                "          AND s.INDEX_NAME = 'PRIMARY' AND s.COLUMN_NAME = c.COLUMN_NAME LIMIT 1), 0), "
                "(EXTRA LIKE '%auto_increment%') "
                "FROM information_schema.COLUMNS c "
                "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ? "
                "ORDER BY ORDINAL_POSITION;";

            auto stmt = Prepare(sql);
            stmt->Binder().BindText(1, tableName);
            std::vector<ColumnInfo> cols;
            while (stmt->Step() == StepResult::Row)
            {
                const auto &r = stmt->Reader();
                ColumnInfo info;
                info.name = std::string(r.GetText(0));
                info.declaredType = std::string(r.GetText(1));
                // Normalize display-width suffixes (e.g. INT(11) -> INT, BIGINT(20) -> BIGINT) except TINYINT(1).
                if (info.declaredType.starts_with("BIGINT("))       { info.declaredType = "BIGINT"; }
                else if (info.declaredType.starts_with("INT("))     { info.declaredType = "INT"; }
                else if (info.declaredType.starts_with("SMALLINT(")){ info.declaredType = "SMALLINT"; }
                info.notNull = r.GetBool(2);
                info.primaryKeyOrder = static_cast<int>(r.GetInt64(3));
                info.autoIncrement = r.GetBool(4);
                info.collation = "BINARY";
                cols.push_back(std::move(info));
            }
            return cols;
        }

        /// @brief Checks whether the table has a UNIQUE index covering `columns` via information_schema.STATISTICS.
        [[nodiscard]] bool HasUniqueConstraintOn(std::string_view tableName,
                                                 const std::vector<std::string> &columns,
                                                 bool /*requireBinaryCollation*/) const
        {
            EnsureOpen("HasUniqueConstraintOn");
            if (columns.empty())
            {
                return false;
            }
            std::string placeholders;
            for (size_t i = 0; i < columns.size(); ++i)
            {
                if (i != 0)
                {
                    placeholders += ", ";
                }
                placeholders += '?';
            }
            const std::string sql =
                "SELECT 1 FROM information_schema.STATISTICS "
                "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ? AND NON_UNIQUE = 0 "
                "GROUP BY INDEX_NAME "
                "HAVING COUNT(*) = ? AND SUM(COLUMN_NAME IN (" +
                placeholders + ")) = ? LIMIT 1;";

            auto stmt = Prepare(sql);
            int idx = 1;
            stmt->Binder().BindText(idx++, tableName);
            stmt->Binder().BindInt64(idx++, static_cast<int64_t>(columns.size()));
            for (const auto &col : columns)
            {
                stmt->Binder().BindText(idx++, col);
            }
            stmt->Binder().BindInt64(idx, static_cast<int64_t>(columns.size()));
            return stmt->Step() == StepResult::Row;
        }

        /// @brief Inspects foreign key constraints declared on `tableName` via INFORMATION_SCHEMA.
        [[nodiscard]] std::vector<ForeignKeyInfo> InspectForeignKeys(std::string_view tableName) const
        {
            EnsureOpen("InspectForeignKeys");
            const std::string sql =
                "SELECT kcu.CONSTRAINT_NAME, kcu.REFERENCED_TABLE_NAME, "
                "       rc.DELETE_RULE, rc.UPDATE_RULE, "
                "       kcu.COLUMN_NAME, kcu.REFERENCED_COLUMN_NAME "
                "FROM INFORMATION_SCHEMA.KEY_COLUMN_USAGE kcu "
                "JOIN INFORMATION_SCHEMA.REFERENTIAL_CONSTRAINTS rc "
                "  ON rc.CONSTRAINT_SCHEMA = kcu.CONSTRAINT_SCHEMA "
                " AND rc.CONSTRAINT_NAME = kcu.CONSTRAINT_NAME "
                " AND rc.TABLE_NAME = kcu.TABLE_NAME "
                "WHERE kcu.TABLE_SCHEMA = DATABASE() "
                "  AND kcu.TABLE_NAME = ? "
                "  AND kcu.REFERENCED_TABLE_NAME IS NOT NULL "
                "ORDER BY kcu.CONSTRAINT_NAME, kcu.ORDINAL_POSITION;";

            auto stmt = Prepare(sql);
            stmt->Binder().BindText(1, tableName);

            std::vector<ForeignKeyInfo> result;
            std::string currentName;
            while (stmt->Step() == StepResult::Row)
            {
                const auto &r = stmt->Reader();
                const std::string name(r.GetText(0));
                if (result.empty() || name != currentName)
                {
                    currentName = name;
                    ForeignKeyInfo info;
                    info.referencedTable = std::string(r.GetText(1));
                    info.onDelete = detail::ParseReferentialAction(r.GetText(2));
                    info.onUpdate = detail::ParseReferentialAction(r.GetText(3));
                    result.push_back(std::move(info));
                }
                result.back().columns.emplace_back(r.GetText(4));
                result.back().referencedColumns.emplace_back(r.GetText(5));
            }
            return result;
        }

        /// @brief Returns the raw libmysqlclient MYSQL connection handle.
        [[nodiscard]] MYSQL *RawHandle() const noexcept { return conn_; }
        /// @brief Returns the MySQL connection URI used to open this driver.
        [[nodiscard]] const std::string &Uri() const noexcept { return uri_; }

    private:
        void EnsureOpen(std::string_view sql) const
        {
            if (!conn_)
            {
                throw DatabaseError(ErrorCategory::Misuse, 0, 0,
                                    "MySQL connection is closed", std::string(sql));
            }
        }

        void Connect(const MysqlConnectionConfig &cfg,
                     unsigned int connectTimeoutSec,
                     unsigned int readTimeoutSec,
                     unsigned int writeTimeoutSec,
                     const std::string &charset)
        {
            conn_ = mysql_init(nullptr);
            if (!conn_)
            {
                throw DatabaseError(ErrorCategory::ConnectionFailed, 0, 0, "mysql_init() failed");
            }
            if (connectTimeoutSec > 0)
            {
                mysql_options(conn_, MYSQL_OPT_CONNECT_TIMEOUT, &connectTimeoutSec);
            }
            if (readTimeoutSec > 0)
            {
                mysql_options(conn_, MYSQL_OPT_READ_TIMEOUT, &readTimeoutSec);
            }
            if (writeTimeoutSec > 0)
            {
                mysql_options(conn_, MYSQL_OPT_WRITE_TIMEOUT, &writeTimeoutSec);
            }
            if (!charset.empty())
            {
                mysql_options(conn_, MYSQL_SET_CHARSET_NAME, charset.c_str());
            }

            const char *socketPtr = cfg.unixSocket.empty() ? nullptr : cfg.unixSocket.c_str();
            const char *dbPtr = cfg.database.empty() ? nullptr : cfg.database.c_str();
            if (!mysql_real_connect(conn_,
                                    cfg.host.c_str(),
                                    cfg.user.c_str(),
                                    cfg.password.c_str(),
                                    dbPtr,
                                    cfg.port,
                                    socketPtr,
                                    0))
            {
                const auto err = detail::MakeMysqlConnError(conn_);
                Close();
                throw err;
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
                    std::cerr << "[TESSERA MYSQL] " << msg << '\n';
                }
            }
            catch (...)
            {
            }
        }

        MYSQL *conn_ = nullptr;
        std::string uri_;
        std::function<void(std::string_view)> logger_;
        bool readOnly_ = false;
        bool inTransaction_ = false;
        mutable int64_t lastInsertRowId_ = 0;
        mutable int64_t affectedRows_ = 0;
    };

    static_assert(DatabaseDriverConcept<MysqlDriver>);
} // namespace tessera
