// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SolarisLatentTask.h"

#include "UObject/ObjectMacros.h"

#if WITH_VERSE_BPVM
#include "VerseVM/VVMContentScope.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(SolarisLatentTask)

#if WITH_VERSE_BPVM

/** In the task's user data, so that freeing the task (cancel, terminate, completion) removes a pending action. */
struct FLatentCallTaskOnFree
{
	explicit FLatentCallTaskOnFree(ULatentCallTask* InTask) : Task(InTask)
	{
	}

	FLatentCallTaskOnFree(const FLatentCallTaskOnFree&) = delete;

	~FLatentCallTaskOnFree()
	{
		Task->Call.RemovePendingAction();
	}

	ULatentCallTask* Task;
};

uint64 ULatentCallTask::Update()
{
	// Runtime errors raised here belong to the task's scope.
	TOptional<verse::FContentScopeGuard> Guard;
	if (_ContentScope.IsValid())
	{
		Guard.Emplace(_ContentScope.ToSharedRef());
	}

	if (_Phase != EPhase::Active || Call.WasCalled())
	{
		// Re-entered: still waiting, or done.
		return static_cast<uint64>((Call.IsPending() && _Phase == EPhase::Active) ? ECoroutineResult::Suspend : ECoroutineResult::Complete);
	}

	// The world context is the task's scope's instantiation outer (an actor under the BPVerse per-actor scopes), what
	// FCodeGenerator::EmitWorldContext passes to a synchronous call.
	UObject* ScopeContext = _ContentScope.IsValid() ? const_cast<UObject*>(_ContentScope->GetWorldContext()) : nullptr;
	if (Call.Start(*this, *this, ScopeContext) == Verse::BPVerseInterop::FLatentCall::EStartResult::Pending)
	{
		_bEverSuspended = true;
		return static_cast<uint64>(ECoroutineResult::Suspend);
	}
	return static_cast<uint64>(ECoroutineResult::Complete);
}

void ULatentCallTask::OnLatentActionCompleted(int32 Linkage)
{
	Call.OnCompleted(*this);
}

bool ULatentCallTask::IsWaitingForLatentCall() const
{
	return _Phase == EPhase::Active;
}

void ULatentCallTask::OnLatentCallPending()
{
	_UserData.New<FLatentCallTaskOnFree>(this);
}

void ULatentCallTask::CompleteLatentCall()
{
	// As TVerseCall::Return: before the first suspension the caller is still on the stack and reads the result from
	// Update's return; afterwards it has suspended on this task and is resumed.
	if (_bEverSuspended)
	{
		Complete();
	}
}

void ULatentCallTask::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);
	ULatentCallTask* This = static_cast<ULatentCallTask*>(InThis);
	This->Call.AddReferencedObjects(Collector, This);
}

void ULatentCallTask::BeginDestroy()
{
	// The user data refers to this object; delete it now rather than from verse::task's destructor.
	_UserData.Delete();
	Call.RemovePendingAction();
	Call.FreeParameters();
	Super::BeginDestroy();
}

#endif // WITH_VERSE_BPVM
