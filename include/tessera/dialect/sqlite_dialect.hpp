// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file sqlite_dialect.hpp
/// @brief Zero-overhead compile-time SQL dialect policy for SQLite 3.

#include "dialect/dialect_concepts.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tessera
{
    /// @brief SQLite 3 SQL dialect policy (default dialect in Tessera).
    struct SqliteDialect
    {
        /// @brief Canonical dialect name.
        static constexpr std::string_view kName = "sqlite";
        /// @brief Identifier quote character (`"`).
        static constexpr char kQuoteChar = '"';
        /// @brief False because SQLite uses positional `?` placeholders.
        static constexpr bool kIndexedPlaceholders = false;
        /// @brief True for SQLite 3.35+ RETURNING clause support.
        static constexpr bool kSupportsReturning = true;
        /// @brief True because SQLite generates AUTOINCREMENT keys when NULL is bound.
        static constexpr bool kAutoIncUsesNullBind = true;
        /// @brief True because SQLite supports WITHOUT ROWID tables.
        static constexpr bool kSupportsWithoutRowid = true;
        /// @brief False because SQLite declares secondary indexes via separate CREATE INDEX statements.
        static constexpr bool kInlineTableIndexes = false;
        /// @brief Default schema qualifier (`main`).
        static constexpr std::string_view kDefaultSchema = "main";
        /// @brief Temporary table schema qualifier (`temp`).
        static constexpr std::string_view kTempSchema = "temp";

        /// @brief Maps a logical SqlType to its SQLite storage affinity name.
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

        /// @brief Returns the SQLite DDL type for keyed/indexed TEXT columns.
        [[nodiscard]] static constexpr std::string_view KeyedTextTypeName() noexcept
        {
            return "TEXT";
        }

        /// @brief Returns the SQLite inline auto-increment primary key clause.
        [[nodiscard]] static constexpr std::string_view AutoIncrementClause() noexcept
        {
            return "PRIMARY KEY AUTOINCREMENT";
        }

        /// @brief Returns SQLite's two-argument scalar maximum function name (`MAX`).
        [[nodiscard]] static constexpr std::string_view ScalarMaxFunc() noexcept
        {
            return "MAX";
        }

        /// @brief Translates a ReferentialAction to SQL keywords.
        [[nodiscard]] static constexpr std::string_view ReferentialActionSql(ReferentialAction action) noexcept
        {
            return detail::AnsiReferentialActionSql(action);
        }

        /// @brief Constant tautology predicate (`1 = 1`).
        [[nodiscard]] static constexpr std::string_view AlwaysTrueSql() noexcept { return "1 = 1"; }
        /// @brief Constant contradiction predicate (`1 = 0`).
        [[nodiscard]] static constexpr std::string_view AlwaysFalseSql() noexcept { return "1 = 0"; }

        /// @brief Appends a `?` parameter placeholder.
        static void AppendPlaceholder(std::string &sql, int)
        {
            sql.push_back('?');
        }

        /// @brief Appends a double-quoted SQLite identifier.
        static void AppendQuotedIdentifier(std::string &sql, std::string_view name)
        {
            sql.push_back('"');
            sql.append(name);
            sql.push_back('"');
        }

        /// @brief Appends `"main"."table"` or `"temp"."table"`.
        static void AppendQualifiedTable(std::string &sql, std::string_view tableName, bool isTemp)
        {
            sql.append(isTemp ? "\"temp\"." : "\"main\".");
            AppendQuotedIdentifier(sql, tableName);
        }

        /// @brief Appends `CREATE [TEMP ]TABLE IF NOT EXISTS "table"`.
        static void AppendCreateTablePrefix(std::string &sql, std::string_view tableName, bool isTemp)
        {
            sql.append(isTemp ? "CREATE TEMP TABLE IF NOT EXISTS " : "CREATE TABLE IF NOT EXISTS ");
            AppendQuotedIdentifier(sql, tableName);
        }

        /// @brief Appends a SQLite `CREATE [UNIQUE ]INDEX IF NOT EXISTS` DDL statement.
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

        /// @brief Appends SQLite LIMIT/OFFSET pagination (inserting `LIMIT -1` when OFFSET has no LIMIT).
        static void AppendPagination(std::string &sql, std::optional<size_t> limit, std::optional<size_t> offset)
        {
            if (limit)
            {
                sql.append(" LIMIT ");
                sql.append(std::to_string(*limit));
            }
            else if (offset)
            {
                sql.append(" LIMIT -1");
            }
            if (offset)
            {
                sql.append(" OFFSET ");
                sql.append(std::to_string(*offset));
            }
        }

        /// @brief Appends a SQLite `ON CONFLICT(...) DO UPDATE SET ... = excluded...` or `DO NOTHING` clause.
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

        /// @brief Appends the conflict-resolution clause used when seeding shared-sequence counters.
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

        /// @brief SQL statement beginning an immediate write transaction.
        [[nodiscard]] static constexpr std::string_view BeginWriteTransactionSql() noexcept
        {
            return "BEGIN IMMEDIATE TRANSACTION;";
        }

        /// @brief SQL statement beginning a deferred read snapshot transaction.
        [[nodiscard]] static constexpr std::string_view BeginReadTransactionSql() noexcept
        {
            return "BEGIN DEFERRED TRANSACTION;";
        }

        /// @brief SQL statement committing an active transaction.
        [[nodiscard]] static constexpr std::string_view CommitTransactionSql() noexcept
        {
            return "COMMIT TRANSACTION;";
        }

        /// @brief SQL statement rolling back an active transaction.
        [[nodiscard]] static constexpr std::string_view RollbackTransactionSql() noexcept
        {
            return "ROLLBACK TRANSACTION;";
        }

        /// @brief Returns SQL creating a named savepoint.
        [[nodiscard]] static std::string SavepointSql(std::string_view name)
        {
            return "SAVEPOINT " + std::string(name) + ";";
        }

        /// @brief Returns SQL releasing a named savepoint.
        [[nodiscard]] static std::string ReleaseSavepointSql(std::string_view name)
        {
            return "RELEASE SAVEPOINT " + std::string(name) + ";";
        }

        /// @brief Returns SQL rolling back to and releasing a named savepoint.
        [[nodiscard]] static std::string RollbackToSavepointSql(std::string_view name)
        {
            return "ROLLBACK TO SAVEPOINT " + std::string(name) + "; RELEASE SAVEPOINT " + std::string(name) + ";";
        }

        /// @brief Returns SQL dropping a main or temporary SQLite table if it exists.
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
