// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file options.hpp
/// @brief Engine-agnostic runtime options shared across all Tessera database backends.

#include <chrono>
#include <cstddef>
#include <functional>
#include <string_view>

namespace tessera
{
    /// @brief Common runtime options independent of the underlying SQL engine.
    ///
    /// Individual drivers (e.g. SqliteOptions, PostgresOptions) extend this struct with
    /// backend-specific tuning knobs.
    struct CoreOptions
    {
        /// @brief Optional diagnostic sink for warnings and errors. Null falls back to stderr.
        std::function<void(std::string_view)> logger = nullptr;

        /// @brief Maximum number of queued asynchronous writes drained in a single batch transaction.
        size_t asyncBatchSize = 1000;

        /// @brief Wakeup interval for the background async writer thread when idle.
        std::chrono::milliseconds asyncFlushInterval{100};

        /// @brief Upper bound on queued async write items before producers receive backpressure errors.
        size_t maxAsyncQueueSize = 10000;

        /// @brief When true, transient driver errors in async batches are logged and skipped.
        /// Application and codec errors always halt the async worker regardless of this flag.
        bool asyncSuppressDriverErrors = false;

        /// @brief When true, Initialize<T>() validates column constraints and unique indexes strictly.
        bool strictConstraintValidation = false;

        /// @brief Maximum distinct SQL statements cached in the per-connection statement pool.
        size_t statementPoolMaxEntries = 128;

        /// @brief Maximum idle prepared statements retained per distinct SQL string.
        size_t statementPoolMaxIdlePerSql = 4;
    };

    /// @brief Common runtime options for read-only database facades.
    struct ReadOnlyCoreOptions
    {
        /// @brief Optional diagnostic sink for warnings and errors. Null falls back to stderr.
        std::function<void(std::string_view)> logger = nullptr;

        /// @brief Maximum distinct SQL statements cached in the read-only statement pool.
        size_t statementPoolMaxEntries = 128;

        /// @brief Maximum idle prepared statements retained per distinct SQL string.
        size_t statementPoolMaxIdlePerSql = 4;
    };
} // namespace tessera
