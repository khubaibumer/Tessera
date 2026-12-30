// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file driver_concepts.hpp
/// @brief Zero-overhead compile-time C++20 concepts defining the Tessera storage driver contract.

#include "../core/error.hpp"
#include "../core/options.hpp"
#include "../core/wire_concepts.hpp"
#include "../dialect/dialect_concepts.hpp"

#include <concepts>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace tessera
{
    /// @brief Result of stepping a prepared statement forward by one row.
    enum class StepResult
    {
        Row,  ///< A result row is available and may be read via Reader().
        Done  ///< Statement execution completed with no further rows.
    };

    /// @brief Engine-neutral column schema metadata returned by Driver::InspectTableColumns.
    struct ColumnInfo
    {
        /// @brief Column name as reported by the database engine.
        std::string name;
        /// @brief Declared SQL column type name (e.g. "INTEGER", "BIGINT", "VARCHAR(255)").
        std::string declaredType;
        /// @brief True when the column carries a NOT NULL constraint.
        bool notNull = false;
        /// @brief 0 if not part of the primary key; 1..N indicating position in a primary key.
        int primaryKeyOrder = 0;
        /// @brief True when the column is database-generated auto-increment / identity.
        bool autoIncrement = false;
        /// @brief Collation name reported by the engine (e.g. "BINARY").
        std::string collation;
    };

    /// @brief Engine-neutral foreign key metadata returned by Driver::InspectForeignKeys.
    struct ForeignKeyInfo
    {
        /// @brief Referencing column names on the child table in key order.
        std::vector<std::string> columns;
        /// @brief Referenced parent table name.
        std::string referencedTable;
        /// @brief Referenced column names on the parent table in key order.
        std::vector<std::string> referencedColumns;
        /// @brief Referential action executed on parent row deletion.
        ReferentialAction onDelete = ReferentialAction::NoAction;
        /// @brief Referential action executed on parent key update.
        ReferentialAction onUpdate = ReferentialAction::NoAction;
    };

    /// @brief Compile-time contract for a driver's prepared statement handle.
    template <typename S>
    concept PreparedStatementConcept =
        requires(S &stmt, const S &cstmt) {
            typename S::binder_type;
            typename S::reader_type;
            requires ParameterBinder<typename S::binder_type>;
            requires RowReader<typename S::reader_type>;

            { stmt.Binder() } noexcept -> std::same_as<typename S::binder_type &>;
            { cstmt.Reader() } noexcept -> std::same_as<const typename S::reader_type &>;
            { stmt.Step() } -> std::same_as<StepResult>;
            { stmt.Reset() } -> std::same_as<void>;
        };

    /// @brief Compile-time contract implemented by every Tessera database driver backend.
    ///
    /// Concrete drivers (SqliteDriver, PostgresDriver, MockDriver, or user-defined backends)
    /// satisfy this concept via static polymorphism so the ORM incurs zero virtual-call overhead.
    template <typename D>
    concept DatabaseDriverConcept =
        requires(D &driver,
                 const D &cdriver,
                 const std::string &uri,
                 std::string_view sql,
                 std::string_view tableName,
                 bool isTemp,
                 bool requireBinary,
                 const std::vector<std::string> &cols) {
            typename D::dialect_type;
            typename D::options_type;
            typename D::read_only_options_type;
            typename D::statement_type;

            requires SqlDialect<typename D::dialect_type>;
            requires std::derived_from<typename D::options_type, CoreOptions>;
            requires std::derived_from<typename D::read_only_options_type, ReadOnlyCoreOptions>;
            requires PreparedStatementConcept<typename D::statement_type>;

            { D::kRequiresConnectionLock } -> std::convertible_to<bool>;
            { D::kSupportsTempTables } -> std::convertible_to<bool>;
            { D::kSupportsSchemaInspection } -> std::convertible_to<bool>;

            { driver.Open(uri, std::declval<const typename D::options_type &>()) } -> std::same_as<void>;
            { driver.OpenReadOnly(uri, std::declval<const typename D::read_only_options_type &>()) } -> std::same_as<void>;
            { driver.Close() } noexcept -> std::same_as<void>;

            { cdriver.IsOpen() } noexcept -> std::same_as<bool>;
            { cdriver.IsReadOnly() } noexcept -> std::same_as<bool>;
            { cdriver.InTransaction() } noexcept -> std::same_as<bool>;

            { driver.ExecuteRaw(sql) } -> std::same_as<void>;
            { driver.Prepare(sql) } -> std::same_as<std::unique_ptr<typename D::statement_type>>;

            { cdriver.LastInsertRowId() } noexcept -> std::same_as<int64_t>;
            { cdriver.AffectedRows() } noexcept -> std::same_as<int64_t>;

            { cdriver.TableExists(tableName) } -> std::same_as<bool>;
            { cdriver.InspectTableColumns(tableName, isTemp) } -> std::same_as<std::vector<ColumnInfo>>;
            { cdriver.HasUniqueConstraintOn(tableName, cols, requireBinary) } -> std::same_as<bool>;
            { cdriver.InspectForeignKeys(tableName) } -> std::same_as<std::vector<ForeignKeyInfo>>;
        };
} // namespace tessera
