// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file wire_concepts.hpp
/// @brief Zero-overhead C++20 concepts for parameter binding and row reading across SQL drivers.

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace tessera
{
    /// @brief Logical engine-independent SQL column type.
    ///
    /// Dialects translate each SqlType into the concrete SQL DDL type name for their engine
    /// (e.g. Int64 -> "INTEGER" in SQLite, "BIGINT" in PostgreSQL).
    enum class SqlType
    {
        Boolean,   ///< Logical boolean column.
        Int8,      ///< Signed 8-bit integer column.
        Int16,     ///< Signed 16-bit integer column.
        Int32,     ///< Signed 32-bit integer column.
        Int64,     ///< Signed 64-bit integer column.
        UInt8,     ///< Unsigned 8-bit integer column.
        UInt16,    ///< Unsigned 16-bit integer column.
        UInt32,    ///< Unsigned 32-bit integer column.
        UInt64,    ///< Unsigned 64-bit integer column.
        Float32,   ///< 32-bit IEEE 754 floating-point column.
        Float64,   ///< 64-bit IEEE 754 floating-point column.
        Text,      ///< UTF-8 character string column.
        Blob,      ///< Raw binary byte sequence column.
        Timestamp  ///< Timestamp column (stored as 64-bit epoch microseconds).
    };

    /// @brief Wire-level storage class reported by a driver for an extracted column value.
    enum class WireValueKind
    {
        Null,    ///< SQL NULL value.
        Boolean, ///< Boolean value.
        Integer, ///< 64-bit signed integer value.
        Real,    ///< 64-bit floating-point value.
        Text,    ///< UTF-8 text value.
        Blob     ///< Binary blob value.
    };

    /// @brief Non-owning view over raw binary bytes.
    using BlobView = std::span<const std::byte>;

    /// @brief Compile-time contract for driver parameter binders (1-based parameter indices).
    ///
    /// Concrete driver binders satisfy this concept without virtual functions so every bind call
    /// can be fully inlined into the native C API (e.g. sqlite3_bind_int64).
    template <typename B>
    concept ParameterBinder = requires(B &binder, int index, bool b, int64_t i64, double d, std::string_view sv, BlobView blob) {
        { binder.BindNull(index) } -> std::same_as<void>;
        { binder.BindBool(index, b) } -> std::same_as<void>;
        { binder.BindInt64(index, i64) } -> std::same_as<void>;
        { binder.BindDouble(index, d) } -> std::same_as<void>;
        { binder.BindText(index, sv) } -> std::same_as<void>;
        { binder.BindBlob(index, blob) } -> std::same_as<void>;
    };

    /// @brief Compile-time contract for driver row readers (0-based column indices).
    ///
    /// Returning non-owning string_view/BlobView allows TypeBinding to construct destination
    /// objects with a single allocation and zero intermediate copies.
    template <typename R>
    concept RowReader = requires(const R &reader, int col) {
        { reader.IsNull(col) } -> std::same_as<bool>;
        { reader.ColumnKind(col) } -> std::same_as<WireValueKind>;
        { reader.GetBool(col) } -> std::same_as<bool>;
        { reader.GetInt64(col) } -> std::same_as<int64_t>;
        { reader.GetDouble(col) } -> std::same_as<double>;
        { reader.GetText(col) } -> std::same_as<std::string_view>;
        { reader.GetBlob(col) } -> std::same_as<BlobView>;
    };
} // namespace tessera
