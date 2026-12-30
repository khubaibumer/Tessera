// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file dialect_concepts.hpp
/// @brief Zero-overhead compile-time SQL dialect policy concept for multi-engine support.

#include "../core/metadata.hpp"
#include "../core/wire_concepts.hpp"

#include <concepts>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tessera
{
    /// @brief Compile-time contract implemented by every SQL dialect policy (SQLite, PostgreSQL, etc.).
    ///
    /// Dialects are stateless policy types whose methods are statically resolved and inlined,
    /// incurring zero runtime overhead.
    template <typename D>
    concept SqlDialect = requires(std::string &sql,
                                  SqlType sqlType,
                                  ReferentialAction action,
                                  int paramIndex,
                                  std::string_view name,
                                  std::string_view tableName,
                                  bool flag,
                                  const std::vector<std::string> &cols,
                                  std::optional<size_t> optSize) {
        { D::kName } -> std::convertible_to<std::string_view>;
        { D::kQuoteChar } -> std::convertible_to<char>;
        { D::kIndexedPlaceholders } -> std::convertible_to<bool>;
        { D::kSupportsReturning } -> std::convertible_to<bool>;
        { D::kAutoIncUsesNullBind } -> std::convertible_to<bool>;
        { D::kSupportsWithoutRowid } -> std::convertible_to<bool>;
        { D::kInlineTableIndexes } -> std::convertible_to<bool>;
        { D::kDefaultSchema } -> std::convertible_to<std::string_view>;
        { D::kTempSchema } -> std::convertible_to<std::string_view>;

        { D::TypeName(sqlType) } -> std::convertible_to<std::string_view>;
        { D::KeyedTextTypeName() } -> std::convertible_to<std::string_view>;
        { D::AutoIncrementClause() } -> std::convertible_to<std::string_view>;
        { D::ScalarMaxFunc() } -> std::convertible_to<std::string_view>;
        { D::ReferentialActionSql(action) } -> std::convertible_to<std::string_view>;
        { D::AlwaysTrueSql() } -> std::convertible_to<std::string_view>;
        { D::AlwaysFalseSql() } -> std::convertible_to<std::string_view>;

        { D::AppendPlaceholder(sql, paramIndex) } -> std::same_as<void>;
        { D::AppendQuotedIdentifier(sql, name) } -> std::same_as<void>;
        { D::AppendQualifiedTable(sql, tableName, flag) } -> std::same_as<void>;
        { D::AppendCreateTablePrefix(sql, tableName, flag) } -> std::same_as<void>;
        { D::AppendCreateIndex(sql, name, tableName, cols, flag, flag) } -> std::same_as<void>;
        { D::AppendPagination(sql, optSize, optSize) } -> std::same_as<void>;
        { D::AppendUpsertConflict(sql, cols, cols) } -> std::same_as<void>;
        { D::AppendSequenceSeedUpsert(sql, tableName, name, name) } -> std::same_as<void>;

        { D::BeginWriteTransactionSql() } -> std::convertible_to<std::string_view>;
        { D::BeginReadTransactionSql() } -> std::convertible_to<std::string_view>;
        { D::CommitTransactionSql() } -> std::convertible_to<std::string_view>;
        { D::RollbackTransactionSql() } -> std::convertible_to<std::string_view>;
        { D::SavepointSql(name) } -> std::same_as<std::string>;
        { D::ReleaseSavepointSql(name) } -> std::same_as<std::string>;
        { D::RollbackToSavepointSql(name) } -> std::same_as<std::string>;
        { D::DropTableSql(tableName, flag) } -> std::same_as<std::string>;
    };

    namespace detail
    {
        /// @brief Validates a SQL identifier against empty names, embedded NULs, and dialect quote chars.
        inline void ValidateSqlIdentifier(std::string_view identifier, char quoteChar, std::string_view kind)
        {
            if (identifier.empty())
            {
                throw std::invalid_argument("Invalid empty SQL " + std::string(kind) + " identifier");
            }
            for (const char c : identifier)
            {
                if (c == '\0' || c == quoteChar)
                {
                    throw std::invalid_argument("Invalid character in SQL " + std::string(kind) + " identifier");
                }
            }
        }

        /// @brief Standard ANSI SQL referential action keywords shared across dialects.
        [[nodiscard]] constexpr std::string_view AnsiReferentialActionSql(ReferentialAction action) noexcept
        {
            switch (action)
            {
                case ReferentialAction::NoAction:   return "NO ACTION";
                case ReferentialAction::Restrict:   return "RESTRICT";
                case ReferentialAction::Cascade:    return "CASCADE";
                case ReferentialAction::SetNull:    return "SET NULL";
                case ReferentialAction::SetDefault: return "SET DEFAULT";
            }
            return "NO ACTION";
        }

        /// @brief Case-insensitive parser converting a backend SQL action string to ReferentialAction.
        [[nodiscard]] inline ReferentialAction ParseReferentialAction(std::string_view action) noexcept
        {
            auto eq = [](std::string_view a, std::string_view b) noexcept
            {
                if (a.size() != b.size())
                {
                    return false;
                }
                for (size_t i = 0; i < a.size(); ++i)
                {
                    const char ca = (a[i] >= 'a' && a[i] <= 'z') ? static_cast<char>(a[i] - 'a' + 'A') : a[i];
                    const char cb = (b[i] >= 'a' && b[i] <= 'z') ? static_cast<char>(b[i] - 'a' + 'A') : b[i];
                    if (ca != cb)
                    {
                        return false;
                    }
                }
                return true;
            };

            if (eq(action, "CASCADE") || eq(action, "c"))
            {
                return ReferentialAction::Cascade;
            }
            if (eq(action, "RESTRICT") || eq(action, "r"))
            {
                return ReferentialAction::Restrict;
            }
            if (eq(action, "SET NULL") || eq(action, "n"))
            {
                return ReferentialAction::SetNull;
            }
            if (eq(action, "SET DEFAULT") || eq(action, "d"))
            {
                return ReferentialAction::SetDefault;
            }
            return ReferentialAction::NoAction;
        }
    } // namespace detail
} // namespace tessera
