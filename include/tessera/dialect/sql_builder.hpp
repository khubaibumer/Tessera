// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file sql_builder.hpp
/// @brief Lightweight dialect-aware SQL string builder with automatic parameter numbering (? vs $N).

#include "dialect/dialect_concepts.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tessera
{
    /// @brief Stateful SQL assembler parameterized by a compile-time SqlDialect policy.
    ///
    /// Tracks the 1-based parameter counter so queries emit `?` on SQLite/MySQL or
    /// `$1, $2, ...` on PostgreSQL automatically across WHERE, SET, IN, JOIN, and UNION ALL.
    template <SqlDialect Dialect>
    class SqlBuilder
    {
    public:
        /// @brief Active SQL dialect policy type.
        using dialect_type = Dialect;

        /// @brief Constructs a SQL builder with an initial reserved buffer size.
        explicit SqlBuilder(size_t reserveBytes = 128)
        {
            sql_.reserve(reserveBytes);
        }

        /// @brief Appends a raw SQL keyword or fragment verbatim.
        SqlBuilder &Raw(std::string_view fragment)
        {
            sql_.append(fragment);
            return *this;
        }

        /// @brief Appends a single raw SQL character verbatim.
        SqlBuilder &Raw(char c)
        {
            sql_.push_back(c);
            return *this;
        }

        /// @brief Validates and appends a dialect-quoted SQL identifier.
        SqlBuilder &Ident(std::string_view identifier, std::string_view kind = "column")
        {
            detail::ValidateSqlIdentifier(identifier, Dialect::kQuoteChar, kind);
            Dialect::AppendQuotedIdentifier(sql_, identifier);
            return *this;
        }

        /// @brief Validates and appends a schema-qualified table reference.
        SqlBuilder &QualifiedTable(std::string_view tableName, bool isTemp = false)
        {
            detail::ValidateSqlIdentifier(tableName, Dialect::kQuoteChar, "table");
            Dialect::AppendQualifiedTable(sql_, tableName, isTemp);
            return *this;
        }

        /// @brief Increments the parameter index and appends the next dialect placeholder (`?` or `$N`).
        SqlBuilder &Param()
        {
            Dialect::AppendPlaceholder(sql_, ++paramIndex_);
            return *this;
        }

        /// @brief Appends dialect-appropriate LIMIT / OFFSET pagination clauses.
        SqlBuilder &Pagination(std::optional<size_t> limit, std::optional<size_t> offset)
        {
            Dialect::AppendPagination(sql_, limit, offset);
            return *this;
        }

        /// @brief Appends the dialect-specific UPSERT conflict-resolution clause.
        SqlBuilder &UpsertConflict(const std::vector<std::string> &conflictCols,
                                   const std::vector<std::string> &updateCols)
        {
            Dialect::AppendUpsertConflict(sql_, conflictCols, updateCols);
            return *this;
        }

        /// @brief Returns the number of parameter placeholders emitted so far.
        [[nodiscard]] int ParameterCount() const noexcept { return paramIndex_; }
        /// @brief Returns a non-owning view of the accumulated SQL string.
        [[nodiscard]] const std::string &View() const noexcept { return sql_; }
        /// @brief Returns a mutable reference to the underlying SQL buffer.
        [[nodiscard]] std::string &MutableSql() noexcept { return sql_; }

        /// @brief Moves the completed SQL string out of an rvalue builder.
        [[nodiscard]] std::string Finish() && noexcept { return std::move(sql_); }
        /// @brief Returns a copy of the accumulated SQL string.
        [[nodiscard]] std::string Str() const { return sql_; }

    private:
        std::string sql_;
        int paramIndex_ = 0;
    };
} // namespace tessera
