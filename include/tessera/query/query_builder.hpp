// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file query_builder.hpp
/// @brief Zero-overhead, dialect-aware QueryBuilder, Aggregates, Filtered Update/Delete, and Projections.

#include "dialect/sql_builder.hpp"
#include "orm/database.hpp"
#include "query/expression.hpp"

#include <array>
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
    /// @brief Sort direction for ORDER BY clauses.
    enum class SortOrder
    {
        Ascending,  ///< SQL ASC ordering.
        Descending  ///< SQL DESC ordering.
    };

    /// @brief Aggregate function descriptor for SELECT projections.
    template <typename Class, typename MemberType>
    struct AggregateExpr
    {
        /// @brief SQL aggregate function name (e.g., "SUM", "AVG", "MIN", "MAX", "COUNT").
        const char *function{};
        /// @brief Member pointer identifying the aggregated column.
        MemberType Class::*member;
        /// @brief True when DISTINCT is applied to the column values.
        bool distinct = false;
    };

    /// @brief Marker descriptor for COUNT(*) in SELECT projections.
    struct CountAllExpr
    {
    };

    /// @brief Creates a `SUM(col)` aggregate projection descriptor.
    template <typename Class, typename MemberType>
    [[nodiscard]] constexpr auto AggSum(MemberType Class::*member) noexcept
    {
        return AggregateExpr<Class, MemberType>{"SUM", member, false};
    }

    /// @brief Creates an `AVG(col)` aggregate projection descriptor.
    template <typename Class, typename MemberType>
    [[nodiscard]] constexpr auto AggAvg(MemberType Class::*member) noexcept
    {
        return AggregateExpr<Class, MemberType>{"AVG", member, false};
    }

    /// @brief Creates a `MIN(col)` aggregate projection descriptor.
    template <typename Class, typename MemberType>
    [[nodiscard]] constexpr auto AggMin(MemberType Class::*member) noexcept
    {
        return AggregateExpr<Class, MemberType>{"MIN", member, false};
    }

    /// @brief Creates a `MAX(col)` aggregate projection descriptor.
    template <typename Class, typename MemberType>
    [[nodiscard]] constexpr auto AggMax(MemberType Class::*member) noexcept
    {
        return AggregateExpr<Class, MemberType>{"MAX", member, false};
    }

    /// @brief Creates a `COUNT(col)` aggregate projection descriptor.
    template <typename Class, typename MemberType>
    [[nodiscard]] constexpr auto AggCount(MemberType Class::*member) noexcept
    {
        return AggregateExpr<Class, MemberType>{"COUNT", member, false};
    }

    /// @brief Creates a `COUNT(DISTINCT col)` aggregate projection descriptor.
    template <typename Class, typename MemberType>
    [[nodiscard]] constexpr auto AggCountDistinct(MemberType Class::*member) noexcept
    {
        return AggregateExpr<Class, MemberType>{"COUNT", member, true};
    }

    /// @brief Creates a `COUNT(*)` aggregate projection descriptor.
    [[nodiscard]] constexpr CountAllExpr AggCount() noexcept { return {}; }

    /// @brief Assignment descriptor for filtered UPDATE queries.
    template <typename Class, typename MemberType, typename Value>
    struct SetExpr
    {
        /// @brief Target column being assigned.
        ColumnExpr<Class, MemberType> column;
        /// @brief Value bound to the assignment placeholder.
        Value value;

        /// @brief Column expression type used for compile-time ownership verification.
        using column_type = ColumnExpr<Class, MemberType>;
    };

    /// @brief Creates an UPDATE assignment expression from a ColumnExpr and value.
    template <typename Class, typename MemberType, typename Value>
    [[nodiscard]] auto Set(ColumnExpr<Class, MemberType> column, Value &&value)
    {
        using Stored = NormalizedExprVal<Value>;
        return SetExpr<Class, MemberType, Stored>{column, Stored(std::forward<Value>(value))};
    }

    /// @brief Creates an UPDATE assignment expression from a member pointer and value.
    template <typename Class, typename MemberType, typename Value>
    [[nodiscard]] auto Set(MemberType Class::*member, Value &&value)
    {
        return Set(Column(member), std::forward<Value>(value));
    }

    namespace detail
    {
        template <typename T>
        struct IsSetExpr : std::false_type
        {
        };

        template <typename Class, typename MemberType, typename Value>
        struct IsSetExpr<SetExpr<Class, MemberType, Value>> : std::true_type
        {
        };

        template <typename T>
        inline constexpr bool is_set_expr_v = IsSetExpr<std::decay_t<T>>::value;

        template <DatabaseDriverConcept Driver, typename... Projections>
        class UnionAllBuilder;

        /// @brief Composable SELECT projection builder returning scalar or DTO rows.
        template <MappedTable T, typename WhereExpr, DatabaseDriverConcept Driver, typename... Selected>
        class QueryProjectionBuilder
        {
        public:
            using row_type = T;
            using driver_type = Driver;
            using dialect_type = typename Driver::dialect_type;

            QueryProjectionBuilder(Database<Driver> &db,
                                   WhereExpr where,
                                   std::vector<std::pair<std::string, SortOrder>> orderColumns,
                                   std::vector<std::string> groupColumns,
                                   std::optional<size_t> limit,
                                   std::optional<size_t> offset,
                                   bool isTemp,
                                   Selected... selected)
                : db_(db)
                , where_(std::move(where))
                , orderColumns_(std::move(orderColumns))
                , groupColumns_(std::move(groupColumns))
                , limit_(limit)
                , offset_(offset)
                , selected_(std::make_tuple(selected...))
                , isTemp_(isTemp)
            {
            }

            /// @brief Executes the projection and materializes rows into scalar or TESSERA_TABLE DTOs.
            template <typename DTO>
            [[nodiscard]] std::vector<DTO> As()
            {
                SqlBuilder<dialect_type> builder;
                AppendSelectSql(builder);
                builder.Raw(';');

                auto lock = db_.LockRead();
                auto stmt = db_.AcquireStatement(builder.View());
                int bindIndex = 1;
                BindParameters(stmt.Binder(), bindIndex);

                std::vector<DTO> results;
                while (stmt.Step() == StepResult::Row)
                {
                    results.push_back(ExtractRow<DTO>(stmt.Reader(), 0));
                }
                return results;
            }

        private:
            template <DatabaseDriverConcept, typename...>
            friend class UnionAllBuilder;

            static constexpr size_t kColumnCount = sizeof...(Selected);

            void AppendSelectSql(SqlBuilder<dialect_type> &b) const
            {
                b.Raw("SELECT ");
                bool first = true;

                [&]<size_t... Is>(std::index_sequence<Is...>)
                {
                    auto appendOne = [&](const auto &item)
                    {
                        using ItemT = std::decay_t<decltype(item)>;
                        if (!first)
                        {
                            b.Raw(", ");
                        }
                        first = false;

                        if constexpr (std::is_same_v<ItemT, CountAllExpr>)
                        {
                            b.Raw("COUNT(*)");
                        }
                        else if constexpr (requires { item.function; item.member; item.distinct; })
                        {
                            VisitField<T>(item.member, [&](const auto &field)
                            {
                                CheckFieldOperation(field, item.function);
                                b.Raw(item.function).Raw('(');
                                if (item.distinct)
                                {
                                    b.Raw("DISTINCT ");
                                }
                                b.Ident(field.name).Raw(')');
                            });
                        }
                        else
                        {
                            VisitField<T>(item, [&](const auto &field)
                            {
                                b.Ident(field.name);
                            });
                        }
                    };
                    (appendOne(std::get<Is>(selected_)), ...);
                }(std::make_index_sequence<kColumnCount>{});

                b.Raw(" FROM ").QualifiedTable(TableTraits<T>::name, isTemp_);

                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    b.Raw(" WHERE ");
                    AppendWhereSql<T>(where_, b);
                }
                if (!groupColumns_.empty())
                {
                    b.Raw(" GROUP BY ");
                    for (size_t i = 0; i < groupColumns_.size(); ++i)
                    {
                        if (i != 0)
                        {
                            b.Raw(", ");
                        }
                        b.Ident(groupColumns_[i]);
                    }
                }
                if (!orderColumns_.empty())
                {
                    b.Raw(" ORDER BY ");
                    for (size_t i = 0; i < orderColumns_.size(); ++i)
                    {
                        if (i != 0)
                        {
                            b.Raw(", ");
                        }
                        b.Ident(orderColumns_[i].first)
                            .Raw(orderColumns_[i].second == SortOrder::Descending ? " DESC" : " ASC");
                    }
                }
                b.Pagination(limit_, offset_);
            }

            template <ParameterBinder Binder>
            void BindParameters(Binder &binder, int &bindIndex) const
            {
                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    BindWhereParams<T>(where_, binder, bindIndex);
                }
            }

            template <size_t Index>
            void CheckOrderColumn() const
            {
                const auto &item = std::get<Index>(selected_);
                if constexpr (std::is_member_object_pointer_v<std::decay_t<decltype(item)>>)
                {
                    CheckMemberOperation<T>(item, "ORDER BY");
                }
            }

            template <typename DTO, RowReader Reader>
            DTO ExtractRow(const Reader &reader, int colOffset) const
            {
                if constexpr (!is_table_v<DTO>)
                {
                    static_assert(kColumnCount == 1, "Scalar projection requires exactly one selected column");
                    return ExtractSelected<DTO>(std::get<0>(selected_), reader, colOffset);
                }
                else
                {
                    static_assert(kColumnCount == std::tuple_size_v<decltype(TableTraits<DTO>::fields)>,
                                  "Selected projection column count must match DTO field count");
                    DTO item{};
                    [&]<size_t... Is>(std::index_sequence<Is...>)
                    {
                        auto assign = [&]<size_t I>()
                        {
                            const auto field = std::get<I>(TableTraits<DTO>::fields);
                            using FieldType = typename std::decay_t<decltype(field)>::value_type;
                            item.*(field.member_ptr) = ExtractSelected<FieldType>(
                                std::get<I>(selected_), reader, colOffset + static_cast<int>(I));
                        };
                        (assign.template operator()<Is>(), ...);
                    }(std::make_index_sequence<kColumnCount>{});
                    return item;
                }
            }

            template <typename Result, typename ItemT, RowReader Reader>
            static Result ExtractSelected(const ItemT &item, const Reader &reader, int col)
            {
                if constexpr (std::is_member_object_pointer_v<std::decay_t<ItemT>>)
                {
                    return ExtractMember<Result, T>(item, reader, col);
                }
                else if constexpr (ExtractableType<Result>)
                {
                    return TypeBinding<Result>::Extract(reader, col);
                }
                else
                {
                    throw std::invalid_argument("Aggregate projection requires an extractable result type");
                }
            }

            Database<Driver> &db_;
            WhereExpr where_;
            std::vector<std::pair<std::string, SortOrder>> orderColumns_;
            std::vector<std::string> groupColumns_;
            std::optional<size_t> limit_;
            std::optional<size_t> offset_;
            std::tuple<Selected...> selected_;
            bool isTemp_;
        };

        /// @brief Fluent query builder supporting filtering, ordering, grouping, paging, aggregates,
        ///        projections, filtered UPDATE, and filtered DELETE.
        template <MappedTable T, typename WhereExpr, DatabaseDriverConcept Driver>
        class QueryBuilder
        {
            static_assert(expression_ownership_v<WhereExpr, T>,
                          "WHERE columns must belong to the queried table or its public base classes");

        public:
            using row_type = T;
            using driver_type = Driver;
            using dialect_type = typename Driver::dialect_type;

            explicit QueryBuilder(Database<Driver> &db, WhereExpr where = EmptyExpr{}, bool isTemp = false)
                : db_(db)
                , where_(std::move(where))
                , isTemp_(isTemp)
            {
            }

            template <typename Class, typename MemberType>
            QueryBuilder &OrderBy(MemberType Class::*member, SortOrder direction = SortOrder::Ascending)
            {
                return OrderBy(Column(member), direction);
            }

            template <typename Class, typename MemberType>
            QueryBuilder &OrderBy(const ColumnExpr<Class, MemberType> &col,
                                  SortOrder direction = SortOrder::Ascending)
            {
                static_assert(std::is_same_v<Class, T> || std::is_base_of_v<Class, T>,
                              "OrderBy column must belong to the queried table");
                const auto mapped = RebindColumn<T>(col);
                mapped.CheckOperation("ORDER BY");
                orderColumns_.emplace_back(mapped.ColumnName(), direction);
                return *this;
            }

            template <typename Class, typename MemberType>
            QueryBuilder &OrderBy(MemberType Class::*member, bool descending)
            {
                return OrderBy(member, descending ? SortOrder::Descending : SortOrder::Ascending);
            }

            template <typename Class, typename MemberType>
            QueryBuilder &GroupBy(MemberType Class::*member)
            {
                static_assert(std::is_same_v<Class, T> || std::is_base_of_v<Class, T>,
                              "GroupBy column must belong to the queried table");
                groupColumns_.emplace_back(RebindColumn<T>(Column(member)).ColumnName());
                return *this;
            }

            QueryBuilder &Limit(size_t limit)
            {
                limit_ = limit;
                return *this;
            }

            QueryBuilder &Offset(size_t offset)
            {
                offset_ = offset;
                return *this;
            }

            template <typename... Selected>
            [[nodiscard]] auto Select(Selected... selected)
            {
                static_assert(sizeof...(Selected) > 0, "Select requires at least one column or aggregate");
                return QueryProjectionBuilder<T, WhereExpr, Driver, Selected...>(
                    db_, where_, orderColumns_, groupColumns_, limit_, offset_, isTemp_, selected...);
            }

            [[nodiscard]] std::vector<T> All()
            {
                auto lock = db_.LockRead();
                const std::string &sql = GetSelectSql(false);
                auto stmt = db_.AcquireStatement(sql);

                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    int bindIndex = 1;
                    BindWhereParams<T>(where_, stmt.Binder(), bindIndex);
                }

                std::vector<T> rows;
                while (stmt.Step() == StepResult::Row)
                {
                    rows.push_back(ExtractRow(stmt.Reader()));
                }
                return rows;
            }

            [[nodiscard]] std::optional<T> First()
            {
                auto lock = db_.LockRead();
                const std::string &sql = GetSelectSql(true);
                auto stmt = db_.AcquireStatement(sql);

                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    int bindIndex = 1;
                    BindWhereParams<T>(where_, stmt.Binder(), bindIndex);
                }

                if (stmt.Step() != StepResult::Row)
                {
                    return std::nullopt;
                }
                return ExtractRow(stmt.Reader());
            }

            [[nodiscard]] int64_t Count()
            {
                auto lock = db_.LockRead();
                SqlBuilder<dialect_type> b;
                b.Raw("SELECT COUNT(*) FROM ").QualifiedTable(TableTraits<T>::name, isTemp_);
                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    b.Raw(" WHERE ");
                    AppendWhereSql<T>(where_, b);
                }
                b.Raw(';');

                auto stmt = db_.AcquireStatement(b.View());
                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    int bindIndex = 1;
                    BindWhereParams<T>(where_, stmt.Binder(), bindIndex);
                }

                if (stmt.Step() != StepResult::Row)
                {
                    throw DatabaseError(ErrorCategory::Unknown, 0, 0, "Expected COUNT(*) row", b.Str());
                }
                return stmt.Reader().GetInt64(0);
            }

            template <typename Class, typename MemberType>
            [[nodiscard]] std::optional<int64_t> Count(MemberType Class::*member)
            {
                return Aggregate<int64_t>("COUNT", member, false);
            }

            template <typename Class, typename MemberType>
            [[nodiscard]] std::optional<int64_t> CountDistinct(MemberType Class::*member)
            {
                return Aggregate<int64_t>("COUNT", member, true);
            }

            template <typename Class, typename MemberType>
            [[nodiscard]] auto Sum(MemberType Class::*member)
            {
                using Value = UnwrapOptionalT<MemberType>;
                static_assert(std::is_arithmetic_v<Value> && !std::is_same_v<Value, bool>,
                              "Sum requires a numeric column");
                using Result = std::conditional_t<std::is_integral_v<Value>, int64_t, double>;
                return Aggregate<Result>("SUM", member, false);
            }

            template <typename Class, typename MemberType>
            [[nodiscard]] std::optional<double> Avg(MemberType Class::*member)
            {
                using Value = UnwrapOptionalT<MemberType>;
                static_assert(std::is_arithmetic_v<Value> && !std::is_same_v<Value, bool>,
                              "Avg requires a numeric column");
                return Aggregate<double>("AVG", member, false);
            }

            template <typename Class, typename MemberType>
            [[nodiscard]] std::optional<UnwrapOptionalT<MemberType>> Min(MemberType Class::*member)
            {
                return Aggregate<UnwrapOptionalT<MemberType>>("MIN", member, false);
            }

            template <typename Class, typename MemberType>
            [[nodiscard]] std::optional<UnwrapOptionalT<MemberType>> Max(MemberType Class::*member)
            {
                return Aggregate<UnwrapOptionalT<MemberType>>("MAX", member, false);
            }

            int64_t Delete()
            {
                auto lock = db_.LockWrite();
                SqlBuilder<dialect_type> b;
                b.Raw("DELETE FROM ").QualifiedTable(TableTraits<T>::name, isTemp_);
                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    b.Raw(" WHERE ");
                    AppendWhereSql<T>(where_, b);
                }
                b.Raw(';');

                auto stmt = db_.AcquireStatement(b.View());
                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    int bindIndex = 1;
                    BindWhereParams<T>(where_, stmt.Binder(), bindIndex);
                }

                (void)stmt.Step();
                return db_.AffectedRows();
            }

            template <typename... Assignments>
            int64_t Update(const Assignments &...assignments)
            {
                static_assert(sizeof...(Assignments) > 0, "Update requires at least one Set(...) assignment");
                static_assert((is_set_expr_v<Assignments> && ...), "Update arguments must be created with Set(...)");
                static_assert((expression_ownership_v<typename std::decay_t<Assignments>::column_type, T> && ...),
                              "Update columns must belong to the queried table");

                auto lock = db_.LockWrite();
                SqlBuilder<dialect_type> b;
                b.Raw("UPDATE ").QualifiedTable(TableTraits<T>::name, isTemp_).Raw(" SET ");

                bool first = true;
                auto appendAssign = [&](const auto &assignment)
                {
                    const auto col = RebindColumn<T>(assignment.column);
                    if constexpr (has_shared_sequence_v<T>)
                    {
                        if (!isTemp_)
                        {
                            const auto seqCol = RebindColumn<T>(Column(SharedSequenceTraits<T>::member)).ColumnName();
                            if (std::string_view(col.ColumnName()) == seqCol)
                            {
                                throw std::invalid_argument("Update cannot assign to a shared-sequence primary key");
                            }
                        }
                    }
                    if (!first)
                    {
                        b.Raw(", ");
                    }
                    first = false;
                    b.Ident(col.ColumnName()).Raw(" = ").Param();
                };
                (appendAssign(assignments), ...);

                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    b.Raw(" WHERE ");
                    AppendWhereSql<T>(where_, b);
                }
                b.Raw(';');

                auto stmt = db_.AcquireStatement(b.View());
                int bindIndex = 1;
                auto bindAssign = [&](const auto &assignment)
                {
                    RebindColumn<T>(assignment.column).BindValue(stmt.Binder(), bindIndex++, assignment.value);
                };
                (bindAssign(assignments), ...);

                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    BindWhereParams<T>(where_, stmt.Binder(), bindIndex);
                }

                (void)stmt.Step();
                return db_.AffectedRows();
            }

        private:
            template <RowReader Reader>
            static T ExtractRow(const Reader &reader)
            {
                T item{};
                int col = 0;
                ForEach(TableTraits<T>::fields, [&](const auto &field)
                {
                    item.*(field.member_ptr) = ExtractField(field, reader, col++);
                });
                return item;
            }

            template <typename Result, typename Class, typename MemberType>
            std::optional<Result> Aggregate(const char *func, MemberType Class::*member, bool distinct)
            {
                static_assert(std::is_same_v<Class, T> || std::is_base_of_v<Class, T>,
                              "Aggregate column must belong to the queried table");
                CheckMemberOperation<T>(member, func);

                auto lock = db_.LockRead();
                SqlBuilder<dialect_type> b;
                b.Raw("SELECT ").Raw(func).Raw('(');
                if (distinct)
                {
                    b.Raw("DISTINCT ");
                }
                b.Ident(RebindColumn<T>(Column(member)).ColumnName())
                    .Raw(") FROM ")
                    .QualifiedTable(TableTraits<T>::name, isTemp_);

                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    b.Raw(" WHERE ");
                    AppendWhereSql<T>(where_, b);
                }
                b.Raw(';');

                auto stmt = db_.AcquireStatement(b.View());
                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    int bindIndex = 1;
                    BindWhereParams<T>(where_, stmt.Binder(), bindIndex);
                }

                if (stmt.Step() != StepResult::Row)
                {
                    throw DatabaseError(ErrorCategory::Unknown, 0, 0, "Expected aggregate scalar row", b.Str());
                }
                if (stmt.Reader().IsNull(0))
                {
                    return std::nullopt;
                }
                return TypeBinding<Result>::Extract(stmt.Reader(), 0);
            }

            [[nodiscard]] const std::string &GetSelectSql(bool firstOnly) const
            {
                if (orderColumns_.empty() && groupColumns_.empty() && !limit_ && !offset_)
                {
                    if constexpr (std::is_same_v<WhereExpr, EmptyExpr>)
                    {
                        static const std::array<std::string, 4> cache{
                            BuildSelectSql(false, false), BuildSelectSql(false, true),
                            BuildSelectSql(true, false), BuildSelectSql(true, true)};
                        return cache[(isTemp_ ? 2U : 0U) + (firstOnly ? 1U : 0U)];
                    }
                    else if constexpr (requires(const WhereExpr &w) {
                                           w.left.member_ptr;
                                           w.right;
                                           w.op;
                                           requires !is_column_expr_v<decltype(w.right)>;
                                       })
                    {
                        // Validate codec operation guard before returning cached SQL.
                        const auto left = RebindColumn<T>(where_.left);
                        left.CheckOperation(decltype(where_.op)::kSymbol);
                        const char *col = left.ColumnName();

                        struct CacheEntry
                        {
                            const char *column = nullptr;
                            std::string sql;
                        };
                        static thread_local std::array<CacheEntry, 4> cache;
                        auto &entry = cache[(isTemp_ ? 2U : 0U) + (firstOnly ? 1U : 0U)];
                        if (entry.column != col)
                        {
                            entry.sql = BuildSelectSql(isTemp_, firstOnly);
                            entry.column = col;
                        }
                        return entry.sql;
                    }
                }
                sqlBuffer_ = BuildSelectSql(isTemp_, firstOnly);
                return sqlBuffer_;
            }

            [[nodiscard]] std::string BuildSelectSql(bool isTemp, bool firstOnly) const
            {
                SqlBuilder<dialect_type> b;
                b.Raw("SELECT ");
                bool first = true;
                ForEach(TableTraits<T>::fields, [&](const auto &field)
                {
                    if (!first)
                    {
                        b.Raw(", ");
                    }
                    first = false;
                    b.Ident(field.name);
                });
                b.Raw(" FROM ").QualifiedTable(TableTraits<T>::name, isTemp);

                if constexpr (!std::is_same_v<WhereExpr, EmptyExpr>)
                {
                    b.Raw(" WHERE ");
                    AppendWhereSql<T>(where_, b);
                }
                if (!groupColumns_.empty())
                {
                    b.Raw(" GROUP BY ");
                    for (size_t i = 0; i < groupColumns_.size(); ++i)
                    {
                        if (i != 0)
                        {
                            b.Raw(", ");
                        }
                        b.Ident(groupColumns_[i]);
                    }
                }
                if (!orderColumns_.empty())
                {
                    b.Raw(" ORDER BY ");
                    for (size_t i = 0; i < orderColumns_.size(); ++i)
                    {
                        if (i != 0)
                        {
                            b.Raw(", ");
                        }
                        b.Ident(orderColumns_[i].first)
                            .Raw(orderColumns_[i].second == SortOrder::Descending ? " DESC" : " ASC");
                    }
                }

                if (firstOnly)
                {
                    b.Pagination(size_t{1}, std::nullopt);
                }
                else
                {
                    b.Pagination(limit_, offset_);
                }
                b.Raw(';');
                return std::move(b).Finish();
            }

            Database<Driver> &db_;
            WhereExpr where_;
            std::vector<std::pair<std::string, SortOrder>> orderColumns_;
            std::vector<std::string> groupColumns_;
            std::optional<size_t> limit_;
            std::optional<size_t> offset_;
            bool isTemp_;
            mutable std::string sqlBuffer_;
        };
    } // namespace detail
} // namespace tessera
