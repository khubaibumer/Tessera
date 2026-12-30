// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file mock_driver.hpp
/// @brief In-memory SQL/binding recording driver for testing multi-dialect ORM behavior without a live server.

#include "../core/error.hpp"
#include "../core/options.hpp"
#include "../core/wire_concepts.hpp"
#include "../dialect/dialect_concepts.hpp"
#include "../dialect/sqlite_dialect.hpp"
#include "driver_concepts.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tessera
{
    /// @brief Dynamic wire cell stored by MockDriver for bound parameters and scripted result rows.
    struct MockValue
    {
        /// @brief Active wire storage kind stored in this cell.
        WireValueKind kind = WireValueKind::Null;
        /// @brief Boolean payload when kind == WireValueKind::Boolean.
        bool boolVal = false;
        /// @brief Integer payload when kind == WireValueKind::Integer.
        int64_t intVal = 0;
        /// @brief Floating-point payload when kind == WireValueKind::Real.
        double doubleVal = 0.0;
        /// @brief Text payload when kind == WireValueKind::Text.
        std::string textVal;
        /// @brief Binary payload when kind == WireValueKind::Blob.
        std::vector<std::byte> blobVal;

        /// @brief Creates a SQL NULL MockValue.
        static MockValue Null() { return {}; }

        /// @brief Creates a boolean MockValue.
        static MockValue Bool(bool v)
        {
            MockValue m;
            m.kind = WireValueKind::Boolean;
            m.boolVal = v;
            return m;
        }

        /// @brief Creates a 64-bit integer MockValue.
        static MockValue Int(int64_t v)
        {
            MockValue m;
            m.kind = WireValueKind::Integer;
            m.intVal = v;
            return m;
        }

        /// @brief Creates a floating-point MockValue.
        static MockValue Real(double v)
        {
            MockValue m;
            m.kind = WireValueKind::Real;
            m.doubleVal = v;
            return m;
        }

        /// @brief Creates a UTF-8 text MockValue.
        static MockValue Text(std::string v)
        {
            MockValue m;
            m.kind = WireValueKind::Text;
            m.textVal = std::move(v);
            return m;
        }

        /// @brief Creates a raw binary BLOB MockValue.
        static MockValue Blob(std::vector<std::byte> v)
        {
            MockValue m;
            m.kind = WireValueKind::Blob;
            m.blobVal = std::move(v);
            return m;
        }
    };

    /// @brief Recorded SQL execution and bound parameter snapshot captured by MockDriver.
    struct MockExecutionRecord
    {
        /// @brief SQL text executed by the ORM.
        std::string sql;
        /// @brief Parameters bound in 1-based slot order.
        std::vector<MockValue> boundParams;
    };

    /// @brief Writable connection options for MockDriver.
    struct MockOptions : CoreOptions
    {
    };

    /// @brief Read-only connection options for MockDriver.
    struct MockReadOnlyOptions : ReadOnlyCoreOptions
    {
    };

    /// @brief In-memory parameter binder recording bound values for MockStatement.
    class MockBinder
    {
    public:
        /// @brief Constructs a binder writing into `params`.
        explicit MockBinder(std::vector<MockValue> &params) noexcept
            : params_(params)
        {
        }

        /// @brief Records SQL NULL at 1-based `index`.
        void BindNull(int index) { Slot(index) = MockValue::Null(); }
        /// @brief Records a boolean value at 1-based `index`.
        void BindBool(int index, bool v) { Slot(index) = MockValue::Bool(v); }
        /// @brief Records an integer value at 1-based `index`.
        void BindInt64(int index, int64_t v) { Slot(index) = MockValue::Int(v); }
        /// @brief Records a floating-point value at 1-based `index`.
        void BindDouble(int index, double v) { Slot(index) = MockValue::Real(v); }

        /// @brief Records a text value at 1-based `index`.
        void BindText(int index, std::string_view v)
        {
            Slot(index) = MockValue::Text(std::string(v.data(), v.size()));
        }

        /// @brief Records a binary BLOB value at 1-based `index`.
        void BindBlob(int index, BlobView v)
        {
            Slot(index) = MockValue::Blob(std::vector<std::byte>(v.begin(), v.end()));
        }

    private:
        MockValue &Slot(int oneBased)
        {
            const auto idx = static_cast<size_t>(oneBased - 1);
            if (params_.size() <= idx)
            {
                params_.resize(idx + 1);
            }
            return params_[idx];
        }

        std::vector<MockValue> &params_;
    };

    /// @brief In-memory row reader serving scripted MockValue rows.
    class MockReader
    {
    public:
        /// @brief Constructs a reader referencing the statement's current row pointer.
        explicit MockReader(const std::vector<MockValue> *&currentRow) noexcept
            : currentRow_(currentRow)
        {
        }

        /// @brief Returns true when column `col` is SQL NULL.
        [[nodiscard]] bool IsNull(int col) const
        {
            return At(col).kind == WireValueKind::Null;
        }

        /// @brief Returns the WireValueKind of column `col`.
        [[nodiscard]] WireValueKind ColumnKind(int col) const { return At(col).kind; }
        /// @brief Reads column `col` as a boolean.
        [[nodiscard]] bool GetBool(int col) const { return At(col).boolVal; }
        /// @brief Reads column `col` as a 64-bit integer.
        [[nodiscard]] int64_t GetInt64(int col) const { return At(col).intVal; }
        /// @brief Reads column `col` as a double.
        [[nodiscard]] double GetDouble(int col) const { return At(col).doubleVal; }

        /// @brief Reads column `col` as a string view.
        [[nodiscard]] std::string_view GetText(int col) const
        {
            const auto &s = At(col).textVal;
            return std::string_view(s.data(), s.size());
        }

        /// @brief Reads column `col` as a BlobView.
        [[nodiscard]] BlobView GetBlob(int col) const { return At(col).blobVal; }

    private:
        [[nodiscard]] const MockValue &At(int col) const
        {
            if (!currentRow_)
            {
                throw DatabaseError(ErrorCategory::Misuse, 0, 0, "No active row in MockReader");
            }
            return currentRow_->at(static_cast<size_t>(col));
        }

        const std::vector<MockValue> *&currentRow_;
    };

    static_assert(ParameterBinder<MockBinder>);
    static_assert(RowReader<MockReader>);

    /// @brief Shared mutable state recorded and inspected by MockDriver tests.
    struct MockDriverState
    {
        /// @brief Chronological log of all raw and prepared SQL executions.
        std::vector<MockExecutionRecord> history;
        /// @brief FIFO queue of scripted result sets consumed by subsequent statement executions.
        std::deque<std::vector<std::vector<MockValue>>> scriptedResultSets;
        /// @brief Simulated active transaction flag.
        bool inTransaction = false;
        /// @brief Simulated last inserted row ID.
        int64_t lastInsertRowId = 0;
        /// @brief Simulated affected row count.
        int64_t affectedRows = 0;
    };

    /// @brief Prepared statement test double satisfying PreparedStatementConcept.
    class MockStatement
    {
    public:
        /// @brief Parameter binder type for this statement.
        using binder_type = MockBinder;
        /// @brief Row reader type for this statement.
        using reader_type = MockReader;

        /// @brief Constructs a MockStatement bound to `state` for `sql`.
        MockStatement(MockDriverState &state, std::string sql)
            : state_(state)
            , sql_(std::move(sql))
            , binder_(params_)
            , reader_(currentRow_)
        {
        }

        /// @brief Returns the parameter binder.
        [[nodiscard]] binder_type &Binder() noexcept { return binder_; }
        /// @brief Returns the row reader for the current scripted row.
        [[nodiscard]] const reader_type &Reader() const noexcept { return reader_; }

        /// @brief Records execution on first call and yields scripted rows until exhausted.
        [[nodiscard]] StepResult Step()
        {
            if (!executed_)
            {
                executed_ = true;
                state_.history.push_back(MockExecutionRecord{sql_, params_});
                if (!state_.scriptedResultSets.empty())
                {
                    rows_ = std::move(state_.scriptedResultSets.front());
                    state_.scriptedResultSets.pop_front();
                }
                rowCursor_ = 0;
            }
            if (rowCursor_ < rows_.size())
            {
                currentRow_ = &rows_[rowCursor_++];
                return StepResult::Row;
            }
            currentRow_ = nullptr;
            return StepResult::Done;
        }

        /// @brief Resets statement execution state and clears bound parameters.
        void Reset()
        {
            executed_ = false;
            rowCursor_ = 0;
            currentRow_ = nullptr;
            rows_.clear();
            params_.clear();
        }

    private:
        MockDriverState &state_;
        std::string sql_;
        std::vector<MockValue> params_;
        std::vector<std::vector<MockValue>> rows_;
        size_t rowCursor_ = 0;
        bool executed_ = false;
        const std::vector<MockValue> *currentRow_ = nullptr;
        MockBinder binder_;
        MockReader reader_;
    };

    static_assert(PreparedStatementConcept<MockStatement>);

    /// @brief Dialect-parameterized mock driver proving ORM engine independence.
    template <SqlDialect Dialect = SqliteDialect>
    class MockDriver
    {
    public:
        /// @brief SQL dialect policy exercised by this mock driver.
        using dialect_type = Dialect;
        /// @brief Writable connection options type.
        using options_type = MockOptions;
        /// @brief Read-only connection options type.
        using read_only_options_type = MockReadOnlyOptions;
        /// @brief Prepared statement handle type.
        using statement_type = MockStatement;

        /// @brief True to exercise connection locking behavior in tests.
        static constexpr bool kRequiresConnectionLock = true;
        /// @brief True so temporary-table SQL paths can be tested.
        static constexpr bool kSupportsTempTables = true;
        /// @brief False because MockDriver does not maintain a live catalog.
        static constexpr bool kSupportsSchemaInspection = false;

        /// @brief Opens the mock driver in writable mode.
        void Open(const std::string &uri, const MockOptions &)
        {
            uri_ = uri;
            open_ = true;
            readOnly_ = false;
        }

        /// @brief Opens the mock driver in read-only mode.
        void OpenReadOnly(const std::string &uri, const MockReadOnlyOptions &)
        {
            uri_ = uri;
            open_ = true;
            readOnly_ = true;
        }

        /// @brief Closes the mock driver.
        void Close() noexcept { open_ = false; }

        /// @brief Reports whether the mock driver is currently open.
        [[nodiscard]] bool IsOpen() const noexcept { return open_; }
        /// @brief Reports whether the mock driver was opened read-only.
        [[nodiscard]] bool IsReadOnly() const noexcept { return readOnly_; }
        /// @brief Reports whether a simulated transaction is currently active.
        [[nodiscard]] bool InTransaction() const noexcept { return state_.inTransaction; }

        /// @brief Records raw SQL execution and tracks simulated transaction state.
        void ExecuteRaw(std::string_view sql)
        {
            if (!open_)
            {
                throw DatabaseError(ErrorCategory::Misuse, 0, 0, "MockDriver is closed", std::string(sql));
            }
            state_.history.push_back(MockExecutionRecord{std::string(sql), {}});
            if (sql.starts_with("BEGIN") || sql.starts_with("START TRANSACTION"))
            {
                state_.inTransaction = true;
            }
            else if (sql.starts_with("COMMIT") || sql.starts_with("ROLLBACK TRANSACTION") || sql == "ROLLBACK;")
            {
                state_.inTransaction = false;
            }
        }

        /// @brief Creates a MockStatement recording future execution for `sql`.
        [[nodiscard]] std::unique_ptr<MockStatement> Prepare(std::string_view sql) const
        {
            if (!open_)
            {
                throw DatabaseError(ErrorCategory::Misuse, 0, 0, "MockDriver is closed", std::string(sql));
            }
            return std::make_unique<MockStatement>(state_, std::string(sql));
        }

        /// @brief Returns the configured simulated LastInsertRowId.
        [[nodiscard]] int64_t LastInsertRowId() const noexcept { return state_.lastInsertRowId; }
        /// @brief Returns the configured simulated AffectedRows count.
        [[nodiscard]] int64_t AffectedRows() const noexcept { return state_.affectedRows; }

        /// @brief Always returns true in MockDriver.
        [[nodiscard]] bool TableExists(std::string_view) const { return true; }

        /// @brief Returns an empty column list (schema inspection disabled on MockDriver).
        [[nodiscard]] std::vector<ColumnInfo> InspectTableColumns(std::string_view, bool) const { return {}; }

        /// @brief Always returns true in MockDriver.
        [[nodiscard]] bool HasUniqueConstraintOn(std::string_view, const std::vector<std::string> &, bool) const
        {
            return true;
        }

        /// @brief Returns an empty foreign-key list (schema inspection disabled on MockDriver).
        [[nodiscard]] std::vector<ForeignKeyInfo> InspectForeignKeys(std::string_view) const { return {}; }

        /// @brief Returns the chronological list of recorded SQL executions.
        [[nodiscard]] const std::vector<MockExecutionRecord> &History() const noexcept { return state_.history; }
        /// @brief Clears recorded SQL execution history.
        void ClearHistory() { state_.history.clear(); }

        /// @brief Enqueues a scripted result set to be returned by the next prepared statement execution.
        void EnqueueRows(std::vector<std::vector<MockValue>> rows)
        {
            state_.scriptedResultSets.push_back(std::move(rows));
        }

        /// @brief Sets the simulated LastInsertRowId returned by the driver.
        void SetLastInsertRowId(int64_t id) noexcept { state_.lastInsertRowId = id; }
        /// @brief Sets the simulated AffectedRows returned by the driver.
        void SetAffectedRows(int64_t rows) noexcept { state_.affectedRows = rows; }

    private:
        mutable MockDriverState state_;
        std::string uri_;
        bool open_ = false;
        bool readOnly_ = false;
    };

    static_assert(DatabaseDriverConcept<MockDriver<SqliteDialect>>);
} // namespace tessera
