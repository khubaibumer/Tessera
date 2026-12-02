// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file sql_builder.hpp
/// @brief Lightweight dialect-aware SQL string builder with automatic parameter numbering (? vs $N).

#include "dialect_concepts.hpp"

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
        using dialect_type = Dialect;

        explicit SqlBuilder(size_t reserveBytes = 128)
        {
            sql_.reserve(reserveBytes);
        }

        SqlBuilder &Raw(std::string_view fragment)
        {
            sql_.append(fragment);
            return *this;
        }

        SqlBuilder &Raw(char c)
        {
            sql_.push_back(c);
            return *this;
        }

        SqlBuilder &Ident(std::string_view identifier, std::string_view kind = "column")
        {
            detail::ValidateSqlIdentifier(identifier, Dialect::kQuoteChar, kind);
            Dialect::AppendQuotedIdentifier(sql_, identifier);
            return *this;
        }

        SqlBuilder &QualifiedTable(std::string_view tableName, bool isTemp = false)
        {
            detail::ValidateSqlIdentifier(tableName, Dialect::kQuoteChar, "table");
            Dialect::AppendQualifiedTable(sql_, tableName, isTemp);
            return *this;
        }

        SqlBuilder &Param()
        {
            Dialect::AppendPlaceholder(sql_, ++paramIndex_);
            return *this;
        }

        SqlBuilder &Pagination(std::optional<size_t> limit, std::optional<size_t> offset)
        {
            Dialect::AppendPagination(sql_, limit, offset);
            return *this;
        }

        SqlBuilder &UpsertConflict(const std::vector<std::string> &conflictCols,
                                   const std::vector<std::string> &updateCols)
        {
            Dialect::AppendUpsertConflict(sql_, conflictCols, updateCols);
            return *this;
        }

        [[nodiscard]] int ParameterCount() const noexcept { return paramIndex_; }
        [[nodiscard]] const std::string &View() const noexcept { return sql_; }
        [[nodiscard]] std::string &MutableSql() noexcept { return sql_; }

        [[nodiscard]] std::string Finish() && noexcept { return std::move(sql_); }
        [[nodiscard]] std::string Str() const { return sql_; }

    private:
        std::string sql_;
        int paramIndex_ = 0;
    };
} // namespace tessera
