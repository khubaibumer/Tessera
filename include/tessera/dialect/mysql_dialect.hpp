// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file mysql_dialect.hpp
/// @brief Zero-overhead compile-time SQL dialect policy for MySQL 8+ and MariaDB (no libmysqlclient dependency).

#include "dialect_concepts.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tessera
{
    /// @brief MySQL / MariaDB SQL dialect policy (backtick quoting, `?` placeholders, AUTO_INCREMENT,
    ///        ON DUPLICATE KEY UPDATE, VARCHAR(255) keyed strings, inline table indexes).
    struct MysqlDialect
    {
        static constexpr std::string_view kName = "mysql";
        static constexpr char kQuoteChar = '`';
        static constexpr bool kIndexedPlaceholders = false;
        static constexpr bool kSupportsReturning = false;
        static constexpr bool kAutoIncUsesNullBind = false;
        static constexpr bool kSupportsWithoutRowid = false;
        static constexpr bool kInlineTableIndexes = true;
        static constexpr std::string_view kDefaultSchema = "";
        static constexpr std::string_view kTempSchema = "";

        [[nodiscard]] static constexpr std::string_view TypeName(SqlType type) noexcept
        {
            switch (type)
            {
                case SqlType::Boolean:   return "TINYINT(1)";
                case SqlType::Int8:      return "TINYINT";
                case SqlType::Int16:
                case SqlType::UInt8:     return "SMALLINT";
                case SqlType::Int32:
                case SqlType::UInt16:    return "INT";
                case SqlType::Int64:
                case SqlType::UInt32:
                case SqlType::UInt64:
                case SqlType::Timestamp: return "BIGINT";
                case SqlType::Float32:   return "FLOAT";
                case SqlType::Float64:   return "DOUBLE";
                case SqlType::Text:      return "TEXT";
                case SqlType::Blob:      return "LONGBLOB";
            }
            return "TEXT";
        }

        /// @brief MySQL forbids unbounded TEXT columns in PRIMARY KEY / UNIQUE / INDEX definitions.
        [[nodiscard]] static constexpr std::string_view KeyedTextTypeName() noexcept
        {
            return "VARCHAR(255)";
        }

        [[nodiscard]] static constexpr std::string_view AutoIncrementClause() noexcept
        {
            return "AUTO_INCREMENT PRIMARY KEY";
        }

        [[nodiscard]] static constexpr std::string_view ScalarMaxFunc() noexcept
        {
            return "GREATEST";
        }

        [[nodiscard]] static constexpr std::string_view ReferentialActionSql(ReferentialAction action) noexcept
        {
            return detail::AnsiReferentialActionSql(action);
        }

        [[nodiscard]] static constexpr std::string_view AlwaysTrueSql() noexcept { return "1 = 1"; }
        [[nodiscard]] static constexpr std::string_view AlwaysFalseSql() noexcept { return "1 = 0"; }

        static void AppendPlaceholder(std::string &sql, int)
        {
            sql.push_back('?');
        }

        static void AppendQuotedIdentifier(std::string &sql, std::string_view name)
        {
            sql.push_back('`');
            sql.append(name);
            sql.push_back('`');
        }

        static void AppendQualifiedTable(std::string &sql, std::string_view tableName, bool /*isTemp*/)
        {
            AppendQuotedIdentifier(sql, tableName);
        }

        static void AppendCreateTablePrefix(std::string &sql, std::string_view tableName, bool isTemp)
        {
            sql.append(isTemp ? "CREATE TEMPORARY TABLE IF NOT EXISTS " : "CREATE TABLE IF NOT EXISTS ");
            AppendQuotedIdentifier(sql, tableName);
        }

        static void AppendCreateIndex(std::string &sql,
                                      std::string_view indexName,
                                      std::string_view tableName,
                                      const std::vector<std::string> &columns,
                                      bool unique,
                                      bool /*isTemp*/)
        {
            sql.append(unique ? "CREATE UNIQUE INDEX " : "CREATE INDEX ");
            AppendQuotedIdentifier(sql, indexName);
            sql.append(" ON ");
            AppendQuotedIdentifier(sql, tableName);
            sql.append(" (");
            for (size_t i = 0; i < columns.size(); ++i)
            {
                if (i != 0)
                {
                    sql.append(", ");
                }
                AppendQuotedIdentifier(sql, columns[i]);
            }
            sql.append(");");
        }

        static void AppendPagination(std::string &sql, std::optional<size_t> limit, std::optional<size_t> offset)
        {
            if (limit)
            {
                sql.append(" LIMIT ");
                sql.append(std::to_string(*limit));
            }
            else if (offset)
            {
                // MySQL requires an explicit LIMIT when OFFSET is specified.
                sql.append(" LIMIT 18446744073709551615");
            }
            if (offset)
            {
                sql.append(" OFFSET ");
                sql.append(std::to_string(*offset));
            }
        }

        static void AppendUpsertConflict(std::string &sql,
                                         const std::vector<std::string> &conflictCols,
                                         const std::vector<std::string> &updateCols)
        {
            sql.append(" ON DUPLICATE KEY UPDATE ");
            if (updateCols.empty())
            {
                // Standard MySQL no-op update when all columns are part of the conflict key.
                const std::string_view noopCol = conflictCols.empty() ? std::string_view("id") : conflictCols.front();
                AppendQuotedIdentifier(sql, noopCol);
                sql.append(" = ");
                AppendQuotedIdentifier(sql, noopCol);
                return;
            }
            for (size_t i = 0; i < updateCols.size(); ++i)
            {
                if (i != 0)
                {
                    sql.append(", ");
                }
                AppendQuotedIdentifier(sql, updateCols[i]);
                sql.append(" = VALUES(");
                AppendQuotedIdentifier(sql, updateCols[i]);
                sql.push_back(')');
            }
        }

        static void AppendSequenceSeedUpsert(std::string &sql,
                                             std::string_view /*tableName*/,
                                             std::string_view /*keyCol*/,
                                             std::string_view valCol)
        {
            sql.append(" ON DUPLICATE KEY UPDATE ");
            AppendQuotedIdentifier(sql, valCol);
            sql.append(" = GREATEST(");
            AppendQuotedIdentifier(sql, valCol);
            sql.append(", VALUES(");
            AppendQuotedIdentifier(sql, valCol);
            sql.append("))");
        }

        [[nodiscard]] static constexpr std::string_view BeginWriteTransactionSql() noexcept
        {
            return "START TRANSACTION;";
        }

        [[nodiscard]] static constexpr std::string_view BeginReadTransactionSql() noexcept
        {
            return "START TRANSACTION READ ONLY;";
        }

        [[nodiscard]] static constexpr std::string_view CommitTransactionSql() noexcept
        {
            return "COMMIT;";
        }

        [[nodiscard]] static constexpr std::string_view RollbackTransactionSql() noexcept
        {
            return "ROLLBACK;";
        }

        [[nodiscard]] static std::string SavepointSql(std::string_view name)
        {
            return "SAVEPOINT " + std::string(name) + ";";
        }

        [[nodiscard]] static std::string ReleaseSavepointSql(std::string_view name)
        {
            return "RELEASE SAVEPOINT " + std::string(name) + ";";
        }

        [[nodiscard]] static std::string RollbackToSavepointSql(std::string_view name)
        {
            return "ROLLBACK TO SAVEPOINT " + std::string(name) + "; RELEASE SAVEPOINT " + std::string(name) + ";";
        }

        [[nodiscard]] static std::string DropTableSql(std::string_view tableName, bool isTemp)
        {
            std::string sql = isTemp ? "DROP TEMPORARY TABLE IF EXISTS " : "DROP TABLE IF EXISTS ";
            AppendQuotedIdentifier(sql, tableName);
            sql.push_back(';');
            return sql;
        }
    };

    static_assert(SqlDialect<MysqlDialect>);
} // namespace tessera
