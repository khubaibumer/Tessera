// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
#pragma once

/// @file locking.hpp
/// @brief Writer-preferring shared mutex preventing write starvation under sustained concurrent reads.

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <shared_mutex>

namespace tessera::detail
{
    /// @brief Shared reader-writer mutex that gives waiting writers priority over incoming readers.
    class WriterPreferringSharedMutex
    {
    public:
        WriterPreferringSharedMutex() = default;
        WriterPreferringSharedMutex(const WriterPreferringSharedMutex &) = delete;
        WriterPreferringSharedMutex &operator=(const WriterPreferringSharedMutex &) = delete;

        void lock()
        {
            {
                std::lock_guard<std::mutex> stateLock(stateMutex_);
                ++waitingWriters_;
            }
            rwMutex_.lock();
            {
                std::lock_guard<std::mutex> stateLock(stateMutex_);
                --waitingWriters_;
            }
            cv_.notify_all();
        }

        void unlock()
        {
            rwMutex_.unlock();
            cv_.notify_all();
        }

        void lock_shared()
        {
            while (true)
            {
                std::unique_lock<std::mutex> stateLock(stateMutex_);
                cv_.wait(stateLock, [this]() { return waitingWriters_ == 0; });
                stateLock.unlock();

                rwMutex_.lock_shared();
                stateLock.lock();
                if (waitingWriters_ == 0)
                {
                    return;
                }
                stateLock.unlock();
                rwMutex_.unlock_shared();
            }
        }

        void unlock_shared()
        {
            rwMutex_.unlock_shared();
        }

    private:
        std::shared_mutex rwMutex_;
        std::mutex stateMutex_;
        std::condition_variable cv_;
        size_t waitingWriters_ = 0;
    };
} // namespace tessera::detail
