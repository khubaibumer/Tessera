// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file database.hpp
/// @brief Zero-overhead, driver-parameterized Database<Driver> and nested Transaction<Driver>.

#include "../core/error.hpp"
#include "../core/locking.hpp"
#include "../core/metadata.hpp"
#include "../core/options.hpp"
#include "../driver/driver_concepts.hpp"
#include "../driver/statement_pool.hpp"
#include "../schema/schema_generator.hpp"
#include "../schema/shared_sequence.hpp"

#if defined(TESSERA_HAS_SQLITE)
#    include "../driver/sqlite_driver.hpp"
#endif

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <iostream>
#include <iterator>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace tessera
{
#if defined(TESSERA_HAS_SQLITE)
    template <DatabaseDriverConcept Driver = SqliteDriver>
    class Database;

    template <MappedTable T, DatabaseDriverConcept Driver = SqliteDriver>
    class Table;

    template <DatabaseDriverConcept Driver = SqliteDriver>
    class ReadOnlyDatabase;
#else
    template <DatabaseDriverConcept Driver>
    class Database;

    template <MappedTable T, DatabaseDriverConcept Driver>
    class Table;

    template <DatabaseDriverConcept Driver>
    class ReadOnlyDatabase;
#endif

    namespace detail
    {
        struct ReadOnlyTag
        {
        };

        /// @brief Thread-local stack of Database instances whose outer transaction is owned by this thread.
        inline std::vector<const void *> &ThreadOwnedTransactions()
        {
            static thread_local std::vector<const void *> owned;
            return owned;
        }
    } // namespace detail

    /// @brief RAII transaction scope supporting thread-affine LIFO nested transactions via SAVEPOINTs.
    template <DatabaseDriverConcept Driver>
    class Transaction
    {
    public:
        explicit Transaction(Database<Driver> &db)
            : db_(&db)
        {
            db_->BeginTransaction(writeLock_, savepointName_);
        }

        ~Transaction()
        {
            if (!completed_ && db_ && db_->IsOpen())
            {
                try
                {
                    Rollback();
                }
                catch (...)
                {
                }
            }
        }

        Transaction(const Transaction &) = delete;
        Transaction &operator=(const Transaction &) = delete;
        Transaction(Transaction &&) = delete;
        Transaction &operator=(Transaction &&) = delete;

        void Commit()
        {
            if (!completed_ && db_)
            {
                db_->FinishTransaction(savepointName_, true);
                completed_ = true;
                if (writeLock_.owns_lock())
                {
                    writeLock_.unlock();
                }
            }
        }

        void Rollback()
        {
            if (!completed_ && db_)
            {
                db_->FinishTransaction(savepointName_, false);
                completed_ = true;
                if (writeLock_.owns_lock())
                {
                    writeLock_.unlock();
                }
            }
        }

        [[nodiscard]] bool IsNested() const noexcept { return !savepointName_.empty(); }

    private:
        Database<Driver> *db_ = nullptr;
        bool completed_ = false;
        std::string savepointName_;
        std::unique_lock<detail::WriterPreferringSharedMutex> writeLock_;
    };

    /// @brief Multi-engine, zero-overhead ORM database handle (defaults to SqliteDriver).
    template <DatabaseDriverConcept Driver>
    class Database
    {
    public:
        using driver_type = Driver;
        using dialect_type = typename Driver::dialect_type;
        using options_type = typename Driver::options_type;
        using read_only_options_type = typename Driver::read_only_options_type;
        using WriteTask = std::function<void(Database<Driver> &)>;

        /// @brief Opens a writable database connection using the configured Driver policy.
        explicit Database(std::string uri, options_type options = {})
            : uri_(std::move(uri))
            , coreOptions_(options)
            , statementPool_(driver_, options.statementPoolMaxEntries, options.statementPoolMaxIdlePerSql)
        {
            driver_.Open(uri_, options);
            StartAsyncWorker();
        }

        ~Database() { Close(); }

        Database(const Database &) = delete;
        Database &operator=(const Database &) = delete;
        Database(Database &&) = delete;
        Database &operator=(Database &&) = delete;

        /// @brief Stops background async writes, shuts down the statement pool, and closes the driver.
        void Close() noexcept
        {
            StopAsyncWorker();
            std::unique_lock<detail::WriterPreferringSharedMutex> lock(rwMutex_);
            statementPool_.Shutdown();
            driver_.Close();
        }

        [[nodiscard]] bool IsOpen() const noexcept { return driver_.IsOpen(); }
        [[nodiscard]] bool IsReadOnly() const noexcept { return driver_.IsReadOnly(); }
        [[nodiscard]] const std::string &Uri() const noexcept { return uri_; }
        [[nodiscard]] const CoreOptions &Options() const noexcept { return coreOptions_; }

        /// @brief Direct zero-cost access to the concrete backend driver for engine-specific operations
        ///        (e.g., SQLite Checkpoint/Vacuum/VerifyIntegrity or MockDriver inspection).
        [[nodiscard]] Driver &Backend() noexcept { return driver_; }
        [[nodiscard]] const Driver &Backend() const noexcept { return driver_; }

        [[nodiscard]] int64_t LastInsertRowId() const noexcept { return driver_.LastInsertRowId(); }
        [[nodiscard]] int64_t AffectedRows() const noexcept { return driver_.AffectedRows(); }

        void ClearStatementPool() const
        {
            auto lock = LockWrite();
            statementPool_.Clear();
        }

        /// @brief Emits a diagnostic message through the configured logger or stderr.
        void Log(std::string_view message) const noexcept
        {
            try
            {
                if (coreOptions_.logger)
                {
                    coreOptions_.logger(message);
                }
                else
                {
                    std::cerr << "[TESSERA] " << message << '\n';
                }
            }
            catch (...)
            {
            }
        }

        // ---------------------------------------------------------------------
        // Locking & Transactions
        // ---------------------------------------------------------------------

        [[nodiscard]] bool IsTransactionOwner() const noexcept
        {
            const auto &owned = detail::ThreadOwnedTransactions();
            return std::find(owned.begin(), owned.end(), static_cast<const void *>(this)) != owned.end();
        }

        [[nodiscard]] std::shared_lock<detail::WriterPreferringSharedMutex> LockRead() const
        {
            if constexpr (!Driver::kRequiresConnectionLock)
            {
                return {};
            }
            if (IsTransactionOwner())
            {
                return {};
            }
            return std::shared_lock<detail::WriterPreferringSharedMutex>(rwMutex_);
        }

        [[nodiscard]] std::unique_lock<detail::WriterPreferringSharedMutex> LockWrite() const
        {
            if constexpr (!Driver::kRequiresConnectionLock)
            {
                return {};
            }
            if (IsTransactionOwner())
            {
                return {};
            }
            return std::unique_lock<detail::WriterPreferringSharedMutex>(rwMutex_);
        }

        [[nodiscard]] Transaction<Driver> ThisTransaction()
        {
            return Transaction<Driver>(*this);
        }

        template <typename... Callables>
        void MakeTransaction(Callables &&...callables)
        {
            auto tx = ThisTransaction();
            try
            {
                (std::forward<Callables>(callables)(), ...);
                tx.Commit();
            }
            catch (...)
            {
                tx.Rollback();
                throw;
            }
        }

        // ---------------------------------------------------------------------
        // Statement & Raw Execution
        // ---------------------------------------------------------------------

        void ExecRaw(std::string_view sql)
        {
            auto lock = LockWrite();
            driver_.ExecuteRaw(sql);
        }

        [[nodiscard]] detail::PooledStatement<Driver> AcquireStatement(std::string_view sql) const
        {
            if (!driver_.IsOpen())
            {
                throw DatabaseError(ErrorCategory::Misuse, 0, 0, "Database connection is closed", std::string(sql));
            }
            return statementPool_.Acquire(sql);
        }

        // ---------------------------------------------------------------------
        // Schema Lifecycle
        // ---------------------------------------------------------------------

        template <MappedTable T>
        void Initialize()
        {
            std::string seqColumn;
            if constexpr (has_shared_sequence_v<T>)
            {
                seqColumn = detail::ValidateSharedSequence<T>();
            }
            auto lock = LockWrite();
            const std::string ddl = detail::SchemaGenerator<T, dialect_type>::CreateTableDdl(false);
            driver_.ExecuteRaw(ddl);
            detail::SchemaValidator<T, Driver>::VerifyTable(driver_, false, coreOptions_.strictConstraintValidation);
            for (const auto &idxDdl : detail::SchemaGenerator<T, dialect_type>::CreateIndexesDdl(false))
            {
                driver_.ExecuteRaw(idxDdl);
            }
            detail::SchemaValidator<T, Driver>::VerifyUniqueConstraints(driver_, coreOptions_.strictConstraintValidation);

            if constexpr (has_shared_sequence_v<T>)
            {
                driver_.ExecuteRaw(detail::SharedSequenceTableDdl<dialect_type>());
                const std::string seedSql = detail::SharedSequenceSeedSql<T, dialect_type>(seqColumn);
                auto stmt = AcquireStatement(seedSql);
                stmt.Binder().BindText(1, SharedSequenceTraits<T>::name);
                (void)stmt.Step();
            }
        }

        template <MappedTable T>
        void InitializeTemp()
        {
            static_assert(Driver::kSupportsTempTables, "Selected database driver does not support temporary tables");
            auto lock = LockWrite();
            const std::string ddl = detail::SchemaGenerator<T, dialect_type>::CreateTableDdl(true);
            driver_.ExecuteRaw(ddl);
            detail::SchemaValidator<T, Driver>::VerifyTable(driver_, true, false);
            for (const auto &idxDdl : detail::SchemaGenerator<T, dialect_type>::CreateIndexesDdl(true))
            {
                driver_.ExecuteRaw(idxDdl);
            }
        }

        template <MappedTable T>
        void DropTable()
        {
            auto lock = LockWrite();
            driver_.ExecuteRaw(dialect_type::DropTableSql(TableTraits<T>::name, false));
        }

        template <MappedTable T>
        void DropTempTable()
        {
            static_assert(Driver::kSupportsTempTables, "Selected database driver does not support temporary tables");
            auto lock = LockWrite();
            driver_.ExecuteRaw(dialect_type::DropTableSql(TableTraits<T>::name, true));
        }

        [[nodiscard]] bool TableExists(std::string_view tableName) const
        {
            auto lock = LockRead();
            return driver_.TableExists(tableName);
        }

        template <MappedTable T>
        [[nodiscard]] bool TableExists() const
        {
            return TableExists(TableTraits<T>::name);
        }

        // ---------------------------------------------------------------------
        // Bounded MPSC Asynchronous Write Queue
        // ---------------------------------------------------------------------

        void EnqueueTask(WriteTask task)
        {
            if (driver_.IsReadOnly())
            {
                throw std::logic_error("Cannot enqueue asynchronous writes on a read-only database");
            }
            {
                std::lock_guard<std::mutex> lock(asyncMutex_);
                if (!asyncRunning_.load())
                {
                    throw std::logic_error("Cannot enqueue asynchronous writes after database shutdown");
                }
                if (asyncError_)
                {
                    std::rethrow_exception(asyncError_);
                }
                if (asyncQueue_.size() >= coreOptions_.maxAsyncQueueSize)
                {
                    throw std::runtime_error("Asynchronous write queue capacity exceeded");
                }
                asyncQueue_.push_back(AsyncItem{++asyncEnqueueVersion_, std::move(task)});
            }
            asyncCvNotEmpty_.notify_one();
        }

        template <MappedTable T>
        void InsertAsync(T item, bool isTemp = false);

        template <MappedTable T>
        void InsertAsync(std::vector<T> items, bool isTemp = false);

        void FlushAsync()
        {
            std::unique_lock<std::mutex> lock(asyncMutex_);
            const uint64_t targetVersion = asyncEnqueueVersion_;
            if (asyncError_)
            {
                std::rethrow_exception(asyncError_);
            }
            if (asyncFlushedVersion_ >= targetVersion)
            {
                return;
            }
            if (!asyncRunning_.load())
            {
                throw std::logic_error("Cannot flush a stopped asynchronous writer");
            }
            asyncCvNotEmpty_.notify_one();
            asyncCvFlushed_.wait(lock, [this, targetVersion]()
            {
                return asyncFlushedVersion_ >= targetVersion || asyncError_ || !asyncRunning_.load();
            });
            if (asyncError_)
            {
                std::rethrow_exception(asyncError_);
            }
            if (asyncFlushedVersion_ < targetVersion)
            {
                throw std::runtime_error("Asynchronous writer stopped before flush completed");
            }
        }

        [[nodiscard]] size_t PendingAsyncCount() const
        {
            std::lock_guard<std::mutex> lock(asyncMutex_);
            return asyncQueue_.size();
        }

        // ---------------------------------------------------------------------
        // Table, Join & UnionAll Accessors (defined in table.hpp / join_builder.hpp / union_all_builder.hpp)
        // ---------------------------------------------------------------------

        template <MappedTable T>
        tessera::Table<T, Driver> Table();

        template <MappedTable T>
        tessera::Table<T, Driver> TempTable();

        template <MappedTable T1, MappedTable T2, typename M1, typename M2>
        [[nodiscard]] auto Join(M1 T1::*m1, M2 T2::*m2);

        template <MappedTable T1, MappedTable T2, typename M1, typename M2>
        [[nodiscard]] auto LeftJoin(M1 T1::*m1, M2 T2::*m2);

        template <typename... Projections>
        [[nodiscard]] auto UnionAll(Projections... projections);

    protected:
        /// @brief Private read-only constructor used exclusively by ReadOnlyDatabase<Driver>.
        Database(detail::ReadOnlyTag, std::string uri, read_only_options_type options)
            : uri_(std::move(uri))
            , statementPool_(driver_, options.statementPoolMaxEntries, options.statementPoolMaxIdlePerSql)
        {
            coreOptions_.logger = options.logger;
            coreOptions_.statementPoolMaxEntries = options.statementPoolMaxEntries;
            coreOptions_.statementPoolMaxIdlePerSql = options.statementPoolMaxIdlePerSql;
            driver_.OpenReadOnly(uri_, options);
        }

    private:
        friend class Transaction<Driver>;
        friend class ReadOnlyDatabase<Driver>;

        void BeginTransaction(std::unique_lock<detail::WriterPreferringSharedMutex> &outerLock,
                              std::string &savepoint)
        {
            std::unique_lock<std::mutex> stateLock(txMutex_);
            const auto currentThread = std::this_thread::get_id();
            if (!txStack_.empty() && txOwner_ == currentThread)
            {
                savepoint = "tessera_sp_" + std::to_string(++savepointCounter_);
                txStack_.push_back(savepoint);
                stateLock.unlock();
                try
                {
                    driver_.ExecuteRaw(dialect_type::SavepointSql(savepoint));
                }
                catch (...)
                {
                    stateLock.lock();
                    txStack_.pop_back();
                    throw;
                }
                return;
            }
            stateLock.unlock();

            if constexpr (Driver::kRequiresConnectionLock)
            {
                outerLock = std::unique_lock<detail::WriterPreferringSharedMutex>(rwMutex_);
            }

            stateLock.lock();
            txOwner_ = currentThread;
            txStack_.emplace_back();
            detail::ThreadOwnedTransactions().push_back(static_cast<const void *>(this));
            stateLock.unlock();

            try
            {
                const std::string_view beginSql = driver_.IsReadOnly()
                                                      ? dialect_type::BeginReadTransactionSql()
                                                      : dialect_type::BeginWriteTransactionSql();
                driver_.ExecuteRaw(beginSql);
            }
            catch (...)
            {
                stateLock.lock();
                txStack_.clear();
                txOwner_ = {};
                auto &owned = detail::ThreadOwnedTransactions();
                if (!owned.empty() && owned.back() == static_cast<const void *>(this))
                {
                    owned.pop_back();
                }
                throw;
            }
        }

        void FinishTransaction(const std::string &savepoint, bool commit)
        {
            {
                std::lock_guard<std::mutex> lock(txMutex_);
                if (txOwner_ != std::this_thread::get_id() || txStack_.empty() || txStack_.back() != savepoint)
                {
                    throw std::logic_error("Transactions must complete on their owner thread in strict LIFO order");
                }
            }

            if (!driver_.InTransaction())
            {
                if (commit)
                {
                    throw std::logic_error("Cannot commit a transaction already rolled back by the database engine");
                }
            }
            else if (savepoint.empty())
            {
                driver_.ExecuteRaw(commit ? dialect_type::CommitTransactionSql()
                                          : dialect_type::RollbackTransactionSql());
            }
            else
            {
                driver_.ExecuteRaw(commit ? dialect_type::ReleaseSavepointSql(savepoint)
                                          : dialect_type::RollbackToSavepointSql(savepoint));
            }

            std::lock_guard<std::mutex> lock(txMutex_);
            txStack_.pop_back();
            if (txStack_.empty())
            {
                txOwner_ = {};
                auto &owned = detail::ThreadOwnedTransactions();
                if (const auto pos = std::find(owned.rbegin(), owned.rend(), static_cast<const void *>(this));
                    pos != owned.rend())
                {
                    owned.erase(std::next(pos).base());
                }
            }
        }

        struct AsyncItem
        {
            uint64_t sequence;
            WriteTask task;
        };

        void StartAsyncWorker()
        {
            asyncRunning_.store(true);
            asyncError_ = nullptr;
            asyncWorker_ = std::thread(&Database::AsyncWorkerLoop, this);
        }

        void StopAsyncWorker() noexcept
        {
            const bool wasRunning = asyncRunning_.exchange(false);
            if (!wasRunning && !asyncWorker_.joinable())
            {
                return;
            }
            asyncCvNotEmpty_.notify_all();
            asyncCvFlushed_.notify_all();
            if (asyncWorker_.joinable())
            {
                asyncWorker_.join();
            }
        }

        void AsyncWorkerLoop()
        {
            try
            {
                std::vector<AsyncItem> batch;
                batch.reserve(std::max<size_t>(1, coreOptions_.asyncBatchSize));

                while (true)
                {
                    try
                    {
                        std::unique_lock<std::mutex> lock(asyncMutex_);
                        asyncCvNotEmpty_.wait_for(lock, coreOptions_.asyncFlushInterval, [this]()
                        {
                            return !asyncQueue_.empty() || !asyncRunning_.load();
                        });

                        if (asyncQueue_.empty())
                        {
                            if (!asyncRunning_.load())
                            {
                                break;
                            }
                            continue;
                        }

                        const size_t count =
                            std::min(asyncQueue_.size(), std::max<size_t>(1, coreOptions_.asyncBatchSize));
                        batch.clear();
                        for (size_t i = 0; i < count; ++i)
                        {
                            batch.push_back(std::move(asyncQueue_.front()));
                            asyncQueue_.pop_front();
                        }
                        lock.unlock();

                        ProcessAsyncBatch(batch);

                        const uint64_t completed = batch.back().sequence;
                        lock.lock();
                        asyncFlushedVersion_ = std::max(asyncFlushedVersion_, completed);
                        lock.unlock();
                        asyncCvFlushed_.notify_all();
                    }
                    catch (const CodecError &)
                    {
                        // Codec/application errors are never suppressed.
                        throw;
                    }
                    catch (const DatabaseError &err)
                    {
                        if (!coreOptions_.asyncSuppressDriverErrors)
                        {
                            throw;
                        }
                        Log("Asynchronous batch database error (suppressed): " + err.Message());
                        const uint64_t completed = batch.back().sequence;
                        {
                            std::lock_guard<std::mutex> lock(asyncMutex_);
                            asyncFlushedVersion_ = std::max(asyncFlushedVersion_, completed);
                        }
                        asyncCvFlushed_.notify_all();
                    }
                }
            }
            catch (...)
            {
                const auto err = std::current_exception();
                try
                {
                    std::rethrow_exception(err);
                }
                catch (const std::exception &ex)
                {
                    Log(std::string("Asynchronous writer halted after error: ") + ex.what());
                }
                catch (...)
                {
                    Log("Asynchronous writer halted after unknown error");
                }
                std::lock_guard<std::mutex> lock(asyncMutex_);
                asyncError_ = err;
                asyncQueue_.clear();
            }
            asyncRunning_.store(false);
            asyncCvFlushed_.notify_all();
        }

        void ProcessAsyncBatch(const std::vector<AsyncItem> &batch)
        {
            auto tx = ThisTransaction();
            try
            {
                for (const auto &item : batch)
                {
                    item.task(*this);
                }
                tx.Commit();
            }
            catch (...)
            {
                try
                {
                    tx.Rollback();
                }
                catch (...)
                {
                }
                throw;
            }
        }

        Driver driver_;
        std::string uri_;
        CoreOptions coreOptions_;
        mutable detail::WriterPreferringSharedMutex rwMutex_;
        detail::StatementPool<Driver> statementPool_;

        mutable std::mutex txMutex_;
        std::thread::id txOwner_{};
        std::vector<std::string> txStack_;
        uint64_t savepointCounter_ = 0;

        mutable std::mutex asyncMutex_;
        std::condition_variable asyncCvNotEmpty_;
        std::condition_variable asyncCvFlushed_;
        std::deque<AsyncItem> asyncQueue_;
        std::atomic<bool> asyncRunning_{false};
        uint64_t asyncEnqueueVersion_ = 0;
        uint64_t asyncFlushedVersion_ = 0;
        std::exception_ptr asyncError_;
        std::thread asyncWorker_;
    };
} // namespace tessera
