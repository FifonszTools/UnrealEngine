// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_BPVM
#include "VerseTask.h"

#include "VerseContentScope.h"
#include "VerseNativeCVars.h"
#include "VersePredictsContext.h"
#include "VerseTaskGroup.h"
#include "UObject/DynamicallyTypedValue.h"
#include "UObject/GCObject.h" 
#include "UObject/Package.h"
#include "VerseInteropStats.h"
#include "AutoRTFM.h"
#include "ProfilingDebugging/CsvProfiler.h"

DECLARE_CYCLE_STAT(TEXT("Verse Task Update Time"), STAT_VerseTaskUpdateTime, STATGROUP_VerseInterop);

//=======================================================================================
// task implementation
//=======================================================================================

namespace verse
{

//---------------------------------------------------------------------------------------
TOptional<EVerseTrue> task::Active()
{
	return (_Phase == task::EPhase::Active)
		? TOptional<EVerseTrue>{EVerseTrue::Value}
		: TOptional<EVerseTrue>{};
}


//---------------------------------------------------------------------------------------
TOptional<EVerseTrue> task::Completed()
{
	return (_Phase == task::EPhase::Completed)
		? TOptional<EVerseTrue>{EVerseTrue::Value}
		: TOptional<EVerseTrue>{};
}


//---------------------------------------------------------------------------------------
TOptional<EVerseTrue> task::Canceling()
{
	return (_Phase == task::EPhase::Canceling)
		? TOptional<EVerseTrue>{EVerseTrue::Value}
		: TOptional<EVerseTrue>{};
	}


//---------------------------------------------------------------------------------------
TOptional<EVerseTrue> task::Canceled()
{
	return (_Phase == task::EPhase::Canceled)
		? TOptional<EVerseTrue>{EVerseTrue::Value}
		: TOptional<EVerseTrue>{};

}


//---------------------------------------------------------------------------------------
TOptional<EVerseTrue> task::Unsettled()
{
	return ((_Phase == task::EPhase::Active) || (_Phase == task::EPhase::Canceling))
		? TOptional<EVerseTrue>{EVerseTrue::Value}
		: TOptional<EVerseTrue>{};
}


//---------------------------------------------------------------------------------------
TOptional<EVerseTrue> task::Settled()
{
	return ((_Phase == task::EPhase::Completed) || (_Phase == task::EPhase::Canceled))
		? TOptional<EVerseTrue>{EVerseTrue::Value}
		: TOptional<EVerseTrue>{};
}


//---------------------------------------------------------------------------------------
TOptional<EVerseTrue> task::Uninterrupted()
{
	return ((_Phase == task::EPhase::Active) || (_Phase == task::EPhase::Completed))
		? TOptional<EVerseTrue>{EVerseTrue::Value}
		: TOptional<EVerseTrue>{};
}


//---------------------------------------------------------------------------------------
TOptional<EVerseTrue> task::Interrupted()
{
	return ((_Phase == task::EPhase::Canceling) || (_Phase == task::EPhase::Canceled) || (_Phase == task::EPhase::Free))
		? TOptional<EVerseTrue>{EVerseTrue::Value}
		: TOptional<EVerseTrue>{};
}


//---------------------------------------------------------------------------------------
FVerseResult task::Await(TVerseCall<FVerseValue> Call)
{
	FExecutionContext ExecContext = FExecutionContext::GetActiveContext();

	if (_Phase == EPhase::Completed)
	{
		return Call.Return(ExecContext, GetResult());
	}

	// Could pass in argument that indicates if this task should be registered as a subtask to `Task`,
	// so that if `Task` is cancelled then this task would also be cancelled which would essentially
	// make `Task` the same as a caller.

	// Note that this mechanism is similar to `event::CommonWait()`

	Call.Defer(ExecContext, [this, Callee = Call._Callee] { SuspendedAwaits.Remove(TVerseCall<FVerseValue>(Callee)); });
	SuspendedAwaits.Add(MoveTemp(Call));

	return FVerseResult::Suspend();
}


//---------------------------------------------------------------------------------------
FVerseResult task::Cancel(TVerseCall<void> Call)
{
	FExecutionContext ExecContext = FExecutionContext::GetActiveContext();

	Cancel();
	return Call.Return(ExecContext);
}

//---------------------------------------------------------------------------------------
void task::Cancel()
{
	task* CurrentTask = this;
	task* ParentTask = this->_Caller;

	while (CurrentTask != ParentTask)
	{
		CurrentTask->_Phase = EPhase::Canceling;

		if (!CurrentTask->_Subtasks.IsEmpty())
		{
			CurrentTask = CurrentTask->_Subtasks.Pop();
			continue;
		}

		// We've found the bottom of one branch of the task-tree, so start the actual cleanup
		task* TaskToFree = CurrentTask;
		CurrentTask = CurrentTask->_Caller;

		// Call cancel section (such as `defer` blocks) if present
		if (TaskToFree->_Caller && (TaskToFree->_CallerCancelState > 0))
		{
			TaskToFree->_Caller->Update(TaskToFree->_CallerCancelState);
		}

		TaskToFree->_Phase = EPhase::Canceled;
		TaskToFree->Free();
	}
}

//---------------------------------------------------------------------------------------
void task::CancelSubtasks()
{
	// Recursively cancel subtasks in LIFO order order (giving newest subtasks a chance
	// to reference info managed in older subtasks during canceling).
	// If additional subtasks occur during this iteration then also accumulate and cancel them.
	while (!_Subtasks.IsEmpty())
	{
		if (auto Subtask = _Subtasks.Pop())
		{
			Subtask->Cancel();
		}
	}
}


//---------------------------------------------------------------------------------------
void task::Terminate()
{
	task* CurrentTask = this;
	task* ParentTask = this->_Caller;

	while (CurrentTask != ParentTask)
	{
		CurrentTask->_Phase = EPhase::Canceling;

		if (!CurrentTask->_Subtasks.IsEmpty())
		{
			CurrentTask = CurrentTask->_Subtasks.Pop();
			continue;
		}

		// We've found the bottom of one branch of the task-tree, so start the actual cleanup
		task* TaskToFree = CurrentTask;
		CurrentTask = CurrentTask->_Caller;

		TaskToFree->_Phase = EPhase::Canceled;
		TaskToFree->Free();
	}
}


//---------------------------------------------------------------------------------------
ECoroutineResult task::ResumeAt(int32 State)
{
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(VerseTasks);
	SCOPE_CYCLE_COUNTER(STAT_VerseTaskUpdateTime);

	task* Task = this;

#if DO_BLUEPRINT_GUARD
	// When resuming a task, consider its callers as part of the current recursion depth.
	// This enables runaway tracking to detect recursion across suspension points.
	//
	// Combining depths this way, as opposed to just checking per-task depth, will also detect
	// when a long chain of task wake-ups is about to lead to a long chain of returns.
	// (If that chain would be shortened by more suspension points, this analysis may be too
	// strict. In the other direction, this analysis will not catch "too many unrelated tasks.")
	FBlueprintContextTracker& BpET = FBlueprintContextTracker::Get();
	if (Task->_Caller != nullptr)
	{
		BpET.Recurse += Task->_Caller->Recurse;
	}
#endif

	FEnsureGameThreadScope EnsureGameThreadScope;

	while (true)
	{
		if (Task->Update(State) == ECoroutineResult::Suspend)
		{
#if DO_BLUEPRINT_GUARD
			if (Task->_Caller != nullptr)
			{
				BpET.Recurse -= Task->_Caller->Recurse;
			}
#endif

			return ECoroutineResult::Suspend;
		}

		task* CallerTask = Task->_Caller;

		// Note that the body of this iteration is essentially copied from Complete() below.

		Task->PhaseToComplete();

		if (!CallerTask)
		{
			// Clean itself up since there is no caller that will do it
			Task->CancelSubtasks();
			Task->Free();

			return ECoroutineResult::Complete;
		}

		// Keep on going - return to caller
		// Caller will free this task once it gets any needed info from it including result
		State = Task->_CallerResumeState;
		Task = CallerTask;

#if DO_BLUEPRINT_GUARD
		--BpET.Recurse;
#endif
	}
}


//---------------------------------------------------------------------------------------
void task::PhaseToComplete()
{
	FExecutionContext ExecContext = FExecutionContext::GetActiveContext();

	// Set as completed before running any follow up code
	_Phase = task::EPhase::Completed;

	// Extract the task's return value as a dynamically typed value.
	FVerseValue ReturnValue = GetResult();

	// Resume any `Await()` calls - iterating in FIFO order	(so order encountered in code can direct order triggered)
	// If additional calls to `Await()` occur during this iteration then also accumulate and resume them.
	// Note that this mechanism is similar to `event::Signal()`
	while (SuspendedAwaits.Num())
	{
		TVerseCall<FVerseValue> AwaitCall = MoveTemp(SuspendedAwaits[0]);
		SuspendedAwaits.RemoveAt(0);

		AwaitCall.Return(ExecContext, ReturnValue);
	}
}


//---------------------------------------------------------------------------------------
ECoroutineResult task::Complete()
{
	// Note that the body of this method is essentially copied in the iterative version of ResumeAt() above.

	PhaseToComplete();

	if (_Caller)
	{
		// Caller will free this task once it gets any needed info from it including result
		return _Caller->ResumeAt(_CallerResumeState);
	}

	// No need to cancel subtasks here; Complete should only be called on leaf <native> tasks.
	Free();

	return ECoroutineResult::Complete;
}


//---------------------------------------------------------------------------------------
ECoroutineResult task::Update(int32 State)
{
#if STATS
	FScopeCycleCounter SystemStat(StatIDUpdate);
#endif

	// Due to current limitations of self-cancellation, a task might get updated even though it has finished,
	// or was cancelled. This test guards against this shortcoming. We hope to address this issue in the near future.
	if (HasAnyFlags(RF_MirroredGarbage) || !_ContentScope || _ContentScope->WasTerminated())
	{
		return ECoroutineResult::Suspend;
	}
	const UObject* WorldContext = _ContentScope->GetWorldContext();
	if (Verse::CVarCheckWorldContextForVerseTasks.GetValueOnAnyThread() == true && !ensureMsgf(WorldContext, TEXT("Could not get a valid world context. This indicates that we're leaking a Verse task after the game has been shutdown.")))
	{
		// TODO: (yiliang.siew) We just suspend here, but it's basically suspending forever and stopping any further Verse code execution.
		// In the future we want to terminate the task groups/tasks on server shutdown, so that we don't even get to this point.
		return ECoroutineResult::Suspend;
	}

	if (_PredictsClientNodeID.IsClient()
		&& (!verse::FPredictsContextDelegates::IsRunnable.IsBound()
			|| !verse::FPredictsContextDelegates::IsRunnable.Execute(WorldContext)))
	{
		return ECoroutineResult::Suspend;
	}

	FContentScopeGuard ContentScopeGuard(_ContentScope.ToSharedRef());
	ECoroutineResult Result = ECoroutineResult::Suspend;
	{
		verse::FScopedClientPredictsContext PredictsContext{_PredictsClientNodeID, ContentScopeGuard};
		if (!PredictsContext.CanExecute())
		{
			// TODO: (SOL-10436) When <predicts> supports spawning tasks, reschedule budget-skipped resumes for the next engine frame.
			return ECoroutineResult::Suspend;
		}

		// Find `Update()` function on this task's class and invoke it (TODO: Cache)
		TGuardValue<int32> StateGuard(_State, State);

		static FName UpdateName("Update");
		UFunction* UpdateFunction = FindFunctionChecked(UpdateName);

		// Dont start a new transaction if we are already in one
		if (AutoRTFM::IsTransactional())
		{
			ProcessEvent(UpdateFunction, &Result);
		}
		else
		{
			AutoRTFM::Transact([this, &Result, UpdateFunction]
			{
				ProcessEvent(UpdateFunction, &Result);
			});
		}
	}

	// Re-check after PredictsContext exits in case Update or an exit-time stall trip terminated the scope.
	if (!_ContentScope || _ContentScope->WasTerminated())
	{
		return ECoroutineResult::Suspend;
	}

	return Result;
}


//---------------------------------------------------------------------------------------
void task::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);

	task* Instance = static_cast<task*>(InThis);
	Collector.AllowEliminatingReferences(false);
	Collector.AddReferencedObject(Instance->_TaskGroup);
	Collector.AddReferencedObject(Instance->_Caller);

	for (auto& SubTask : Instance->_Subtasks)
	{
		Collector.AddReferencedObject(SubTask);
	}

	for (auto& Awaiter : Instance->SuspendedAwaits)
	{
		Awaiter.AddReferencedObjects(Collector);
	}

	Collector.AllowEliminatingReferences(true);
}

//---------------------------------------------------------------------------------------
void task::Free()
{
	if (!_TaskGroup)
	{
		return;
	}

	_TaskGroup->TaskFree(this);
}

//---------------------------------------------------------------------------------------
void task::RemoveFromCaller()
{
	if (!_Caller)
	{
		return;
	}	 
	
	_Caller->_Subtasks.Remove(this);
	_Caller = nullptr;
}

//---------------------------------------------------------------------------------------
FVerseValue task::GetResult() const
{
	FVerseValue ReturnValue{FVerseValue::EConstruct::UninitializedValue};

	UE_AUTORTFM_OPEN
	{
		if (FProperty* ReturnValueProperty = ((UFunction*)GetClass())->GetReturnProperty())
		{
			ReturnValue = FVerseValue::MakeFromProperty(ReturnValueProperty, ReturnValueProperty->ContainerPtrToValuePtr<void>(this));
		}
	};

	return ReturnValue;
}

}  // namespace verse

#endif // WITH_VERSE_BPVM
