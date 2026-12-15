// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseTaskGroup.h"

#if WITH_VERSE_BPVM
#include "AutoRTFM.h"
#include "VerseContentScope.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseNativeCVars.h"
#include "VersePredictsContext.h"

#if STATS
#include "VerseInteropStats.h"
#endif

#define VERSE_LOG_TASKS 0

DEFINE_LOG_CATEGORY_STATIC(LogVerseTaskGroup, Log, All);

namespace verse
{

task_group::FAutoRTFMValidation::~FAutoRTFMValidation()
{
	if (bModifiedInClosed)
	{
		AutoRTFM::PopOnCommitHandler(this);
	}
}

// Called when the task_group::ActiveTasks is modified.
// If the Verse::CVarCheckAutoRTFMForTaskGroups is enabled, then this function
// will detect modifications to the array in the open after being modified by
// a closed transaction, which will very likely cause memory corruption (SOL-7934).
void task_group::FAutoRTFMValidation::OnModifyActiveTasks()
{
	if (Verse::CVarCheckAutoRTFMForTaskGroups.GetValueOnAnyThread())
	{
		if (AutoRTFM::IsClosed())
		{
			if (!bModifiedInClosed)
			{
				bModifiedInClosed = true;
				AutoRTFM::PushOnCommitHandler(this, [this]
				{
					bModifiedInClosed = false;
				});
			}
		}
		else
		{
			ensureMsgf(!bModifiedInClosed,
				TEXT("task_group was modified in a closed transaction, and then again in the open"));
		}
	}
}

static void TaskFreeInternal(task* Task);

//---------------------------------------------------------------------------------------
task_group::task_group()
{
	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		ActiveTasks.Reserve(1024);
	}
}

//---------------------------------------------------------------------------------------
task_group::~task_group()
{
	AutoRTFMValidation.OnModifyActiveTasks();

	checkf(ActiveTasks.Num() == 0, TEXT("There are still %d active coroutine tasks around after system shutdown."), ActiveTasks.Num());
}

//---------------------------------------------------------------------------------------
void task_group::Initialize()
{
	check(!IsInitialized());
	State = EState::Initialized;
}

//---------------------------------------------------------------------------------------
void task_group::Shutdown()
{
	checkf(IsInitialized(), TEXT("Invalid task_group state."));

	TerminateAll();

	State = EState::Shutdown;
}

//---------------------------------------------------------------------------------------
void task_group::BeginDestroy()
{
	Super::BeginDestroy();

	// When turning this to ensure remember to reverse the condition
	UE_CLOGF(IsInitialized(), LogVerseTaskGroup, Warning, "TaskGroup is being destroyed without having been Shutdown.");
    UE_CLOGF(HasActiveTasks(), LogVerseTaskGroup, Warning, "TaskGroup is being destroyed but still has tasks.");

	TerminateAll();
}


//---------------------------------------------------------------------------------------
int64 task_group::GetNumActive()
{
	return ActiveTasks.Num();
}

//---------------------------------------------------------------------------------------
void task_group::TerminateAll()
{
	AutoRTFMValidation.OnModifyActiveTasks();

	// Detach the task list from the group, in case we recursively re-enter this function.
	TArray<TObjectPtr<task>, FNonshrinkingAllocator> TasksToFree = MoveTemp(ActiveTasks);
	ActiveTasks.Empty();

	// Free tasks directly, without going through `task::Terminate` and `task_group::TaskFree`.
	// This avoids repeatedly searching through `ActiveTasks`.
	for (TObjectPtr<task>& Task : TasksToFree)
	{
		if (ensureMsgf(Task, TEXT("A task was unexpectedly null in the active-task list of a terminating `task_group`!")))
		{
			Task->_Phase = task::EPhase::Canceled;
			TaskFreeInternal(Task);
			Task = nullptr;
		}
	}
}

//---------------------------------------------------------------------------------------
void task_group::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);

	task_group* instance = (task_group*)InThis;
	if (instance->ActiveTasks.Num() > 0)
	{
		Collector.AllowEliminatingReferences(false);

		for (TObjectPtr<task>& Task : instance->ActiveTasks)
		{
			Collector.AddReferencedObject(Task);
		}

		Collector.AllowEliminatingReferences(true);
	}
}

