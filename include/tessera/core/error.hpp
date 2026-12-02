// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file error.hpp
/// @brief Engine-neutral exception hierarchy and error categorization for Tessera.

#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace tessera
{
    /// @brief Engine-agnostic classification of database errors.
    enum class ErrorCategory
    {
        Unknown = 0,
        ConnectionFailed,
        Misuse,
        ConstraintViolation,
        Busy,
        Locked,
        Timeout,
        Corruption,
        SyntaxError,
        SchemaMismatch,
        TypeMismatch,
        Overflow,
        IoError,
        ReadOnly,
        TransactionError
    };

    /// @brief Returns a short stable string name for an ErrorCategory.
    [[nodiscard]] constexpr std::string_view ErrorCategoryName(const ErrorCategory category) noexcept
    {
        switch (category)
        {
            case ErrorCategory::Unknown:             return "Unknown";
            case ErrorCategory::ConnectionFailed:    return "ConnectionFailed";
            case ErrorCategory::Misuse:              return "Misuse";
            case ErrorCategory::ConstraintViolation: return "ConstraintViolation";
            case ErrorCategory::Busy:                return "Busy";
            case ErrorCategory::Locked:              return "Locked";
            case ErrorCategory::Timeout:             return "Timeout";
            case ErrorCategory::Corruption:          return "Corruption";
            case ErrorCategory::SyntaxError:         return "SyntaxError";
            case ErrorCategory::SchemaMismatch:      return "SchemaMismatch";
            case ErrorCategory::TypeMismatch:        return "TypeMismatch";
            case ErrorCategory::Overflow:            return "Overflow";
            case ErrorCategory::IoError:             return "IoError";
            case ErrorCategory::ReadOnly:            return "ReadOnly";
            case ErrorCategory::TransactionError:    return "TransactionError";
        }
        return "Unknown";
    }

    /// @brief Exception raised for database driver, preparation, execution, or schema failures.
    class DatabaseError : public std::runtime_error
    {
    public:
        /// @brief Constructs a DatabaseError with driver diagnostics and optional SQL text.
        DatabaseError(ErrorCategory category,
                      int nativeCode,
                      int extendedCode,
                      std::string message,
                      std::string sql = {},
                      std::string sqlState = {})
            : std::runtime_error(message)
            , category_(category)
            , nativeCode_(nativeCode)
            , extendedCode_(extendedCode)
            , message_(std::move(message))
            , sql_(std::move(sql))
            , sqlState_(std::move(sqlState))
        {
        }

        [[nodiscard]] ErrorCategory Category() const noexcept { return category_; }
        [[nodiscard]] int NativeCode() const noexcept { return nativeCode_; }
        [[nodiscard]] int ExtendedCode() const noexcept { return extendedCode_; }
        [[nodiscard]] const std::string &Message() const noexcept { return message_; }
        [[nodiscard]] const std::string &Sql() const noexcept { return sql_; }
        [[nodiscard]] const std::string &SqlState() const noexcept { return sqlState_; }

    private:
        ErrorCategory category_;
        int nativeCode_;
        int extendedCode_;
        std::string message_;
        std::string sql_;
        std::string sqlState_;
    };

    /// @brief Exception raised when a field codec fails to encode or decode a value.
    ///
    /// Kept distinct from DatabaseError so asynchronous writers never mistake application
    /// conversion failures for suppressible transient database errors.
    class CodecError : public std::runtime_error
    {
    public:
        explicit CodecError(const std::string &message)
            : std::runtime_error(message)
        {
        }
    };
} // namespace tessera
