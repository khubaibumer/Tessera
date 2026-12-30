// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file statement_pool.hpp
/// @brief Generic, thread-safe, bounded prepared-statement lease pool parameterized by Driver.

#include "core/error.hpp"
#include "driver/driver_concepts.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tessera::detail
{
    /// @brief Transparent string hasher enabling zero-allocation string_view lookups in unordered_map.
    struct TransparentStringHash
    {
        using is_transparent = void;

        [[nodiscard]] size_t operator()(std::string_view sv) const noexcept
        {
            return std::hash<std::string_view>{}(sv);
        }

        [[nodiscard]] size_t operator()(const std::string &s) const noexcept
        {
            return std::hash<std::string_view>{}(s);
        }
    };

    template <typename Statement>
    struct StatementPoolEntry
    {
        std::vector<std::unique_ptr<Statement>> idle;
        bool active = true;
    };

    template <typename Statement>
    struct StatementPoolState
    {
        size_t maxSqlEntries = 128;
        size_t maxIdlePerSql = 4;
        std::mutex mutex;
        bool shuttingDown = false;
        std::unordered_map<std::string,
                           std::shared_ptr<StatementPoolEntry<Statement>>,
                           TransparentStringHash,
                           std::equal_to<>>
            entries;
    };

    /// @brief RAII exclusive lease of a prepared statement from StatementPool<Driver>.
    ///
    /// Resets and recycles the statement on destruction. Safe even if the owning pool
    /// has already been shut down (in which case the statement is finalized directly).
    template <DatabaseDriverConcept Driver>
    class PooledStatement
    {
    public:
        using statement_type = typename Driver::statement_type;
        using binder_type = typename statement_type::binder_type;
        using reader_type = typename statement_type::reader_type;

        PooledStatement(std::shared_ptr<StatementPoolState<statement_type>> state,
                        std::shared_ptr<StatementPoolEntry<statement_type>> entry,
                        std::unique_ptr<statement_type> statement) noexcept
            : state_(std::move(state))
            , entry_(std::move(entry))
            , statement_(std::move(statement))
        {
        }

        ~PooledStatement() { ReturnToPool(); }

        PooledStatement(const PooledStatement &) = delete;
        PooledStatement &operator=(const PooledStatement &) = delete;

        PooledStatement(PooledStatement &&other) noexcept
            : state_(std::move(other.state_))
            , entry_(std::move(other.entry_))
            , statement_(std::move(other.statement_))
        {
        }

        PooledStatement &operator=(PooledStatement &&other) noexcept
        {
            if (this != &other)
            {
                ReturnToPool();
                state_ = std::move(other.state_);
                entry_ = std::move(other.entry_);
                statement_ = std::move(other.statement_);
            }
            return *this;
        }

        [[nodiscard]] statement_type *Get() const noexcept { return statement_.get(); }

        [[nodiscard]] binder_type &Binder() noexcept { return statement_->Binder(); }
        [[nodiscard]] const reader_type &Reader() const noexcept { return statement_->Reader(); }

        [[nodiscard]] StepResult Step() { return statement_->Step(); }
        void Reset() { statement_->Reset(); }

    private:
        void ReturnToPool() noexcept
        {
            if (!state_ || !statement_)
            {
                return;
            }
            try
            {
                statement_->Reset();
            }
            catch (...)
            {
                // Discard statement if Reset fails.
                statement_.reset();
                entry_.reset();
                state_.reset();
                return;
            }

            std::lock_guard<std::mutex> lock(state_->mutex);
            if (!state_->shuttingDown && entry_ && entry_->active &&
                entry_->idle.size() < state_->maxIdlePerSql)
            {
                entry_->idle.push_back(std::move(statement_));
            }
            else
            {
                statement_.reset();
            }
            entry_.reset();
            state_.reset();
        }

        std::shared_ptr<StatementPoolState<statement_type>> state_;
        std::shared_ptr<StatementPoolEntry<statement_type>> entry_;
        std::unique_ptr<statement_type> statement_;
    };

    /// @brief Thread-safe bounded prepared-statement cache for any Tessera database driver.
    template <DatabaseDriverConcept Driver>
    class StatementPool
    {
    public:
        using statement_type = typename Driver::statement_type;

        explicit StatementPool(Driver &driver,
                               size_t maxSqlEntries = 128,
                               size_t maxIdlePerSql = 4)
            : driver_(driver)
            , state_(std::make_shared<StatementPoolState<statement_type>>())
        {
            state_->maxSqlEntries = std::max<size_t>(1, maxSqlEntries);
            state_->maxIdlePerSql = std::max<size_t>(1, maxIdlePerSql);
        }

        ~StatementPool() { Shutdown(); }

        StatementPool(const StatementPool &) = delete;
        StatementPool &operator=(const StatementPool &) = delete;

        void Configure(size_t maxSqlEntries, size_t maxIdlePerSql)
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->maxSqlEntries = std::max<size_t>(1, maxSqlEntries);
            state_->maxIdlePerSql = std::max<size_t>(1, maxIdlePerSql);
        }

        [[nodiscard]] PooledStatement<Driver> Acquire(std::string_view sql) const
        {
            std::unique_ptr<statement_type> stmt;
            std::shared_ptr<StatementPoolEntry<statement_type>> entry;

            {
                std::lock_guard<std::mutex> lock(state_->mutex);
                if (state_->shuttingDown)
                {
                    throw DatabaseError(ErrorCategory::Misuse, 0, 0,
                                        "Statement pool is shutting down", std::string(sql));
                }

                if (const auto it = state_->entries.find(sql); it == state_->entries.end())
                {
                    if (state_->entries.size() >= state_->maxSqlEntries)
                    {
                        const auto eviction = std::find_if(
                            state_->entries.begin(), state_->entries.end(),
                            [](const auto &candidate)
                            {
                                return candidate.second.use_count() == 1;
                            });
                        if (eviction != state_->entries.end())
                        {
                            eviction->second->active = false;
                            state_->entries.erase(eviction);
                        }
                    }
                    if (state_->entries.size() < state_->maxSqlEntries)
                    {
                        entry = std::make_shared<StatementPoolEntry<statement_type>>();
                        state_->entries.emplace(std::string(sql), entry);
                    }
                }
                else
                {
                    entry = it->second;
                }

                if (entry && !entry->idle.empty())
                {
                    stmt = std::move(entry->idle.back());
                    entry->idle.pop_back();
                }
            }

            if (stmt)
            {
                return PooledStatement<Driver>(state_, std::move(entry), std::move(stmt));
            }

            return PooledStatement<Driver>(state_, std::move(entry), driver_.Prepare(sql));
        }

        void Clear() const
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            for (auto &[key, entry] : state_->entries)
            {
                entry->idle.clear();
            }
        }

        void Shutdown() const
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->shuttingDown = true;
            for (auto &[key, entry] : state_->entries)
            {
                entry->active = false;
                entry->idle.clear();
            }
            state_->entries.clear();
        }

        [[nodiscard]] size_t CachedEntryCount() const
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            return state_->entries.size();
        }

    private:
        Driver &driver_;
        std::shared_ptr<StatementPoolState<statement_type>> state_;
    };
} // namespace tessera::detail
