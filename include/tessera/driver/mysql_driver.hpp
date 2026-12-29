// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file mysql_driver.hpp
/// @brief Opt-in MySQL / MariaDB storage driver built on libmysqlclient (enable with -DTESSERA_ENABLE_MYSQL=ON).

#if !defined(TESSERA_HAS_MYSQL)
#    error "MysqlDriver is opt-in. Enable CMake option -DTESSERA_ENABLE_MYSQL=ON (and link MySQL/MariaDB client library)."
#endif

#include "../core/error.hpp"
#include "../core/wire_concepts.hpp"
#include "../dialect/mysql_dialect.hpp"
#include "driver_concepts.hpp"
#include "mysql_wire.hpp"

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
        struct ParamSlot
        {
            enum_field_types fieldType = MYSQL_TYPE_NULL;
            detail::MysqlBoolFlag isNull = 1;
            int8_t boolVal = 0;
            int64_t intVal = 0;
            double doubleVal = 0.0;
            std::string buffer;
            unsigned long length = 0;
        };

        void BindNull(int index)
        {
            auto &s = At(index);
            s.fieldType = MYSQL_TYPE_NULL;
            s.isNull = 1;
            s.length = 0;
            s.buffer.clear();
        }

        void BindBool(int index, bool value)
        {
            auto &s = At(index);
            s.fieldType = MYSQL_TYPE_TINY;
            s.isNull = 0;
            s.boolVal = value ? 1 : 0;
            s.length = sizeof(int8_t);
        }

        void BindInt64(int index, int64_t value)
        {
            auto &s = At(index);
            s.fieldType = MYSQL_TYPE_LONGLONG;
            s.isNull = 0;
            s.intVal = value;
            s.length = sizeof(int64_t);
        }

        void BindDouble(int index, double value)
        {
            auto &s = At(index);
            s.fieldType = MYSQL_TYPE_DOUBLE;
            s.isNull = 0;
            s.doubleVal = value;
            s.length = sizeof(double);
        }

        void BindText(int index, std::string_view value)
        {
            auto &s = At(index);
            s.fieldType = MYSQL_TYPE_STRING;
            s.isNull = 0;
            s.buffer.assign(value.data(), value.size());
            s.length = static_cast<unsigned long>(s.buffer.size());
        }

        void BindBlob(int index, BlobView value)
        {
            auto &s = At(index);
            s.fieldType = MYSQL_TYPE_BLOB;
            s.isNull = 0;
            s.buffer.assign(reinterpret_cast<const char *>(value.data()), value.size());
            s.length = static_cast<unsigned long>(s.buffer.size());
        }

        void Clear() noexcept { slots_.clear(); }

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
        struct ColumnBuffer
        {
            WireValueKind kind = WireValueKind::Text;
            enum_field_types mysqlType = MYSQL_TYPE_STRING;
            detail::MysqlBoolFlag isNull = 0;
            detail::MysqlBoolFlag error = 0;
            unsigned long length = 0;
            int64_t intVal = 0;
            double doubleVal = 0.0;
            std::vector<char> bytes;
        };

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

        void Clear() noexcept
        {
            columns_.clear();
            binds_.clear();
        }

        [[nodiscard]] bool IsNull(int col) const noexcept
        {
            return columns_[static_cast<size_t>(col)].isNull != 0;
        }

        [[nodiscard]] WireValueKind ColumnKind(int col) const noexcept
        {
            const auto &c = columns_[static_cast<size_t>(col)];
            return c.isNull ? WireValueKind::Null : c.kind;
        }

        [[nodiscard]] bool GetBool(int col) const noexcept
        {
            return columns_[static_cast<size_t>(col)].intVal != 0;
        }

        [[nodiscard]] int64_t GetInt64(int col) const noexcept
        {
            return columns_[static_cast<size_t>(col)].intVal;
        }

        [[nodiscard]] double GetDouble(int col) const noexcept
        {
            return columns_[static_cast<size_t>(col)].doubleVal;
        }

        [[nodiscard]] std::string_view GetText(int col) const noexcept
        {
            const auto &c = columns_[static_cast<size_t>(col)];
            if (c.isNull || c.length == 0)
            {
                return {};
            }
            return std::string_view(c.bytes.data(), static_cast<size_t>(c.length));
        }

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
        using binder_type = MysqlBinder;
        using reader_type = MysqlReader;

        MysqlStatement(MYSQL_STMT *stmt, std::string sql, int64_t &lastInsertIdOut, int64_t &affectedRowsOut)
            : stmt_(stmt)
            , sql_(std::move(sql))
            , lastInsertIdOut_(lastInsertIdOut)
            , affectedRowsOut_(affectedRowsOut)
        {
        }

        ~MysqlStatement()
        {
            if (stmt_)
            {
                mysql_stmt_close(stmt_);
            }
        }

        MysqlStatement(const MysqlStatement &) = delete;
        MysqlStatement &operator=(const MysqlStatement &) = delete;

        [[nodiscard]] binder_type &Binder() noexcept { return binder_; }
        [[nodiscard]] const reader_type &Reader() const noexcept { return reader_; }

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
        using dialect_type = MysqlDialect;
        using options_type = MysqlOptions;
        using read_only_options_type = MysqlReadOnlyOptions;
        using statement_type = MysqlStatement;

        static constexpr bool kRequiresConnectionLock = true;
        static constexpr bool kSupportsTempTables = true;
        static constexpr bool kSupportsSchemaInspection = true;

        MysqlDriver() = default;
        ~MysqlDriver() { Close(); }

        MysqlDriver(const MysqlDriver &) = delete;
        MysqlDriver &operator=(const MysqlDriver &) = delete;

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

        void OpenReadOnly(const std::string &uri, const MysqlReadOnlyOptions &options)
        {
            Close();
            uri_ = uri;
            readOnly_ = true;
            logger_ = options.logger;
            Connect(detail::ParseMysqlUri(uri), options.connectTimeoutSec, 0, 0, options.charset);
            ExecuteRaw("SET SESSION TRANSACTION READ ONLY;");
        }

        void Close() noexcept
        {
            if (conn_)
            {
                mysql_close(conn_);
                conn_ = nullptr;
            }
            inTransaction_ = false;
        }

        [[nodiscard]] bool IsOpen() const noexcept { return conn_ != nullptr; }
        [[nodiscard]] bool IsReadOnly() const noexcept { return readOnly_; }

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

        void ExecuteRaw(std::string_view sql)
        {
            EnsureOpen(sql);
            if (mysql_real_query(conn_, sql.data(), static_cast<unsigned long>(sql.size())) != 0)
            {
                const auto err = detail::MakeMysqlConnError(conn_, sql);
                Log("MySQL error (" + std::to_string(err.NativeCode()) + "): " + err.Message());
                throw err;
            }
            // Drain any result sets produced by raw queries.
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

        [[nodiscard]] int64_t LastInsertRowId() const noexcept { return lastInsertRowId_; }
        [[nodiscard]] int64_t AffectedRows() const noexcept { return affectedRows_; }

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

        // MySQL-specific accessors via db.Backend()
        [[nodiscard]] MYSQL *RawHandle() const noexcept { return conn_; }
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
