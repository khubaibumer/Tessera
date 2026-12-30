// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file read_only_database.hpp
/// @brief Compile-time + runtime enforced read-only facade over Database<Driver>.

#include "query/graph.hpp"
#include "query/join_builder.hpp"
#include "query/query_builder.hpp"
#include "query/relations.hpp"
#include "query/union_all_builder.hpp"
#include "orm/database.hpp"
#include "orm/table.hpp"

#include <string>
#include <utility>

namespace tessera
{
    /// @brief Read-only query facade. Write operations (Update, Delete) are absent at compile time.
    template <MappedTable T, typename WhereExpr, DatabaseDriverConcept Driver>
    class ReadOnlyQuery : private detail::QueryBuilder<T, WhereExpr, Driver>
    {
        using Base = detail::QueryBuilder<T, WhereExpr, Driver>;

    public:
        /// @brief Wraps an underlying QueryBuilder created by ReadOnlyTable.
        explicit ReadOnlyQuery(Base builder)
            : Base(std::move(builder))
        {
        }

        /// @brief Appends an ORDER BY clause on a mapped column.
        template <typename Class, typename MemberType>
        ReadOnlyQuery &OrderBy(MemberType Class::*member, SortOrder direction = SortOrder::Ascending)
        {
            Base::OrderBy(member, direction);
            return *this;
        }

        /// @brief Appends an ORDER BY clause on a ColumnExpr.
        template <typename Class, typename MemberType>
        ReadOnlyQuery &OrderBy(const ColumnExpr<Class, MemberType> &col, SortOrder direction = SortOrder::Ascending)
        {
            Base::OrderBy(col, direction);
            return *this;
        }

        /// @brief Appends an ORDER BY clause using a boolean descending flag.
        template <typename Class, typename MemberType>
        ReadOnlyQuery &OrderBy(MemberType Class::*member, bool descending)
        {
            Base::OrderBy(member, descending);
            return *this;
        }

        /// @brief Appends a GROUP BY clause on a mapped column.
        template <typename Class, typename MemberType>
        ReadOnlyQuery &GroupBy(MemberType Class::*member)
        {
            Base::GroupBy(member);
            return *this;
        }

        /// @brief Limits the maximum number of returned rows.
        ReadOnlyQuery &Limit(size_t limit)
        {
            Base::Limit(limit);
            return *this;
        }

        /// @brief Skips the specified number of rows before returning results.
        ReadOnlyQuery &Offset(size_t offset)
        {
            Base::Offset(offset);
            return *this;
        }

        /// @brief Returns all matching rows.
        using Base::All;
        /// @brief Computes the average of a numeric column across matching rows.
        using Base::Avg;
        /// @brief Counts matching rows or non-NULL values of a column.
        using Base::Count;
        /// @brief Counts distinct non-NULL values of a column across matching rows.
        using Base::CountDistinct;
        /// @brief Returns the first matching row, if any.
        using Base::First;
        /// @brief Returns the maximum value of a column across matching rows.
        using Base::Max;
        /// @brief Returns the minimum value of a column across matching rows.
        using Base::Min;
        /// @brief Projects specific columns or aggregates into a scalar or DTO result.
        using Base::Select;
        /// @brief Computes the sum of a numeric column across matching rows.
        using Base::Sum;
    };

    /// @brief Read-only table facade. Mutating operations do not exist on this type.
    template <MappedTable T, DatabaseDriverConcept Driver>
    class ReadOnlyTable : private Table<T, Driver>
    {
        using Base = Table<T, Driver>;

    public:
        /// @brief Starts a filtered read-only query.
        template <typename Expr>
        [[nodiscard]] auto Where(Expr expr)
        {
            return ReadOnlyQuery<T, Expr, Driver>(Base::Where(std::move(expr)));
        }

        /// @brief Starts an ordered read-only query.
        template <typename Class, typename MemberType>
        [[nodiscard]] auto OrderBy(MemberType Class::*member, SortOrder direction = SortOrder::Ascending)
        {
            return ReadOnlyQuery<T, EmptyExpr, Driver>(Base::OrderBy(member, direction));
        }

        /// @brief Starts an ordered read-only query using a boolean descending flag.
        template <typename Class, typename MemberType>
        [[nodiscard]] auto OrderBy(MemberType Class::*member, bool descending)
        {
            return ReadOnlyQuery<T, EmptyExpr, Driver>(Base::OrderBy(member, descending));
        }

        /// @brief Starts a grouped read-only query.
        template <typename Class, typename MemberType>
        [[nodiscard]] auto GroupBy(MemberType Class::*member)
        {
            return ReadOnlyQuery<T, EmptyExpr, Driver>(Base::GroupBy(member));
        }

        /// @brief Starts a row-limited read-only query.
        [[nodiscard]] auto Limit(size_t limit)
        {
            return ReadOnlyQuery<T, EmptyExpr, Driver>(Base::Limit(limit));
        }

        /// @brief Starts an offset read-only query.
        [[nodiscard]] auto Offset(size_t offset)
        {
            return ReadOnlyQuery<T, EmptyExpr, Driver>(Base::Offset(offset));
        }

