// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#ifndef WITH_EDITOR
#include <carbon/utils/TaskThreadPoolStd.h>
#include <carbon/utils/TaskFailures.h>

#include <algorithm>
#include <cstdint>
#include <exception>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

using taskfailures::LogErrorNoThrow;
using taskfailures::RecordTaskFailure;

// One RunChunksAndWait call. Threads claim chunk indices from nextChunk, so the job is queued once however many
// chunks it has. A worker can still hold the job after the call returned, so it is shared, but it only calls
// chunkFunction for a chunk it claimed, and the call waits for every claimed chunk, so the reference stays valid
// for as long as it is used.
struct TaskThreadPoolStd::ChunkJob
{
    ChunkJob(int numChunks, const std::function<void(int)>& chunkFunction) : numChunks(numChunks), chunkFunction(chunkFunction) {}

    bool HasChunksLeft() const { return nextChunk.load(std::memory_order_relaxed) < numChunks; }

    void RunChunks()
    {
        if (!HasChunksLeft()) { return; }
        int64_t chunk;
        while ((chunk = nextChunk.fetch_add(1, std::memory_order_relaxed)) < numChunks)
        {
            try
            {
                chunkFunction(int(chunk));
            }
            catch (...)
            {
                std::lock_guard<std::mutex> lock(exceptionMutex);
                RecordTaskFailure(firstException, std::current_exception());
            }
            // release: the caller reads the chunk's results after seeing every chunk finished
            numFinished.fetch_add(1, std::memory_order_release);
        }
    }

    const int numChunks;
    const std::function<void(int)>& chunkFunction;
    // 64 bit: each thread takes one index past the last chunk, which must not overflow when numChunks is close to INT_MAX
    std::atomic<int64_t> nextChunk{0};
    std::atomic<int> numFinished{0};
    std::mutex exceptionMutex;
    std::exception_ptr firstException;
};

std::shared_ptr<TaskThreadPoolStd> TaskThreadPoolStd::GlobalInstance(bool createIfNotAvailable, int numThreads)
{
    static std::mutex mutex;
    static std::weak_ptr<TaskThreadPoolStd> weakPtr;
    std::unique_lock<std::mutex> lock(mutex);
    auto ptr = weakPtr.lock();
    if (!ptr && createIfNotAvailable)
    {
        ptr = std::make_shared<TaskThreadPoolStd>(numThreads);
        weakPtr = ptr;
    }
    return ptr;
}

TaskThreadPoolStd::TaskThreadPoolStd(int numThreads) : m_stop(false)
{
    if (numThreads <= 0 || numThreads > (int)MaxNumThreads()) numThreads = (int)MaxNumThreads();

    LOG_VERBOSE("Creating thread pool with {} threads.", numThreads);
    for (int i = 0; i < numThreads; ++i)
    {
        m_workerThreads.emplace_back(std::thread([&](int threadNum) {
                #if defined(__APPLE__)
                std::string threadName = std::string("TaskThread ") + std::to_string(threadNum);
                pthread_setname_np(threadName.c_str());
                #elif !defined(_MSC_VER)
                std::string threadName = std::string("TaskThread ") + std::to_string(threadNum);
                pthread_setname_np(pthread_self(), threadName.c_str());
                #else
                (void)threadNum;
                #endif
                RunWorkerThread();
            }, i));
    }
}

TaskThreadPoolStd::~TaskThreadPoolStd()
{
    Stop();
}

size_t TaskThreadPoolStd::MaxNumThreads()
{
    return std::thread::hardware_concurrency();
}

void TaskThreadPoolStd::SetNumThreads(int numThreads)
{
    if (numThreads <= 0 || numThreads > (int)MaxNumThreads()) numThreads = (int)MaxNumThreads();

    Stop();
    m_stop = false;
    m_workerThreads.clear();
    for (int i = 0; i < numThreads; ++i)
    {
        m_workerThreads.emplace_back(std::thread([&](int threadNum) {
                #if defined(__APPLE__)
                std::string threadName = std::string("TaskThread ") + std::to_string(threadNum);
                pthread_setname_np(threadName.c_str());
                #elif !defined(_MSC_VER)
                std::string threadName = std::string("TaskThread ") + std::to_string(threadNum);
                pthread_setname_np(pthread_self(), threadName.c_str());
                #else
                (void)threadNum;
                #endif
                RunWorkerThread();
            }, i));
    }
}

