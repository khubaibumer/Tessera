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
        /// @brief Downcasts this CRTP base to its concrete derived expression node.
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

    /// @brief SQL equality (`=`) comparison operator tag.
    struct OpEq   { static constexpr std::string_view kSymbol = "=";    ///< SQL operator token.
    };
    /// @brief SQL inequality (`!=`) comparison operator tag.
    struct OpNeq  { static constexpr std::string_view kSymbol = "!=";   ///< SQL operator token.
    };
    /// @brief SQL greater-than (`>`) comparison operator tag.
    struct OpGt   { static constexpr std::string_view kSymbol = ">";    ///< SQL operator token.
    };
    /// @brief SQL greater-than-or-equal (`>=`) comparison operator tag.
    struct OpGte  { static constexpr std::string_view kSymbol = ">=";   ///< SQL operator token.
    };
    /// @brief SQL less-than (`<`) comparison operator tag.
    struct OpLt   { static constexpr std::string_view kSymbol = "<";    ///< SQL operator token.
    };
    /// @brief SQL less-than-or-equal (`<=`) comparison operator tag.
    struct OpLte  { static constexpr std::string_view kSymbol = "<=";   ///< SQL operator token.
    };
    /// @brief SQL pattern-matching (`LIKE`) operator tag.
    struct OpLike { static constexpr std::string_view kSymbol = "LIKE"; ///< SQL operator token.
    };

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
        /// @brief Struct or class declaring the referenced member.
        using class_type = Class;
        /// @brief Value type of the referenced member.
        using value_type = MemberType;

        /// @brief Pointer-to-member identifying the mapped column.
        MemberType Class::*member_ptr;

        /// @brief Constructs a column reference from a pointer-to-member.
        explicit constexpr ColumnExpr(MemberType Class::*ptr) noexcept
            : member_ptr(ptr)
        {
        }

        /// @brief Resolves and returns the SQL column name registered in TableTraits<Class>.
        [[nodiscard]] const char *ColumnName() const
        {
            const char *name = nullptr;
            detail::VisitField<Class>(member_ptr, [&](const auto &field) { name = field.name; });
            return name;
        }

        /// @brief Binds a value to a parameter slot using this column's codec or TypeBinding.
        template <ParameterBinder Binder, typename Value>
        void BindValue(Binder &binder, int index, const Value &value) const
        {
            detail::BindMember<Class>(member_ptr, binder, index, value);
        }

        /// @brief Validates that the requested SQL operation is permitted on this column's codec.
        void CheckOperation(std::string_view op) const
        {
            detail::CheckMemberOperation<Class>(member_ptr, op);
        }

        /// @brief Builds an `IN (...)` predicate from a vector of candidate values.
        template <typename Value>
        [[nodiscard]] auto In(const std::vector<Value> &values) const;

        /// @brief Builds an `IN (...)` predicate from an initializer list of candidate values.
        template <typename Value>
        [[nodiscard]] auto In(std::initializer_list<Value> values) const;

        /// @brief Builds a `NOT IN (...)` predicate from a vector of excluded values.
        template <typename Value>
        [[nodiscard]] auto NotIn(const std::vector<Value> &values) const;

        /// @brief Builds a `NOT IN (...)` predicate from an initializer list of excluded values.
        template <typename Value>
        [[nodiscard]] auto NotIn(std::initializer_list<Value> values) const;

        /// @brief Builds an `IS NULL` predicate for this column.
        [[nodiscard]] auto IsNull() const;
        /// @brief Builds an `IS NOT NULL` predicate for this column.
        [[nodiscard]] auto IsNotNull() const;

        /// @brief Builds a `LIKE` pattern-matching predicate for this column.
        template <typename Val>
        [[nodiscard]] auto Like(Val &&pattern) const;

        /// @brief Builds an inclusive `BETWEEN low AND high` predicate for this column.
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

    /// @brief AST node representing a SQL `IN (...)` or `NOT IN (...)` predicate.
    template <typename Class, typename MemberType, typename Value>
    struct InExpr : Expression<InExpr<Class, MemberType, Value>>
    {
        /// @brief Column tested against the candidate set.
        ColumnExpr<Class, MemberType> column;
        /// @brief Candidate values bound into the SQL placeholder list.
        std::vector<Value> values;
        /// @brief True for `NOT IN`, false for `IN`.
        bool is_not = false;

        /// @brief Constructs an IN / NOT IN predicate node.
        InExpr(ColumnExpr<Class, MemberType> col, std::vector<Value> vals, bool negated = false)
            : column(col)
            , values(std::move(vals))
            , is_not(negated)
        {
        }
    };

    /// @brief AST node representing a SQL `IS NULL` predicate.
    template <typename Class, typename MemberType>
    struct IsNullExpr : Expression<IsNullExpr<Class, MemberType>>
    {
        /// @brief Column tested for SQL NULL.
        ColumnExpr<Class, MemberType> column;
        /// @brief Compile-time marker indicating an IS NULL test.
        static constexpr bool kIsNullCheck = true;

        /// @brief Constructs an IS NULL predicate node.
        explicit constexpr IsNullExpr(ColumnExpr<Class, MemberType> col) noexcept
            : column(col)
        {
        }
    };

    /// @brief AST node representing a SQL `IS NOT NULL` predicate.
    template <typename Class, typename MemberType>
    struct IsNotNullExpr : Expression<IsNotNullExpr<Class, MemberType>>
    {
        /// @brief Column tested for non-NULL values.
        ColumnExpr<Class, MemberType> column;
        /// @brief Compile-time marker indicating an IS NOT NULL test.
        static constexpr bool kIsNullCheck = false;

        /// @brief Constructs an IS NOT NULL predicate node.
        explicit constexpr IsNotNullExpr(ColumnExpr<Class, MemberType> col) noexcept
            : column(col)
        {
        }
    };

    /// @brief AST node representing an inclusive SQL `BETWEEN low AND high` predicate.
    template <typename Class, typename MemberType, typename Low, typename High>
    struct BetweenExpr : Expression<BetweenExpr<Class, MemberType, Low, High>>
    {
        /// @brief Column tested against the inclusive range.
        ColumnExpr<Class, MemberType> column;
        /// @brief Lower bound value.
        Low low;
        /// @brief Upper bound value.
        High high;

        /// @brief Constructs a BETWEEN predicate node.
        BetweenExpr(ColumnExpr<Class, MemberType> col, Low l, High h)
            : column(col)
            , low(std::move(l))
            , high(std::move(h))
        {
        }
    };

    /// @brief AST node representing a binary SQL comparison (`=`, `!=`, `<`, `<=`, `>`, `>=`, `LIKE`).
    template <typename Left, typename Right, typename Op>
    struct BinaryExpr : Expression<BinaryExpr<Left, Right, Op>>
    {
        /// @brief Left-hand column expression.
        Left left;
        /// @brief Right-hand literal value or column expression.
        Right right;
        /// @brief Zero-size operator tag type.
        [[no_unique_address]] Op op{};

        /// @brief Constructs a binary comparison predicate node.
        BinaryExpr(Left l, Right r, Op o = {})
            : left(std::move(l))
            , right(std::move(r))
            , op(o)
        {
        }
    };

    /// @brief AST node combining two predicates with SQL `AND`.
    template <typename Left, typename Right>
    struct LogicalAndExpr : Expression<LogicalAndExpr<Left, Right>>
    {
        /// @brief Left operand predicate.
        Left left;
        /// @brief Right operand predicate.
        Right right;

        /// @brief Constructs a logical AND predicate node.
        LogicalAndExpr(Left l, Right r)
            : left(std::move(l))
            , right(std::move(r))
        {
        }
    };

    /// @brief AST node combining two predicates with SQL `OR`.
    template <typename Left, typename Right>
    struct LogicalOrExpr : Expression<LogicalOrExpr<Left, Right>>
    {
        /// @brief Left operand predicate.
        Left left;
        /// @brief Right operand predicate.
        Right right;

        /// @brief Constructs a logical OR predicate node.
        LogicalOrExpr(Left l, Right r)
            : left(std::move(l))
            , right(std::move(r))
        {
        }
    };

    /// @brief AST node negating a sub-predicate with SQL `NOT (...)`.
    template <typename Sub>
    struct LogicalNotExpr : Expression<LogicalNotExpr<Sub>>
    {
        /// @brief Predicate negated by this node.
        Sub sub;

        /// @brief Constructs a logical NOT predicate node.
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

    /// @brief Builds a SQL equality (`=`) predicate.
    template <typename T, typename M, typename Val>
    [[nodiscard]] auto operator==(ColumnExpr<T, M> col, Val &&val)
    {
        using Stored = NormalizedExprVal<Val>;
        return BinaryExpr<ColumnExpr<T, M>, Stored, OpEq>(col, Stored(std::forward<Val>(val)));
    }

    /// @brief Builds a SQL inequality (`!=`) predicate.
    template <typename T, typename M, typename Val>
    [[nodiscard]] auto operator!=(ColumnExpr<T, M> col, Val &&val)
    {
        using Stored = NormalizedExprVal<Val>;
        return BinaryExpr<ColumnExpr<T, M>, Stored, OpNeq>(col, Stored(std::forward<Val>(val)));
    }

    /// @brief Builds a SQL greater-than (`>`) predicate.
    template <typename T, typename M, typename Val>
    [[nodiscard]] auto operator>(ColumnExpr<T, M> col, Val &&val)
    {
        using Stored = NormalizedExprVal<Val>;
        return BinaryExpr<ColumnExpr<T, M>, Stored, OpGt>(col, Stored(std::forward<Val>(val)));
    }

    /// @brief Builds a SQL greater-than-or-equal (`>=`) predicate.
    template <typename T, typename M, typename Val>
    [[nodiscard]] auto operator>=(ColumnExpr<T, M> col, Val &&val)
    {
        using Stored = NormalizedExprVal<Val>;
        return BinaryExpr<ColumnExpr<T, M>, Stored, OpGte>(col, Stored(std::forward<Val>(val)));
    }

    /// @brief Builds a SQL less-than (`<`) predicate.
    template <typename T, typename M, typename Val>
    [[nodiscard]] auto operator<(ColumnExpr<T, M> col, Val &&val)
    {
        using Stored = NormalizedExprVal<Val>;
        return BinaryExpr<ColumnExpr<T, M>, Stored, OpLt>(col, Stored(std::forward<Val>(val)));
    }

    /// @brief Builds a SQL less-than-or-equal (`<=`) predicate.
    template <typename T, typename M, typename Val>
    [[nodiscard]] auto operator<=(ColumnExpr<T, M> col, Val &&val)
    {
        using Stored = NormalizedExprVal<Val>;
        return BinaryExpr<ColumnExpr<T, M>, Stored, OpLte>(col, Stored(std::forward<Val>(val)));
    }

    /// @brief Combines two predicate expressions with SQL `AND`.
    template <typename E1, typename E2>
    [[nodiscard]] auto operator&&(const Expression<E1> &lhs, const Expression<E2> &rhs)
    {
        return LogicalAndExpr<E1, E2>(lhs.Self(), rhs.Self());
    }

    /// @brief Combines two predicate expressions with SQL `OR`.
    template <typename E1, typename E2>
    [[nodiscard]] auto operator||(const Expression<E1> &lhs, const Expression<E2> &rhs)
    {
        return LogicalOrExpr<E1, E2>(lhs.Self(), rhs.Self());
    }

    /// @brief Negates a predicate expression with SQL `NOT`.
    template <typename E>
    [[nodiscard]] auto operator!(const Expression<E> &expr)
    {
        return LogicalNotExpr<E>(expr.Self());
    }

    /// @brief Free helper creating an `IN (...)` predicate from a vector.
    template <typename Class, typename MemberType, typename Value>
    [[nodiscard]] auto In(ColumnExpr<Class, MemberType> col, const std::vector<Value> &values)
    {
        return col.In(values);
    }

    /// @brief Free helper creating an `IN (...)` predicate from an initializer list.
    template <typename Class, typename MemberType, typename Value>
    [[nodiscard]] auto In(ColumnExpr<Class, MemberType> col, std::initializer_list<Value> values)
    {
        return col.In(values);
    }

    /// @brief Free helper creating a `LIKE` predicate.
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

        /// @brief Resolves which table in a variadic multi-table JOIN owns a member or ColumnExpr.
        template <typename Owner, typename... Tables>
        struct ResolveJoinedTable
        {
            static constexpr size_t kExactMatches = (size_t{std::is_same_v<Owner, Tables>} + ... + size_t{0});
            static constexpr size_t kBaseMatches = (size_t{std::is_base_of_v<Owner, Tables>} + ... + size_t{0});
            static_assert(
                kExactMatches == 1 || (kExactMatches == 0 && kBaseMatches == 1),
                "Join column must unambiguously identify one joined table; cast shared base members to a specific table type");

            template <typename First, typename... Rest>
            static consteval auto Pick() noexcept
            {
                if constexpr (kExactMatches == 1)
                {
                    if constexpr (std::is_same_v<Owner, First>)
                    {
                        return std::type_identity<First>{};
                    }
                    else
                    {
                        return Pick<Rest...>();
                    }
                }
                else
                {
                    if constexpr (std::is_base_of_v<Owner, First>)
                    {
                        return std::type_identity<First>{};
                    }
                    else
                    {
                        return Pick<Rest...>();
                    }
                }
            }

            using type = typename decltype(Pick<Tables...>())::type;
        };

        /// @brief Backwards-compatible 2-table alias for ResolveJoinedTable.
        template <typename T1, typename T2, typename Owner>
        struct ResolveJoinTable
        {
            using type = typename ResolveJoinedTable<Owner, T1, T2>::type;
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

        /// @brief Renders a WHERE expression over a multi-table JOIN with qualified table prefixes.
        template <typename... Tables, SqlDialect Dialect, typename Expr>
        void AppendJoinedWhereSql(const Expr &expr, SqlBuilder<Dialect> &builder)
        {
            using E = std::decay_t<Expr>;
            if constexpr (std::is_same_v<E, EmptyExpr>)
            {
                return;
            }
            else if constexpr (requires { expr.column; expr.values; expr.is_not; })
            {
                using ColTable = typename ResolveJoinedTable<typename decltype(expr.column)::class_type, Tables...>::type;
                AppendWhereSql<ColTable>(expr, builder, true);
            }
            else if constexpr (requires { expr.column; E::kIsNullCheck; })
            {
                using ColTable = typename ResolveJoinedTable<typename decltype(expr.column)::class_type, Tables...>::type;
                AppendWhereSql<ColTable>(expr, builder, true);
            }
            else if constexpr (requires { expr.column; expr.low; expr.high; })
            {
                using ColTable = typename ResolveJoinedTable<typename decltype(expr.column)::class_type, Tables...>::type;
                AppendWhereSql<ColTable>(expr, builder, true);
            }
            else if constexpr (requires { expr.left; expr.right; expr.op; })
            {
                using LeftTable = typename ResolveJoinedTable<typename decltype(expr.left)::class_type, Tables...>::type;
                const auto left = RebindColumn<LeftTable>(expr.left);
                left.CheckOperation(decltype(expr.op)::kSymbol);
                AppendColumnRef<LeftTable>(expr.left, builder, true);
                builder.Raw(' ').Raw(decltype(expr.op)::kSymbol).Raw(' ');
                if constexpr (is_column_expr_v<decltype(expr.right)>)
                {
                    using RightTable =
                        typename ResolveJoinedTable<typename decltype(expr.right)::class_type, Tables...>::type;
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
                AppendJoinedWhereSql<Tables...>(expr.left, builder);
                if constexpr (std::is_same_v<E, LogicalAndExpr<decltype(expr.left), decltype(expr.right)>>)
                {
                    builder.Raw(" AND ");
                }
                else
                {
                    builder.Raw(" OR ");
                }
                AppendJoinedWhereSql<Tables...>(expr.right, builder);
                builder.Raw(')');
            }
            else if constexpr (requires { expr.sub; })
            {
                builder.Raw("NOT (");
                AppendJoinedWhereSql<Tables...>(expr.sub, builder);
                builder.Raw(')');
            }
        }

        /// @brief Backwards-compatible 2-table wrapper for AppendJoinedWhereSql.
        template <typename T1, typename T2, SqlDialect Dialect, typename Expr>
        void AppendJoinWhereSql(const Expr &expr, SqlBuilder<Dialect> &builder)
        {
            AppendJoinedWhereSql<T1, T2>(expr, builder);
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

        /// @brief Binds parameters of a WHERE expression over a multi-table JOIN.
        template <typename... Tables, ParameterBinder Binder, typename Expr>
        void BindJoinedWhereParams(const Expr &expr, Binder &binder, int &bindIndex)
        {
            using E = std::decay_t<Expr>;
            if constexpr (std::is_same_v<E, EmptyExpr>)
            {
                return;
            }
            else if constexpr (requires { expr.column; expr.values; expr.is_not; })
            {
                using ColTable = typename ResolveJoinedTable<typename decltype(expr.column)::class_type, Tables...>::type;
                BindWhereParams<ColTable>(expr, binder, bindIndex);
            }
            else if constexpr (requires { expr.column; E::kIsNullCheck; })
            {
                return;
            }
            else if constexpr (requires { expr.column; expr.low; expr.high; })
            {
                using ColTable = typename ResolveJoinedTable<typename decltype(expr.column)::class_type, Tables...>::type;
                BindWhereParams<ColTable>(expr, binder, bindIndex);
            }
            else if constexpr (requires { expr.left; expr.right; expr.op; })
            {
                using LeftTable = typename ResolveJoinedTable<typename decltype(expr.left)::class_type, Tables...>::type;
                const auto left = RebindColumn<LeftTable>(expr.left);
                left.CheckOperation(decltype(expr.op)::kSymbol);
                if constexpr (!is_column_expr_v<decltype(expr.right)>)
                {
                    left.BindValue(binder, bindIndex++, expr.right);
                }
            }
            else if constexpr (requires { expr.left; expr.right; })
            {
                BindJoinedWhereParams<Tables...>(expr.left, binder, bindIndex);
                BindJoinedWhereParams<Tables...>(expr.right, binder, bindIndex);
            }
            else if constexpr (requires { expr.sub; })
            {
                BindJoinedWhereParams<Tables...>(expr.sub, binder, bindIndex);
            }
        }

        /// @brief Backwards-compatible 2-table wrapper for BindJoinedWhereParams.
        template <typename T1, typename T2, ParameterBinder Binder, typename Expr>
        void BindJoinWhereParams(const Expr &expr, Binder &binder, int &bindIndex)
        {
            BindJoinedWhereParams<T1, T2>(expr, binder, bindIndex);
        }
    } // namespace detail
} // namespace tessera
