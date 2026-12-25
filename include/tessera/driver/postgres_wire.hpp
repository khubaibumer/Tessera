// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file postgres_wire.hpp
/// @brief Pure C++20 PostgreSQL options, SQLSTATE error mapping, and wire encoding/decoding helpers.
///
/// Header has zero libpq dependency so protocol helpers can be compiled and unit-tested even when
/// TESSERA_ENABLE_POSTGRES is OFF.

#include "../core/error.hpp"
#include "../core/options.hpp"
#include "../core/wire_concepts.hpp"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace tessera
{
    /// @brief PostgreSQL-specific connection options extending CoreOptions.
    struct PostgresOptions : CoreOptions
    {
        /// @brief Optional server-side statement timeout applied via SET statement_timeout.
        std::optional<int> statementTimeoutMs;

        /// @brief Optional PostgreSQL application_name reported in pg_stat_activity.
        std::string applicationName = "tessera";

        /// @brief Optional schema search_path override (empty preserves server default).
        std::string searchPath;
    };

    /// @brief PostgreSQL-specific read-only connection options extending ReadOnlyCoreOptions.
    struct PostgresReadOnlyOptions : ReadOnlyCoreOptions
    {
        /// @brief Optional server-side statement timeout applied via SET statement_timeout.
        std::optional<int> statementTimeoutMs;

        /// @brief Optional PostgreSQL application_name reported in pg_stat_activity.
        std::string applicationName = "tessera";
    };

    namespace detail
    {
        /// @brief Maps a 5-character ANSI/PostgreSQL SQLSTATE code to an engine-neutral ErrorCategory.
        [[nodiscard]] constexpr ErrorCategory MapPostgresSqlState(std::string_view state) noexcept
        {
            if (state.size() < 2)
            {
                return ErrorCategory::Unknown;
            }
            if (state == "40001" || state == "40P01")
            {
                return ErrorCategory::Locked;
            }
            if (state == "55P03")
            {
                return ErrorCategory::Busy;
            }
            if (state == "57014")
            {
                return ErrorCategory::Timeout;
            }
            if (state == "25006")
            {
                return ErrorCategory::ReadOnly;
            }
            if (state == "22003")
            {
                return ErrorCategory::Overflow;
            }

            const std::string_view cls = state.substr(0, 2);
            if (cls == "08")
            {
                return ErrorCategory::ConnectionFailed;
            }
            if (cls == "22")
            {
                return ErrorCategory::TypeMismatch;
            }
            if (cls == "23")
            {
                return ErrorCategory::ConstraintViolation;
            }
            if (cls == "25")
            {
                return ErrorCategory::TransactionError;
            }
            if (cls == "42")
            {
                return ErrorCategory::SyntaxError;
            }
            if (cls == "53" || cls == "58")
            {
                return ErrorCategory::IoError;
            }
            if (cls == "XX")
            {
                return ErrorCategory::Corruption;
            }
            return ErrorCategory::Unknown;
        }

        [[nodiscard]] inline uint8_t DecodeHexNibble(char c)
        {
            if (c >= '0' && c <= '9')
            {
                return static_cast<uint8_t>(c - '0');
            }
            if (c >= 'a' && c <= 'f')
            {
                return static_cast<uint8_t>(10 + (c - 'a'));
            }
            if (c >= 'A' && c <= 'F')
            {
                return static_cast<uint8_t>(10 + (c - 'A'));
            }
            throw std::invalid_argument("Invalid hex digit in PostgreSQL BYTEA value");
        }

        /// @brief Encodes raw bytes into PostgreSQL hex BYTEA format (`\x...`).
        [[nodiscard]] inline std::string EncodePostgresByteaHex(BlobView bytes)
        {
            static constexpr char kHex[] = "0123456789abcdef";
            std::string out;
            out.reserve(2 + bytes.size() * 2);
            out.push_back('\\');
            out.push_back('x');
            for (const std::byte b : bytes)
            {
                const auto v = static_cast<uint8_t>(b);
                out.push_back(kHex[(v >> 4) & 0x0F]);
                out.push_back(kHex[v & 0x0F]);
            }
            return out;
        }

        /// @brief Decodes PostgreSQL hex BYTEA text (`\x...`) into raw bytes.
        [[nodiscard]] inline std::vector<std::byte> DecodePostgresByteaHex(std::string_view text)
        {
            if (text.empty())
            {
                return {};
            }
            if (text.size() < 2 || text[0] != '\\' || (text[1] != 'x' && text[1] != 'X'))
            {
                throw std::invalid_argument("Unsupported PostgreSQL BYTEA encoding (expected hex \\x format)");
            }
            const std::string_view hex = text.substr(2);
            if ((hex.size() % 2) != 0)
            {
                throw std::invalid_argument("Malformed PostgreSQL BYTEA hex length");
            }
            std::vector<std::byte> bytes;
            bytes.reserve(hex.size() / 2);
            for (size_t i = 0; i < hex.size(); i += 2)
            {
                const uint8_t hi = DecodeHexNibble(hex[i]);
                const uint8_t lo = DecodeHexNibble(hex[i + 1]);
                bytes.push_back(static_cast<std::byte>((hi << 4) | lo));
            }
            return bytes;
        }

        [[nodiscard]] inline bool ParsePostgresBool(std::string_view text)
        {
            if (text == "t" || text == "true" || text == "TRUE" || text == "1" || text == "y" || text == "yes")
            {
                return true;
            }
            if (text == "f" || text == "false" || text == "FALSE" || text == "0" || text == "n" || text == "no")
            {
                return false;
            }
            throw std::invalid_argument("Malformed PostgreSQL BOOLEAN value: " + std::string(text));
        }

        [[nodiscard]] inline int64_t ParsePostgresInt64(std::string_view text)
        {
            int64_t value = 0;
            const auto res = std::from_chars(text.data(), text.data() + text.size(), value);
            if (text.empty() || res.ec != std::errc{} || res.ptr != text.data() + text.size())
            {
                throw std::invalid_argument("Malformed PostgreSQL integer value: " + std::string(text));
            }
            return value;
        }

        [[nodiscard]] inline double ParsePostgresDouble(std::string_view text)
        {
            double value = 0.0;
            const auto res = std::from_chars(text.data(), text.data() + text.size(), value,
                                             std::chars_format::general);
            if (text.empty() || res.ec != std::errc{} || res.ptr != text.data() + text.size())
            {
                throw std::invalid_argument("Malformed PostgreSQL floating-point value: " + std::string(text));
            }
            return value;
        }

        /// @brief Escapes single quotes for safe literal embedding in PostgreSQL SET session commands.
        [[nodiscard]] inline std::string QuotePostgresLiteral(std::string_view value)
        {
            std::string out;
            out.reserve(value.size() + 2);
            out.push_back('\'');
            for (const char c : value)
            {
                if (c == '\'')
                {
                    out.push_back('\'');
                }
                out.push_back(c);
            }
            out.push_back('\'');
            return out;
        }
    } // namespace detail
} // namespace tessera
