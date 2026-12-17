// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#ifdef WITH_EDITOR
#include "carbon/utils/TaskThreadPoolUE.h"
#include <carbon/utils/TaskFailures.h>
#include <Runtime/Core/Public/Templates/UniquePtr.h>
#include <Runtime/Core/Public/Async/TaskGraphInterfaces.h>
#include <carbon/utils/TaskThreadPoolUE.h>
#include <Runtime/Core/Public/Misc/QueuedThreadPool.h>
#include <Async/ParallelFor.h>
#include <Tasks/Task.h>
#include <algorithm>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

std::shared_ptr<TaskThreadPoolUE> TaskThreadPoolUE::GlobalInstance(bool createIfNotAvailable, int numThreads) 
{ 
    // NB we always recreateFromScratch for the UE ThreadPool; this parameter is not used and is present just to match the non UE API
    return std::make_shared<TaskThreadPoolUE>(numThreads); 
}

TaskThreadPoolUE::TaskThreadPoolUE()
{
    m_numThreads = FTaskGraphInterface::Get().GetNumBackgroundThreads();
}

TaskThreadPoolUE::TaskThreadPoolUE(int numThreads)
{
    m_numThreads = std::min<int>((numThreads > 0 ? numThreads : MaxNumThreads()), MaxNumThreads());
}

TaskThreadPoolUE::~TaskThreadPoolUE()
{
    Stop();
}

void TaskThreadPoolUE::Stop() {}

size_t TaskThreadPoolUE::MaxNumThreads()
{
    return FTaskGraphInterface::Get().GetNumBackgroundThreads();
}

size_t TaskThreadPoolUE::NumThreads() const
{
    return m_numThreads;
}

void TaskThreadPoolUE::SetNumThreads(int numThreads)
{
    // the task graph may report no background threads; the pool still runs on the calling thread
    m_numThreads = std::clamp<int>(numThreads, 1, std::max<int>(static_cast<int>(MaxNumThreads()), 1));
}

void TaskThreadPoolUE::RunTask()
{
    // The tasks are kicked off automatically
}

// defined before AddTask, which sets the failure of the future
struct TaskFutureUE::Data
{
    FGraphEventRef m_task;
    //! the exception of the task, set by the task (AddTask) and taken by Wait
    std::shared_ptr<taskfailures::TaskFailureSlot> m_failure;

    ~Data()
    {
        // a future dropped or overwritten without Wait, possibly while its task still runs, must not lose a failure
        if (m_failure)
        {
            m_failure->Abandon();
        }
    }
};

// An exception must not escape a task: UE's task graph does not catch it, so it would bring down the process. Tasks
// record it instead, and it is rethrown on the thread that waits for them, as TaskThreadPoolStd does.

TaskFutureUE TaskThreadPoolUE::AddTask(std::function<void()>&& Function)
{
    auto failure = std::make_shared<taskfailures::TaskFailureSlot>();
    FGraphEventRef task = FFunctionGraphTask::CreateAndDispatchWhenReady(
        [TaskFunction = MoveTemp(Function), failure]()
        {
            try
            {
                TaskFunction();
            }
            catch (...)
            {
                failure->Record();
            }
        }, TStatId(), nullptr, ENamedThreads::AnyBackgroundThreadNormalTask);
    TaskFutureUE future(task);
    future.m_data->m_failure = failure;
    return future;
}

void TaskThreadPoolUE::AddTaskRangeAndWait(int numTasks, const std::function<void(int, int)>& processFunction, int numThreadsToUseHint)
{
    using namespace UE::Tasks;

    if (numTasks == 0)
    {
        return;
    }

    if (numTasks == 1)
    {
        processFunction(0, numTasks);
        return;
    }

    // the task graph can report no background threads; run on one task then
    const int maxNumThreads = std::max<int>(static_cast<int>(NumThreads()), 1);
    const int numThreadsToUse = std::min<int>(numTasks, (numThreadsToUseHint > 0 && numThreadsToUseHint < maxNumThreads) ? numThreadsToUseHint : maxNumThreads);
    const int tasksPerThread = numTasks / numThreadsToUse;
    const int additionalTasks = numTasks - tasksPerThread * numThreadsToUse;

    FGraphEventArray tasks;
    tasks.Reserve(numThreadsToUse);
    int taskIndex = 0;
    taskfailures::TaskFailureCollector failures;

    for (int threadIndex = 0; threadIndex < numThreadsToUse; ++threadIndex)
    {
        const int numTasksForThisThread = (threadIndex < additionalTasks) ? (tasksPerThread + 1) : tasksPerThread;

        tasks.Add(FFunctionGraphTask::CreateAndDispatchWhenReady(
                      [this, &processFunction, &failures, taskIndex, numTasksForThisThread]()
            {
                try
                {
                    processFunction(taskIndex, taskIndex + numTasksForThisThread);
                }
                catch (...)
                {
                    failures.Record();
                }
            }, TStatId(), nullptr, ENamedThreads::AnyBackgroundThreadNormalTask));

        taskIndex += numTasksForThisThread;
    }

    // every task has finished, so none still uses processFunction or failures
    FTaskGraphInterface::Get().WaitUntilTasksComplete(tasks, ENamedThreads::AnyBackgroundThreadNormalTask);
    failures.Rethrow();
}

