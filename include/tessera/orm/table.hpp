// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file table.hpp
/// @brief Zero-overhead, dialect-aware Table<T, Driver> CRUD, lookup, and Upsert interface.

#include "core/metadata.hpp"
#include "dialect/sql_builder.hpp"
#include "query/expression.hpp"
#include "query/join_builder.hpp"
#include "query/query_builder.hpp"
#include "schema/schema_generator.hpp"
#include "schema/shared_sequence.hpp"
#include "orm/database.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace tessera
{
    /// @brief Explicit conflict target for UPSERT operations.
    template <typename Class, typename... MemberTypes>
    struct ConflictTarget
    {
        /// @brief Tuple of member pointers identifying the unique conflict key columns.
        std::tuple<MemberTypes Class::*...> members;
    };

    /// @brief Builds an explicit UPSERT conflict target from one or more mapped member pointers.
    template <typename Class, typename... MemberTypes>
    constexpr auto OnConflict(MemberTypes Class::*...members)
    {
        return ConflictTarget<Class, MemberTypes...>{std::make_tuple(members...)};
    }

    /// @brief Type-safe CRUD and query handle for a mapped table on Database<Driver>.
    template <MappedTable T, DatabaseDriverConcept Driver>
    class Table
    {
    public:
        /// @brief Mapped C++ row type.
        using row_type = T;
        /// @brief Concrete storage driver policy type.
        using driver_type = Driver;
        /// @brief SQL dialect policy associated with Driver.
        using dialect_type = typename Driver::dialect_type;

        /// @brief Constructs a table handle bound to db's main or temp schema.
        explicit Table(Database<Driver> &db, bool isTemp = false) noexcept
            : db_(db)
            , isTemp_(isTemp)
        {
        }

        /// @brief Returns a reference to the owning Database.
        [[nodiscard]] Database<Driver> &DatabaseRef() const noexcept { return db_; }
        /// @brief Returns true when this handle targets the temporary table schema.
        [[nodiscard]] bool IsTemp() const noexcept { return isTemp_; }

        // ---------------------------------------------------------------------
        // Asynchronous Fire-and-Forget Writes
        // ---------------------------------------------------------------------

        /// @brief Enqueues a single row for asynchronous background insertion.
        void InsertAsync(T item)
        {
            db_.template InsertAsync<T>(std::move(item), isTemp_);
        }

        /// @brief Enqueues a batch of rows for asynchronous background insertion.
        void InsertAsync(std::vector<T> items)
        {
            db_.template InsertAsync<T>(std::move(items), isTemp_);
        }

        /// @brief Blocks until all queued asynchronous writes on the database have committed.
        void FlushAsync() const { db_.FlushAsync(); }
        /// @brief Returns the count of pending asynchronous write tasks.
        [[nodiscard]] size_t PendingAsyncCount() const { return db_.PendingAsyncCount(); }

        // ---------------------------------------------------------------------
        // Insert (Stage / Write)
        // ---------------------------------------------------------------------

        /// @brief Inserts a row without starting a transaction.
        int64_t Stage(const T &item)
        {
            int64_t generatedKey = 0;
            return StageWithSharedSequence(item, generatedKey);
        }

        /// @brief Inserts a row without starting a transaction and writes back its generated key.
        int64_t Stage(T &item)
        {
            int64_t generatedKey = 0;
            const int64_t rowid = StageWithSharedSequence(item, generatedKey);
            if constexpr (has_shared_sequence_v<T>)
            {
                if (generatedKey != 0)
                {
                    item.*(detail::SharedSequenceMember<T>()) =
                        static_cast<detail::shared_sequence_value_t<T>>(generatedKey);
                }
            }
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                using FieldType = typename std::decay_t<decltype(field)>::value_type;
                if constexpr (std::is_integral_v<FieldType> && !std::is_same_v<FieldType, bool>)
                {
                    if ((field.flags & AUTOINCREMENT) != 0 && item.*(field.member_ptr) == 0)
                    {
                        item.*(field.member_ptr) = static_cast<FieldType>(rowid);
                    }
                }
            });
            return rowid;
        }

        /// @brief Stages multiple rows in order without starting a transaction.
        void Stage(const std::vector<T> &items)
        {
            for (const auto &item : items)
            {
                (void)Stage(item);
            }
        }

        /// @brief Inserts a row inside an immediate transaction.
        int64_t Write(const T &item)
        {
            Transaction<Driver> tx(db_);
            const int64_t rowid = Stage(item);
            tx.Commit();
            return rowid;
        }

        /// @brief Inserts a row inside an immediate transaction and writes back its generated key.
        int64_t Write(T &item)
        {
            Transaction<Driver> tx(db_);
            const int64_t rowid = Stage(item);
            tx.Commit();
            return rowid;
        }

        /// @brief Inserts multiple rows atomically in a single transaction.
        void Write(const std::vector<T> &items)
        {
            Transaction<Driver> tx(db_);
            Stage(items);
            tx.Commit();
        }

        // ---------------------------------------------------------------------
        // Upsert (StageUpsert / Upsert)
        // ---------------------------------------------------------------------

        /// @brief Stages an UPSERT using the table's primary key without starting a transaction.
        bool StageUpsert(const T &item)
        {
            return StageUpsertWithColumns(item, PrimaryKeyColumns());
        }

        /// @brief Stages a shared-sequence UPSERT on the primary key and writes back the persisted key.
        bool StageUpsert(T &item) requires(has_shared_sequence_v<T>)
        {
            return StageUpsertWithColumns(item, PrimaryKeyColumns());
        }

        /// @brief Stages an UPSERT against an explicit UNIQUE conflict target without starting a transaction.
        template <typename... MemberTypes>
        bool StageUpsert(const T &item, const ConflictTarget<T, MemberTypes...> &target)
        {
            return StageUpsertWithColumns(item, ResolveConflictColumns(target));
        }

        /// @brief Stages a shared-sequence UPSERT against an explicit conflict target and writes back the persisted key.
        template <typename... MemberTypes>
        bool StageUpsert(T &item, const ConflictTarget<T, MemberTypes...> &target) requires(has_shared_sequence_v<T>)
        {
            return StageUpsertWithColumns(item, ResolveConflictColumns(target));
        }

        /// @brief Stages a batch of primary-key UPSERTs without starting a transaction.
        bool StageUpsert(const std::vector<T> &items)
        {
            return StageUpsertBatch(items, PrimaryKeyColumns());
        }

        /// @brief Stages a mutable batch of shared-sequence UPSERTs and writes back every persisted key.
        bool StageUpsert(std::vector<T> &items) requires(has_shared_sequence_v<T>)
        {
            return StageUpsertBatch(items, PrimaryKeyColumns());
        }

        /// @brief Stages a batch of UPSERTs against an explicit conflict target without starting a transaction.
        template <typename... MemberTypes>
        bool StageUpsert(const std::vector<T> &items, const ConflictTarget<T, MemberTypes...> &target)
        {
            return StageUpsertBatch(items, ResolveConflictColumns(target));
        }

        /// @brief Stages a mutable batch of shared-sequence UPSERTs against an explicit conflict target.
        template <typename... MemberTypes>
        bool StageUpsert(std::vector<T> &items, const ConflictTarget<T, MemberTypes...> &target)
            requires(has_shared_sequence_v<T>)
        {
            return StageUpsertBatch(items, ResolveConflictColumns(target));
        }

        /// @brief Executes a primary-key UPSERT inside an immediate transaction.
        bool Upsert(const T &item)
        {
            Transaction<Driver> tx(db_);
            const bool changed = StageUpsert(item);
            tx.Commit();
            return changed;
        }

        /// @brief Executes a shared-sequence primary-key UPSERT in a transaction and writes back the persisted key.
        bool Upsert(T &item) requires(has_shared_sequence_v<T>)
        {
            Transaction<Driver> tx(db_);
            const bool changed = StageUpsert(item);
            tx.Commit();
            return changed;
        }

        /// @brief Executes an UPSERT against an explicit UNIQUE conflict target in an immediate transaction.
        template <typename... MemberTypes>
        bool Upsert(const T &item, const ConflictTarget<T, MemberTypes...> &target)
        {
            Transaction<Driver> tx(db_);
            const bool changed = StageUpsert(item, target);
            tx.Commit();
            return changed;
        }

        /// @brief Executes a shared-sequence UPSERT against an explicit conflict target and writes back the persisted key.
        template <typename... MemberTypes>
        bool Upsert(T &item, const ConflictTarget<T, MemberTypes...> &target) requires(has_shared_sequence_v<T>)
        {
            Transaction<Driver> tx(db_);
            const bool changed = StageUpsert(item, target);
            tx.Commit();
            return changed;
        }

        /// @brief Executes a batch of primary-key UPSERTs atomically in one transaction.
        bool Upsert(const std::vector<T> &items)
        {
            Transaction<Driver> tx(db_);
            const bool changed = StageUpsert(items);
            tx.Commit();
            return changed;
        }

        /// @brief Executes a mutable batch of shared-sequence UPSERTs atomically and writes back persisted keys.
        bool Upsert(std::vector<T> &items) requires(has_shared_sequence_v<T>)
        {
            Transaction<Driver> tx(db_);
            const bool changed = StageUpsert(items);
            tx.Commit();
            return changed;
        }

        /// @brief Executes a batch of UPSERTs against an explicit conflict target atomically in one transaction.
        template <typename... MemberTypes>
        bool Upsert(const std::vector<T> &items, const ConflictTarget<T, MemberTypes...> &target)
        {
            Transaction<Driver> tx(db_);
            const bool changed = StageUpsert(items, target);
            tx.Commit();
            return changed;
        }

        /// @brief Executes a mutable batch of shared-sequence UPSERTs against an explicit conflict target.
        template <typename... MemberTypes>
        bool Upsert(std::vector<T> &items, const ConflictTarget<T, MemberTypes...> &target)
            requires(has_shared_sequence_v<T>)
        {
            Transaction<Driver> tx(db_);
            const bool changed = StageUpsert(items, target);
            tx.Commit();
            return changed;
        }

        // ---------------------------------------------------------------------
        // Update / Remove / Delete / Clear
        // ---------------------------------------------------------------------

        /// @brief Updates all non-primary-key columns of the row matching item's primary key.
        bool Update(const T &item)
        {
            auto lock = db_.LockWrite();
            const std::string &sql = GetUpdateSql(isTemp_);
            if (sql.empty())
            {
                return false;
            }

            auto stmt = db_.AcquireStatement(sql);
            auto &binder = stmt.Binder();
            int index = 1;

            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if ((field.flags & (PRIMARY_KEY | AUTOINCREMENT)) == 0)
                {
                    detail::BindField(field, binder, index++, item.*(field.member_ptr));
                }
            });
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if ((field.flags & (PRIMARY_KEY | AUTOINCREMENT)) != 0)
                {
                    detail::BindField(field, binder, index++, item.*(field.member_ptr));
                }
            });

            (void)stmt.Step();
            return db_.AffectedRows() != 0;
        }

        /// @brief Deletes the row matching item's primary key.
        bool Remove(const T &item)
        {
            auto lock = db_.LockWrite();
            const std::string &sql = GetRemoveSql(isTemp_);
            auto stmt = db_.AcquireStatement(sql);
            auto &binder = stmt.Binder();

            int index = 1;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if ((field.flags & (PRIMARY_KEY | AUTOINCREMENT)) != 0)
                {
                    detail::BindField(field, binder, index++, item.*(field.member_ptr));
                }
            });

            (void)stmt.Step();
            return db_.AffectedRows() != 0;
        }

        /// @brief Alias for Remove(item).
        bool Delete(const T &item) { return Remove(item); }

        /// @brief Deletes all rows in the table.
        int64_t Clear()
        {
            auto lock = db_.LockWrite();
            const std::string &sql = GetClearSql(isTemp_);
            auto stmt = db_.AcquireStatement(sql);
            (void)stmt.Step();
            return db_.AffectedRows();
        }

        // ---------------------------------------------------------------------
        // Point Lookups & Whole-Table Reads
        // ---------------------------------------------------------------------

        /// @brief Looks up a single row by its single primary key value.
        template <typename KeyType>
        [[nodiscard]] std::optional<T> FindById(const KeyType &id)
        {
            static_assert(detail::PrimaryKeyCount<T>() == 1, "FindById requires exactly one primary key column");
            return FindByKey(id);
        }

        /// @brief Looks up a single row by single or composite primary key values in declaration order.
        template <typename... Keys>
        [[nodiscard]] std::optional<T> FindByKey(const Keys &...keys)
        {
            static_assert(sizeof...(Keys) == detail::PrimaryKeyCount<T>(),
                          "FindByKey argument count must match primary key column count");

            auto lock = db_.LockRead();
            const std::string &sql = GetFindByKeySql(isTemp_);
            auto stmt = db_.AcquireStatement(sql);
            auto &binder = stmt.Binder();

            BindKeys(binder, keys...);

            if (stmt.Step() != StepResult::Row)
            {
                return std::nullopt;
            }
            return ExtractRow(stmt.Reader());
        }

        /// @brief Materializes and returns all rows in the table.
        [[nodiscard]] std::vector<T> All()
        {
            auto lock = db_.LockRead();
            const std::string &sql = GetSelectAllSql(isTemp_);
            auto stmt = db_.AcquireStatement(sql);
            std::vector<T> rows;
            while (stmt.Step() == StepResult::Row)
            {
                rows.push_back(ExtractRow(stmt.Reader()));
            }
            return rows;
        }

        /// @brief Returns the first row in the table, or std::nullopt when empty.
        [[nodiscard]] std::optional<T> First()
        {
            auto lock = db_.LockRead();
            const std::string &sql = GetSelectFirstSql(isTemp_);
            auto stmt = db_.AcquireStatement(sql);
            if (stmt.Step() != StepResult::Row)
            {
                return std::nullopt;
            }
            return ExtractRow(stmt.Reader());
        }

        /// @brief Returns the total number of rows in the table.
        [[nodiscard]] int64_t Count()
        {
            auto lock = db_.LockRead();
            const std::string &sql = GetCountAllSql(isTemp_);
            auto stmt = db_.AcquireStatement(sql);
            if (stmt.Step() != StepResult::Row)
            {
                throw DatabaseError(ErrorCategory::Unknown, 0, 0, "Expected scalar count result", sql);
            }
            return stmt.Reader().GetInt64(0);
        }

        // ---------------------------------------------------------------------
        // Fluent Query, Aggregate, Projection, Join & WhereInTemp Surface
        // ---------------------------------------------------------------------

        /// @brief Starts a filtered query with the supplied predicate expression.
        template <typename Expr>
        [[nodiscard]] auto Where(Expr expr)
        {
            return detail::QueryBuilder<T, Expr, Driver>(db_, std::move(expr), isTemp_);
        }

        /// @brief Builds a ColumnExpr bound to T (including inherited base-class members).
        template <typename Class, typename MemberType>
        [[nodiscard]] constexpr auto Column(MemberType Class::*member) const noexcept
        {
            static_assert(std::is_same_v<Class, T> || std::is_base_of_v<Class, T>,
                          "Column member must belong to the table type or one of its bases");
            return ColumnExpr<T, MemberType>(static_cast<MemberType T::*>(member));
        }

        /// @brief Shorthand alias for Column(member).
        template <typename Class, typename MemberType>
        [[nodiscard]] constexpr auto Col(MemberType Class::*member) const noexcept
        {
            return Column(member);
        }

        /// @brief Creates a filtered UPDATE SetExpr bound to T (including inherited members).
        template <typename Class, typename MemberType, typename Value>
        [[nodiscard]] auto Set(MemberType Class::*member, Value &&value) const
        {
            return tessera::Set(Column(member), std::forward<Value>(value));
        }

        /// @brief Starts an ordered query sorted by the given column.
        template <typename Class, typename MemberType>
        [[nodiscard]] auto OrderBy(MemberType Class::*member, SortOrder direction = SortOrder::Ascending)
        {
            return detail::QueryBuilder<T, EmptyExpr, Driver>(db_, EmptyExpr{}, isTemp_).OrderBy(member, direction);
        }

        /// @brief Starts an ordered query sorted by the given column using a boolean descending flag.
        template <typename Class, typename MemberType>
        [[nodiscard]] auto OrderBy(MemberType Class::*member, bool descending)
        {
            return OrderBy(member, descending ? SortOrder::Descending : SortOrder::Ascending);
        }

        /// @brief Starts a grouped query grouped by the given column.
        template <typename Class, typename MemberType>
        [[nodiscard]] auto GroupBy(MemberType Class::*member)
        {
            return detail::QueryBuilder<T, EmptyExpr, Driver>(db_, EmptyExpr{}, isTemp_).GroupBy(member);
        }

        /// @brief Starts a row-limited query.
        [[nodiscard]] auto Limit(size_t limit)
        {
            return detail::QueryBuilder<T, EmptyExpr, Driver>(db_, EmptyExpr{}, isTemp_).Limit(limit);
        }

        /// @brief Starts an offset query skipping the first `offset` rows.
        [[nodiscard]] auto Offset(size_t offset)
        {
            return detail::QueryBuilder<T, EmptyExpr, Driver>(db_, EmptyExpr{}, isTemp_).Offset(offset);
        }

        /// @brief Starts a column or aggregate SELECT projection over all rows.
        template <typename... Selected>
        [[nodiscard]] auto Select(Selected... selected)
        {
            return detail::QueryBuilder<T, EmptyExpr, Driver>(db_, EmptyExpr{}, isTemp_).Select(selected...);
        }

        /// @brief Counts non-NULL values of a specific column across the table.
        template <typename Class, typename MemberType>
        [[nodiscard]] std::optional<int64_t> Count(MemberType Class::*member)
        {
            return detail::QueryBuilder<T, EmptyExpr, Driver>(db_, EmptyExpr{}, isTemp_).Count(member);
        }

        /// @brief Counts distinct non-NULL values of a specific column across the table.
        template <typename Class, typename MemberType>
        [[nodiscard]] std::optional<int64_t> CountDistinct(MemberType Class::*member)
        {
            return detail::QueryBuilder<T, EmptyExpr, Driver>(db_, EmptyExpr{}, isTemp_).CountDistinct(member);
        }

        /// @brief Computes the SUM of a numeric column across the table.
        template <typename Class, typename MemberType>
        [[nodiscard]] auto Sum(MemberType Class::*member)
        {
            return detail::QueryBuilder<T, EmptyExpr, Driver>(db_, EmptyExpr{}, isTemp_).Sum(member);
        }

        /// @brief Computes the AVG of a numeric column across the table.
        template <typename Class, typename MemberType>
        [[nodiscard]] std::optional<double> Avg(MemberType Class::*member)
        {
            return detail::QueryBuilder<T, EmptyExpr, Driver>(db_, EmptyExpr{}, isTemp_).Avg(member);
        }

        /// @brief Computes the MIN value of a column across the table.
        template <typename Class, typename MemberType>
        [[nodiscard]] auto Min(MemberType Class::*member)
        {
            return detail::QueryBuilder<T, EmptyExpr, Driver>(db_, EmptyExpr{}, isTemp_).Min(member);
        }

        /// @brief Computes the MAX value of a column across the table.
        template <typename Class, typename MemberType>
        [[nodiscard]] auto Max(MemberType Class::*member)
        {
            return detail::QueryBuilder<T, EmptyExpr, Driver>(db_, EmptyExpr{}, isTemp_).Max(member);
        }

        /// @brief Starts an INNER JOIN with mapped table T2 on key columns m1 and m2.
        template <MappedTable T2, typename M1, typename M2>
        [[nodiscard]] auto InnerJoin(M1 T::*m1, M2 T2::*m2)
        {
            return db_.template Join<T, T2>(m1, m2);
        }

        /// @brief Starts a LEFT JOIN with mapped table T2 on key columns m1 and m2.
        template <MappedTable T2, typename M1, typename M2>
        [[nodiscard]] auto LeftJoin(M1 T::*m1, M2 T2::*m2)
        {
            return db_.template LeftJoin<T, T2>(m1, m2);
        }

        /// @brief Starts an INNER JOIN with mapped table T2 inferring the ON clause from TESSERA_FOREIGN_KEY.
        template <MappedTable T2>
        [[nodiscard]] auto InnerJoin()
        {
            return db_.template Join<T, T2>();
        }

        /// @brief Starts a LEFT JOIN with mapped table T2 inferring the ON clause from TESSERA_FOREIGN_KEY.
        template <MappedTable T2>
        [[nodiscard]] auto LeftJoin()
        {
            return db_.template LeftJoin<T, T2>();
        }

        /// @brief Filters rows against a large set of keys via a connection-local temp table + INNER JOIN,
        ///        avoiding SQL parameter-count limits (e.g. SQLITE_MAX_VARIABLE_NUMBER).
        template <typename Class, typename MemberType, typename Value>
        [[nodiscard]] std::vector<T> WhereInTemp(const ColumnExpr<Class, MemberType> &column,
                                                 const std::vector<Value> &values)
        {
            static_assert(Driver::kSupportsTempTables, "Selected driver does not support temporary tables");
            static_assert(detail::expression_ownership_v<ColumnExpr<Class, MemberType>, T>,
                          "WhereInTemp column must belong to the queried table");

            if (values.empty())
            {
                return {};
            }

            static std::atomic<uint64_t> tempCounter{0};
            const std::string tempName = "_tessera_in_" + std::to_string(++tempCounter);

            std::string_view colSqlType;
            detail::VisitField<T>(column.member_ptr, [&](const auto &field)
            {
                SqlType logical = SqlType::Text;
                if constexpr (detail::has_field_codec_v<std::decay_t<decltype(field)>>)
                {
                    logical = detail::FieldSqlType(field);
                }
                else if constexpr (detail::BindableType<Value>)
                {
                    logical = detail::TypeBinding<std::decay_t<Value>>::sql_type;
                }
                else
                {
                    throw std::invalid_argument("WhereInTemp value type does not have a valid TypeBinding");
                }
                colSqlType = (logical == SqlType::Text) ? dialect_type::KeyedTextTypeName()
                                                        : dialect_type::TypeName(logical);
            });

            auto cleanupTemp = [&]() noexcept
            {
                try
                {
                    db_.ExecRaw(dialect_type::DropTableSql(tempName, true));
                }
                catch (...)
                {
                }
            };

            try
            {
                auto tx = db_.ThisTransaction();

                std::string createSql;
                dialect_type::AppendCreateTablePrefix(createSql, tempName, true);
                createSql += " (";
                dialect_type::AppendQuotedIdentifier(createSql, "val");
                createSql += ' ';
                createSql += colSqlType;
                createSql += " PRIMARY KEY);";
                db_.ExecRaw(createSql);

                SqlBuilder<dialect_type> ins;
                ins.Raw("INSERT INTO ")
                    .QualifiedTable(tempName, true)
                    .Raw(" (")
                    .Ident("val")
                    .Raw(") VALUES (")
                    .Param()
                    .Raw(')')
                    .UpsertConflict({"val"}, {})
                    .Raw(';');

                auto insertStmt = db_.AcquireStatement(ins.View());
                for (const auto &v : values)
                {
                    detail::BindMember<T>(column.member_ptr, insertStmt.Binder(), 1, v);
                    (void)insertStmt.Step();
                    insertStmt.Reset();
                }
                tx.Commit();
            }
            catch (...)
            {
                cleanupTemp();
                throw;
            }

            SqlBuilder<dialect_type> joinB;
            joinB.Raw("SELECT ");
            bool first = true;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if (!first)
                {
                    joinB.Raw(", ");
                }
                first = false;
                joinB.Ident(TableTraits<T>::name, "table").Raw('.').Ident(field.name);
            });
            joinB.Raw(" FROM ")
                .QualifiedTable(TableTraits<T>::name, isTemp_)
                .Raw(" INNER JOIN ")
                .QualifiedTable(tempName, true)
                .Raw(" ON ")
                .Ident(TableTraits<T>::name, "table")
                .Raw('.')
                .Ident(detail::RebindColumn<T>(column).ColumnName())
                .Raw(" = ")
                .Ident(tempName, "table")
                .Raw('.')
                .Ident("val")
                .Raw(';');

            std::vector<T> results;
            try
            {
                auto readLock = db_.LockRead();
                auto stmt = db_.AcquireStatement(joinB.View());
                while (stmt.Step() == StepResult::Row)
                {
                    results.push_back(ExtractRow(stmt.Reader()));
                }
            }
            catch (...)
            {
                cleanupTemp();
                throw;
            }

            cleanupTemp();
            return results;
        }

    private:
        template <RowReader Reader>
        static T ExtractRow(const Reader &reader)
        {
            T item{};
            int col = 0;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                item.*(field.member_ptr) = detail::ExtractField(field, reader, col++);
            });
            return item;
        }

        template <ParameterBinder Binder, typename... Keys>
        static void BindKeys(Binder &binder, const Keys &...keys)
        {
            const auto keyTuple = std::tie(keys...);
            int bindIdx = 1;
            size_t keyCursor = 0;

            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if ((field.flags & (PRIMARY_KEY | AUTOINCREMENT)) != 0)
                {
                    BindTupleElementAt(field, binder, bindIdx++, keyTuple, keyCursor++);
                }
            });
        }

        template <typename Field, ParameterBinder Binder, typename Tuple, size_t I = 0>
        static void BindTupleElementAt(const Field &field, Binder &binder, int bindIdx,
                                       const Tuple &tuple, size_t target)
        {
            if constexpr (I < std::tuple_size_v<Tuple>)
            {
                if (I == target)
                {
                    detail::BindField(field, binder, bindIdx, std::get<I>(tuple));
                    return;
                }
                BindTupleElementAt<Field, Binder, Tuple, I + 1>(field, binder, bindIdx, tuple, target);
            }
        }

        [[nodiscard]] static bool HasZeroAutoIncrementKey(const T &item) noexcept
        {
            bool zeroAutoInc = false;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                using FieldType = typename std::decay_t<decltype(field)>::value_type;
                if constexpr (std::is_integral_v<FieldType> && !std::is_same_v<FieldType, bool>)
                {
                    if ((field.flags & AUTOINCREMENT) != 0 && item.*(field.member_ptr) == 0)
                    {
                        zeroAutoInc = true;
                    }
                }
            });
            return zeroAutoInc;
        }

        template <typename Callable>
        auto WithSharedSequenceTransaction(Callable &&operation)
        {
            if constexpr (has_shared_sequence_v<T>)
            {
                if (!isTemp_)
                {
                    Transaction<Driver> tx(db_);
                    const auto result = operation();
                    tx.Commit();
                    return result;
                }
            }
            return operation();
        }

        int64_t ReserveSharedSequence([[maybe_unused]] const T &item)
        {
            if constexpr (has_shared_sequence_v<T>)
            {
                if (isTemp_)
                {
                    return 0;
                }
                const auto explicitKey = static_cast<int64_t>(item.*(detail::SharedSequenceMember<T>()));
                const char *seqName = SharedSequenceTraits<T>::name;
                int64_t generatedKey = 0;

                {
                    auto stmt = db_.AcquireStatement(detail::SharedSequenceValueSql<dialect_type>());
                    stmt.Binder().BindText(1, seqName);
                    if (stmt.Step() != StepResult::Row)
                    {
                        throw std::logic_error(std::string("Shared sequence '") + seqName +
                                               "' is not initialized; call Initialize<" + TableTraits<T>::name +
                                               ">() first");
                    }
                    if (explicitKey == 0)
                    {
                        using ValueT = detail::shared_sequence_value_t<T>;
                        const auto current = detail::TypeBinding<ValueT>::Extract(stmt.Reader(), 0);
                        if (current == std::numeric_limits<ValueT>::max())
                        {
                            throw std::overflow_error(std::string("Shared sequence '") + seqName +
                                                      "' exhausted the mapped primary key range");
                        }
                        generatedKey = static_cast<int64_t>(current) + 1;
                    }
                }

                auto adv = db_.AcquireStatement(detail::SharedSequenceAdvanceSql<dialect_type>());
                adv.Binder().BindInt64(1, explicitKey == 0 ? generatedKey : explicitKey);
                adv.Binder().BindText(2, seqName);
                (void)adv.Step();
                return generatedKey;
            }
            else
            {
                return 0;
            }
        }

        [[nodiscard]] std::optional<int64_t> FindUpsertSequenceKey(const T &item,
                                                                   const std::vector<std::string> &columns)
            requires(has_shared_sequence_v<T>)
        {
            if constexpr (Driver::kSupportsSchemaInspection)
            {
                if (!db_.Backend().HasUniqueConstraintOn(TableTraits<T>::name, columns, true))
                {
                    throw std::invalid_argument(
                        "Mutable shared-sequence upserts require BINARY-collated unique conflict indexes");
                }
            }

            const char *seqCol = Column(detail::SharedSequenceMember<T>()).ColumnName();
            SqlBuilder<dialect_type> b;
            b.Raw("SELECT ").Ident(seqCol).Raw(" FROM ").QualifiedTable(TableTraits<T>::name, isTemp_).Raw(" WHERE ");
            for (size_t i = 0; i < columns.size(); ++i)
            {
                if (i != 0)
                {
                    b.Raw(" AND ");
                }
                b.Ident(columns[i]).Raw(" = ").Param();
            }
            b.Pagination(size_t{1}, std::nullopt).Raw(';');

            auto stmt = db_.AcquireStatement(b.View());
            int index = 1;
            for (const auto &col : columns)
            {
                detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
                {
                    if (col == field.name)
                    {
                        detail::BindField(field, stmt.Binder(), index++, item.*(field.member_ptr));
                    }
                });
            }
            if (stmt.Step() != StepResult::Row)
            {
                return std::nullopt;
            }
            return detail::TypeBinding<detail::shared_sequence_value_t<T>>::Extract(stmt.Reader(), 0);
        }

        int64_t StageWithSharedSequence(const T &item, int64_t &generatedKey)
        {
            return WithSharedSequenceTransaction([&] { return StageInsertImpl(item, generatedKey); });
        }

        int64_t StageInsertImpl(const T &item, int64_t &generatedKey)
        {
            auto lock = db_.LockWrite();
            generatedKey = ReserveSharedSequence(item);

            if constexpr (!dialect_type::kAutoIncUsesNullBind)
            {
                if (generatedKey == 0 && HasZeroAutoIncrementKey(item))
                {
                    const std::string &sql = GetInsertAutoIncSql(isTemp_);
                    auto stmt = db_.AcquireStatement(sql);
                    auto &binder = stmt.Binder();
                    int index = 1;
                    detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
                    {
                        if ((field.flags & AUTOINCREMENT) == 0)
                        {
                            detail::BindField(field, binder, index++, item.*(field.member_ptr));
                        }
                    });
                    if (stmt.Step() == StepResult::Row)
                    {
                        return stmt.Reader().GetInt64(0);
                    }
                    return db_.LastInsertRowId();
                }
            }

            const std::string &sql = GetInsertSql(isTemp_);
            auto stmt = db_.AcquireStatement(sql);
            auto &binder = stmt.Binder();
            int index = 1;

            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                using FieldType = typename std::decay_t<decltype(field)>::value_type;
                if (generatedKey != 0 && detail::IsSharedSequenceField<T>(field))
                {
                    binder.BindInt64(index++, generatedKey);
                    return;
                }
                if constexpr (dialect_type::kAutoIncUsesNullBind &&
                              std::is_integral_v<FieldType> && !std::is_same_v<FieldType, bool>)
                {
                    if ((field.flags & AUTOINCREMENT) != 0 && item.*(field.member_ptr) == 0)
                    {
                        binder.BindNull(index++);
                        return;
                    }
                }
                detail::BindField(field, binder, index++, item.*(field.member_ptr));
            });

            (void)stmt.Step();
            return db_.LastInsertRowId();
        }

        template <typename Rows>
        bool StageUpsertBatch(Rows &items, const std::vector<std::string> &cols)
        {
            bool changed = false;
            for (auto &item : items)
            {
                changed = StageUpsertWithColumns(item, cols) || changed;
            }
            return changed;
        }

        template <typename Item>
        bool StageUpsertWithColumns(Item &item, const std::vector<std::string> &conflictColumns)
        {
            return WithSharedSequenceTransaction([&]
            {
                auto lock = db_.LockWrite();
                std::optional<int64_t> existingKey;
                if constexpr (has_shared_sequence_v<T> && !std::is_const_v<Item>)
                {
                    if (!isTemp_)
                    {
                        const std::string_view seqCol = Column(detail::SharedSequenceMember<T>()).ColumnName();
                        if (std::find(conflictColumns.begin(), conflictColumns.end(), seqCol) == conflictColumns.end())
                        {
                            existingKey = FindUpsertSequenceKey(item, conflictColumns);
                        }
                    }
                }

                const int64_t generatedKey = ReserveSharedSequence(item);
                const std::string sql = BuildUpsertSql(isTemp_, conflictColumns);
                auto stmt = db_.AcquireStatement(sql);
                auto &binder = stmt.Binder();

                int index = 1;
                detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
                {
                    using FieldType = typename std::decay_t<decltype(field)>::value_type;
                    if (generatedKey != 0 && detail::IsSharedSequenceField<T>(field))
                    {
                        binder.BindInt64(index++, generatedKey);
                        return;
                    }
                    if constexpr (dialect_type::kAutoIncUsesNullBind &&
                                  std::is_integral_v<FieldType> && !std::is_same_v<FieldType, bool>)
                    {
                        if ((field.flags & AUTOINCREMENT) != 0 && item.*(field.member_ptr) == 0)
                        {
                            binder.BindNull(index++);
                            return;
                        }
                    }
                    detail::BindField(field, binder, index++, item.*(field.member_ptr));
                });

                (void)stmt.Step();

                if constexpr (has_shared_sequence_v<T> && !std::is_const_v<Item>)
                {
                    if (!isTemp_)
                    {
                        const int64_t persistedKey = existingKey.value_or(
                            generatedKey != 0 ? generatedKey
                                              : static_cast<int64_t>(item.*(detail::SharedSequenceMember<T>())));
                        item.*(detail::SharedSequenceMember<T>()) =
                            static_cast<detail::shared_sequence_value_t<T>>(persistedKey);
                    }
                }
                return db_.AffectedRows() != 0;
            });
        }

        static std::vector<std::string> PrimaryKeyColumns()
        {
            std::vector<std::string> cols;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if ((field.flags & (PRIMARY_KEY | AUTOINCREMENT)) != 0)
                {
                    cols.emplace_back(field.name);
                }
            });
            if (cols.empty())
            {
                throw std::invalid_argument("Upsert requires a primary key or explicit OnConflict target");
            }
            return cols;
        }

        static std::string ColumnsSignature(const std::vector<std::string> &cols)
        {
            std::string sig;
            for (const auto &c : cols)
            {
                sig += std::to_string(c.size()) + ":" + c;
            }
            return sig;
        }

        static std::string ColumnsSetSignature(std::vector<std::string> cols)
        {
            std::sort(cols.begin(), cols.end());
            return ColumnsSignature(cols);
        }

        template <typename... MemberTypes>
        static std::vector<std::string> ResolveConflictColumns(const ConflictTarget<T, MemberTypes...> &target)
        {
            std::vector<std::string> cols;
            std::apply(
                [&](auto... member)
                {
                    auto add = [&](auto m)
                    {
                        detail::VisitField<T>(m, [&](const auto &field) { cols.emplace_back(field.name); });
                    };
                    (add(member), ...);
                },
                target.members);

            if (cols.empty())
            {
                throw std::invalid_argument("Conflict target requires at least one column");
            }

            const std::string requestedSet = ColumnsSetSignature(cols);

            if (cols.size() == 1)
            {
                bool found = false;
                detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
                {
                    if (((field.flags & (UNIQUE | PRIMARY_KEY | AUTOINCREMENT)) != 0) && cols.front() == field.name)
                    {
                        found = true;
                    }
                });
                if (found)
                {
                    return cols;
                }
            }

            std::vector<std::string> pkCols;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if ((field.flags & (PRIMARY_KEY | AUTOINCREMENT)) != 0)
                {
                    pkCols.emplace_back(field.name);
                }
            });
            if (!pkCols.empty() && ColumnsSetSignature(pkCols) == requestedSet)
            {
                return pkCols;
            }

            for (const auto &uniqueSet : detail::SchemaGenerator<T, dialect_type>::UniqueColumns())
            {
                if (ColumnsSetSignature(uniqueSet) == requestedSet)
                {
                    return uniqueSet;
                }
            }

            throw std::invalid_argument("Conflict target must match a declared UNIQUE constraint or primary key");
        }

        // ---------------------------------------------------------------------
        // Static Cached SQL Builders (zero per-call SQL assembly on hot paths)
        // ---------------------------------------------------------------------

        static void AppendPrimaryKeyWhere(SqlBuilder<dialect_type> &b, const char *errMsg)
        {
            bool first = true;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if ((field.flags & (PRIMARY_KEY | AUTOINCREMENT)) != 0)
                {
                    b.Raw(first ? " WHERE " : " AND ");
                    first = false;
                    b.Ident(field.name).Raw(" = ").Param();
                }
            });
            if (first)
            {
                throw std::invalid_argument(errMsg);
            }
        }

        static std::string BuildInsertSql(bool isTemp)
        {
            SqlBuilder<dialect_type> b;
            b.Raw("INSERT INTO ").QualifiedTable(TableTraits<T>::name, isTemp).Raw(" (");

            size_t count = 0;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if (count++ != 0)
                {
                    b.Raw(", ");
                }
                b.Ident(field.name);
            });

            b.Raw(") VALUES (");
            for (size_t i = 0; i < count; ++i)
            {
                if (i != 0)
                {
                    b.Raw(", ");
                }
                b.Param();
            }
            b.Raw(");");
            return std::move(b).Finish();
        }

        static std::string BuildInsertAutoIncSql(bool isTemp)
        {
            SqlBuilder<dialect_type> b;
            b.Raw("INSERT INTO ").QualifiedTable(TableTraits<T>::name, isTemp).Raw(" (");

            size_t count = 0;
            const char *autoIncCol = nullptr;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if ((field.flags & AUTOINCREMENT) != 0)
                {
                    autoIncCol = field.name;
                    return;
                }
                if (count++ != 0)
                {
                    b.Raw(", ");
                }
                b.Ident(field.name);
            });

            b.Raw(") VALUES (");
            for (size_t i = 0; i < count; ++i)
            {
                if (i != 0)
                {
                    b.Raw(", ");
                }
                b.Param();
            }
            b.Raw(')');
            if constexpr (dialect_type::kSupportsReturning)
            {
                if (autoIncCol)
                {
                    b.Raw(" RETURNING ").Ident(autoIncCol);
                }
            }
            b.Raw(';');
            return std::move(b).Finish();
        }

        static std::string BuildUpdateSql(bool isTemp)
        {
            SqlBuilder<dialect_type> b;
            b.Raw("UPDATE ").QualifiedTable(TableTraits<T>::name, isTemp).Raw(" SET ");

            bool first = true;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if ((field.flags & (PRIMARY_KEY | AUTOINCREMENT)) == 0)
                {
                    if (!first)
                    {
                        b.Raw(", ");
                    }
                    first = false;
                    b.Ident(field.name).Raw(" = ").Param();
                }
            });
            if (first)
            {
                return {};
            }
            AppendPrimaryKeyWhere(b, "Update requires a primary key");
            b.Raw(';');
            return std::move(b).Finish();
        }

        static std::string BuildRemoveSql(bool isTemp)
        {
            SqlBuilder<dialect_type> b;
            b.Raw("DELETE FROM ").QualifiedTable(TableTraits<T>::name, isTemp);
            AppendPrimaryKeyWhere(b, "Remove requires a primary key");
            b.Raw(';');
            return std::move(b).Finish();
        }

        static std::string BuildFindByKeySql(bool isTemp)
        {
            SqlBuilder<dialect_type> b;
            b.Raw("SELECT ");
            bool first = true;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if (!first)
                {
                    b.Raw(", ");
                }
                first = false;
                b.Ident(field.name);
            });
            b.Raw(" FROM ").QualifiedTable(TableTraits<T>::name, isTemp);
            AppendPrimaryKeyWhere(b, "FindByKey requires a primary key");
            b.Pagination(size_t{1}, std::nullopt).Raw(';');
            return std::move(b).Finish();
        }

        static std::string BuildSelectSimpleSql(bool isTemp, bool firstOnly)
        {
            SqlBuilder<dialect_type> b;
            b.Raw("SELECT ");
            bool first = true;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if (!first)
                {
                    b.Raw(", ");
                }
                first = false;
                b.Ident(field.name);
            });
            b.Raw(" FROM ").QualifiedTable(TableTraits<T>::name, isTemp);
            if (firstOnly)
            {
                b.Pagination(size_t{1}, std::nullopt);
            }
            b.Raw(';');
            return std::move(b).Finish();
        }

        static std::string BuildCountAllSql(bool isTemp)
        {
            SqlBuilder<dialect_type> b;
            b.Raw("SELECT COUNT(*) FROM ").QualifiedTable(TableTraits<T>::name, isTemp).Raw(';');
            return std::move(b).Finish();
        }

        static std::string BuildClearSql(bool isTemp)
        {
            SqlBuilder<dialect_type> b;
            b.Raw("DELETE FROM ").QualifiedTable(TableTraits<T>::name, isTemp).Raw(';');
            return std::move(b).Finish();
        }

        static std::string BuildUpsertSql(bool isTemp, const std::vector<std::string> &conflictColumns)
        {
            SqlBuilder<dialect_type> b;
            b.Raw("INSERT INTO ").QualifiedTable(TableTraits<T>::name, isTemp).Raw(" (");

            size_t count = 0;
            std::vector<std::string> updateCols;
            detail::ForEach(TableTraits<T>::fields, [&](const auto &field)
            {
                if (count++ != 0)
                {
                    b.Raw(", ");
                }
                b.Ident(field.name);

                const bool isConflict =
                    std::find(conflictColumns.begin(), conflictColumns.end(), field.name) != conflictColumns.end();
                if (!isConflict && (field.flags & (PRIMARY_KEY | AUTOINCREMENT)) == 0)
                {
                    updateCols.emplace_back(field.name);
                }
            });

            b.Raw(") VALUES (");
            for (size_t i = 0; i < count; ++i)
            {
                if (i != 0)
                {
                    b.Raw(", ");
                }
                b.Param();
            }
            b.Raw(')').UpsertConflict(conflictColumns, updateCols).Raw(';');
            return std::move(b).Finish();
        }

        static const std::string &GetInsertSql(bool isTemp)
        {
            static const std::string mainSql = BuildInsertSql(false);
            static const std::string tempSql = BuildInsertSql(true);
            return isTemp ? tempSql : mainSql;
        }

        static const std::string &GetInsertAutoIncSql(bool isTemp)
        {
            static const std::string mainSql = BuildInsertAutoIncSql(false);
            static const std::string tempSql = BuildInsertAutoIncSql(true);
            return isTemp ? tempSql : mainSql;
        }

        static const std::string &GetUpdateSql(bool isTemp)
        {
            static const std::string mainSql = BuildUpdateSql(false);
            static const std::string tempSql = BuildUpdateSql(true);
            return isTemp ? tempSql : mainSql;
        }

        static const std::string &GetRemoveSql(bool isTemp)
        {
            static const std::string mainSql = BuildRemoveSql(false);
            static const std::string tempSql = BuildRemoveSql(true);
            return isTemp ? tempSql : mainSql;
        }

        static const std::string &GetFindByKeySql(bool isTemp)
        {
            static const std::string mainSql = BuildFindByKeySql(false);
            static const std::string tempSql = BuildFindByKeySql(true);
            return isTemp ? tempSql : mainSql;
        }

        static const std::string &GetSelectAllSql(bool isTemp)
        {
            static const std::string mainSql = BuildSelectSimpleSql(false, false);
            static const std::string tempSql = BuildSelectSimpleSql(true, false);
            return isTemp ? tempSql : mainSql;
        }

        static const std::string &GetSelectFirstSql(bool isTemp)
        {
            static const std::string mainSql = BuildSelectSimpleSql(false, true);
            static const std::string tempSql = BuildSelectSimpleSql(true, true);
            return isTemp ? tempSql : mainSql;
        }

        static const std::string &GetCountAllSql(bool isTemp)
        {
            static const std::string mainSql = BuildCountAllSql(false);
            static const std::string tempSql = BuildCountAllSql(true);
            return isTemp ? tempSql : mainSql;
        }

        static const std::string &GetClearSql(bool isTemp)
        {
            static const std::string mainSql = BuildClearSql(false);
            static const std::string tempSql = BuildClearSql(true);
            return isTemp ? tempSql : mainSql;
        }

        Database<Driver> &db_;
        bool isTemp_ = false;
    };

    template <DatabaseDriverConcept Driver>
    template <MappedTable T>
    inline tessera::Table<T, Driver> Database<Driver>::Table()
    {
        return tessera::Table<T, Driver>(*this, false);
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable T>
    inline tessera::Table<T, Driver> Database<Driver>::TempTable()
    {
        static_assert(Driver::kSupportsTempTables, "Selected database driver does not support temporary tables");
        return tessera::Table<T, Driver>(*this, true);
    }
} // namespace tessera
