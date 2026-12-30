// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file database.hpp
/// @brief Zero-overhead, driver-parameterized Database<Driver> and nested Transaction<Driver>.

#include "core/error.hpp"
#include "core/locking.hpp"
#include "core/metadata.hpp"
#include "core/options.hpp"
#include "driver/driver_concepts.hpp"
#include "driver/statement_pool.hpp"
#include "schema/schema_generator.hpp"
#include "schema/shared_sequence.hpp"

#if defined(TESSERA_HAS_SQLITE)
#    include "driver/sqlite_driver.hpp"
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
#include <optional>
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

    template <MappedTable T, typename... ChildNodes>
    struct Loaded;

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
        /// @brief Begins an outer transaction or nested savepoint on db.
        explicit Transaction(Database<Driver> &db)
            : db_(&db)
        {
            db_->BeginTransaction(writeLock_, savepointName_);
        }

        /// @brief Automatically rolls back the transaction or savepoint if not yet committed.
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

        /// @brief Transaction is non-copyable.
        Transaction(const Transaction &) = delete;
        /// @brief Transaction is non-copy-assignable.
        Transaction &operator=(const Transaction &) = delete;
        /// @brief Transaction is non-movable.
        Transaction(Transaction &&) = delete;
        /// @brief Transaction is non-move-assignable.
        Transaction &operator=(Transaction &&) = delete;

        /// @brief Commits this transaction or releases its savepoint.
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

        /// @brief Rolls back this transaction or rolls back to its savepoint.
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

        /// @brief Returns true when this guard represents a nested SAVEPOINT inside an outer transaction.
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
        /// @brief Concrete storage driver policy type.
        using driver_type = Driver;
        /// @brief SQL dialect policy associated with Driver.
        using dialect_type = typename Driver::dialect_type;
        /// @brief Driver-specific writable options type.
        using options_type = typename Driver::options_type;
        /// @brief Driver-specific read-only options type.
        using read_only_options_type = typename Driver::read_only_options_type;
        /// @brief Callable executed by the background asynchronous writer thread.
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

        /// @brief Stops the async writer, clears pooled statements, and closes the database connection.
        ~Database() { Close(); }

        /// @brief Database is non-copyable.
        Database(const Database &) = delete;
        /// @brief Database is non-copy-assignable.
        Database &operator=(const Database &) = delete;
        /// @brief Database is non-movable.
        Database(Database &&) = delete;
        /// @brief Database is non-move-assignable.
        Database &operator=(Database &&) = delete;

        /// @brief Stops background async writes, shuts down the statement pool, and closes the driver.
        void Close() noexcept
        {
            StopAsyncWorker();
            std::unique_lock<detail::WriterPreferringSharedMutex> lock(rwMutex_);
            statementPool_.Shutdown();
            driver_.Close();
        }

        /// @brief Returns true when the underlying backend connection is open.
        [[nodiscard]] bool IsOpen() const noexcept { return driver_.IsOpen(); }
        /// @brief Returns true when the connection was opened in read-only mode.
        [[nodiscard]] bool IsReadOnly() const noexcept { return driver_.IsReadOnly(); }
        /// @brief Returns the filesystem path or connection URI used to open this database.
        [[nodiscard]] const std::string &Uri() const noexcept { return uri_; }
        /// @brief Returns the engine-agnostic CoreOptions snapshot for this connection.
        [[nodiscard]] const CoreOptions &Options() const noexcept { return coreOptions_; }

        /// @brief Direct zero-cost access to the concrete backend driver for engine-specific operations
        ///        (e.g., SQLite Checkpoint/Vacuum/VerifyIntegrity or MockDriver inspection).
        [[nodiscard]] Driver &Backend() noexcept { return driver_; }
        /// @brief Const access to the concrete backend driver.
        [[nodiscard]] const Driver &Backend() const noexcept { return driver_; }

        /// @brief Returns the most recently generated auto-increment row identifier on this connection.
        [[nodiscard]] int64_t LastInsertRowId() const noexcept { return driver_.LastInsertRowId(); }
        /// @brief Returns the number of rows modified by the most recent statement.
        [[nodiscard]] int64_t AffectedRows() const noexcept { return driver_.AffectedRows(); }

        /// @brief Clears idle cached prepared statements to reclaim memory.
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

        /// @brief Returns true when the calling thread owns an active outer transaction on this database.
        [[nodiscard]] bool IsTransactionOwner() const noexcept
        {
            const auto &owned = detail::ThreadOwnedTransactions();
            return std::find(owned.begin(), owned.end(), static_cast<const void *>(this)) != owned.end();
        }

        /// @brief Acquires a shared reader lock unless the current thread already owns a transaction.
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

        /// @brief Acquires an exclusive writer lock unless the current thread already owns a transaction.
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

        /// @brief Starts an RAII transaction or nested savepoint scoped to the caller.
        [[nodiscard]] Transaction<Driver> ThisTransaction()
        {
            return Transaction<Driver>(*this);
        }

        /// @brief Runs one or more callables inside a single transaction, committing on success or rolling back on throw.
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

        /// @brief Executes a raw SQL string under the database write lock.
        void ExecRaw(std::string_view sql)
        {
            auto lock = LockWrite();
            driver_.ExecuteRaw(sql);
        }

        /// @brief Leases a prepared statement from the bounded per-connection statement pool.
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

        /// @brief Creates the main table, indexes, and optional shared-sequence counter for T idempotently,
        ///        validating existing schema metadata against TESSERA_TABLE.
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
            detail::SchemaValidator<T, Driver>::VerifyForeignKeys(driver_, coreOptions_.strictConstraintValidation);

            if constexpr (has_shared_sequence_v<T>)
            {
                driver_.ExecuteRaw(detail::SharedSequenceTableDdl<dialect_type>());
                const std::string seedSql = detail::SharedSequenceSeedSql<T, dialect_type>(seqColumn);
                auto stmt = AcquireStatement(seedSql);
                stmt.Binder().BindText(1, SharedSequenceTraits<T>::name);
                (void)stmt.Step();
            }
        }

        /// @brief Creates a session-local temporary table and its indexes for T idempotently.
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

        /// @brief Drops the main table for T if it exists.
        template <MappedTable T>
        void DropTable()
        {
            auto lock = LockWrite();
            driver_.ExecuteRaw(dialect_type::DropTableSql(TableTraits<T>::name, false));
        }

        /// @brief Drops the temporary table for T if it exists.
        template <MappedTable T>
        void DropTempTable()
        {
            static_assert(Driver::kSupportsTempTables, "Selected database driver does not support temporary tables");
            auto lock = LockWrite();
            driver_.ExecuteRaw(dialect_type::DropTableSql(TableTraits<T>::name, true));
        }

        /// @brief Checks whether a table with the given SQL name exists.
        [[nodiscard]] bool TableExists(std::string_view tableName) const
        {
            auto lock = LockRead();
            return driver_.TableExists(tableName);
        }

        /// @brief Checks whether the mapped table for T exists.
        template <MappedTable T>
        [[nodiscard]] bool TableExists() const
        {
            return TableExists(TableTraits<T>::name);
        }

        // ---------------------------------------------------------------------
        // Bounded MPSC Asynchronous Write Queue
        // ---------------------------------------------------------------------

        /// @brief Enqueues a write task onto the bounded background MPSC writer queue.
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

        /// @brief Enqueues a single row for asynchronous background insertion.
        template <MappedTable T>
        void InsertAsync(T item, bool isTemp = false);

        /// @brief Enqueues a batch of rows for asynchronous background insertion.
        template <MappedTable T>
        void InsertAsync(std::vector<T> items, bool isTemp = false);

        /// @brief Blocks until all queued asynchronous writes up to this point have committed, rethrowing worker errors.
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

        /// @brief Returns the number of queued asynchronous write tasks not yet drained.
        [[nodiscard]] size_t PendingAsyncCount() const
        {
            std::lock_guard<std::mutex> lock(asyncMutex_);
            return asyncQueue_.size();
        }

        // ---------------------------------------------------------------------
        // Table, Join & UnionAll Accessors (defined in table.hpp / join_builder.hpp / union_all_builder.hpp)
        // ---------------------------------------------------------------------

        /// @brief Returns a Table handle targeting the main schema for mapped type T.
        template <MappedTable T>
        tessera::Table<T, Driver> Table();

        /// @brief Returns a Table handle targeting the temporary schema for mapped type T.
        template <MappedTable T>
        tessera::Table<T, Driver> TempTable();

        /// @brief Starts a variadic multi-table join chain rooted at mapped table T1.
        template <MappedTable T1>
        [[nodiscard]] auto From();

        /// @brief Starts an INNER JOIN between two mapped tables on the specified key columns.
        template <MappedTable T1, MappedTable T2, typename M1, typename M2>
        [[nodiscard]] auto Join(M1 T1::*m1, M2 T2::*m2);

        /// @brief Starts a LEFT JOIN between two mapped tables on the specified key columns.
        template <MappedTable T1, MappedTable T2, typename M1, typename M2>
        [[nodiscard]] auto LeftJoin(M1 T1::*m1, M2 T2::*m2);

        /// @brief Starts an INNER JOIN between T1 and T2 inferring the ON clause from TESSERA_FOREIGN_KEY.
        template <MappedTable T1, MappedTable T2>
        [[nodiscard]] auto Join();

        /// @brief Starts a LEFT JOIN between T1 and T2 inferring the ON clause from TESSERA_FOREIGN_KEY.
        template <MappedTable T1, MappedTable T2>
        [[nodiscard]] auto LeftJoin();

        /// @brief Finds all Child rows referencing `parent` via the unique TESSERA_FOREIGN_KEY from Child to Parent.
        template <MappedTable Child, MappedTable Parent>
        [[nodiscard]] std::vector<Child> FindRelated(const Parent &parent);

        /// @brief Finds all Child rows referencing `parent` via explicitly specified foreign key columns.
        template <MappedTable Child, MappedTable Parent, typename ChildMember, typename ParentMember>
        [[nodiscard]] std::vector<Child> FindRelated(const Parent &parent,
                                                     ChildMember Child::*fkMember,
                                                     ParentMember Parent::*refMember);

        /// @brief Finds the Parent row referenced by `child` via the unique TESSERA_FOREIGN_KEY from Child to Parent.
        template <MappedTable Parent, MappedTable Child>
        [[nodiscard]] std::optional<Parent> FindParent(const Child &child);

        /// @brief Finds the Parent row referenced by `child` via explicitly specified foreign key columns.
        template <MappedTable Parent, MappedTable Child, typename ChildMember, typename ParentMember>
        [[nodiscard]] std::optional<Parent> FindParent(const Child &child,
                                                       ChildMember Child::*fkMember,
                                                       ParentMember Parent::*refMember);

        /// @brief Batch-loads related Child rows for every Parent in `parents` without N+1 queries.
        template <MappedTable Child, MappedTable Parent>
        [[nodiscard]] std::vector<std::vector<Child>> Preload(const std::vector<Parent> &parents);

        /// @brief Batch-loads related Child rows for every Parent in `parents` using explicit foreign key columns.
        template <MappedTable Child, MappedTable Parent, typename ChildMember, typename ParentMember>
        [[nodiscard]] std::vector<std::vector<Child>> Preload(const std::vector<Parent> &parents,
                                                              ChildMember Child::*fkMember,
                                                              ParentMember Parent::*refMember);

        /// @brief Batch-loads referenced Parent rows for every Child in `children` without N+1 queries.
        template <MappedTable Parent, MappedTable Child>
        [[nodiscard]] std::vector<std::optional<Parent>> PreloadParents(const std::vector<Child> &children);

        /// @brief Batch-loads referenced Parent rows for every Child in `children` using explicit foreign key columns.
        template <MappedTable Parent, MappedTable Child, typename ChildMember, typename ParentMember>
        [[nodiscard]] std::vector<std::optional<Parent>> PreloadParents(const std::vector<Child> &children,
                                                                        ChildMember Child::*fkMember,
                                                                        ParentMember Parent::*refMember);

        /// @brief Stages a parent row, stamps its key onto `children`, and stages all children (no transaction started).
        template <MappedTable Parent, MappedTable Child>
        void StageWithChildren(Parent &parent, std::vector<Child> &children);

        /// @brief Stages a parent row and `children` using explicitly specified foreign key columns.
        template <MappedTable Parent, MappedTable Child, typename ChildMember, typename ParentMember>
        void StageWithChildren(Parent &parent,
                               std::vector<Child> &children,
                               ChildMember Child::*fkMember,
                               ParentMember Parent::*refMember);

        /// @brief Atomically inserts `parent`, stamps its key onto `children`, and inserts all children in one transaction.
        template <MappedTable Parent, MappedTable Child>
        void WriteWithChildren(Parent &parent, std::vector<Child> &children);

        /// @brief Atomically inserts `parent` and `children` using explicitly specified foreign key columns.
        template <MappedTable Parent, MappedTable Child, typename ChildMember, typename ParentMember>
        void WriteWithChildren(Parent &parent,
                               std::vector<Child> &children,
                               ChildMember Child::*fkMember,
                               ParentMember Parent::*refMember);

        /// @brief Stages `parent` and one or more WithChildren(...) child groups without starting a transaction.
        template <MappedTable Parent, typename... ChildGroups>
        void StageGraph(Parent &parent, ChildGroups &&...groups);

        /// @brief Atomically inserts `parent` and one or more WithChildren(...) child groups in a single transaction.
        template <MappedTable Parent, typename... ChildGroups>
        void WriteGraph(Parent &parent, ChildGroups &&...groups);

        /// @brief Recursively stages a multi-level Loaded<T, ...> tree without starting a transaction.
        template <MappedTable T, typename... ChildNodes>
        void StageGraph(Loaded<T, ChildNodes...> &node);

        /// @brief Atomically inserts a multi-level Loaded<T, ...> tree in a single transaction.
        template <MappedTable T, typename... ChildNodes>
        void WriteGraph(Loaded<T, ChildNodes...> &node);

        /// @brief Eagerly hydrates a multi-level value tree for `parents` with zero N+1 queries (1 query per branch).
        template <MappedTable Parent, typename... Includes>
        [[nodiscard]] auto LoadGraph(const std::vector<Parent> &parents, Includes... includes);

        /// @brief Eagerly hydrates a multi-level value tree rooted at a single `parent` row.
        template <MappedTable Parent, typename... Includes>
        [[nodiscard]] auto LoadGraph(const Parent &parent, Includes... includes);

        /// @brief Finds all Target rows linked to `source` via a many-to-many JoinTable in a single JOIN query.
        template <MappedTable Target, MappedTable JoinTable, MappedTable Source>
        [[nodiscard]] std::vector<Target> FindRelatedThrough(const Source &source);

        /// @brief Batch-loads all Target rows linked to every Source in `sources` via JoinTable (zero N+1 queries).
        template <MappedTable Target, MappedTable JoinTable, MappedTable Source>
        [[nodiscard]] std::vector<std::vector<Target>> PreloadThrough(const std::vector<Source> &sources);

        /// @brief Stages an idempotent many-to-many link row in JoinTable connecting `source` and `target`.
        template <MappedTable JoinTable, MappedTable Source, MappedTable Target>
        void StageLink(const Source &source, const Target &target);

        /// @brief Atomically creates an idempotent many-to-many link row in JoinTable connecting `source` and `target`.
        template <MappedTable JoinTable, MappedTable Source, MappedTable Target>
        void Link(const Source &source, const Target &target);

        /// @brief Stages deletion of the JoinTable link row connecting `source` and `target`.
        template <MappedTable JoinTable, MappedTable Source, MappedTable Target>
        int64_t StageUnlink(const Source &source, const Target &target);

        /// @brief Atomically removes the JoinTable link row connecting `source` and `target`.
        template <MappedTable JoinTable, MappedTable Source, MappedTable Target>
        int64_t Unlink(const Source &source, const Target &target);

        /// @brief Stages a full replacement of `source`'s JoinTable links with `targets`.
        template <MappedTable JoinTable, MappedTable Source, MappedTable Target>
        void StageSyncLinks(const Source &source, const std::vector<Target> &targets);

        /// @brief Atomically replaces all of `source`'s JoinTable links with `targets` in a single transaction.
        template <MappedTable JoinTable, MappedTable Source, MappedTable Target>
        void SyncLinks(const Source &source, const std::vector<Target> &targets);

        /// @brief Combines two or more Select projections from this database into a heterogeneous variant stream.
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
