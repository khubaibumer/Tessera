// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file postgres_driver.hpp
/// @brief Opt-in PostgreSQL storage driver built on libpq (enable with -DTESSERA_ENABLE_POSTGRES=ON).

#if !defined(TESSERA_HAS_POSTGRES)
#    error "PostgresDriver is opt-in. Enable CMake option -DTESSERA_ENABLE_POSTGRES=ON (and link PostgreSQL::PostgreSQL)."
#endif

#include "core/error.hpp"
#include "core/wire_concepts.hpp"
#include "dialect/postgres_dialect.hpp"
#include "driver/driver_concepts.hpp"
#include "driver/postgres_wire.hpp"

#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <libpq-fe.h>

namespace tessera
{
    namespace detail
    {
        struct PgResultDeleter
        {
            void operator()(PGresult *res) const noexcept
            {
                if (res)
                {
                    PQclear(res);
                }
            }
        };

        using PgResultPtr = std::unique_ptr<PGresult, PgResultDeleter>;

        [[nodiscard]] inline DatabaseError MakePostgresError(PGconn *conn, PGresult *res, std::string_view sql = {})
        {
            const char *rawState = res ? PQresultErrorField(res, PG_DIAG_SQLSTATE) : nullptr;
            const std::string sqlState = rawState ? std::string(rawState) : std::string{};
            const char *rawMsg = res ? PQresultErrorMessage(res) : (conn ? PQerrorMessage(conn) : "Unknown libpq error");
            std::string msg = rawMsg ? std::string(rawMsg) : std::string("Unknown PostgreSQL error");
            while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r'))
            {
                msg.pop_back();
            }
            return DatabaseError(MapPostgresSqlState(sqlState),
                                 res ? static_cast<int>(PQresultStatus(res)) : 0,
                                 0,
                                 std::move(msg),
                                 std::string(sql),
                                 sqlState);
        }

        // Standard built-in PostgreSQL OIDs (stable across all PostgreSQL releases).
        inline constexpr Oid kPgOidBool = 16;
        inline constexpr Oid kPgOidBytea = 17;
        inline constexpr Oid kPgOidInt8 = 20;
        inline constexpr Oid kPgOidInt2 = 21;
        inline constexpr Oid kPgOidInt4 = 23;
        inline constexpr Oid kPgOidFloat4 = 700;
        inline constexpr Oid kPgOidFloat8 = 701;
        inline constexpr Oid kPgOidNumeric = 1700;
    } // namespace detail

    /// @brief Parameter binder for PostgreSQL PQexecPrepared satisfying ParameterBinder.
    class PostgresBinder
    {
    public:
        /// @brief Encoded parameter slot bound to a PostgreSQL prepared statement.
        struct Slot
        {
            /// @brief True when SQL NULL is bound for this slot.
            bool isNull = true;
            /// @brief True when `data` holds raw binary bytes (BYTEA format = 1).
            bool isBinary = false;
            /// @brief Encoded parameter text or raw binary payload.
            std::string data;
        };

        /// @brief Binds SQL NULL at 1-based parameter index.
        void BindNull(int index)
        {
            auto &s = At(index);
            s.isNull = true;
            s.isBinary = false;
            s.data.clear();
        }

        /// @brief Binds a boolean as PostgreSQL text `"true"` / `"false"`.
        void BindBool(int index, bool value)
        {
            auto &s = At(index);
            s.isNull = false;
            s.isBinary = false;
            s.data = value ? "true" : "false";
        }

        /// @brief Binds a signed 64-bit integer.
        void BindInt64(int index, int64_t value)
        {
            auto &s = At(index);
            s.isNull = false;
            s.isBinary = false;
            char buf[32]{};
            const auto res = std::to_chars(std::begin(buf), std::end(buf), value);
            s.data.assign(buf, res.ptr);
        }

        /// @brief Binds a double-precision floating-point value.
        void BindDouble(int index, double value)
        {
            auto &s = At(index);
            s.isNull = false;
            s.isBinary = false;
            char buf[128]{};
            const auto res = std::to_chars(std::begin(buf), std::end(buf), value,
                                           std::chars_format::general, std::numeric_limits<double>::max_digits10);
            s.data.assign(buf, res.ptr);
        }

        /// @brief Binds a UTF-8 string parameter.
        void BindText(int index, std::string_view value)
        {
            auto &s = At(index);
            s.isNull = false;
            s.isBinary = false;
            s.data.assign(value.data(), value.size());
        }

