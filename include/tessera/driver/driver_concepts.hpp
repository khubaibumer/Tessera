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
        Row,
        Done
    };

    /// @brief Engine-neutral column schema metadata returned by Driver::InspectTableColumns.
    struct ColumnInfo
    {
        std::string name;
        std::string declaredType;
        bool notNull = false;
        int primaryKeyOrder = 0; // 0 = not part of PK; 1..N = position in PK
        bool autoIncrement = false;
        std::string collation;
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
        };
} // namespace tessera