void TaskThreadPoolStd::Stop()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    if (m_stop || m_workerThreads.empty()) { return; }

    m_stop = true;
    lock.unlock();
    m_conditionVariable.notify_all();
    for (size_t i = 0; i < m_workerThreads.size(); ++i)
    {
        if (m_workerThreads[i].joinable())
        {
            // for now detach here as we have a strange bug on windows where this will not join even if the threads have finished
            m_workerThreads[i].join();
        }
        else
        {
            LOG_ERROR("thread {} is not joinable", i);
        }
    }
    m_workerThreads.clear();
}

void TaskThreadPoolStd::RunWorkerThread()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    while (true)
    {
        if (RunQueuedWork(lock))
        {
            lock.lock();
        }
        else if (m_stop)
        {
            return;
        }
        else
        {
            m_conditionVariable.wait(lock);
        }
    }
}

bool TaskThreadPoolStd::RunQueuedWork(std::unique_lock<std::mutex>& lock)
{
    // chunk jobs first: their callers are blocked until every chunk has finished
    while (!m_chunkJobs.empty())
    {
        std::shared_ptr<ChunkJob> job = m_chunkJobs.front();
        if (job->HasChunksLeft())
        {
            lock.unlock();
            job->RunChunks();
            return true;
        }
        // every chunk is claimed, so nobody needs to find this job again
        m_chunkJobs.pop_front();
        UpdateNumQueued();
    }
    if (m_tasks.size() > 0)
    {
        std::packaged_task<void()> packagedTask = std::move(m_tasks.front());
        m_tasks.pop_front();
        UpdateNumQueued();
        lock.unlock();
        if (packagedTask.valid())
        {
            packagedTask();
        }
        return true;
    }
    return false;
}

void TaskThreadPoolStd::RunTask()
{
    // Take the lock even when nothing is queued. TaskFutureStd::Wait calls this in a loop between checks of its
    // future; without the lock in between, that loop takes the future's mutex so often that the worker finishing
    // the task waits to store its result (120 AddTask + TaskFutures::Wait became 3-4x slower).
    std::unique_lock<std::mutex> lock(m_mutex);
    RunQueuedWork(lock);
}

TaskFutureStd TaskThreadPoolStd::AddTask(std::function<void()>&& task)
{
    if (m_stop)
    {
        CARBON_CRITICAL("no tasks should be added when the thread pool has been stopped");
    }
    if (!task)
    {
        return TaskFutureStd(std::future<void>(), this);
    }
    std::packaged_task<void()> packagedTask(std::move(task));
    std::future<void> future = packagedTask.get_future();
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_tasks.emplace_back(std::move(packagedTask));
        UpdateNumQueued();
    }
    m_conditionVariable.notify_one();
    return TaskFutureStd(std::move(future), this);
}

void TaskThreadPoolStd::ParallelFor(int numTasks, std::function<void(int)>&& processFunction)
{
    // parallel for is only applicable when there is a global thread pool
    auto threadPool = GlobalInstance(/*createIfNotAvailable=*/false);
    if (threadPool)
    {
        threadPool->AddTaskRangeAndWait(numTasks, [&processFunction](int start, int end) {
                for (int i = start; i < end; ++i)
                {
                    processFunction(i);
                }
            });
    }
    else
    {
        for (int i = 0; i < numTasks; ++i)
        {
            processFunction(i);
        }
    }
}

void TaskThreadPoolStd::AddTaskRangeAndWait(int numTasks, const std::function<void(int, int)>& processFunction, int numThreadsToUseHint)
{
    if (m_stop)
    {
        CARBON_CRITICAL("no tasks should be added when the thread pool has been stopped");
    }
    if (numTasks == 0) { return; }
    if (numTasks == 1)
    {
        processFunction(0, numTasks);
        return;
    }

    if (numTasks < 0)
    {
        CARBON_CRITICAL("incorrect parallel call");
    }

    // The chunk boundaries are the ones this function always used (numThreadsToUse chunks whose sizes differ by at
    // most one), so callers whose results depend on them see no change; only the dispatch moved to RunChunksAndWait.
    const int maxNumThreads = std::max<int>(static_cast<int>(NumThreads()), 1);
    const int numThreadsToUse = std::min<int>(numTasks, (numThreadsToUseHint > 0 && numThreadsToUseHint < maxNumThreads) ? numThreadsToUseHint : maxNumThreads);
    const int tasksPerThread = numTasks / numThreadsToUse;
    const int additionalTasks = numTasks - tasksPerThread * numThreadsToUse;

    RunChunksAndWait(numThreadsToUse, [&](int k) {
            const int start = k * tasksPerThread + std::min(k, additionalTasks);
            const int numTasksForThisThread = (k < additionalTasks) ? (tasksPerThread + 1) : tasksPerThread;
            processFunction(start, start + numTasksForThisThread);
        });
}