void TaskThreadPoolUE::RunChunksAndWait(int numChunks, const std::function<void(int)>& chunkFunction)
{
    // as in TaskThreadPoolStd, a chunk that throws does not skip the other chunks of its range; the first failure is
    // rethrown once every chunk has run
    taskfailures::TaskFailureCollector failures;
    AddTaskRangeAndWait(numChunks, [&chunkFunction, &failures](int start, int end) {
            for (int chunk = start; chunk < end; ++chunk)
            {
                try
                {
                    chunkFunction(chunk);
                }
                catch (...)
                {
                    failures.Record();
                }
            }
        });
    failures.Rethrow();
}

void TaskThreadPoolUE::ParallelForRange(int numItems, int grainSize, const std::function<void(int, int)>& processFunction)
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

void TaskThreadPoolUE::ParallelFor(int number, std::function<void(int32)>&& Body) {
    taskfailures::TaskFailureCollector failures;
    ::ParallelFor(static_cast<int32>(number), [&Body, &failures](int32 index)
        {
            try
            {
                Body(index);
            }
            catch (...)
            {
                failures.Record();
            }
        }, EParallelForFlags::None);
    failures.Rethrow();
}

TaskFutureUE::TaskFutureUE() : m_data(std::make_unique<Data>())
{}

TaskFutureUE::~TaskFutureUE()
{}

TaskFutureUE::TaskFutureUE(FGraphEventRef Task) : m_data(std::make_unique<Data>())
{
    m_data->m_task = Task;
}

TaskFutureUE::TaskFutureUE(TaskFutureUE&& other)
{
    m_data = std::move(other.m_data);
}

TaskFutureUE& TaskFutureUE::operator=(TaskFutureUE&& other)
{
    m_data = std::move(other.m_data);

    return *this;
}

bool TaskFutureUE::Valid() const
{
    return m_data->m_task.IsValid();
}

void TaskFutureUE::Wait()
{
    FTaskGraphInterface::Get().WaitUntilTasksComplete({ m_data->m_task }, ENamedThreads::AnyBackgroundThreadNormalTask);
    if (std::exception_ptr failure = m_data->m_failure ? m_data->m_failure->Take() : nullptr)
    {
        std::rethrow_exception(failure);
    }
}

TaskFuturesUE::~TaskFuturesUE()
{
    // A destructor must not throw, and this one can run during exception unwinding. Still wait for every task,
    // otherwise abandoned tasks read the caller's destroyed stack frame.
    try
    {
        Wait();
    }
    catch (const std::exception& e)
    {
        taskfailures::LogErrorNoThrow("task failed during TaskFutures destruction: {}", e.what());
    }
    catch (...)
    {
        taskfailures::LogErrorNoThrow("task failed during TaskFutures destruction");
    }
}

void TaskFuturesUE::Add(TaskFutureUE&& future) { m_futures.emplace_back(std::move(future)); }

void TaskFuturesUE::Wait()
{
    // wait for every task even if one failed, as TaskFuturesStd::Wait does
    std::exception_ptr firstException;
    for (size_t i = 0; i < m_futures.size(); ++i)
    {
        try
        {
            m_futures[i].Wait();
        }
        catch (...)
        {
            taskfailures::RecordTaskFailure(firstException, std::current_exception());
        }
    }
    m_futures.clear();
    if (firstException)
    {
        std::rethrow_exception(firstException);
    }
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#endif // WITH_EDITOR
