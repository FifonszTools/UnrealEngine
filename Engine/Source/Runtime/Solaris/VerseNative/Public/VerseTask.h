// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_VERSE_BPVM
#include "Containers/IntrusiveDoubleLinkedList.h"
#include "VerseVM/VVMCoroutine.h"
#include "VerseVM/VVMExecutionContext.h"
#include "VerseVM/VVMNativeFunction.h"
#include "Templates/SharedPointer.h"
#include "UObject/Object.h"
#include "VerseValue.h"
#include "VerseRuntimeType.h"
#include "VersePredictsContext.h"

#if STATS
#include "Stats/Stats.h"
#endif

#include "VerseTask.generated.h"

//-------------------------------------------------------------------------------------------------
// The result of a coroutine update
enum class ECoroutineResult : uint64
{
	Complete, // Done!
	Suspend,  // Needs more time - suspend / wait for completion
};

namespace verse 
{

//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
// Forward declarations
class FContentScope;
class task_group;


//-------------------------------------------------------------------------------------------------
/*
 * Task base class to represent invoked coroutine context (Generally named FTask_coroutine_name)
 * Task objects are essentially the stack frame of invoked coroutines and store their parameters,
 * return value, this pointer, user data and local script variables.
 */

UCLASS(abstract, MinimalAPI, Verse = (name = "task", module = "Concurrency"))
class task : public UObject // Also implements non-native verse interface awaitable
{
	GENERATED_BODY()

public:
	// Failing phase query methods - see task.verse for comments
	UFUNCTION(Verse = (verse_callable, decides))
	VERSENATIVE_API TOptional<EVerseTrue> Active();

	UFUNCTION(Verse = (verse_callable, decides))
	VERSENATIVE_API TOptional<EVerseTrue> Completed();

	UFUNCTION(Verse = (verse_callable, decides))
	VERSENATIVE_API TOptional<EVerseTrue> Canceling();

	UFUNCTION(Verse = (verse_callable, decides))
	VERSENATIVE_API TOptional<EVerseTrue> Canceled();

	UFUNCTION(Verse = (verse_callable, decides))
	VERSENATIVE_API TOptional<EVerseTrue> Unsettled();

	UFUNCTION(Verse = (verse_callable, decides))
	VERSENATIVE_API TOptional<EVerseTrue> Settled();

	UFUNCTION(Verse = (verse_callable, decides))
	VERSENATIVE_API TOptional<EVerseTrue> Uninterrupted();

	UFUNCTION(Verse = (verse_callable, decides))
	VERSENATIVE_API TOptional<EVerseTrue> Interrupted();

	// Coroutine that waits for task to complete - see task.verse for comments
	// This method implement the Await method on awaitable which isn't a native interface
	UFUNCTION(Verse = (verse_callable, no_rollback, name = "Await"))
	VERSENATIVE_API FVerseResult Await(TVerseCall<FVerseValue> Call);

	UFUNCTION(Verse = (verse_callable, no_rollback, name = "Cancel"))
	VERSENATIVE_API FVerseResult Cancel(TVerseCall<void> Call);

	VERSENATIVE_API void Cancel();

public:

	// Nested types

	// The current phase of this task:
	// [Free] -> Active -> Completed
	//                  -> [Canceling] -> Canceled
	enum class EPhase : int8
	{
		Free       = 0,  // In pool / unallocated / prior to use. Only used by pooled task objects - heap objects do not use this phase
		Active     = 1,  // Executing (either suspended or running) and has not been completed or cancelled
		Completed  = 2,  // Finished executing and has not been cancelled
		Canceling = 3,  // Executing a cancel (executing `defer` code and either suspended or running). If there is no `defer` code then this phase is skipped during a cancel.
		Canceled  = 4,  // Finished cancel including running any cancel code
	};

	enum class EStorage : int8
	{
		Heap,           // Created on the heap and eventually reclaimed by the garbage collector (GC) - generally due to being too big for pooled version or passed around as top level task object
		HeapKeepValues  // Heap + keep arguments and return value after settled (acts as a *future*)
	};

	enum class EState : int32
	{
		MakeOnHeapKeepValues = -2,  // Make task on the heap + keep arguments and return value after settled (acts as a *future*)
		MakeOnHeap           = -1,  // Make task on the heap - allowing task to be used as a top level object: used by `spawn` and native callable async functions when task result is desired
		None                 = 0    // No special state
	};

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Handy class for storing user data
	class FUserData
	{
	public:
		FUserData() : Deleter(nullptr) {}
		~FUserData() { Delete(); }

		// Allocate new user data that self destructs
		template<class UserDataType, typename... CtorArgsType>
		void New(CtorArgsType&&... CtorArgs)
		{
			checkf(Deleter == nullptr, TEXT("Attempted to allocate user data that is already allocated."));

			if constexpr (sizeof(UserDataType) <= sizeof(Storage) && alignof(UserDataType) <= alignof(decltype(Storage)))
			{
				new((void*)&Storage) UserDataType(Forward<CtorArgsType>(CtorArgs)...);
				Deleter = [](FUserData* UserData)
				{
					reinterpret_cast<UserDataType*>(&UserData->Storage)->~UserDataType();
				};
			}
			else
			{
				*reinterpret_cast<UserDataType**>(&Storage) = new UserDataType(Forward<CtorArgsType>(CtorArgs)...);
				Deleter = [](FUserData* UserData)
				{
					delete* reinterpret_cast<UserDataType**>(&UserData->Storage);
				};
			}
		}

