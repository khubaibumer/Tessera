// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file sqlite_dialect.hpp
/// @brief Zero-overhead compile-time SQL dialect policy for SQLite 3.

#include "dialect_concepts.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tessera
{
    /// @brief SQLite 3 SQL dialect policy (default dialect in Tessera).
    struct SqliteDialect
    {
        static constexpr std::string_view kName = "sqlite";
        static constexpr char kQuoteChar = '"';
        static constexpr bool kIndexedPlaceholders = false;
        static constexpr bool kSupportsReturning = true;
        static constexpr bool kAutoIncUsesNullBind = true;
        static constexpr bool kSupportsWithoutRowid = true;
        static constexpr bool kInlineTableIndexes = false;
        static constexpr std::string_view kDefaultSchema = "main";
        static constexpr std::string_view kTempSchema = "temp";

        [[nodiscard]] static constexpr std::string_view TypeName(SqlType type) noexcept
        {
            switch (type)
            {
                case SqlType::Boolean:
                case SqlType::Int8:
                case SqlType::Int16:
                case SqlType::Int32:
                case SqlType::Int64:
                case SqlType::UInt8:
                case SqlType::UInt16:
                case SqlType::UInt32:
                case SqlType::UInt64:
                case SqlType::Timestamp:
                    return "INTEGER";
                case SqlType::Float32:
                case SqlType::Float64:
                    return "REAL";
                case SqlType::Text:
                    return "TEXT";
                case SqlType::Blob:
                    return "BLOB";
            }
            return "TEXT";
        }

        [[nodiscard]] static constexpr std::string_view KeyedTextTypeName() noexcept
        {
            return "TEXT";
        }

        [[nodiscard]] static constexpr std::string_view AutoIncrementClause() noexcept
        {
            return "PRIMARY KEY AUTOINCREMENT";
        }

        [[nodiscard]] static constexpr std::string_view ScalarMaxFunc() noexcept
        {
            return "MAX";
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
            sql.push_back('"');
            sql.append(name);
            sql.push_back('"');
        }

        static void AppendQualifiedTable(std::string &sql, std::string_view tableName, bool isTemp)
        {
            sql.append(isTemp ? "\"temp\"." : "\"main\".");
            AppendQuotedIdentifier(sql, tableName);
        }

        static void AppendCreateTablePrefix(std::string &sql, std::string_view tableName, bool isTemp)
        {
            sql.append(isTemp ? "CREATE TEMP TABLE IF NOT EXISTS " : "CREATE TABLE IF NOT EXISTS ");
            AppendQuotedIdentifier(sql, tableName);
        }

        static void AppendCreateIndex(std::string &sql,
                                      std::string_view indexName,
                                      std::string_view tableName,
                                      const std::vector<std::string> &columns,
                                      bool unique,
                                      bool isTemp)
        {
            sql.append(unique ? "CREATE UNIQUE INDEX IF NOT EXISTS " : "CREATE INDEX IF NOT EXISTS ");
            sql.append(isTemp ? "\"temp\"." : "\"main\".");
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
                // SQLite requires LIMIT -1 when OFFSET is specified without an explicit LIMIT.
                sql.append(" LIMIT -1");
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
            sql.append(" ON CONFLICT(");
            for (size_t i = 0; i < conflictCols.size(); ++i)
            {
                if (i != 0)
                {
                    sql.append(", ");
                }
                AppendQuotedIdentifier(sql, conflictCols[i]);
            }
            sql.append(") ");
            if (updateCols.empty())
            {
                sql.append("DO NOTHING");
                return;
            }
            sql.append("DO UPDATE SET ");
            for (size_t i = 0; i < updateCols.size(); ++i)
            {
                if (i != 0)
                {
                    sql.append(", ");
                }
                AppendQuotedIdentifier(sql, updateCols[i]);
                sql.append(" = excluded.");
                AppendQuotedIdentifier(sql, updateCols[i]);
            }
        }

        static void AppendSequenceSeedUpsert(std::string &sql,
                                             std::string_view tableName,
                                             std::string_view keyCol,
                                             std::string_view valCol)
        {
            sql.append(" ON CONFLICT(");
            AppendQuotedIdentifier(sql, keyCol);
            sql.append(") DO UPDATE SET ");
            AppendQuotedIdentifier(sql, valCol);
            sql.append(" = MAX(");
            AppendQuotedIdentifier(sql, tableName);
            sql.push_back('.');
            AppendQuotedIdentifier(sql, valCol);
            sql.append(", excluded.");
            AppendQuotedIdentifier(sql, valCol);
            sql.push_back(')');
        }

        [[nodiscard]] static constexpr std::string_view BeginWriteTransactionSql() noexcept
        {
            return "BEGIN IMMEDIATE TRANSACTION;";
        }

        [[nodiscard]] static constexpr std::string_view BeginReadTransactionSql() noexcept
        {
            return "BEGIN DEFERRED TRANSACTION;";
        }

        [[nodiscard]] static constexpr std::string_view CommitTransactionSql() noexcept
        {
            return "COMMIT TRANSACTION;";
        }

        [[nodiscard]] static constexpr std::string_view RollbackTransactionSql() noexcept
        {
            return "ROLLBACK TRANSACTION;";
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
            std::string sql = "DROP TABLE IF EXISTS ";
            AppendQualifiedTable(sql, tableName, isTemp);
            sql.push_back(';');
            return sql;
        }
    };

    static_assert(SqlDialect<SqliteDialect>);
} // namespace tessera