        /// @brief Binds raw binary bytes in PostgreSQL binary BYTEA wire format.
        void BindBlob(int index, BlobView value)
        {
            auto &s = At(index);
            s.isNull = false;
            s.isBinary = true;
            s.data.assign(reinterpret_cast<const char *>(value.data()), value.size());
        }

        /// @brief Clears all bound parameter slots.
        void Clear() noexcept { slots_.clear(); }
        /// @brief Returns the vector of bound parameter slots.
        [[nodiscard]] const std::vector<Slot> &Slots() const noexcept { return slots_; }

    private:
        Slot &At(int oneBased)
        {
            const auto idx = static_cast<size_t>(oneBased - 1);
            if (slots_.size() <= idx)
            {
                slots_.resize(idx + 1);
            }
            return slots_[idx];
        }

        std::vector<Slot> slots_;
    };

    /// @brief Row reader over an active libpq PGresult row satisfying RowReader.
    class PostgresReader
    {
    public:
        /// @brief Constructs an unbound PostgresReader.
        PostgresReader() = default;

        /// @brief Positions this reader on `rowIndex` of `res`.
        void BindResult(const PGresult *res, int rowIndex) noexcept
        {
            result_ = res;
            row_ = rowIndex;
            decodedBlobs_.clear();
        }

        /// @brief Returns true when column `col` is SQL NULL.
        [[nodiscard]] bool IsNull(int col) const noexcept
        {
            return !result_ || PQgetisnull(result_, row_, col) != 0;
        }

        /// @brief Maps the PostgreSQL column OID to WireValueKind.
        [[nodiscard]] WireValueKind ColumnKind(int col) const noexcept
        {
            if (IsNull(col))
            {
                return WireValueKind::Null;
            }
            switch (PQftype(result_, col))
            {
                case detail::kPgOidBool:
                    return WireValueKind::Boolean;
                case detail::kPgOidInt2:
                case detail::kPgOidInt4:
                case detail::kPgOidInt8:
                    return WireValueKind::Integer;
                case detail::kPgOidFloat4:
                case detail::kPgOidFloat8:
                case detail::kPgOidNumeric:
                    return WireValueKind::Real;
                case detail::kPgOidBytea:
                    return WireValueKind::Blob;
                default:
                    return WireValueKind::Text;
            }
        }

        /// @brief Reads column `col` as a boolean.
        [[nodiscard]] bool GetBool(int col) const
        {
            return detail::ParsePostgresBool(GetText(col));
        }

        /// @brief Reads column `col` as a signed 64-bit integer.
        [[nodiscard]] int64_t GetInt64(int col) const
        {
            return detail::ParsePostgresInt64(GetText(col));
        }

        /// @brief Reads column `col` as a double.
        [[nodiscard]] double GetDouble(int col) const
        {
            return detail::ParsePostgresDouble(GetText(col));
        }

        /// @brief Returns a non-owning string view over column `col`.
        [[nodiscard]] std::string_view GetText(int col) const noexcept
        {
            if (!result_ || PQgetisnull(result_, row_, col) != 0)
            {
                return {};
            }
            const char *val = PQgetvalue(result_, row_, col);
            const int len = PQgetlength(result_, row_, col);
            return val && len > 0 ? std::string_view(val, static_cast<size_t>(len)) : std::string_view{};
        }

        /// @brief Returns a byte span over BYTEA column `col` (decoding hex format when needed).
        [[nodiscard]] BlobView GetBlob(int col) const
        {
            if (!result_ || PQgetisnull(result_, row_, col) != 0)
            {
                return {};
            }
            if (PQfformat(result_, col) == 1)
            {
                const auto *ptr = reinterpret_cast<const std::byte *>(PQgetvalue(result_, row_, col));
                const int len = PQgetlength(result_, row_, col);
                return ptr && len > 0 ? BlobView(ptr, static_cast<size_t>(len)) : BlobView{};
            }
            const auto colIdx = static_cast<size_t>(col);
            if (decodedBlobs_.size() <= colIdx)
            {
                decodedBlobs_.resize(colIdx + 1);
            }
            decodedBlobs_[colIdx] = detail::DecodePostgresByteaHex(GetText(col));
            return decodedBlobs_[colIdx];
        }

    private:
        const PGresult *result_ = nullptr;
        int row_ = 0;
        mutable std::vector<std::vector<std::byte>> decodedBlobs_;
    };

