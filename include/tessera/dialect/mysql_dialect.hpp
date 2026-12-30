// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file mysql_dialect.hpp
/// @brief Zero-overhead compile-time SQL dialect policy for MySQL 8+ and MariaDB (no libmysqlclient dependency).

#include "dialect/dialect_concepts.hpp"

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
        /// @brief Canonical dialect name.
        static constexpr std::string_view kName = "mysql";
        /// @brief Identifier quote character (`` ` ``).
        static constexpr char kQuoteChar = '`';
        /// @brief False because MySQL uses positional `?` placeholders.
        static constexpr bool kIndexedPlaceholders = false;
        /// @brief False because MySQL 8 does not support INSERT ... RETURNING.
        static constexpr bool kSupportsReturning = false;
        /// @brief False because MySQL AUTO_INCREMENT columns are omitted to generate keys.
        static constexpr bool kAutoIncUsesNullBind = false;
        /// @brief False because MySQL does not support WITHOUT ROWID.
        static constexpr bool kSupportsWithoutRowid = false;
        /// @brief True so indexes are declared inline inside CREATE TABLE IF NOT EXISTS for idempotency.
        static constexpr bool kInlineTableIndexes = true;
        /// @brief Default schema qualifier (empty; implicit session database).
        static constexpr std::string_view kDefaultSchema = "";
        /// @brief Temporary table schema qualifier (empty; implicit session namespace).
        static constexpr std::string_view kTempSchema = "";

        /// @brief Maps a logical SqlType to its MySQL DDL column type name.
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

        /// @brief Returns the MySQL inline auto-increment primary key clause.
        [[nodiscard]] static constexpr std::string_view AutoIncrementClause() noexcept
        {
            return "AUTO_INCREMENT PRIMARY KEY";
        }

        /// @brief Returns MySQL's two-argument scalar maximum function name (`GREATEST`).
        [[nodiscard]] static constexpr std::string_view ScalarMaxFunc() noexcept
        {
            return "GREATEST";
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

        /// @brief Appends a backtick-quoted MySQL identifier.
        static void AppendQuotedIdentifier(std::string &sql, std::string_view name)
        {
            sql.push_back('`');
            sql.append(name);
            sql.push_back('`');
        }

        /// @brief Appends a backtick-quoted table reference.
        static void AppendQualifiedTable(std::string &sql, std::string_view tableName, bool /*isTemp*/)
        {
            AppendQuotedIdentifier(sql, tableName);
        }

        /// @brief Appends `CREATE [TEMPORARY ]TABLE IF NOT EXISTS \`table\``.
        static void AppendCreateTablePrefix(std::string &sql, std::string_view tableName, bool isTemp)
        {
            sql.append(isTemp ? "CREATE TEMPORARY TABLE IF NOT EXISTS " : "CREATE TABLE IF NOT EXISTS ");
            AppendQuotedIdentifier(sql, tableName);
        }

        /// @brief Appends a standalone MySQL `CREATE [UNIQUE ]INDEX` statement.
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

        /// @brief Appends MySQL LIMIT/OFFSET pagination (using UINT64_MAX when OFFSET has no LIMIT).
        static void AppendPagination(std::string &sql, std::optional<size_t> limit, std::optional<size_t> offset)
        {
            if (limit)
            {
                sql.append(" LIMIT ");
                sql.append(std::to_string(*limit));
            }
            else if (offset)
            {
                sql.append(" LIMIT 18446744073709551615");
            }
            if (offset)
            {
                sql.append(" OFFSET ");
                sql.append(std::to_string(*offset));
            }
        }

        /// @brief Appends MySQL's `ON DUPLICATE KEY UPDATE` clause (or no-op self-assignment when updateCols is empty).
        static void AppendUpsertConflict(std::string &sql,
                                         const std::vector<std::string> &conflictCols,
                                         const std::vector<std::string> &updateCols)
        {
            sql.append(" ON DUPLICATE KEY UPDATE ");
            if (updateCols.empty())
            {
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

        /// @brief Appends the duplicate-key clause used when seeding shared-sequence counters.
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

        /// @brief SQL statement beginning a read-write transaction.
        [[nodiscard]] static constexpr std::string_view BeginWriteTransactionSql() noexcept
        {
            return "START TRANSACTION;";
        }

        /// @brief SQL statement beginning a read-only transaction.
        [[nodiscard]] static constexpr std::string_view BeginReadTransactionSql() noexcept
        {
            return "START TRANSACTION READ ONLY;";
        }

        /// @brief SQL statement committing an active transaction.
        [[nodiscard]] static constexpr std::string_view CommitTransactionSql() noexcept
        {
            return "COMMIT;";
        }

        /// @brief SQL statement rolling back an active transaction.
        [[nodiscard]] static constexpr std::string_view RollbackTransactionSql() noexcept
        {
            return "ROLLBACK;";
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

        /// @brief Returns SQL dropping a regular or temporary MySQL table if it exists.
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
