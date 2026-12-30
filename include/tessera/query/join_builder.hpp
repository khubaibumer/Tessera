// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file join_builder.hpp
/// @brief Zero-overhead type-safe INNER/LEFT JOIN builder with WHERE, ORDER BY, LIMIT/OFFSET, and DTO projections.

#include "../dialect/sql_builder.hpp"
#include "../orm/database.hpp"
#include "expression.hpp"
#include "query_builder.hpp"

#include <cstddef>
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
        template <MappedTable T1, MappedTable T2, typename WhereExpr, DatabaseDriverConcept Driver, typename... Selected>
        class JoinProjectionBuilder
        {
        public:
            using dialect_type = typename Driver::dialect_type;

            JoinProjectionBuilder(Database<Driver> &db,
                                  JoinKind kind,
                                  std::string onCol1,
                                  std::string onCol2,
                                  WhereExpr where,
                                  std::vector<std::tuple<std::string, std::string, SortOrder>> orderCols,
                                  std::optional<size_t> limit,
                                  std::optional<size_t> offset,
                                  Selected... selected)
                : db_(db)
                , kind_(kind)
                , onCol1_(std::move(onCol1))
                , onCol2_(std::move(onCol2))
                , where_(std::move(where))
                , orderCols_(std::move(orderCols))
                , limit_(limit)
                , offset_(offset)
                , selected_(std::make_tuple(selected...))
            {
            }

            template <MappedTable DTO>
            [[nodiscard]] std::vector<DTO> As()
            {
                static_assert(sizeof...(Selected) == std::tuple_size_v<decltype(TableTraits<DTO>::fields)>,
                              "Selected join column count must match DTO field count");

                SqlBuilder<dialect_type> b;
                b.Raw("SELECT ");
                bool first = true;

                [&]<size_t... Is>(std::index_sequence<Is...>)
                {
                    auto appendCol = [&](auto member)
                    {
                        using Owner = member_class_t<decltype(member)>;
                        using Source = typename ResolveJoinTable<T1, T2, Owner>::type;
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
                }(std::index_sequence_for<Selected...>{});

                b.Raw(" FROM ")
                    .QualifiedTable(TableTraits<T1>::name, false)
                    .Raw(kind_ == JoinKind::Left ? " LEFT JOIN " : " INNER JOIN ")
                    .QualifiedTable(TableTraits<T2>::name, false)
                    .Raw(" ON ")
                    .Ident(TableTraits<T1>::name, "table")
                    .Raw('.')
                    .Ident(onCol1_)
                    .Raw(" = ")
                    .Ident(TableTraits<T2>::name, "table")
                    .Raw('.')
                    .Ident(onCol2_);

                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    b.Raw(" WHERE ");
                    AppendJoinWhereSql<T1, T2>(where_, b);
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
                        b.Ident(tbl, "table").Raw('.').Ident(col)
                            .Raw(dir == SortOrder::Descending ? " DESC" : " ASC");
                    }
                }

                b.Pagination(limit_, offset_).Raw(';');

                auto lock = db_.LockRead();
                auto stmt = db_.AcquireStatement(b.View());
                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    int bindIndex = 1;
                    BindJoinWhereParams<T1, T2>(where_, stmt.Binder(), bindIndex);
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
                            using Source = typename ResolveJoinTable<T1, T2, Owner>::type;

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
                    }(std::index_sequence_for<Selected...>{});
                    results.push_back(std::move(item));
                }
                return results;
            }

        private:
            Database<Driver> &db_;
            JoinKind kind_;
            std::string onCol1_;
            std::string onCol2_;
            WhereExpr where_;
            std::vector<std::tuple<std::string, std::string, SortOrder>> orderCols_;
            std::optional<size_t> limit_;
            std::optional<size_t> offset_;
            std::tuple<Selected...> selected_;
        };

        /// @brief Fluent INNER / LEFT JOIN builder supporting WHERE, ORDER BY, LIMIT, OFFSET, and Select().
        template <MappedTable T1, MappedTable T2, DatabaseDriverConcept Driver, typename WhereExpr = EmptyExpr>
        class JoinBuilder
        {
            static_assert(expression_ownership_v<WhereExpr, T1, T2>,
                          "Join WHERE columns must belong to either joined table");

        public:
            JoinBuilder(Database<Driver> &db,
                        JoinKind kind,
                        std::string onCol1,
                        std::string onCol2,
                        WhereExpr where = EmptyExpr{},
                        std::vector<std::tuple<std::string, std::string, SortOrder>> orderCols = {},
                        std::optional<size_t> limit = std::nullopt,
                        std::optional<size_t> offset = std::nullopt)
                : db_(db)
                , kind_(kind)
                , onCol1_(std::move(onCol1))
                , onCol2_(std::move(onCol2))
                , where_(std::move(where))
                , orderCols_(std::move(orderCols))
                , limit_(limit)
                , offset_(offset)
            {
            }

            template <typename NewExpr>
            [[nodiscard]] auto Where(NewExpr expr) const
            {
                static_assert(expression_ownership_v<NewExpr, T1, T2>,
                              "Join WHERE columns must belong to either joined table");
                return JoinBuilder<T1, T2, Driver, NewExpr>(
                    db_, kind_, onCol1_, onCol2_, std::move(expr), orderCols_, limit_, offset_);
            }

            template <typename Class, typename MemberType>
            JoinBuilder &OrderBy(MemberType Class::*member, SortOrder direction = SortOrder::Ascending)
            {
                using Source = typename ResolveJoinTable<T1, T2, Class>::type;
                CheckMemberOperation<Source>(member, "ORDER BY");
                const char *colName = nullptr;
                VisitField<Source>(member, [&](const auto &field) { colName = field.name; });
                orderCols_.emplace_back(TableTraits<Source>::name, colName, direction);
                return *this;
            }

            JoinBuilder &Limit(size_t limit)
            {
                limit_ = limit;
                return *this;
            }

            JoinBuilder &Offset(size_t offset)
            {
                offset_ = offset;
                return *this;
            }

            template <typename... Selected>
            [[nodiscard]] auto Select(Selected... members) const
            {
                static_assert(sizeof...(Selected) > 0, "Join Select requires at least one column");
                return JoinProjectionBuilder<T1, T2, WhereExpr, Driver, Selected...>(
                    db_, kind_, onCol1_, onCol2_, where_, orderCols_, limit_, offset_, members...);
            }

        private:
            Database<Driver> &db_;
            JoinKind kind_;
            std::string onCol1_;
            std::string onCol2_;
            WhereExpr where_;
            std::vector<std::tuple<std::string, std::string, SortOrder>> orderCols_;
            std::optional<size_t> limit_;
            std::optional<size_t> offset_;
        };
    } // namespace detail

    template <DatabaseDriverConcept Driver>
    template <MappedTable T1, MappedTable T2, typename M1, typename M2>
    inline auto Database<Driver>::Join(M1 T1::*m1, M2 T2::*m2)
    {
        detail::CheckMemberOperation<T1>(m1, "JOIN");
        detail::CheckMemberOperation<T2>(m2, "JOIN");
        return detail::JoinBuilder<T1, T2, Driver>(
            *this, JoinKind::Inner, Column(m1).ColumnName(), Column(m2).ColumnName());
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable T1, MappedTable T2, typename M1, typename M2>
    inline auto Database<Driver>::LeftJoin(M1 T1::*m1, M2 T2::*m2)
    {
        detail::CheckMemberOperation<T1>(m1, "JOIN");
        detail::CheckMemberOperation<T2>(m2, "JOIN");
        return detail::JoinBuilder<T1, T2, Driver>(
            *this, JoinKind::Left, Column(m1).ColumnName(), Column(m2).ColumnName());
    }
} // namespace tessera