    static_assert(ParameterBinder<PostgresBinder>);
    static_assert(RowReader<PostgresReader>);

    /// @brief Server-side prepared PostgreSQL statement satisfying PreparedStatementConcept.
    class PostgresStatement
    {
    public:
        /// @brief Parameter binder type for this statement.
        using binder_type = PostgresBinder;
        /// @brief Row reader type for this statement.
        using reader_type = PostgresReader;

        /// @brief Wraps a server-side prepared statement named `stmtName` on `conn`.
        PostgresStatement(PGconn *conn, std::string stmtName, std::string sql, int64_t &affectedRowsOut)
            : conn_(conn)
            , stmtName_(std::move(stmtName))
            , sql_(std::move(sql))
            , affectedRowsOut_(affectedRowsOut)
        {
        }

        /// @brief Releases result memory and deallocates the server-side prepared statement.
        ~PostgresStatement()
        {
            result_.reset();
            if (conn_ && PQstatus(conn_) == CONNECTION_OK &&
                PQtransactionStatus(conn_) != PQTRANS_INERROR && !stmtName_.empty())
            {
                const std::string dealloc = "DEALLOCATE \"" + stmtName_ + "\";";
                detail::PgResultPtr r(PQexec(conn_, dealloc.c_str()));
            }
        }

        /// @brief PostgresStatement is non-copyable.
        PostgresStatement(const PostgresStatement &) = delete;
        /// @brief PostgresStatement is non-copy-assignable.
        PostgresStatement &operator=(const PostgresStatement &) = delete;

        /// @brief Returns the parameter binder for this statement.
        [[nodiscard]] binder_type &Binder() noexcept { return binder_; }
        /// @brief Returns the row reader positioned at the current row.
        [[nodiscard]] const reader_type &Reader() const noexcept { return reader_; }

        /// @brief Executes the statement on first call and advances through returned rows.
        [[nodiscard]] StepResult Step()
        {
            if (!executed_)
            {
                Execute();
            }
            if (rowCursor_ < rowCount_)
            {
                reader_.BindResult(result_.get(), rowCursor_++);
                return StepResult::Row;
            }
            reader_.BindResult(nullptr, 0);
            return StepResult::Done;
        }

        /// @brief Clears result state and bound parameters so the statement can be reused.
        void Reset()
        {
            result_.reset();
            reader_.BindResult(nullptr, 0);
            binder_.Clear();
            executed_ = false;
            rowCursor_ = 0;
            rowCount_ = 0;
        }

    private:
        void Execute()
        {
            executed_ = true;
            const auto &slots = binder_.Slots();
            const int nParams = static_cast<int>(slots.size());

            std::vector<const char *> values(slots.size(), nullptr);
            std::vector<int> lengths(slots.size(), 0);
            std::vector<int> formats(slots.size(), 0);

            for (size_t i = 0; i < slots.size(); ++i)
            {
                if (!slots[i].isNull)
                {
                    values[i] = slots[i].data.c_str();
                    lengths[i] = static_cast<int>(slots[i].data.size());
                    formats[i] = slots[i].isBinary ? 1 : 0;
                }
            }

            result_.reset(PQexecPrepared(conn_,
                                         stmtName_.c_str(),
                                         nParams,
                                         nParams > 0 ? values.data() : nullptr,
                                         nParams > 0 ? lengths.data() : nullptr,
                                         nParams > 0 ? formats.data() : nullptr,
                                         0));
            if (!result_)
            {
                throw detail::MakePostgresError(conn_, nullptr, sql_);
            }

            const ExecStatusType status = PQresultStatus(result_.get());
            if (status != PGRES_TUPLES_OK && status != PGRES_COMMAND_OK)
            {
                throw detail::MakePostgresError(conn_, result_.get(), sql_);
            }

            if (const char *tuples = PQcmdTuples(result_.get()); tuples && *tuples != '\0')
            {
                int64_t count = 0;
                const std::string_view sv(tuples);
                if (const auto r = std::from_chars(sv.data(), sv.data() + sv.size(), count); r.ec == std::errc{})
                {
                    affectedRowsOut_ = count;
                }
            }
            else
            {
                affectedRowsOut_ = 0;
            }

            rowCount_ = (status == PGRES_TUPLES_OK) ? PQntuples(result_.get()) : 0;
            rowCursor_ = 0;
        }