        /// @brief Returns all rows in the table.
        using Base::All;
        /// @brief Computes the average of a numeric column.
        using Base::Avg;
        /// @brief Shorthand ColumnExpr factory bound to this table type.
        using Base::Col;
        /// @brief Creates a ColumnExpr bound to this table type (supporting inherited members).
        using Base::Column;
        /// @brief Counts all rows or non-NULL values of a column.
        using Base::Count;
        /// @brief Counts distinct non-NULL values of a column.
        using Base::CountDistinct;
        /// @brief Looks up a row by its single primary key.
        using Base::FindById;
        /// @brief Looks up a row by single or composite primary key values.
        using Base::FindByKey;
        /// @brief Returns the first row in the table, if any.
        using Base::First;
        /// @brief Starts an INNER JOIN with another mapped table.
        using Base::InnerJoin;
        /// @brief Starts a LEFT JOIN with another mapped table.
        using Base::LeftJoin;
        /// @brief Returns the maximum value of a column.
        using Base::Max;
        /// @brief Returns the minimum value of a column.
        using Base::Min;
        /// @brief Projects specific columns or aggregates into a scalar or DTO result.
        using Base::Select;
        /// @brief Computes the sum of a numeric column.
        using Base::Sum;
        /// @brief Filters rows against a large key set via a connection-local temporary table.
        using Base::WhereInTemp;

    private:
        friend class ReadOnlyDatabase<Driver>;

        explicit ReadOnlyTable(Database<Driver> &db) noexcept
            : Base(db, false)
        {
        }
    };

    /// @brief Read-only database facade preventing writes both at compile time and at driver level.
    template <DatabaseDriverConcept Driver>
    class ReadOnlyDatabase : private Database<Driver>
    {
        using Base = Database<Driver>;

    public:
        /// @brief Concrete storage driver policy type.
        using driver_type = Driver;
        /// @brief SQL dialect policy associated with Driver.
        using dialect_type = typename Driver::dialect_type;
        /// @brief Driver-specific read-only connection options type.
        using read_only_options_type = typename Driver::read_only_options_type;

        /// @brief Opens an existing database in read-only mode without modifying or creating files.
        explicit ReadOnlyDatabase(std::string uri, read_only_options_type options = {})
            : Base(detail::ReadOnlyTag{}, std::move(uri), std::move(options))
        {
        }

        /// @brief ReadOnlyDatabase is non-copyable.
        ReadOnlyDatabase(const ReadOnlyDatabase &) = delete;
        /// @brief ReadOnlyDatabase is non-copy-assignable.
        ReadOnlyDatabase &operator=(const ReadOnlyDatabase &) = delete;
        /// @brief ReadOnlyDatabase is non-movable.
        ReadOnlyDatabase(ReadOnlyDatabase &&) = delete;
        /// @brief ReadOnlyDatabase is non-move-assignable.
        ReadOnlyDatabase &operator=(ReadOnlyDatabase &&) = delete;

        /// @brief Returns a read-only table handle for mapped type T.
        template <MappedTable T>
        [[nodiscard]] ReadOnlyTable<T, Driver> Table()
        {
            return ReadOnlyTable<T, Driver>(*this);
        }

        /// @brief Starts a variadic multi-table join chain rooted at mapped table T1.
        using Base::From;
        /// @brief Starts an INNER JOIN between two mapped tables.
        using Base::Join;
        /// @brief Starts a LEFT JOIN between two mapped tables.
        using Base::LeftJoin;
        /// @brief Finds all Child rows referencing a Parent via foreign key metadata.
        using Base::FindRelated;
        /// @brief Finds the Parent row referenced by a Child via foreign key metadata.
        using Base::FindParent;
        /// @brief Batch-loads related Child rows for a vector of Parents without N+1 queries.
        using Base::Preload;
        /// @brief Batch-loads referenced Parent rows for a vector of Children without N+1 queries.
        using Base::PreloadParents;
        /// @brief Eagerly hydrates a multi-level value tree with zero N+1 queries.
        using Base::LoadGraph;
        /// @brief Finds all Target rows linked to a Source via a many-to-many JoinTable.
        using Base::FindRelatedThrough;
        /// @brief Batch-loads all Target rows linked to a vector of Sources via a many-to-many JoinTable.
        using Base::PreloadThrough;
        /// @brief Combines two or more Select projections into a heterogeneous variant stream.
        using Base::UnionAll;

        /// @brief Runs multiple reads against one consistent snapshot (deferred/read-only transaction).
        template <typename... Callables>
        void MakeReadTransaction(Callables &&...callables)
        {
            Base::MakeTransaction(std::forward<Callables>(callables)...);
        }

        /// @brief Const-only access to the backend driver for read-only diagnostics (e.g. PageSize, VerifyIntegrity).
        [[nodiscard]] const Driver &Backend() const noexcept
        {
            return Base::Backend();
        }

        /// @brief Closes the read-only connection and statement pool.
        using Base::Close;
        /// @brief Reports whether the underlying connection is open.
        using Base::IsOpen;
        /// @brief Reports true (this connection is opened read-only).
        using Base::IsReadOnly;
        /// @brief Checks whether a table exists in the database.
        using Base::TableExists;
        /// @brief Returns the URI or path used to open this database.
        using Base::Uri;
    };
} // namespace tessera
