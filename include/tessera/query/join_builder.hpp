// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file join_builder.hpp
/// @brief Zero-overhead type-safe variadic multi-table INNER/LEFT JOIN builder with FK inference and DTO projections.

#include "dialect/sql_builder.hpp"
#include "orm/database.hpp"
#include "schema/foreign_key_traits.hpp"
#include "query/expression.hpp"
#include "query/query_builder.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace tessera
{
    /// @brief SQL join kind supported by JoinBuilder.
    enum class JoinKind
    {
        Inner, ///< SQL INNER JOIN (returns only matching row pairs).
        Left   ///< SQL LEFT JOIN (preserves all rows from the left table).
    };

    namespace detail
    {
        /// @brief Runtime descriptor for a single JOIN step in a multi-table JoinBuilder chain.
        struct JoinClause
        {
            JoinKind kind = JoinKind::Inner;
            std::string tableName;
            /// @brief Equality column pairs (leftTable, leftCol, rightTable, rightCol) joined by AND.
            std::vector<std::tuple<std::string, std::string, std::string, std::string>> onPairs;
        };

        template <SqlDialect Dialect>
        inline void AppendJoinClauses(SqlBuilder<Dialect> &b,
                                      std::string_view baseTable,
                                      const std::vector<JoinClause> &joins)
        {
            b.Raw(" FROM ").QualifiedTable(baseTable, false);
            for (const auto &join : joins)
            {
                b.Raw(join.kind == JoinKind::Left ? " LEFT JOIN " : " INNER JOIN ")
                    .QualifiedTable(join.tableName, false)
                    .Raw(" ON ");
                for (size_t i = 0; i < join.onPairs.size(); ++i)
                {
                    if (i != 0)
                    {
                        b.Raw(" AND ");
                    }
                    const auto &[leftTbl, leftCol, rightTbl, rightCol] = join.onPairs[i];
                    b.Ident(leftTbl, "table")
                        .Raw('.')
                        .Ident(leftCol)
                        .Raw(" = ")
                        .Ident(rightTbl, "table")
                        .Raw('.')
                        .Ident(rightCol);
                }
            }
        }

        template <DatabaseDriverConcept Driver, typename WhereExpr, typename SelectedTuple, MappedTable... Tables>
        class JoinProjectionBuilder
        {
        public:
            using dialect_type = typename Driver::dialect_type;

            JoinProjectionBuilder(Database<Driver> &db,
                                  std::string baseTable,
                                  std::vector<JoinClause> joins,
                                  WhereExpr where,
                                  std::vector<std::tuple<std::string, std::string, SortOrder>> orderCols,
                                  std::optional<size_t> limit,
                                  std::optional<size_t> offset,
                                  SelectedTuple selected)
                : db_(db)
                , baseTable_(std::move(baseTable))
                , joins_(std::move(joins))
                , where_(std::move(where))
                , orderCols_(std::move(orderCols))
                , limit_(limit)
                , offset_(offset)
                , selected_(std::move(selected))
            {
            }

            template <MappedTable DTO>
            [[nodiscard]] std::vector<DTO> As()
            {
                constexpr size_t kSelectedCount = std::tuple_size_v<SelectedTuple>;
                static_assert(kSelectedCount == std::tuple_size_v<decltype(TableTraits<DTO>::fields)>,
                              "Selected join column count must match DTO field count");

                SqlBuilder<dialect_type> b;
                b.Raw("SELECT ");
                bool first = true;

                [&]<size_t... Is>(std::index_sequence<Is...>)
                {
                    auto appendCol = [&](auto member)
                    {
                        using Owner = member_class_t<decltype(member)>;
                        using Source = typename ResolveJoinedTable<Owner, Tables...>::type;
                        VisitField<Source>(member, [&](const auto &field)
                        {
                            if (!first)
                            {
                                b.Raw(", ");
                            }
                            first = false;
                            b.Ident(TableTraits<Source>::name, "table").Raw('.').Ident(field.name);
                        });
                    };
                    (appendCol(std::get<Is>(selected_)), ...);
                }(std::make_index_sequence<kSelectedCount>{});

                AppendJoinClauses(b, baseTable_, joins_);

                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    b.Raw(" WHERE ");
                    AppendJoinedWhereSql<Tables...>(where_, b);
                }

                if (!orderCols_.empty())
                {
                    b.Raw(" ORDER BY ");
                    for (size_t i = 0; i < orderCols_.size(); ++i)
                    {
                        if (i != 0)
                        {
                            b.Raw(", ");
                        }
                        const auto &[tbl, col, dir] = orderCols_[i];
                        b.Ident(tbl, "table")
                            .Raw('.')
                            .Ident(col)
                            .Raw(dir == SortOrder::Descending ? " DESC" : " ASC");
                    }
                }

                b.Pagination(limit_, offset_).Raw(';');

                auto lock = db_.LockRead();
                auto stmt = db_.AcquireStatement(b.View());
                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    int bindIndex = 1;
                    BindJoinedWhereParams<Tables...>(where_, stmt.Binder(), bindIndex);
                }

                std::vector<DTO> results;
                while (stmt.Step() == StepResult::Row)
                {
                    DTO item{};
                    [&]<size_t... Is>(std::index_sequence<Is...>)
                    {
                        auto assign = [&]<size_t I>()
                        {
                            const auto dtoField = std::get<I>(TableTraits<DTO>::fields);
                            const auto member = std::get<I>(selected_);
                            using DestType = typename std::decay_t<decltype(dtoField)>::value_type;
                            using Owner = member_class_t<decltype(member)>;
                            using Source = typename ResolveJoinedTable<Owner, Tables...>::type;

                            if constexpr (is_optional_v<DestType>)
                            {
                                if (stmt.Reader().IsNull(static_cast<int>(I)))
                                {
                                    item.*(dtoField.member_ptr) = std::nullopt;
                                    return;
                                }
                            }
                            item.*(dtoField.member_ptr) =
                                ExtractMember<DestType, Source>(member, stmt.Reader(), static_cast<int>(I));
                        };
                        (assign.template operator()<Is>(), ...);
                    }(std::make_index_sequence<kSelectedCount>{});
                    results.push_back(std::move(item));
                }
                return results;
            }

        private:
            Database<Driver> &db_;
            std::string baseTable_;
            std::vector<JoinClause> joins_;
            WhereExpr where_;
            std::vector<std::tuple<std::string, std::string, SortOrder>> orderCols_;
            std::optional<size_t> limit_;
            std::optional<size_t> offset_;
            SelectedTuple selected_;
        };

        /// @brief Fluent variadic multi-table INNER / LEFT JOIN builder supporting chaining,
        ///        FK inference, WHERE, ORDER BY, LIMIT, OFFSET, Count/Exists, and Select().
        template <DatabaseDriverConcept Driver, typename WhereExpr, MappedTable... Tables>
        class JoinBuilder
        {
            static_assert(sizeof...(Tables) >= 1, "JoinBuilder requires at least one table");
            static_assert(expression_ownership_v<WhereExpr, Tables...>,
                          "Join WHERE columns must belong to one of the joined tables");

        public:
            using dialect_type = typename Driver::dialect_type;

            JoinBuilder(Database<Driver> &db,
                        std::string baseTable,
                        std::vector<JoinClause> joins = {},
                        WhereExpr where = EmptyExpr{},
                        std::vector<std::tuple<std::string, std::string, SortOrder>> orderCols = {},
                        std::optional<size_t> limit = std::nullopt,
                        std::optional<size_t> offset = std::nullopt)
                : db_(db)
                , baseTable_(std::move(baseTable))
                , joins_(std::move(joins))
                , where_(std::move(where))
                , orderCols_(std::move(orderCols))
                , limit_(limit)
                , offset_(offset)
            {
            }

            /// @brief Chains an INNER JOIN with NextTable using explicit key columns.
            template <MappedTable NextTable, typename LeftOwner, typename M1, typename RightOwner, typename M2>
            [[nodiscard]] auto InnerJoin(M1 LeftOwner::*leftMember, M2 RightOwner::*rightMember) const
            {
                return ChainExplicitJoin<NextTable>(JoinKind::Inner, leftMember, rightMember);
            }

            /// @brief Chains a LEFT JOIN with NextTable using explicit key columns.
            template <MappedTable NextTable, typename LeftOwner, typename M1, typename RightOwner, typename M2>
            [[nodiscard]] auto LeftJoin(M1 LeftOwner::*leftMember, M2 RightOwner::*rightMember) const
            {
                return ChainExplicitJoin<NextTable>(JoinKind::Left, leftMember, rightMember);
            }

            /// @brief Chains an INNER JOIN with NextTable inferring the ON clause from TESSERA_FOREIGN_KEY.
            template <MappedTable NextTable>
            [[nodiscard]] auto InnerJoin() const
            {
                return ChainInferredJoin<NextTable>(JoinKind::Inner);
            }

            /// @brief Chains a LEFT JOIN with NextTable inferring the ON clause from TESSERA_FOREIGN_KEY.
            template <MappedTable NextTable>
            [[nodiscard]] auto LeftJoin() const
            {
                return ChainInferredJoin<NextTable>(JoinKind::Left);
            }

            /// @brief Filters the joined rows with a compile-time-checked cross-table predicate.
            template <typename NewExpr>
            [[nodiscard]] auto Where(NewExpr expr) const
            {
                static_assert(expression_ownership_v<NewExpr, Tables...>,
                              "Join WHERE columns must belong to one of the joined tables");
                if constexpr (std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    return JoinBuilder<Driver, NewExpr, Tables...>(
                        db_, baseTable_, joins_, std::move(expr), orderCols_, limit_, offset_);
                }
                else
                {
                    auto combined = LogicalAndExpr<WhereExpr, NewExpr>(where_, std::move(expr));
                    return JoinBuilder<Driver, decltype(combined), Tables...>(
                        db_, baseTable_, joins_, std::move(combined), orderCols_, limit_, offset_);
                }
            }

            /// @brief Appends an ORDER BY clause on any column belonging to one of the joined tables.
            template <typename Class, typename MemberType>
            JoinBuilder &OrderBy(MemberType Class::*member, SortOrder direction = SortOrder::Ascending)
            {
                using Source = typename ResolveJoinedTable<Class, Tables...>::type;
                CheckMemberOperation<Source>(member, "ORDER BY");
                const char *colName = nullptr;
                VisitField<Source>(member, [&](const auto &field) { colName = field.name; });
                orderCols_.emplace_back(TableTraits<Source>::name, colName, direction);
                return *this;
            }

            /// @brief Limits the maximum number of returned joined rows.
            JoinBuilder &Limit(size_t limit)
            {
                limit_ = limit;
                return *this;
            }

            /// @brief Skips the first `offset` joined rows.
            JoinBuilder &Offset(size_t offset)
            {
                offset_ = offset;
                return *this;
            }

            /// @brief Counts the number of rows produced by this join and WHERE predicate.
            [[nodiscard]] int64_t Count() const
            {
                SqlBuilder<dialect_type> b;
                b.Raw("SELECT COUNT(*)");
                AppendJoinClauses(b, baseTable_, joins_);
                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    b.Raw(" WHERE ");
                    AppendJoinedWhereSql<Tables...>(where_, b);
                }
                b.Raw(';');

                auto lock = db_.LockRead();
                auto stmt = db_.AcquireStatement(b.View());
                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    int bindIndex = 1;
                    BindJoinedWhereParams<Tables...>(where_, stmt.Binder(), bindIndex);
                }
                if (stmt.Step() != StepResult::Row)
                {
                    throw DatabaseError(ErrorCategory::Unknown, 0, 0, "Expected scalar count result",
                                        std::move(b).Finish());
                }
                return stmt.Reader().GetInt64(0);
            }

            /// @brief Returns true when at least one row matches this join and WHERE predicate.
            [[nodiscard]] bool Exists() const
            {
                SqlBuilder<dialect_type> b;
                b.Raw("SELECT 1");
                AppendJoinClauses(b, baseTable_, joins_);
                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    b.Raw(" WHERE ");
                    AppendJoinedWhereSql<Tables...>(where_, b);
                }
                b.Pagination(size_t{1}, std::nullopt).Raw(';');

                auto lock = db_.LockRead();
                auto stmt = db_.AcquireStatement(b.View());
                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    int bindIndex = 1;
                    BindJoinedWhereParams<Tables...>(where_, stmt.Binder(), bindIndex);
                }
                return stmt.Step() == StepResult::Row;
            }

            /// @brief Projects columns from any joined table into a DTO via `.As<DTO>()`.
            template <typename... Selected>
            [[nodiscard]] auto Select(Selected... members) const
            {
                static_assert(sizeof...(Selected) > 0, "Join Select requires at least one column");
                return JoinProjectionBuilder<Driver, WhereExpr, std::tuple<Selected...>, Tables...>(
                    db_, baseTable_, joins_, where_, orderCols_, limit_, offset_, std::make_tuple(members...));
            }

        private:
            template <MappedTable NextTable, typename LeftOwner, typename M1, typename RightOwner, typename M2>
            [[nodiscard]] auto ChainExplicitJoin(JoinKind kind,
                                                 M1 LeftOwner::*leftMember,
                                                 M2 RightOwner::*rightMember) const
            {
                static_assert(!(std::is_same_v<NextTable, Tables> || ...),
                              "Duplicate table type in JoinBuilder; each joined table type must be distinct");
                static_assert(std::is_same_v<RightOwner, NextTable> || std::is_base_of_v<RightOwner, NextTable>,
                              "Right join column must belong to NextTable");

                using LeftTable = typename ResolveJoinedTable<LeftOwner, Tables...>::type;
                CheckMemberOperation<LeftTable>(leftMember, "JOIN");
                CheckMemberOperation<NextTable>(rightMember, "JOIN");

                const char *leftCol = nullptr;
                const char *rightCol = nullptr;
                VisitField<LeftTable>(leftMember, [&](const auto &f) { leftCol = f.name; });
                VisitField<NextTable>(rightMember, [&](const auto &f) { rightCol = f.name; });

                auto nextJoins = joins_;
                JoinClause clause;
                clause.kind = kind;
                clause.tableName = TableTraits<NextTable>::name;
                clause.onPairs.emplace_back(TableTraits<LeftTable>::name, leftCol,
                                            TableTraits<NextTable>::name, rightCol);
                nextJoins.push_back(std::move(clause));

                return JoinBuilder<Driver, WhereExpr, Tables..., NextTable>(
                    db_, baseTable_, std::move(nextJoins), where_, orderCols_, limit_, offset_);
            }

            template <MappedTable NextTable>
            [[nodiscard]] auto ChainInferredJoin(JoinKind kind) const
            {
                static_assert(!(std::is_same_v<NextTable, Tables> || ...),
                              "Duplicate table type in JoinBuilder; each joined table type must be distinct");

                auto nextJoins = joins_;
                JoinClause clause;
                clause.kind = kind;
                clause.tableName = TableTraits<NextTable>::name;
                clause.onPairs = ResolveInferredJoinOnPairs<NextTable, Tables...>();
                nextJoins.push_back(std::move(clause));

                return JoinBuilder<Driver, WhereExpr, Tables..., NextTable>(
                    db_, baseTable_, std::move(nextJoins), where_, orderCols_, limit_, offset_);
            }

            Database<Driver> &db_;
            std::string baseTable_;
            std::vector<JoinClause> joins_;
            WhereExpr where_;
            std::vector<std::tuple<std::string, std::string, SortOrder>> orderCols_;
            std::optional<size_t> limit_;
            std::optional<size_t> offset_;
        };
    } // namespace detail

    template <DatabaseDriverConcept Driver>
    template <MappedTable T1>
    inline auto Database<Driver>::From()
    {
        return detail::JoinBuilder<Driver, EmptyExpr, T1>(*this, TableTraits<T1>::name);
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable T1, MappedTable T2, typename M1, typename M2>
    inline auto Database<Driver>::Join(M1 T1::*m1, M2 T2::*m2)
    {
        return From<T1>().template InnerJoin<T2>(m1, m2);
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable T1, MappedTable T2, typename M1, typename M2>
    inline auto Database<Driver>::LeftJoin(M1 T1::*m1, M2 T2::*m2)
    {
        return From<T1>().template LeftJoin<T2>(m1, m2);
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable T1, MappedTable T2>
    inline auto Database<Driver>::Join()
    {
        return From<T1>().template InnerJoin<T2>();
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable T1, MappedTable T2>
    inline auto Database<Driver>::LeftJoin()
    {
        return From<T1>().template LeftJoin<T2>();
    }
} // namespace tessera