        PGconn *conn_ = nullptr;
        std::string stmtName_;
        std::string sql_;
        int64_t &affectedRowsOut_;
        PostgresBinder binder_;
        PostgresReader reader_;
        detail::PgResultPtr result_;
        bool executed_ = false;
        int rowCursor_ = 0;
        int rowCount_ = 0;
    };

    static_assert(PreparedStatementConcept<PostgresStatement>);

    /// @brief Opt-in PostgreSQL storage driver over libpq satisfying DatabaseDriverConcept.
    class PostgresDriver
    {
    public:
        /// @brief SQL dialect policy used by PostgresDriver.
        using dialect_type = PostgresDialect;
        /// @brief Writable connection options struct.
        using options_type = PostgresOptions;
        /// @brief Read-only connection options struct.
        using read_only_options_type = PostgresReadOnlyOptions;
        /// @brief Prepared statement handle type.
        using statement_type = PostgresStatement;

        /// @brief True because a single libpq PGconn is not thread-safe without external locking.
        static constexpr bool kRequiresConnectionLock = true;
        /// @brief True because PostgreSQL supports session-local temporary tables (`pg_temp`).
        static constexpr bool kSupportsTempTables = true;
        /// @brief True because PostgreSQL supports pg_catalog schema introspection.
        static constexpr bool kSupportsSchemaInspection = true;

        /// @brief Constructs an unopened PostgresDriver.
        PostgresDriver() = default;
        /// @brief Closes the libpq connection if open.
        ~PostgresDriver() { Close(); }

        /// @brief PostgresDriver is non-copyable.
        PostgresDriver(const PostgresDriver &) = delete;
        /// @brief PostgresDriver is non-copy-assignable.
        PostgresDriver &operator=(const PostgresDriver &) = delete;

        /// @brief Opens a writable PostgreSQL connection using a libpq connection string or URI.
        void Open(const std::string &uri, const PostgresOptions &options)
        {
            Close();
            uri_ = uri;
            readOnly_ = false;
            logger_ = options.logger;
            Connect(uri);
            ApplySessionSettings(options.applicationName, options.statementTimeoutMs, options.searchPath, false);
        }

        /// @brief Opens a PostgreSQL connection configured as server-side READ ONLY.
        void OpenReadOnly(const std::string &uri, const PostgresReadOnlyOptions &options)
        {
            Close();
            uri_ = uri;
            readOnly_ = true;
            logger_ = options.logger;
            Connect(uri);
            ApplySessionSettings(options.applicationName, options.statementTimeoutMs, {}, true);
        }

        /// @brief Closes the underlying libpq connection handle.
        void Close() noexcept
        {
            if (conn_)
            {
                PQfinish(conn_);
                conn_ = nullptr;
            }
        }

        /// @brief Returns true when the libpq connection is open and healthy.
        [[nodiscard]] bool IsOpen() const noexcept
        {
            return conn_ != nullptr && PQstatus(conn_) == CONNECTION_OK;
        }

        /// @brief Returns true when the session was opened read-only.
        [[nodiscard]] bool IsReadOnly() const noexcept { return readOnly_; }

        /// @brief Returns true when a PostgreSQL transaction block is currently active.
        [[nodiscard]] bool InTransaction() const noexcept
        {
            if (!conn_)
            {
                return false;
            }
            const PGTransactionStatusType st = PQtransactionStatus(conn_);
            return st == PQTRANS_INTRANS || st == PQTRANS_INERROR;
        }

        /// @brief Executes a raw SQL command via PQexec.
        void ExecuteRaw(std::string_view sql)
        {
            EnsureOpen(sql);
            const std::string owned(sql);
            detail::PgResultPtr res(PQexec(conn_, owned.c_str()));
            if (!res)
            {
                throw detail::MakePostgresError(conn_, nullptr, owned);
            }
            const ExecStatusType st = PQresultStatus(res.get());
            if (st != PGRES_COMMAND_OK && st != PGRES_TUPLES_OK)
            {
                const auto err = detail::MakePostgresError(conn_, res.get(), owned);
                Log("PostgreSQL error (" + err.SqlState() + "): " + err.Message());
                throw err;
            }
        }

