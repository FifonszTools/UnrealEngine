// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include <carbon/Common.h>
#include <carbon/common/Log.h>

#include <exception>
#include <mutex>
#include <utility>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

//! Failures of thread pool tasks: an exception must not escape a task (in UE it brings down the process), so it is recorded
//! in the task and rethrown on the waiting thread. Both pools use RecordTaskFailure and LogErrorNoThrow;
//! TaskFailureCollector and TaskFailureSlot (a failure kept for a future, logged if the future is dropped) are used by
//! TaskThreadPoolUE only.
namespace taskfailures {

// LOG_ERROR formats its arguments (fmt::format), which can itself throw (e.g.
// std::bad_alloc, or a malformed format string). That is fine everywhere else,
// but a log call made from inside a catch block that must not itself throw -
// a TaskFutures destructor, or RecordTaskFailure below where a fresh throw
// would abort the wait-for-all loop early - needs that possibility swallowed.
template <class... Args>
void LogErrorNoThrow(Args&&... args) noexcept
{
    try
    {
        LOG_ERROR(std::forward<Args>(args)...);
    }
    catch (...)
    {
        // Best-effort logging only: losing the message is preferable to letting
        // a formatting failure crash the process or hide the real exception.
    }
}

// Logs the exception in @p failure after @p message.
inline void LogTaskFailureNoThrow(std::exception_ptr failure, const char* message) noexcept
{
    try
    {
        std::rethrow_exception(failure);
    }
    catch (const std::exception& e)
    {
        LogErrorNoThrow("{}: {}", message, e.what());
    }
    catch (...)
    {
        LogErrorNoThrow("{}", message);
    }
}

// Records a task failure while waiting for a batch of sibling tasks: the first
// failure is kept in @p firstException for the caller to rethrow once every task
// has finished; any further failure is only logged, since only one exception can
// be propagated. Callers must still finish waiting for every task regardless of
// failures, otherwise tasks still running read the caller's destroyed stack frame.
inline void RecordTaskFailure(std::exception_ptr& firstException, std::exception_ptr current) noexcept
{
    if (!firstException)
    {
        firstException = current;
        return;
    }
    LogTaskFailureNoThrow(current, "additional task failed while waiting for sibling tasks, only the first exception is rethrown");
}

//! The failures of tasks running concurrently: Record() from a catch block in a task, Rethrow() on the waiting thread
//! once every task has finished.
class TaskFailureCollector
{
public:
    //! records the exception being handled
    void Record() noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        RecordTaskFailure(m_firstException, std::current_exception());
    }

    //! rethrows the first recorded exception, if any, and forgets it
    void Rethrow()
    {
        std::exception_ptr firstException;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            std::swap(firstException, m_firstException);
        }
        if (firstException)
        {
            std::rethrow_exception(firstException);
        }
    }

private:
    std::mutex m_mutex;
    std::exception_ptr m_firstException;
};

//! The failure of a single task, shared by the task and its future, which may be dropped without waiting: Record() from
//! the task's catch block, Take() on the thread that waits for it, Abandon() when the future goes away. A failure that is
//! never taken is logged, whether the task fails before or after its future goes away.
class TaskFailureSlot
{
public:
    //! records the exception being handled, or logs it if the future is gone
    void Record() noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_abandoned)
        {
            LogTaskFailureNoThrow(std::current_exception(), "task failed and nothing waits for it");
        }
        else
        {
            m_failure = std::current_exception();
        }
    }

    //! returns the recorded exception, if any, and forgets it
    std::exception_ptr Take() noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::exception_ptr failure;
        std::swap(failure, m_failure);
        return failure;
    }

    //! the future goes away: logs a recorded exception nobody took, and any the task records from now on
    void Abandon() noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_abandoned = true;
        if (m_failure)
        {
            LogTaskFailureNoThrow(m_failure, "task failed and was never waited for");
            m_failure = nullptr;
        }
    }

private:
    std::mutex m_mutex;
    std::exception_ptr m_failure;
    bool m_abandoned = false;
};

} // namespace taskfailures

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
