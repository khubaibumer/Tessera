// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file expression.hpp
/// @brief Zero-overhead CRTP SQL predicate AST with compile-time ownership checks and dialect rendering.

#include "../core/metadata.hpp"
#include "../dialect/sql_builder.hpp"

#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace tessera
{
    /// @brief CRTP base for all compile-time SQL predicate AST nodes.
    template <typename Derived>
    struct Expression
    {
        [[nodiscard]] constexpr const Derived &Self() const noexcept
        {
            return static_cast<const Derived &>(*this);
        }
    };

    /// @brief Sentinel predicate representing the absence of a WHERE clause.
    struct EmptyExpr : Expression<EmptyExpr>
    {
    };

    template <typename Class, typename MemberType, typename Value>
    struct InExpr;

    template <typename Class, typename MemberType>
    struct IsNullExpr;

    template <typename Class, typename MemberType>
    struct IsNotNullExpr;

    template <typename Class, typename MemberType, typename Low, typename High>
    struct BetweenExpr;

    template <typename Left, typename Right, typename Op>
    struct BinaryExpr;

    struct OpEq   { static constexpr std::string_view kSymbol = "="; };
    struct OpNeq  { static constexpr std::string_view kSymbol = "!="; };
    struct OpGt   { static constexpr std::string_view kSymbol = ">"; };
    struct OpGte  { static constexpr std::string_view kSymbol = ">="; };
    struct OpLt   { static constexpr std::string_view kSymbol = "<"; };
    struct OpLte  { static constexpr std::string_view kSymbol = "<="; };
    struct OpLike { static constexpr std::string_view kSymbol = "LIKE"; };

    /// @brief Normalizes C-string/string_view literals to owning std::string inside AST nodes.
    template <typename T>
    using NormalizedExprVal = std::conditional_t<
        std::is_convertible_v<std::decay_t<T>, std::string_view> && !std::is_same_v<std::decay_t<T>, std::string>,
        std::string,
        std::decay_t<T>>;

    /// @brief Typed column reference inside an expression AST.
    template <typename Class, typename MemberType>
    struct ColumnExpr : Expression<ColumnExpr<Class, MemberType>>
    {
        using class_type = Class;
        using value_type = MemberType;

        MemberType Class::*member_ptr;

        explicit constexpr ColumnExpr(MemberType Class::*ptr) noexcept
            : member_ptr(ptr)
        {
        }

        [[nodiscard]] const char *ColumnName() const
        {
            const char *name = nullptr;
            detail::VisitField<Class>(member_ptr, [&](const auto &field) { name = field.name; });
            return name;
        }

        template <ParameterBinder Binder, typename Value>
        void BindValue(Binder &binder, int index, const Value &value) const
        {
            detail::BindMember<Class>(member_ptr, binder, index, value);
        }

        void CheckOperation(std::string_view op) const
        {
            detail::CheckMemberOperation<Class>(member_ptr, op);
        }

        template <typename Value>
        [[nodiscard]] auto In(const std::vector<Value> &values) const;

        template <typename Value>
        [[nodiscard]] auto In(std::initializer_list<Value> values) const;

        template <typename Value>
        [[nodiscard]] auto NotIn(const std::vector<Value> &values) const;

        template <typename Value>
        [[nodiscard]] auto NotIn(std::initializer_list<Value> values) const;

        [[nodiscard]] auto IsNull() const;
        [[nodiscard]] auto IsNotNull() const;

        template <typename Val>
        [[nodiscard]] auto Like(Val &&pattern) const;

        template <typename Low, typename High>
        [[nodiscard]] auto Between(Low &&low, High &&high) const;
    };

    /// @brief Creates a ColumnExpr from a mapped member pointer.
    template <typename Class, typename MemberType>
    [[nodiscard]] constexpr auto Column(MemberType Class::*ptr) noexcept
    {
        return ColumnExpr<Class, MemberType>(ptr);
    }

    /// @brief Shorthand alias for Column(&T::member).
    template <typename Class, typename MemberType>
    [[nodiscard]] constexpr auto Col(MemberType Class::*ptr) noexcept
    {
        return ColumnExpr<Class, MemberType>(ptr);
    }

    template <typename Class, typename MemberType, typename Value>
    struct InExpr : Expression<InExpr<Class, MemberType, Value>>
    {
        ColumnExpr<Class, MemberType> column;
        std::vector<Value> values;
        bool is_not = false;

        InExpr(ColumnExpr<Class, MemberType> col, std::vector<Value> vals, bool negated = false)
            : column(col)
            , values(std::move(vals))
            , is_not(negated)
        {
        }
    };

    template <typename Class, typename MemberType>
    struct IsNullExpr : Expression<IsNullExpr<Class, MemberType>>
    {
        ColumnExpr<Class, MemberType> column;
        static constexpr bool kIsNullCheck = true;

        explicit constexpr IsNullExpr(ColumnExpr<Class, MemberType> col) noexcept
            : column(col)
        {
        }
    };

    template <typename Class, typename MemberType>
    struct IsNotNullExpr : Expression<IsNotNullExpr<Class, MemberType>>
    {
        ColumnExpr<Class, MemberType> column;
        static constexpr bool kIsNullCheck = false;

        explicit constexpr IsNotNullExpr(ColumnExpr<Class, MemberType> col) noexcept
            : column(col)
        {
        }
    };

    template <typename Class, typename MemberType, typename Low, typename High>
    struct BetweenExpr : Expression<BetweenExpr<Class, MemberType, Low, High>>
    {
        ColumnExpr<Class, MemberType> column;
        Low low;
        High high;

        BetweenExpr(ColumnExpr<Class, MemberType> col, Low l, High h)
            : column(col)
            , low(std::move(l))
            , high(std::move(h))
        {
        }
    };

    template <typename Left, typename Right, typename Op>
    struct BinaryExpr : Expression<BinaryExpr<Left, Right, Op>>
    {
        Left left;
        Right right;
        [[no_unique_address]] Op op{};

        BinaryExpr(Left l, Right r, Op o = {})
            : left(std::move(l))
            , right(std::move(r))
            , op(o)
        {
        }
    };

    template <typename Left, typename Right>
    struct LogicalAndExpr : Expression<LogicalAndExpr<Left, Right>>
    {
        Left left;
        Right right;

        LogicalAndExpr(Left l, Right r)
            : left(std::move(l))
            , right(std::move(r))
        {
        }
    };

    template <typename Left, typename Right>
    struct LogicalOrExpr : Expression<LogicalOrExpr<Left, Right>>
    {
        Left left;
        Right right;

        LogicalOrExpr(Left l, Right r)
            : left(std::move(l))
            , right(std::move(r))
        {
        }
    };

    template <typename Sub>
    struct LogicalNotExpr : Expression<LogicalNotExpr<Sub>>
    {
        Sub sub;

        explicit LogicalNotExpr(Sub s)
            : sub(std::move(s))
        {
        }
    };

    // ColumnExpr fluent method definitions
    template <typename Class, typename MemberType>
    template <typename Value>
    auto ColumnExpr<Class, MemberType>::In(const std::vector<Value> &values) const
    {
        return InExpr<Class, MemberType, Value>{*this, values, false};
    }

    template <typename Class, typename MemberType>
    template <typename Value>
    auto ColumnExpr<Class, MemberType>::In(std::initializer_list<Value> values) const
    {
        using Stored = NormalizedExprVal<Value>;
        return InExpr<Class, MemberType, Stored>{*this, std::vector<Stored>(values.begin(), values.end()), false};
    }

    template <typename Class, typename MemberType>
    template <typename Value>
    auto ColumnExpr<Class, MemberType>::NotIn(const std::vector<Value> &values) const
    {
        return InExpr<Class, MemberType, Value>{*this, values, true};
    }

    template <typename Class, typename MemberType>
    template <typename Value>
    auto ColumnExpr<Class, MemberType>::NotIn(std::initializer_list<Value> values) const
    {
        using Stored = NormalizedExprVal<Value>;
        return InExpr<Class, MemberType, Stored>{*this, std::vector<Stored>(values.begin(), values.end()), true};
    }

    template <typename Class, typename MemberType>
    auto ColumnExpr<Class, MemberType>::IsNull() const
    {
        return IsNullExpr<Class, MemberType>{*this};
    }

    template <typename Class, typename MemberType>
    auto ColumnExpr<Class, MemberType>::IsNotNull() const
    {
        return IsNotNullExpr<Class, MemberType>{*this};
    }

    template <typename Class, typename MemberType>
    template <typename Val>
    auto ColumnExpr<Class, MemberType>::Like(Val &&pattern) const
    {
        using Stored = NormalizedExprVal<Val>;
        return BinaryExpr<ColumnExpr<Class, MemberType>, Stored, OpLike>(
            *this, Stored(std::forward<Val>(pattern)));
    }

    template <typename Class, typename MemberType>
    template <typename Low, typename High>
    auto ColumnExpr<Class, MemberType>::Between(Low &&low, High &&high) const
    {
        using StoredLow = NormalizedExprVal<Low>;
        using StoredHigh = NormalizedExprVal<High>;
        return BetweenExpr<Class, MemberType, StoredLow, StoredHigh>(
            *this, StoredLow(std::forward<Low>(low)), StoredHigh(std::forward<High>(high)));
    }

    // Comparison operators
    template <typename T, typename M, typename Val>
    [[nodiscard]] auto operator==(ColumnExpr<T, M> col, Val &&val)
    {
        using Stored = NormalizedExprVal<Val>;
        return BinaryExpr<ColumnExpr<T, M>, Stored, OpEq>(col, Stored(std::forward<Val>(val)));
    }

    template <typename T, typename M, typename Val>
    [[nodiscard]] auto operator!=(ColumnExpr<T, M> col, Val &&val)
    {
        using Stored = NormalizedExprVal<Val>;
        return BinaryExpr<ColumnExpr<T, M>, Stored, OpNeq>(col, Stored(std::forward<Val>(val)));
    }

    template <typename T, typename M, typename Val>
    [[nodiscard]] auto operator>(ColumnExpr<T, M> col, Val &&val)
    {
        using Stored = NormalizedExprVal<Val>;
        return BinaryExpr<ColumnExpr<T, M>, Stored, OpGt>(col, Stored(std::forward<Val>(val)));
    }

    template <typename T, typename M, typename Val>
    [[nodiscard]] auto operator>=(ColumnExpr<T, M> col, Val &&val)
    {
        using Stored = NormalizedExprVal<Val>;
        return BinaryExpr<ColumnExpr<T, M>, Stored, OpGte>(col, Stored(std::forward<Val>(val)));
    }

    template <typename T, typename M, typename Val>
    [[nodiscard]] auto operator<(ColumnExpr<T, M> col, Val &&val)
    {
        using Stored = NormalizedExprVal<Val>;
        return BinaryExpr<ColumnExpr<T, M>, Stored, OpLt>(col, Stored(std::forward<Val>(val)));
    }

    template <typename T, typename M, typename Val>
    [[nodiscard]] auto operator<=(ColumnExpr<T, M> col, Val &&val)
    {
        using Stored = NormalizedExprVal<Val>;
        return BinaryExpr<ColumnExpr<T, M>, Stored, OpLte>(col, Stored(std::forward<Val>(val)));
    }

    // Logical operators
    template <typename E1, typename E2>
    [[nodiscard]] auto operator&&(const Expression<E1> &lhs, const Expression<E2> &rhs)
    {
        return LogicalAndExpr<E1, E2>(lhs.Self(), rhs.Self());
    }

    template <typename E1, typename E2>
    [[nodiscard]] auto operator||(const Expression<E1> &lhs, const Expression<E2> &rhs)
    {
        return LogicalOrExpr<E1, E2>(lhs.Self(), rhs.Self());
    }

    template <typename E>
    [[nodiscard]] auto operator!(const Expression<E> &expr)
    {
        return LogicalNotExpr<E>(expr.Self());
    }

    // Free helpers
    template <typename Class, typename MemberType, typename Value>
    [[nodiscard]] auto In(ColumnExpr<Class, MemberType> col, const std::vector<Value> &values)
    {
        return col.In(values);
    }

    template <typename Class, typename MemberType, typename Value>
    [[nodiscard]] auto In(ColumnExpr<Class, MemberType> col, std::initializer_list<Value> values)
    {
        return col.In(values);
    }

    template <typename Class, typename MemberType, typename Val>
    [[nodiscard]] auto Like(ColumnExpr<Class, MemberType> col, Val &&pattern)
    {
        return col.Like(std::forward<Val>(pattern));
    }

    namespace detail
    {
        template <typename T>
        struct IsColumnExpr : std::false_type
        {
        };

        template <typename Class, typename MemberType>
        struct IsColumnExpr<ColumnExpr<Class, MemberType>> : std::true_type
        {
        };

        template <typename T>
        inline constexpr bool is_column_expr_v = IsColumnExpr<std::decay_t<T>>::value;

        template <typename Table, typename Class, typename Type>
        constexpr auto RebindColumn(const ColumnExpr<Class, Type> &col) noexcept
        {
            if constexpr (std::is_void_v<Table>)
            {
                return col;
            }
            else
            {
                return ColumnExpr<Table, Type>(static_cast<Type Table::*>(col.member_ptr));
            }
        }

        // ---------------------------------------------------------------------
        // Compile-time ownership verification for single-table and joined queries
        // ---------------------------------------------------------------------

        template <typename Expr, typename... Tables>
        struct ExpressionOwnership : std::bool_constant<!std::is_base_of_v<Expression<Expr>, Expr>>
        {
        };

        template <typename... Tables>
        struct ExpressionOwnership<EmptyExpr, Tables...> : std::true_type
        {
        };

        template <typename Class, typename MemberType, typename... Tables>
        struct ExpressionOwnership<ColumnExpr<Class, MemberType>, Tables...>
            : std::bool_constant<((std::is_same_v<Class, Tables> || std::is_base_of_v<Class, Tables>) || ...)>
        {
        };

        template <typename Expr, typename... Tables>
        inline constexpr bool expression_ownership_v = ExpressionOwnership<std::decay_t<Expr>, Tables...>::value;

        template <typename Left, typename Right, typename Op, typename... Tables>
        struct ExpressionOwnership<BinaryExpr<Left, Right, Op>, Tables...>
            : std::bool_constant<expression_ownership_v<Left, Tables...> &&
                                 expression_ownership_v<Right, Tables...>>
        {
        };

        template <typename Left, typename Right, typename... Tables>
        struct ExpressionOwnership<LogicalAndExpr<Left, Right>, Tables...>
            : std::bool_constant<expression_ownership_v<Left, Tables...> &&
                                 expression_ownership_v<Right, Tables...>>
        {
        };

        template <typename Left, typename Right, typename... Tables>
        struct ExpressionOwnership<LogicalOrExpr<Left, Right>, Tables...>
            : std::bool_constant<expression_ownership_v<Left, Tables...> &&
                                 expression_ownership_v<Right, Tables...>>
        {
        };

        template <typename Sub, typename... Tables>
        struct ExpressionOwnership<LogicalNotExpr<Sub>, Tables...>
            : ExpressionOwnership<std::decay_t<Sub>, Tables...>
        {
        };

        template <typename Class, typename MemberType, typename Value, typename... Tables>
        struct ExpressionOwnership<InExpr<Class, MemberType, Value>, Tables...>
            : std::bool_constant<expression_ownership_v<ColumnExpr<Class, MemberType>, Tables...> &&
                                 expression_ownership_v<Value, Tables...>>
        {
        };

        template <typename Class, typename MemberType, typename... Tables>
        struct ExpressionOwnership<IsNullExpr<Class, MemberType>, Tables...>
            : ExpressionOwnership<ColumnExpr<Class, MemberType>, Tables...>
        {
        };

        template <typename Class, typename MemberType, typename... Tables>
        struct ExpressionOwnership<IsNotNullExpr<Class, MemberType>, Tables...>
            : ExpressionOwnership<ColumnExpr<Class, MemberType>, Tables...>
        {
        };

        template <typename Class, typename MemberType, typename Low, typename High, typename... Tables>
        struct ExpressionOwnership<BetweenExpr<Class, MemberType, Low, High>, Tables...>
            : std::bool_constant<expression_ownership_v<ColumnExpr<Class, MemberType>, Tables...> &&
                                 expression_ownership_v<Low, Tables...> &&
                                 expression_ownership_v<High, Tables...>>
        {
        };

        /// @brief Resolves which table in a 2-table JOIN owns a member or ColumnExpr.
        template <typename T1, typename T2, typename Owner>
        struct ResolveJoinTable
        {
            static constexpr bool isLeft = std::is_same_v<Owner, T1> ||
                                           (!std::is_same_v<Owner, T2> && std::is_base_of_v<Owner, T1>);
            static constexpr bool isRight = std::is_same_v<Owner, T2> ||
                                            (!std::is_same_v<Owner, T1> && std::is_base_of_v<Owner, T2>);
            static_assert(isLeft != isRight,
                          "Join column must unambiguously identify one table; cast shared base members to T1 or T2");
            using type = std::conditional_t<isLeft, T1, T2>;
        };

        // ---------------------------------------------------------------------
        // Dialect-aware WHERE rendering & parameter binding
        // ---------------------------------------------------------------------

        template <typename Table, SqlDialect Dialect, typename Class, typename MemberType>
        void AppendColumnRef(const ColumnExpr<Class, MemberType> &col,
                             SqlBuilder<Dialect> &builder,
                             bool qualifyWithTableName)
        {
            const auto rebound = RebindColumn<Table>(col);
            if (qualifyWithTableName)
            {
                using ResolvedTable = std::conditional_t<std::is_void_v<Table>, Class, Table>;
                builder.Ident(TableTraits<ResolvedTable>::name, "table").Raw('.');
            }
            builder.Ident(rebound.ColumnName());
        }

        template <typename Table = void, SqlDialect Dialect, typename Expr>
        void AppendWhereSql(const Expr &expr, SqlBuilder<Dialect> &builder, bool qualifyWithTableName = false)
        {
            using E = std::decay_t<Expr>;
            if constexpr (std::is_same_v<E, EmptyExpr>)
            {
                return;
            }
            else if constexpr (requires { expr.column; expr.values; expr.is_not; })
            {
                if (expr.values.empty())
                {
                    builder.Raw(expr.is_not ? Dialect::AlwaysTrueSql() : Dialect::AlwaysFalseSql());
                    return;
                }
                AppendColumnRef<Table>(expr.column, builder, qualifyWithTableName);
                builder.Raw(expr.is_not ? " NOT IN (" : " IN (");
                for (size_t i = 0; i < expr.values.size(); ++i)
                {
                    if (i != 0)
                    {
                        builder.Raw(", ");
                    }
                    builder.Param();
                }
                builder.Raw(')');
            }
            else if constexpr (requires { expr.column; E::kIsNullCheck; })
            {
                AppendColumnRef<Table>(expr.column, builder, qualifyWithTableName);
                builder.Raw(E::kIsNullCheck ? " IS NULL" : " IS NOT NULL");
            }
            else if constexpr (requires { expr.column; expr.low; expr.high; })
            {
                const auto col = RebindColumn<Table>(expr.column);
                col.CheckOperation("BETWEEN");
                AppendColumnRef<Table>(expr.column, builder, qualifyWithTableName);
                builder.Raw(" BETWEEN ").Param().Raw(" AND ").Param();
            }
            else if constexpr (requires { expr.left; expr.right; expr.op; })
            {
                const auto left = RebindColumn<Table>(expr.left);
                left.CheckOperation(decltype(expr.op)::kSymbol);
                AppendColumnRef<Table>(expr.left, builder, qualifyWithTableName);
                builder.Raw(' ').Raw(decltype(expr.op)::kSymbol).Raw(' ');

                if constexpr (is_column_expr_v<decltype(expr.right)>)
                {
                    const auto right = RebindColumn<Table>(expr.right);
                    left.CheckOperation("column comparison");
                    right.CheckOperation("column comparison");
                    AppendColumnRef<Table>(expr.right, builder, qualifyWithTableName);
                }
                else
                {
                    builder.Param();
                }
            }
            else if constexpr (requires { expr.left; expr.right; })
            {
                builder.Raw('(');
                AppendWhereSql<Table>(expr.left, builder, qualifyWithTableName);
                if constexpr (std::is_same_v<E, LogicalAndExpr<decltype(expr.left), decltype(expr.right)>>)
                {
                    builder.Raw(" AND ");
                }
                else
                {
                    builder.Raw(" OR ");
                }
                AppendWhereSql<Table>(expr.right, builder, qualifyWithTableName);
                builder.Raw(')');
            }
            else if constexpr (requires { expr.sub; })
            {
                builder.Raw("NOT (");
                AppendWhereSql<Table>(expr.sub, builder, qualifyWithTableName);
                builder.Raw(')');
            }
        }

        /// @brief Renders a WHERE expression over a 2-table JOIN with qualified table prefixes.
        template <typename T1, typename T2, SqlDialect Dialect, typename Expr>
        void AppendJoinWhereSql(const Expr &expr, SqlBuilder<Dialect> &builder)
        {
            using E = std::decay_t<Expr>;
            if constexpr (std::is_same_v<E, EmptyExpr>)
            {
                return;
            }
            else if constexpr (requires { expr.column; expr.values; expr.is_not; })
            {
                using ColTable = typename ResolveJoinTable<T1, T2, typename decltype(expr.column)::class_type>::type;
                AppendWhereSql<ColTable>(expr, builder, true);
            }
            else if constexpr (requires { expr.column; E::kIsNullCheck; })
            {
                using ColTable = typename ResolveJoinTable<T1, T2, typename decltype(expr.column)::class_type>::type;
                AppendWhereSql<ColTable>(expr, builder, true);
            }
            else if constexpr (requires { expr.column; expr.low; expr.high; })
            {
                using ColTable = typename ResolveJoinTable<T1, T2, typename decltype(expr.column)::class_type>::type;
                AppendWhereSql<ColTable>(expr, builder, true);
            }
            else if constexpr (requires { expr.left; expr.right; expr.op; })
            {
                using LeftTable = typename ResolveJoinTable<T1, T2, typename decltype(expr.left)::class_type>::type;
                const auto left = RebindColumn<LeftTable>(expr.left);
                left.CheckOperation(decltype(expr.op)::kSymbol);
                AppendColumnRef<LeftTable>(expr.left, builder, true);
                builder.Raw(' ').Raw(decltype(expr.op)::kSymbol).Raw(' ');
                if constexpr (is_column_expr_v<decltype(expr.right)>)
                {
                    using RightTable = typename ResolveJoinTable<T1, T2, typename decltype(expr.right)::class_type>::type;
                    const auto right = RebindColumn<RightTable>(expr.right);
                    left.CheckOperation("column comparison");
                    right.CheckOperation("column comparison");
                    AppendColumnRef<RightTable>(expr.right, builder, true);
                }
                else
                {
                    builder.Param();
                }
            }
            else if constexpr (requires { expr.left; expr.right; })
            {
                builder.Raw('(');
                AppendJoinWhereSql<T1, T2>(expr.left, builder);
                if constexpr (std::is_same_v<E, LogicalAndExpr<decltype(expr.left), decltype(expr.right)>>)
                {
                    builder.Raw(" AND ");
                }
                else
                {
                    builder.Raw(" OR ");
                }
                AppendJoinWhereSql<T1, T2>(expr.right, builder);
                builder.Raw(')');
            }
            else if constexpr (requires { expr.sub; })
            {
                builder.Raw("NOT (");
                AppendJoinWhereSql<T1, T2>(expr.sub, builder);
                builder.Raw(')');
            }
        }

        template <typename Table = void, ParameterBinder Binder, typename Expr>
        void BindWhereParams(const Expr &expr, Binder &binder, int &bindIndex)
        {
            using E = std::decay_t<Expr>;
            if constexpr (std::is_same_v<E, EmptyExpr>)
            {
                return;
            }
            else if constexpr (requires { expr.column; expr.values; expr.is_not; })
            {
                const auto col = RebindColumn<Table>(expr.column);
                for (const auto &v : expr.values)
                {
                    col.BindValue(binder, bindIndex++, v);
                }
            }
            else if constexpr (requires { expr.column; E::kIsNullCheck; })
            {
                return;
            }
            else if constexpr (requires { expr.column; expr.low; expr.high; })
            {
                const auto col = RebindColumn<Table>(expr.column);
                col.CheckOperation("BETWEEN");
                col.BindValue(binder, bindIndex++, expr.low);
                col.BindValue(binder, bindIndex++, expr.high);
            }
            else if constexpr (requires { expr.left; expr.right; expr.op; })
            {
                const auto left = RebindColumn<Table>(expr.left);
                left.CheckOperation(decltype(expr.op)::kSymbol);
                if constexpr (!is_column_expr_v<decltype(expr.right)>)
                {
                    left.BindValue(binder, bindIndex++, expr.right);
                }
                else
                {
                    const auto right = RebindColumn<Table>(expr.right);
                    left.CheckOperation("column comparison");
                    right.CheckOperation("column comparison");
                }
            }
            else if constexpr (requires { expr.left; expr.right; })
            {
                BindWhereParams<Table>(expr.left, binder, bindIndex);
                BindWhereParams<Table>(expr.right, binder, bindIndex);
            }
            else if constexpr (requires { expr.sub; })
            {
                BindWhereParams<Table>(expr.sub, binder, bindIndex);
            }
        }

        template <typename T1, typename T2, ParameterBinder Binder, typename Expr>
        void BindJoinWhereParams(const Expr &expr, Binder &binder, int &bindIndex)
        {
            using E = std::decay_t<Expr>;
            if constexpr (std::is_same_v<E, EmptyExpr>)
            {
                return;
            }
            else if constexpr (requires { expr.column; expr.values; expr.is_not; })
            {
                using ColTable = typename ResolveJoinTable<T1, T2, typename decltype(expr.column)::class_type>::type;
                BindWhereParams<ColTable>(expr, binder, bindIndex);
            }
            else if constexpr (requires { expr.column; E::kIsNullCheck; })
            {
                return;
            }
            else if constexpr (requires { expr.column; expr.low; expr.high; })
            {
                using ColTable = typename ResolveJoinTable<T1, T2, typename decltype(expr.column)::class_type>::type;
                BindWhereParams<ColTable>(expr, binder, bindIndex);
            }
            else if constexpr (requires { expr.left; expr.right; expr.op; })
            {
                using LeftTable = typename ResolveJoinTable<T1, T2, typename decltype(expr.left)::class_type>::type;
                const auto left = RebindColumn<LeftTable>(expr.left);
                left.CheckOperation(decltype(expr.op)::kSymbol);
                if constexpr (!is_column_expr_v<decltype(expr.right)>)
                {
                    left.BindValue(binder, bindIndex++, expr.right);
                }
            }
            else if constexpr (requires { expr.left; expr.right; })
            {
                BindJoinWhereParams<T1, T2>(expr.left, binder, bindIndex);
                BindJoinWhereParams<T1, T2>(expr.right, binder, bindIndex);
            }
            else if constexpr (requires { expr.sub; })
            {
                BindJoinWhereParams<T1, T2>(expr.sub, binder, bindIndex);
            }
        }
    } // namespace detail
} // namespace tessera