        /// @brief Prepares a named server-side PostgreSQL statement via PQprepare.
        [[nodiscard]] std::unique_ptr<PostgresStatement> Prepare(std::string_view sql) const
        {
            EnsureOpen(sql);
            const std::string stmtName = "tessera_ps_" + std::to_string(++stmtCounter_);
            const std::string owned(sql);
            detail::PgResultPtr res(PQprepare(conn_, stmtName.c_str(), owned.c_str(), 0, nullptr));
            if (!res || PQresultStatus(res.get()) != PGRES_COMMAND_OK)
            {
                throw detail::MakePostgresError(conn_, res.get(), owned);
            }
            return std::make_unique<PostgresStatement>(conn_, stmtName, owned, affectedRows_);
        }

        /// @brief Returns the last insert ID (PostgreSQL uses INSERT ... RETURNING directly).
        [[nodiscard]] int64_t LastInsertRowId() const noexcept { return lastInsertRowId_; }
        /// @brief Returns the number of rows affected by the most recent prepared statement.
        [[nodiscard]] int64_t AffectedRows() const noexcept { return affectedRows_; }

        /// @brief Checks whether a table exists in the active or temporary PostgreSQL schema.
        [[nodiscard]] bool TableExists(std::string_view tableName) const
        {
            EnsureOpen("TableExists");
            constexpr std::string_view sql =
                "SELECT 1 FROM pg_class c "
                "JOIN pg_namespace n ON n.oid = c.relnamespace "
                "WHERE c.relkind IN ('r', 'p') AND c.relname = $1 "
                "AND (n.nspname = current_schema() OR n.oid = pg_my_temp_schema()) "
                "LIMIT 1;";
            auto stmt = Prepare(sql);
            stmt->Binder().BindText(1, tableName);
            return stmt->Step() == StepResult::Row;
        }

        /// @brief Inspects column definitions for a table via pg_catalog.
        [[nodiscard]] std::vector<ColumnInfo> InspectTableColumns(std::string_view tableName, bool isTemp) const
        {
            EnsureOpen("InspectTableColumns");
            const std::string sql = isTemp
                ? "SELECT a.attname, upper(format_type(a.atttypid, a.atttypmod)), a.attnotnull, "
                  "COALESCE(array_position(pk.indkey::int2[], a.attnum), 0), "
                  "(a.attidentity <> '') "
                  "FROM pg_attribute a "
                  "JOIN pg_class c ON c.oid = a.attrelid "
                  "LEFT JOIN pg_index pk ON pk.indrelid = c.oid AND pk.indisprimary "
                  "WHERE c.relnamespace = pg_my_temp_schema() AND c.relname = $1 "
                  "AND a.attnum > 0 AND NOT a.attisdropped ORDER BY a.attnum;"
                : "SELECT a.attname, upper(format_type(a.atttypid, a.atttypmod)), a.attnotnull, "
                  "COALESCE(array_position(pk.indkey::int2[], a.attnum), 0), "
                  "(a.attidentity <> '') "
                  "FROM pg_attribute a "
                  "JOIN pg_class c ON c.oid = a.attrelid "
                  "JOIN pg_namespace n ON n.oid = c.relnamespace "
                  "LEFT JOIN pg_index pk ON pk.indrelid = c.oid AND pk.indisprimary "
                  "WHERE n.nspname = 'public' AND c.relname = $1 "
                  "AND a.attnum > 0 AND NOT a.attisdropped ORDER BY a.attnum;";

            auto stmt = Prepare(sql);
            stmt->Binder().BindText(1, tableName);
            std::vector<ColumnInfo> cols;
            while (stmt->Step() == StepResult::Row)
            {
                const auto &r = stmt->Reader();
                ColumnInfo info;
                info.name = std::string(r.GetText(0));
                info.declaredType = std::string(r.GetText(1));
                info.notNull = r.GetBool(2);
                info.primaryKeyOrder = static_cast<int>(r.GetInt64(3));
                info.autoIncrement = r.GetBool(4);
                info.collation = "BINARY";
                cols.push_back(std::move(info));
            }
            return cols;
        }

        /// @brief Checks whether the table has a non-partial UNIQUE index covering `columns`.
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
                placeholders += '$' + std::to_string(i + 2);
            }
            const std::string sql =
                "SELECT 1 FROM pg_index ix "
                "JOIN pg_class c ON c.oid = ix.indrelid "
                "JOIN pg_namespace n ON n.oid = c.relnamespace "
                "WHERE n.nspname = 'public' AND c.relname = $1 "
                "AND ix.indisunique AND ix.indpred IS NULL "
                "AND ix.indnkeyatts = " +
                std::to_string(columns.size()) +
                " AND NOT EXISTS ("
                "  SELECT a.attname FROM pg_attribute a "
                "  WHERE a.attrelid = c.oid AND a.attnum = ANY(ix.indkey::int2[]) "
                "  AND a.attname NOT IN (" +
                placeholders +
                ")) LIMIT 1;";

