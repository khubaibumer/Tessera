// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file async_writer.hpp
/// @brief Fire-and-forget asynchronous batch writer over Database<Driver>'s bounded MPSC queue.

#include "orm/database.hpp"
#include "orm/table.hpp"

#include <cstddef>
#include <utility>
#include <vector>

namespace tessera
{
    template <DatabaseDriverConcept Driver>
    template <MappedTable T>
    inline void Database<Driver>::InsertAsync(T item, bool isTemp)
    {
        EnqueueTask([item = std::move(item), isTemp](Database<Driver> &db) mutable
        {
            auto tbl = isTemp ? db.template TempTable<T>() : db.template Table<T>();
            (void)tbl.Stage(item);
        });
    }

    template <DatabaseDriverConcept Driver>
    template <MappedTable T>
    inline void Database<Driver>::InsertAsync(std::vector<T> items, bool isTemp)
    {
        for (auto &item : items)
        {
            InsertAsync<T>(std::move(item), isTemp);
        }
    }

    /// @brief Convenience typed handle for pushing rows into Database<Driver>'s background MPSC writer.
#if defined(TESSERA_HAS_SQLITE)
    template <MappedTable T, DatabaseDriverConcept Driver = SqliteDriver>
#else
    template <MappedTable T, DatabaseDriverConcept Driver>
#endif
    class AsyncWriter
    {
    public:
        /// @brief Constructs an AsyncWriter targeting main (or temp) table T on db.
        explicit AsyncWriter(Database<Driver> &db, bool isTemp = false) noexcept
            : db_(db)
            , isTemp_(isTemp)
        {
        }

        /// @brief Enqueues a single row for background batched insertion.
        void Push(T item) { db_.template InsertAsync<T>(std::move(item), isTemp_); }
        /// @brief Enqueues a vector of rows for background batched insertion.
        void Push(std::vector<T> items) { db_.template InsertAsync<T>(std::move(items), isTemp_); }

        /// @brief Blocks until all queued asynchronous writes have been committed.
        void Flush() const { db_.FlushAsync(); }
        /// @brief Returns the number of queued asynchronous write items not yet drained.
        [[nodiscard]] size_t PendingCount() const { return db_.PendingAsyncCount(); }
        /// @brief Flushes pending writes prior to shutdown.
        void Stop() const { db_.FlushAsync(); }

    private:
        Database<Driver> &db_;
        bool isTemp_ = false;
    };
} // namespace tessera