//---------------------------------------------------------------------------------------
task* task_group::TaskMake(const TSharedPtr<FContentScope>& ContentScope, UClass* Type, task* Caller, int32 CallerResumeState, int32 CallerCancelState)
{
	AutoRTFMValidation.OnModifyActiveTasks();

	// When turning this to ensure remember to reverse the condition
	UE_CLOGF(!IsInitialized(), LogVerseTaskGroup, Warning, "New tasks are being created for a TaskGroup that has been shutdown.");

	check(Type && Type->IsChildOf(task::StaticClass()));

	static uint32 NameCounter = 0;
	task* NewTask;

	// If we detect that we are running out of `UObject` indices to be able to allocate, we throw a runtime error.
	// This is because we would otherwise trigger an assert that checks the `UObject` limit.
	// TODO: (yiliang.siew) `NativeInterfaceWriter` will generate calls to `task::MakePersistent` that assume non-`nullptr`,
	// so that also needs to be handled.
	if (!CanAllocateUObjects())
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(Verse::ERuntimeDiagnostic::ErrRuntime_MemoryLimitExceeded, TEXT("Ran out of memory for allocating `UObject`s while attempting to create a Verse task: %s!"), *Type->GetFName().ToString());
		return nullptr;
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Allocate task from the heap
	NewTask = NewObject<task>(GetTransientPackage(), Type, NAME_None);
	NewTask->_Storage = (CallerResumeState == static_cast<int32>(task::EState::MakeOnHeapKeepValues)) ? task::EStorage::HeapKeepValues : task::EStorage::Heap;

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Link into call graph
	NewTask->_TaskGroup = this;
	NewTask->_Caller            = Caller;
	NewTask->_bEverSuspended    = false;
	NewTask->_CallerResumeState = CallerResumeState;
	NewTask->_CallerCancelState = CallerCancelState;
	NewTask->_State             = 0;
	NewTask->_Phase             = task::EPhase::Active;
	NewTask->_ContentScope		= ContentScope;
	NewTask->_PredictsClientNodeID = verse::GetTLSPredictsClientContextNodeID();
	NewTask->_Subtasks.Reset();

#if DO_BLUEPRINT_GUARD
	NewTask->Recurse = 1 + (Caller ? Caller->Recurse : 0);
#endif
#if STATS
	NewTask->StatIDUpdate = FDynamicStats::CreateStatId<FStatGroup_STATGROUP_VerseInterop>(Type->GetFName());
#endif

	#if VERSE_LOG_TASKS
		UE_LOGF(LogVerseTaskGroup, Log, "task_group::TaskMake(Cancel:%i) %ls #0x%016llX heap keep-values:%ls",
			CallerCancelState,
			*Type->GetFName().GetPlainNameString(),
			(uint64)NewTask,
			(CallerResumeState == int64(task::EState::MakeOnHeapKeepValues)) ? TEXT("true") : TEXT("false"));
	#endif

	if (Caller)
	{
		Caller->_Subtasks.Add(NewTask);
	}

	// Mark as active
	ActiveTasks.Add(NewTask);

	return NewTask;
}


//---------------------------------------------------------------------------------------
void task_group::TaskFree(task* Task)
{
	AutoRTFMValidation.OnModifyActiveTasks();

	#if VERSE_LOG_TASKS
		UE_LOGF(LogVerseTaskGroup, Log, "task_group::TaskFree() %ls #0x%016llX",
			*Task->GetClass()->GetFName().GetPlainNameString(),
			(uint64)Task);
	#endif

	// When turning this to ensure remember to reverse the condition
	UE_CLOGF(!IsInitialized(), LogVerseTaskGroup, Warning, "Tasks are being freed for a TaskGroup that has been shutdown.");

	if (ActiveTasks.RemoveSingleSwap(Task))
	{
		// [There may never be subtasks at this point - test Jira SOL-1101]
		UE_CLOGF(Task->_Subtasks.Num() > 0, LogVerseTaskGroup, Warning, "TaskFree is called on %ls but it is still keeping tasks.", *Task->GetClass()->GetFName().GetPlainNameString());

		TaskFreeInternal(Task);
	}
	#if VERSE_LOG_TASKS
	else
	{
		UE_LOGF(LogVerseTaskGroup, Log, "task_group::TaskFree() - Tried to free an already freed task! %ls #0x%016llX",
			*Task->GetClass()->GetFName().GetPlainNameString(),
			(uint64)Task);
	}
	#endif
}


//---------------------------------------------------------------------------------------
static void TaskFreeInternal(task* Task)
{
	UClass* TaskClass = Task->GetClass();

	// The task may be kept alive as a future; don't leak the task_group.
	Task->_TaskGroup = nullptr;

	// Unlink from caller's subtask list
	Task->RemoveFromCaller();

	// Unlink from ContentScope
	Task->_ContentScope.Reset();
	Task->_PredictsClientNodeID = {};

	// Delete user data
	Task->_UserData.Delete();

	// Allow native spawner to unlink from the task
	while (Task->NativeAwaits.Num())
	{
		TFunction<void(FVerseTask)> NativeAwait = MoveTemp(Task->NativeAwaits[0]);
		Task->NativeAwaits.RemoveAt(0);

		NativeAwait(Task);
	}
}

} // namespace verse
#endif // WITH_VERSE_BPVM