            auto stmt = Prepare(sql);
            stmt->Binder().BindText(1, tableName);
            for (size_t i = 0; i < columns.size(); ++i)
            {
                stmt->Binder().BindText(static_cast<int>(i + 2), columns[i]);
            }
            return stmt->Step() == StepResult::Row;
        }

        /// @brief Inspects foreign key constraints declared on `tableName` via pg_constraint.
        [[nodiscard]] std::vector<ForeignKeyInfo> InspectForeignKeys(std::string_view tableName) const
        {
            EnsureOpen("InspectForeignKeys");
            const std::string sql =
                "SELECT con.conname, refc.relname, con.confdeltype::text, con.confupdtype::text, "
                "       ca.attname, ra.attname "
                "FROM pg_constraint con "
                "JOIN pg_class c ON c.oid = con.conrelid "
                "JOIN pg_namespace n ON n.oid = c.relnamespace "
                "JOIN pg_class refc ON refc.oid = con.confrelid "
                "JOIN LATERAL unnest(con.conkey, con.confkey) WITH ORDINALITY AS k(col_attnum, ref_attnum, ord) ON TRUE "
                "JOIN pg_attribute ca ON ca.attrelid = con.conrelid AND ca.attnum = k.col_attnum "
                "JOIN pg_attribute ra ON ra.attrelid = con.confrelid AND ra.attnum = k.ref_attnum "
                "WHERE con.contype = 'f' AND n.nspname = current_schema() AND c.relname = $1 "
                "ORDER BY con.conname, k.ord;";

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

        /// @brief Returns the raw libpq PGconn handle.
        [[nodiscard]] PGconn *RawHandle() const noexcept { return conn_; }
        /// @brief Returns the PostgreSQL connection URI used to open this driver.
        [[nodiscard]] const std::string &Uri() const noexcept { return uri_; }

    private:
        void EnsureOpen(std::string_view sql) const
        {
            if (!IsOpen())
            {
                throw DatabaseError(ErrorCategory::Misuse, 0, 0,
                                    "PostgreSQL connection is closed", std::string(sql));
            }
        }

        void Connect(const std::string &uri)
        {
            conn_ = PQconnectdb(uri.c_str());
            if (!conn_ || PQstatus(conn_) != CONNECTION_OK)
            {
                const std::string msg = conn_ ? PQerrorMessage(conn_) : "PQconnectdb returned null";
                Close();
                throw DatabaseError(ErrorCategory::ConnectionFailed, 0, 0, msg);
            }
        }

        void ApplySessionSettings(const std::string &appName,
                                  std::optional<int> statementTimeoutMs,
                                  const std::string &searchPath,
                                  bool readOnlySession)
        {
            try
            {
                if (!appName.empty())
                {
                    ExecuteRaw("SET application_name = " + detail::QuotePostgresLiteral(appName) + ";");
                }
                if (statementTimeoutMs)
                {
                    if (*statementTimeoutMs < 0)
                    {
                        throw std::invalid_argument("statementTimeoutMs must be non-negative");
                    }
                    ExecuteRaw("SET statement_timeout = " + std::to_string(*statementTimeoutMs) + ";");
                }
                if (!searchPath.empty())
                {
                    ExecuteRaw("SET search_path TO " + searchPath + ";");
                }
                if (readOnlySession)
                {
                    ExecuteRaw("SET SESSION CHARACTERISTICS AS TRANSACTION READ ONLY;");
                }
            }
            catch (...)
            {
                Close();
                throw;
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
                    std::cerr << "[TESSERA POSTGRES] " << msg << '\n';
                }
            }
            catch (...)
            {
            }
        }

        PGconn *conn_ = nullptr;
        std::string uri_;
        std::function<void(std::string_view)> logger_;
        bool readOnly_ = false;
        mutable std::atomic<uint64_t> stmtCounter_{0};
        mutable int64_t affectedRows_ = 0;
        int64_t lastInsertRowId_ = 0;
    };

    static_assert(DatabaseDriverConcept<PostgresDriver>);
} // namespace tessera