void TaskThreadPoolStd::RunChunksAndWait(int numChunks, const std::function<void(int)>& chunkFunction)
{
    if (m_stop)
    {
        CARBON_CRITICAL("no tasks should be added when the thread pool has been stopped");
    }
    if (numChunks <= 0) { return; }
    if (numChunks == 1)
    {
        chunkFunction(0);
        return;
    }

    auto job = std::make_shared<ChunkJob>(numChunks, chunkFunction);
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_chunkJobs.emplace_back(job);
        UpdateNumQueued();
    }
    // the caller takes chunks too, so wake at most one worker per remaining chunk
    const int numWorkers = static_cast<int>(NumThreads());
    if (numChunks - 1 >= numWorkers)
    {
        m_conditionVariable.notify_all();
    }
    else
    {
        for (int i = 0; i < numChunks - 1; ++i)
        {
            m_conditionVariable.notify_one();
        }
    }

    job->RunChunks();

    // Every chunk must finish before we return, including when one of them throws.
    // The chunks hold references to the caller's stack frame, so propagating an
    // exception while a sibling chunk is still running destroys the data that chunk
    // is reading, and the process dies from a use-after-free. ChunkJob keeps the
    // first exception; wait for all chunks, then rethrow.
    while (job->numFinished.load(std::memory_order_acquire) < numChunks)
    {
        // run other work while waiting
        if (m_numQueued.load(std::memory_order_relaxed) > 0)
        {
            RunTask();
        }
        else
        {
            std::this_thread::yield();
        }
    }
    if (job->firstException)
    {
        std::rethrow_exception(job->firstException);
    }
}

void TaskThreadPoolStd::ParallelForRange(int numItems, int grainSize, const std::function<void(int, int)>& processFunction)
{
    if (numItems <= 0) { return; }
    if (grainSize <= 0)
    {
        CARBON_CRITICAL("invalid grain size {}", grainSize);
    }
    const int numChunks = int((int64_t(numItems) + grainSize - 1) / grainSize);
    RunChunksAndWait(numChunks, [&](int chunk) {
            const int start = int(int64_t(chunk) * grainSize);
            processFunction(start, int(std::min<int64_t>(int64_t(start) + grainSize, numItems)));
        });
}

bool TaskFutureStd::Valid() const
{
    return m_future.valid();
}

bool TaskFutureStd::Ready() const
{
    return (m_future.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
}

void TaskFutureStd::Wait()
{
    if (Valid())
    {
        while (!Ready())
        {
            m_pool->RunTask();
        }
        m_future.get();
    }
}

TaskFuturesStd::~TaskFuturesStd()
{
    // A destructor must not throw, and this one runs during exception unwinding.
    // Still wait for every task, otherwise abandoned tasks read the caller's
    // destroyed stack frame.
    try
    {
        Wait();
    }
    catch (const std::exception& e)
    {
        LogErrorNoThrow("task failed during TaskFutures destruction: {}", e.what());
    }
    catch (...)
    {
        LogErrorNoThrow("task failed during TaskFutures destruction");
    }
}

void TaskFuturesStd::Add(TaskFutureStd&& future) { m_futures.emplace_back(std::move(future)); }

void TaskFuturesStd::Wait()
{
    // Wait for all tasks even if one throws. See the comment in
    // AddTaskRangeAndWait: returning early leaves tasks running against a stack
    // frame that is about to be destroyed.
    std::exception_ptr firstException;
    for (size_t i = 0; i < m_futures.size(); ++i)
    {
        try
        {
            m_futures[i].Wait();
        }
        catch (...)
        {
            RecordTaskFailure(firstException, std::current_exception());
        }
    }
    m_futures.clear();
    if (firstException)
    {
        std::rethrow_exception(firstException);
    }
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#endif
