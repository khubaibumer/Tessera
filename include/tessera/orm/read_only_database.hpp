// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file read_only_database.hpp
/// @brief Compile-time + runtime enforced read-only facade over Database<Driver>.

#include "../query/join_builder.hpp"
#include "../query/query_builder.hpp"
#include "../query/union_all_builder.hpp"
#include "database.hpp"
#include "table.hpp"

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
        explicit ReadOnlyQuery(Base builder)
            : Base(std::move(builder))
        {
        }

        template <typename Class, typename MemberType>
        ReadOnlyQuery &OrderBy(MemberType Class::*member, SortOrder direction = SortOrder::Ascending)
        {
            Base::OrderBy(member, direction);
            return *this;
        }

        template <typename Class, typename MemberType>
        ReadOnlyQuery &OrderBy(const ColumnExpr<Class, MemberType> &col, SortOrder direction = SortOrder::Ascending)
        {
            Base::OrderBy(col, direction);
            return *this;
        }

        template <typename Class, typename MemberType>
        ReadOnlyQuery &OrderBy(MemberType Class::*member, bool descending)
        {
            Base::OrderBy(member, descending);
            return *this;
        }

        template <typename Class, typename MemberType>
        ReadOnlyQuery &GroupBy(MemberType Class::*member)
        {
            Base::GroupBy(member);
            return *this;
        }

        ReadOnlyQuery &Limit(size_t limit)
        {
            Base::Limit(limit);
            return *this;
        }

        ReadOnlyQuery &Offset(size_t offset)
        {
            Base::Offset(offset);
            return *this;
        }

        using Base::All;
        using Base::Avg;
        using Base::Count;
        using Base::CountDistinct;
        using Base::First;
        using Base::Max;
        using Base::Min;
        using Base::Select;
        using Base::Sum;
    };

    /// @brief Read-only table facade. Mutating operations do not exist on this type.
    template <MappedTable T, DatabaseDriverConcept Driver>
    class ReadOnlyTable : private Table<T, Driver>
    {
        using Base = Table<T, Driver>;

    public:
        template <typename Expr>
        [[nodiscard]] auto Where(Expr expr)
        {
            return ReadOnlyQuery<T, Expr, Driver>(Base::Where(std::move(expr)));
        }

        template <typename Class, typename MemberType>
        [[nodiscard]] auto OrderBy(MemberType Class::*member, SortOrder direction = SortOrder::Ascending)
        {
            return ReadOnlyQuery<T, EmptyExpr, Driver>(Base::OrderBy(member, direction));
        }

        template <typename Class, typename MemberType>
        [[nodiscard]] auto OrderBy(MemberType Class::*member, bool descending)
        {
            return ReadOnlyQuery<T, EmptyExpr, Driver>(Base::OrderBy(member, descending));
        }

        template <typename Class, typename MemberType>
        [[nodiscard]] auto GroupBy(MemberType Class::*member)
        {
            return ReadOnlyQuery<T, EmptyExpr, Driver>(Base::GroupBy(member));
        }

        [[nodiscard]] auto Limit(size_t limit)
        {
            return ReadOnlyQuery<T, EmptyExpr, Driver>(Base::Limit(limit));
        }

        [[nodiscard]] auto Offset(size_t offset)
        {
            return ReadOnlyQuery<T, EmptyExpr, Driver>(Base::Offset(offset));
        }

        using Base::All;
        using Base::Avg;
        using Base::Col;
        using Base::Column;
        using Base::Count;
        using Base::CountDistinct;
        using Base::FindById;
        using Base::FindByKey;
        using Base::First;
        using Base::InnerJoin;
        using Base::LeftJoin;
        using Base::Max;
        using Base::Min;
        using Base::Select;
        using Base::Sum;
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
        using driver_type = Driver;
        using dialect_type = typename Driver::dialect_type;
        using read_only_options_type = typename Driver::read_only_options_type;

        explicit ReadOnlyDatabase(std::string uri, read_only_options_type options = {})
            : Base(detail::ReadOnlyTag{}, std::move(uri), std::move(options))
        {
        }

        ReadOnlyDatabase(const ReadOnlyDatabase &) = delete;
        ReadOnlyDatabase &operator=(const ReadOnlyDatabase &) = delete;
        ReadOnlyDatabase(ReadOnlyDatabase &&) = delete;
        ReadOnlyDatabase &operator=(ReadOnlyDatabase &&) = delete;

        template <MappedTable T>
        [[nodiscard]] ReadOnlyTable<T, Driver> Table()
        {
            return ReadOnlyTable<T, Driver>(*this);
        }

        using Base::Join;
        using Base::LeftJoin;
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

        using Base::Close;
        using Base::IsOpen;
        using Base::IsReadOnly;
        using Base::TableExists;
        using Base::Uri;
    };
} // namespace tessera
