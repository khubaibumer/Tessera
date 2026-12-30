// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file mysql_wire.hpp
/// @brief Pure C++20 MySQL/MariaDB connection URI parser, options, and error categorization.
///
/// Header has zero libmysqlclient/libmariadb dependency so URI parsing and error mapping can be
/// unit-tested even when TESSERA_ENABLE_MYSQL is OFF.

#include "../core/error.hpp"
#include "../core/options.hpp"

#include <charconv>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace tessera
{
    /// @brief Parsed MySQL/MariaDB connection endpoint components.
    struct MysqlConnectionConfig
    {
        /// @brief Server hostname or IP address (defaults to "127.0.0.1").
        std::string host = "127.0.0.1";
        /// @brief Server TCP port (defaults to 3306).
        unsigned int port = 3306;
        /// @brief Database username.
        std::string user;
        /// @brief Database password.
        std::string password;
        /// @brief Default schema / database name.
        std::string database;
        /// @brief Optional local Unix domain socket path.
        std::string unixSocket;
    };

    /// @brief MySQL/MariaDB-specific connection options extending CoreOptions.
    struct MysqlOptions : CoreOptions
    {
        /// @brief TCP connection timeout in seconds.
        unsigned int connectTimeoutSec = 10;
        /// @brief Optional socket read timeout in seconds (0 = driver default).
        unsigned int readTimeoutSec = 0;
        /// @brief Optional socket write timeout in seconds (0 = driver default).
        unsigned int writeTimeoutSec = 0;
        /// @brief Client character set applied via MYSQL_SET_CHARSET_NAME (default "utf8mb4").
        std::string charset = "utf8mb4";
        /// @brief When true, appends STRICT_TRANS_TABLES to the session sql_mode.
        bool strictSqlMode = true;
    };

    /// @brief MySQL/MariaDB-specific read-only connection options extending ReadOnlyCoreOptions.
    struct MysqlReadOnlyOptions : ReadOnlyCoreOptions
    {
        /// @brief TCP connection timeout in seconds.
        unsigned int connectTimeoutSec = 10;
        /// @brief Client character set applied via MYSQL_SET_CHARSET_NAME (default "utf8mb4").
        std::string charset = "utf8mb4";
    };

    namespace detail
    {
        /// @brief Maps a MySQL server/client errno and 5-char SQLSTATE to ErrorCategory.
        [[nodiscard]] constexpr ErrorCategory MapMysqlErrorCategory(unsigned int errNo,
                                                                    std::string_view sqlState) noexcept
        {
            switch (errNo)
            {
                case 1062: // ER_DUP_ENTRY
                case 1048: // ER_BAD_NULL_ERROR
                case 1216: // ER_NO_REFERENCED_ROW
                case 1217: // ER_ROW_IS_REFERENCED
                case 1451: // ER_ROW_IS_REFERENCED_2
                case 1452: // ER_NO_REFERENCED_ROW_2
                case 3819: // ER_CHECK_CONSTRAINT_VIOLATED
                    return ErrorCategory::ConstraintViolation;
                case 1205: // ER_LOCK_WAIT_TIMEOUT
                    return ErrorCategory::Timeout;
                case 1213: // ER_LOCK_DEADLOCK
                    return ErrorCategory::Locked;
                case 3572: // ER_LOCK_NOWAIT
                    return ErrorCategory::Busy;
                case 1064: // ER_PARSE_ERROR
                case 1146: // ER_NO_SUCH_TABLE
                case 1054: // ER_BAD_FIELD_ERROR
                    return ErrorCategory::SyntaxError;
                case 1290: // ER_OPTION_PREVENTS_STATEMENT (read-only)
                case 1792: // ER_CANT_EXECUTE_IN_READ_ONLY_TRANSACTION
                    return ErrorCategory::ReadOnly;
                case 1264: // ER_WARN_DATA_OUT_OF_RANGE
                case 1690: // ER_DATA_OUT_OF_RANGE
                    return ErrorCategory::Overflow;
                case 1034: // ER_NOT_KEYFILE
                case 1035: // ER_OLD_KEYFILE
                case 1194: // ER_CRASHED_ON_USAGE
                case 1195: // ER_CRASHED_ON_REPAIR
                    return ErrorCategory::Corruption;
                case 2002: // CR_CONNECTION_ERROR
                case 2003: // CR_CONN_HOST_ERROR
                case 2005: // CR_UNKNOWN_HOST
                case 2006: // CR_SERVER_GONE_ERROR
                case 2013: // CR_SERVER_LOST
                    return ErrorCategory::ConnectionFailed;
                default:
                    break;
            }

            if (sqlState.size() >= 2)
            {
                const std::string_view cls = sqlState.substr(0, 2);
                if (cls == "23") { return ErrorCategory::ConstraintViolation; }
                if (cls == "08") { return ErrorCategory::ConnectionFailed; }
                if (cls == "42") { return ErrorCategory::SyntaxError; }
                if (cls == "22") { return ErrorCategory::TypeMismatch; }
                if (cls == "25") { return ErrorCategory::TransactionError; }
            }
            return ErrorCategory::Unknown;
        }

        [[nodiscard]] inline unsigned int ParsePort(std::string_view text)
        {
            unsigned int port = 0;
            const auto res = std::from_chars(text.data(), text.data() + text.size(), port);
            if (text.empty() || res.ec != std::errc{} || res.ptr != text.data() + text.size() || port == 0 ||
                port > 65535)
            {
                throw std::invalid_argument("Invalid MySQL port: " + std::string(text));
            }
            return port;
        }

        /// @brief Parses either `mysql://[user[:pass]@]host[:port]/database` or
        ///        semicolon-delimited `host=...;port=...;user=...;password=...;db=...`.
        [[nodiscard]] inline MysqlConnectionConfig ParseMysqlUri(std::string_view uri)
        {
            if (uri.empty())
            {
                throw std::invalid_argument("MySQL connection URI cannot be empty");
            }

            MysqlConnectionConfig cfg;
            if (uri.starts_with("mysql://") || uri.starts_with("mariadb://"))
            {
                const size_t schemeEnd = uri.find("://") + 3;
                std::string_view rest = uri.substr(schemeEnd);

                // Strip optional query string
                if (const size_t qPos = rest.find('?'); qPos != std::string_view::npos)
                {
                    rest = rest.substr(0, qPos);
                }

                // Split authority and /database
                std::string_view authority = rest;
                if (const size_t slashPos = rest.find('/'); slashPos != std::string_view::npos)
                {
                    authority = rest.substr(0, slashPos);
                    cfg.database = std::string(rest.substr(slashPos + 1));
                }

                // Split optional user[:pass]@host[:port]
                std::string_view hostPort = authority;
                if (const size_t atPos = authority.rfind('@'); atPos != std::string_view::npos)
                {
                    const std::string_view userInfo = authority.substr(0, atPos);
                    hostPort = authority.substr(atPos + 1);
                    if (const size_t colon = userInfo.find(':'); colon != std::string_view::npos)
                    {
                        cfg.user = std::string(userInfo.substr(0, colon));
                        cfg.password = std::string(userInfo.substr(colon + 1));
                    }
                    else
                    {
                        cfg.user = std::string(userInfo);
                    }
                }

                if (hostPort.empty())
                {
                    throw std::invalid_argument("MySQL URI is missing a host");
                }

                if (hostPort.front() == '[')
                {
                    // IPv6 literal [::1]:3306
                    const size_t closeBracket = hostPort.find(']');
                    if (closeBracket == std::string_view::npos)
                    {
                        throw std::invalid_argument("Malformed IPv6 host in MySQL URI");
                    }
                    cfg.host = std::string(hostPort.substr(1, closeBracket - 1));
                    const std::string_view after = hostPort.substr(closeBracket + 1);
                    if (!after.empty())
                    {
                        if (after.front() != ':')
                        {
                            throw std::invalid_argument("Malformed port in MySQL URI");
                        }
                        cfg.port = ParsePort(after.substr(1));
                    }
                }
                else if (const size_t colon = hostPort.rfind(':'); colon != std::string_view::npos)
                {
                    cfg.host = std::string(hostPort.substr(0, colon));
                    cfg.port = ParsePort(hostPort.substr(colon + 1));
                }
                else
                {
                    cfg.host = std::string(hostPort);
                }

                if (cfg.host.empty())
                {
                    throw std::invalid_argument("MySQL URI host cannot be empty");
                }
                return cfg;
            }

            // Key-value format: host=...;port=...;user=...;password=...;db=...;socket=...
            size_t pos = 0;
            bool sawPair = false;
            while (pos < uri.size())
            {
                const size_t semi = uri.find(';', pos);
                const std::string_view token =
                    (semi == std::string_view::npos) ? uri.substr(pos) : uri.substr(pos, semi - pos);
                pos = (semi == std::string_view::npos) ? uri.size() : semi + 1;
                if (token.empty())
                {
                    continue;
                }
                const size_t eq = token.find('=');
                if (eq == std::string_view::npos)
                {
                    throw std::invalid_argument("Malformed MySQL connection parameter: " + std::string(token));
                }
                sawPair = true;
                const std::string_view key = token.substr(0, eq);
                const std::string_view val = token.substr(eq + 1);
                if (key == "host")           { cfg.host = std::string(val); }
                else if (key == "port")      { cfg.port = ParsePort(val); }
                else if (key == "user")      { cfg.user = std::string(val); }
                else if (key == "password")  { cfg.password = std::string(val); }
                else if (key == "db" || key == "database") { cfg.database = std::string(val); }
                else if (key == "socket")    { cfg.unixSocket = std::string(val); }
                else
                {
                    throw std::invalid_argument("Unknown MySQL connection key: " + std::string(key));
                }
            }
            if (!sawPair)
            {
                throw std::invalid_argument("Invalid MySQL connection URI");
            }
            return cfg;
        }
    } // namespace detail
} // namespace tessera