		void Delete()
		{
			if (Deleter)
			{
				(*Deleter)(this);
				Deleter = nullptr;
			}
		}

		bool IsSet() const { return !!Deleter; }

		template<class UserDataType>
		UserDataType& Get()
		{
			checkf(Deleter, TEXT("Tried to access unset task user data."));

			if constexpr (sizeof(UserDataType) <= sizeof(Storage) && alignof(UserDataType) <= alignof(decltype(Storage)))
			{
				return *reinterpret_cast<UserDataType*>(&Storage);
			}
			else
			{
				return **reinterpret_cast<UserDataType**>(&Storage);
			}
		}

	private:
		alignas(8) uint8_t Storage[32];
		void(*Deleter)(FUserData* UserData);
	};	// task::FUserData


	// Other members

	// Free any sub tasks and the this task itself, but without notifying the caller (and without running `defer`s)
	VERSENATIVE_API void Terminate();

	static VERSENATIVE_API void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

	// C++ interface for initial start of coroutine task
	ECoroutineResult Start() { return ResumeAt(0); }

	// Resume a previously suspended coroutine task
	VERSENATIVE_API ECoroutineResult ResumeAt(int32 State);

	// C++ interface for updating on derived classes
	VERSENATIVE_API ECoroutineResult Update(int32 State);

	// Cancel all sub tasks of this task
	VERSENATIVE_API void CancelSubtasks();

	// End this coroutine with ECoroutineResult::Complete
	// If there is a return value, it must be set prior to calling this function
	VERSENATIVE_API ECoroutineResult Complete();

	VERSENATIVE_API void Free();

	// Extracts the result from the task as dynamically typed value. Assumes that that task has completed.
	VERSENATIVE_API FVerseValue GetResult() const;

	template<typename ResultType>
	ResultType GetResult() const
	{
		FProperty* Property = ((UFunction*)GetClass())->GetReturnProperty();
		check(&UE::Verse::GetRuntimeTypeFromProperty(Property) == &UE::Verse::TRuntimeTypeTraits<ResultType>::GetType());
		return *Property->ContainerPtrToValuePtr<ResultType>(this);
	}

	VERSENATIVE_API void PhaseToComplete();

public:

	// Public Member variables
	// Using underscores here to avoid naming conflicts with parameter/custom state variables in generated derived classes

	TObjectPtr<task_group> _TaskGroup;   // The task_group this coroutine is tracked by
	TObjectPtr<task> _Caller;   // Parent/super task that is waiting for this task to complete so it can continue
	bool _bEverSuspended;       // For native coroutines, whether this invocation has suspended at least once.
	int32 _CallerResumeState;   // Variable used by the caller to remember to which point in execution to return to after this task is complete
	int32 _CallerCancelState;   // Variable that indicates where to execute in the caller any accumulated cancel code (such as a `defer`) if this task is cancelled - or zero if no cancel code to run
	int32 _State;               // Variable that stores state info for this coroutine, initialized to zero when coroutine starts, set by Resume() to the _CallerResumeState of completed subtask, or to arbitrary data by native C++ coroutines
	EPhase _Phase;              // Current phase of task: [Free] -> Active -> Completed or [Free] -> Active -> [Canceling] -> Canceled
	EStorage _Storage;          // Pooled or Heap (big or task object result of `spawn`)
	TSharedPtr<FContentScope> _ContentScope; // The content scope which this was allocated with -- needed for setting, before entering subsequent script execution
	FVersePredictsNode _PredictsClientNodeID;

#if DO_BLUEPRINT_GUARD
	int32 Recurse;              // Task recursion depth, used for runaway tracking
#endif
#if STATS
	TStatId StatIDUpdate;
#endif
	// Currently tracked suspended Await() calls - similar to an array of _Caller tasks though this task not stored as a subtask.
	// Completed in FIFO order when this task completes and ignored otherwise.
	TArray<TVerseCall<FVerseValue>, FNonshrinkingAllocator> SuspendedAwaits;
	TArray<TFunction<void(FVerseTask)>, FNonshrinkingAllocator> NativeAwaits;

	// C++ coroutines can store their user data here
	FUserData _UserData;

	VERSENATIVE_API void RemoveFromCaller();

	TArray<TObjectPtr<task>, FNonshrinkingAllocator> _Subtasks; // List of tasks this task is currently depending on to complete
};  // task

} // namespace verse

inline bool FVerseTask::IsValid() const { return _Task && _Task->IsValidLowLevel(); }

inline TOptional<EVerseTrue> FVerseTask::Active() const { return _Task->Active(); }

