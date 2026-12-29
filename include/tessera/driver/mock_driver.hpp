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
        WireValueKind kind = WireValueKind::Null;
        bool boolVal = false;
        int64_t intVal = 0;
        double doubleVal = 0.0;
        std::string textVal;
        std::vector<std::byte> blobVal;

        static MockValue Null() { return {}; }

        static MockValue Bool(bool v)
        {
            MockValue m;
            m.kind = WireValueKind::Boolean;
            m.boolVal = v;
            return m;
        }

        static MockValue Int(int64_t v)
        {
            MockValue m;
            m.kind = WireValueKind::Integer;
            m.intVal = v;
            return m;
        }

        static MockValue Real(double v)
        {
            MockValue m;
            m.kind = WireValueKind::Real;
            m.doubleVal = v;
            return m;
        }

        static MockValue Text(std::string v)
        {
            MockValue m;
            m.kind = WireValueKind::Text;
            m.textVal = std::move(v);
            return m;
        }

        static MockValue Blob(std::vector<std::byte> v)
        {
            MockValue m;
            m.kind = WireValueKind::Blob;
            m.blobVal = std::move(v);
            return m;
        }
    };

    /// @brief Recorded execution event captured by MockDriver.
    struct MockExecutionRecord
    {
        std::string sql;
        std::vector<MockValue> boundParams;
    };

    struct MockOptions : CoreOptions
    {
    };

    struct MockReadOnlyOptions : ReadOnlyCoreOptions
    {
    };

    class MockBinder
    {
    public:
        explicit MockBinder(std::vector<MockValue> &params) noexcept
            : params_(params)
        {
        }

        void BindNull(int index) { Slot(index) = MockValue::Null(); }
        void BindBool(int index, bool v) { Slot(index) = MockValue::Bool(v); }
        void BindInt64(int index, int64_t v) { Slot(index) = MockValue::Int(v); }
        void BindDouble(int index, double v) { Slot(index) = MockValue::Real(v); }

        void BindText(int index, std::string_view v)
        {
            Slot(index) = MockValue::Text(std::string(v.data(), v.size()));
        }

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

    class MockReader
    {
    public:
        explicit MockReader(const std::vector<MockValue> *&currentRow) noexcept
            : currentRow_(currentRow)
        {
        }

        [[nodiscard]] bool IsNull(int col) const
        {
            return At(col).kind == WireValueKind::Null;
        }

        [[nodiscard]] WireValueKind ColumnKind(int col) const { return At(col).kind; }
        [[nodiscard]] bool GetBool(int col) const { return At(col).boolVal; }
        [[nodiscard]] int64_t GetInt64(int col) const { return At(col).intVal; }
        [[nodiscard]] double GetDouble(int col) const { return At(col).doubleVal; }

        [[nodiscard]] std::string_view GetText(int col) const
        {
            const auto &s = At(col).textVal;
            return std::string_view(s.data(), s.size());
        }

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

    struct MockDriverState
    {
        std::vector<MockExecutionRecord> history;
        std::deque<std::vector<std::vector<MockValue>>> scriptedResultSets;
        bool inTransaction = false;
        int64_t lastInsertRowId = 0;
        int64_t affectedRows = 0;
    };

    class MockStatement
    {
    public:
        using binder_type = MockBinder;
        using reader_type = MockReader;

        MockStatement(MockDriverState &state, std::string sql)
            : state_(state)
            , sql_(std::move(sql))
            , binder_(params_)
            , reader_(currentRow_)
        {
        }

        [[nodiscard]] binder_type &Binder() noexcept { return binder_; }
        [[nodiscard]] const reader_type &Reader() const noexcept { return reader_; }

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
        using dialect_type = Dialect;
        using options_type = MockOptions;
        using read_only_options_type = MockReadOnlyOptions;
        using statement_type = MockStatement;

        static constexpr bool kRequiresConnectionLock = true;
        static constexpr bool kSupportsTempTables = true;
        static constexpr bool kSupportsSchemaInspection = false;

        void Open(const std::string &uri, const MockOptions &)
        {
            uri_ = uri;
            open_ = true;
            readOnly_ = false;
        }

        void OpenReadOnly(const std::string &uri, const MockReadOnlyOptions &)
        {
            uri_ = uri;
            open_ = true;
            readOnly_ = true;
        }

        void Close() noexcept { open_ = false; }

        [[nodiscard]] bool IsOpen() const noexcept { return open_; }
        [[nodiscard]] bool IsReadOnly() const noexcept { return readOnly_; }
        [[nodiscard]] bool InTransaction() const noexcept { return state_.inTransaction; }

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

        [[nodiscard]] std::unique_ptr<MockStatement> Prepare(std::string_view sql) const
        {
            if (!open_)
            {
                throw DatabaseError(ErrorCategory::Misuse, 0, 0, "MockDriver is closed", std::string(sql));
            }
            return std::make_unique<MockStatement>(state_, std::string(sql));
        }

        [[nodiscard]] int64_t LastInsertRowId() const noexcept { return state_.lastInsertRowId; }
        [[nodiscard]] int64_t AffectedRows() const noexcept { return state_.affectedRows; }

        [[nodiscard]] bool TableExists(std::string_view) const { return true; }

        [[nodiscard]] std::vector<ColumnInfo> InspectTableColumns(std::string_view, bool) const { return {}; }

        [[nodiscard]] bool HasUniqueConstraintOn(std::string_view, const std::vector<std::string> &, bool) const
        {
            return true;
        }

        // Test inspection helpers
        [[nodiscard]] const std::vector<MockExecutionRecord> &History() const noexcept { return state_.history; }
        void ClearHistory() { state_.history.clear(); }

        void EnqueueRows(std::vector<std::vector<MockValue>> rows)
        {
            state_.scriptedResultSets.push_back(std::move(rows));
        }

        void SetLastInsertRowId(int64_t id) noexcept { state_.lastInsertRowId = id; }
        void SetAffectedRows(int64_t rows) noexcept { state_.affectedRows = rows; }

    private:
        mutable MockDriverState state_;
        std::string uri_;
        bool open_ = false;
        bool readOnly_ = false;
    };

    static_assert(DatabaseDriverConcept<MockDriver<SqliteDialect>>);
} // namespace tessera
