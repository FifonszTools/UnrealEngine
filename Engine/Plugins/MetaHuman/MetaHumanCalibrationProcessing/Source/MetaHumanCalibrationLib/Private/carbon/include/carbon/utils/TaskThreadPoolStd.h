// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
#pragma once

#include <carbon/Common.h>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "carbon/utils/TaskThreadPoolUE.h"

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)


// A collection of classes that implement Asynchronous execution.
// When running outside of UE the custom implementation in XXXX is used.
// When running within UE the function calls are passed to native UE types.

class TaskFutureStd;
class TaskThreadPoolStd
{
public:
    static std::shared_ptr<TaskThreadPoolStd> GlobalInstance(bool createIfNotAvailable, int numThreads = MaxNumThreads());
    static void ParallelFor(int number, std::function<void(int)>&& Body);

    TaskThreadPoolStd(int numThreads);
    ~TaskThreadPoolStd();

    void Stop();

    size_t NumThreads() const { return m_workerThreads.size(); }
    void SetNumThreads(int numThreads);
    static size_t MaxNumThreads();

    TaskFutureStd AddTask(std::function<void()>&& task);

    void AddTaskRangeAndWait(int numTasks, const std::function<void(int, int)>& processFunction, int numThreadsToUseHint = -1);

    /**
     * Calls chunkFunction(chunk) for every chunk in [0, numChunks) and waits until all of them have finished.
     * The calling thread processes chunks too, and workers claim the next chunk from an atomic counter, so a call
     * costs one allocation and one lock however many chunks it has, and completes even when no worker is free.
     * If chunks throw, the first exception is rethrown once every chunk has finished.
     */
    void RunChunksAndWait(int numChunks, const std::function<void(int)>& chunkFunction);

    /**
     * Calls processFunction(start, end) on chunks of grainSize items covering [0, numItems) (the last chunk may be
     * smaller) and waits until all of them have finished. The chunk boundaries depend only on numItems and grainSize,
     * never on the number of threads. Use it for kernels whose cost per item is known, so that every chunk is worth
     * dispatching.
     */
    void ParallelForRange(int numItems, int grainSize, const std::function<void(int, int)>& processFunction);

    //! explicitly run a task (or the chunks of a RunChunksAndWait call) if any is queued
    void RunTask();

private:
    struct ChunkJob;

    void RunWorkerThread();

    //! Runs queued work: the chunks of the oldest chunk job that has any left, else the oldest task.
    //! Expects @p lock to hold m_mutex and releases it before running anything; returns false, with the lock still
    //! held, if nothing was queued.
    bool RunQueuedWork(std::unique_lock<std::mutex>& lock);

    //! Call with m_mutex held after changing m_tasks or m_chunkJobs.
    void UpdateNumQueued() { m_numQueued.store(int(m_tasks.size() + m_chunkJobs.size()), std::memory_order_relaxed); }

private:
    std::atomic<bool> m_stop;
    std::mutex m_mutex;
    std::condition_variable m_conditionVariable;
    std::deque<std::packaged_task<void()>> m_tasks;
    std::deque<std::shared_ptr<ChunkJob>> m_chunkJobs;
    //! m_tasks.size() + m_chunkJobs.size(), readable without the lock so that waiting threads poll it instead of m_mutex
    std::atomic<int> m_numQueued{0};
    std::vector<std::thread> m_workerThreads;
};

class TaskFutureStd
{
public:
    TaskFutureStd() : m_future(), m_pool(nullptr) {}
    TaskFutureStd(std::future<void>&& future, TaskThreadPoolStd* pool) : m_future(std::move(future)), m_pool(pool) {}
    TaskFutureStd(TaskFutureStd&&) = default;
    TaskFutureStd(const TaskFutureStd&) = delete;
    TaskFutureStd& operator=(TaskFutureStd&&) = default;
    TaskFutureStd& operator=(const TaskFutureStd&) = delete;

    bool Valid() const;
    bool Ready() const;
    void Wait();

private:
    std::future<void> m_future;
    TaskThreadPoolStd* m_pool;
};

class TaskFuturesStd
{
public:
    TaskFuturesStd() = default;
    ~TaskFuturesStd();

    void Reserve(size_t size) { m_futures.reserve(size); }

    void Add(TaskFutureStd&& future);
    void Wait();

private:
    std::vector<TaskFutureStd> m_futures;
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