inline TOptional<EVerseTrue> FVerseTask::Completed() const { return _Task->Completed(); }

template<typename TFunc>
inline void FVerseTask::Await(verse::FExecutionContext, TFunc&& F)
{
	checkf(_Task, TEXT("Tried to call await on a null task."));
	if (_Task->Completed())
	{
		return Forward<TFunc>(F)(FVerseTask(_Task));
	}

	_Task->NativeAwaits.Emplace(Forward<TFunc>(F));
}

inline void FVerseTask::Cancel(verse::FExecutionContext ExecContext) { return _Task->Cancel(); }

template<typename TResult>
TResult FVerseTask::GetResult() { return _Task->GetResult<TResult>(); }

inline bool FVerseResult::IsComplete() const { return Result == ECoroutineResult::Complete; }

template<typename TResult>
TVerseCall<TResult>::operator bool() const { return IsValid(_Callee); }

static thread_local bool ThreadLocalExecuteDefer = true;

template<typename TResult>
void TVerseCall<TResult>::AddRef()
{
	if (_Callee)
	{
		_Callee->AddRef();
	}
}

template<typename TResult>
void TVerseCall<TResult>::ReleaseRef()
{
	if (_Callee)
	{
		_Callee->ReleaseRef();
	}
}

template<typename TResult>
template<typename TFunc>
void TVerseCall<TResult>::Defer(verse::FExecutionContext ExecContext, TFunc F) const
{
	struct FOnExit
	{
		FOnExit(TFunc&& InF) : F(MoveTemp(InF)) {}
		TFunc F;
		~FOnExit()
		{
			if (ThreadLocalExecuteDefer)
			{
				F();
			}
		}
	};
	_Callee->_UserData.New<FOnExit>(MoveTemp(F));
}

template<typename TResult>
void TVerseCall<TResult>::ClearDefer() const
{
	if (IsValid(_Callee))
	{
		ThreadLocalExecuteDefer = false;
		_Callee->_UserData.Delete();
		ThreadLocalExecuteDefer = true;
	}
}

inline FVerseResult FVerseResult::Suspend()
{
	return ECoroutineResult::Suspend;
}

template<typename TResult>
FVerseResult TVerseCall<TResult>::Suspend(verse::FExecutionContext ExecContext) const
{
	return FVerseResult::Suspend();
}

template<typename TResult>
template<typename T, std::enable_if_t<!std::is_void_v<T>, int>>
FVerseResult TVerseCall<TResult>::Return(verse::FExecutionContext ExecContext, T&& RetVal) const
{
#if WITH_VERSE_CALL_USE_AFTER_FREE_CHECK
	checkf(_Callee->IsValidLowLevel(), TEXT("A verse::task named '%s' was GC'ed while the task was suspended. Please make sure all suspended TVerseCalls are either visited by GC via AddReferencedObjects (preferred), or wrapped in a TStrongVerseCall while being stored."), *_Callee->GetName());
#endif

	FProperty* ReturnProperty = ((UFunction*)_Callee->GetClass())->GetReturnProperty();
	check(ReturnProperty != nullptr);
	TResult* Dest = ReturnProperty->ContainerPtrToValuePtr<TResult>(_Callee);
	*Dest = Forward<T>(RetVal);

	// Before suspending, the caller is still on the stack and must be resumed via return.
	// Otherwise, the caller has been suspended and needs to be re-entered.
	if (!_Callee->_bEverSuspended)
	{
		return ECoroutineResult::Complete;
	}
	else
	{
		return _Callee->Complete();
	}
}

template<typename TResult>
template<typename T, std::enable_if_t<std::is_void_v<T>, int>>
FVerseResult TVerseCall<TResult>::Return(verse::FExecutionContext ExecContext) const
{
#if WITH_VERSE_CALL_USE_AFTER_FREE_CHECK
	checkf(_Callee->IsValidLowLevel(), TEXT("A verse::task named '%s' was GC'ed while the task was suspended. Please make sure all suspended TVerseCalls are either visited by GC via AddReferencedObjects (preferred), or wrapped in a TStrongVerseCall while being stored."), *_Callee->GetName());
#endif

	// Before suspending, the caller is still on the stack and must be resumed via return.
	// Otherwise, the caller has been suspended and needs to be re-entered.
	if (!_Callee->_bEverSuspended)
	{
		return ECoroutineResult::Complete;
	}
	else
	{
		return _Callee->Complete();
	}
}

template <typename ReturnType, typename... ParamTypes>
template <typename... ArgTypes>
FVerseTask TVerseFunction<FVerseResult(TVerseCall<ReturnType>, ParamTypes...)>::operator()(verse::FExecutionContext ExecContext, ArgTypes&&... Args) const
{
	verse::task* Task = TaskInvoke<ParamTypes...>(ExecContext, nullptr, int64(verse::task::EState::MakeOnHeapKeepValues), 0, ::Forward<ArgTypes>(Args)...);
	if (Task != nullptr)
	{
		Task->Start();
	}
	return FVerseTask{Task};
}
#endif // WITH_VERSE_BPVM
