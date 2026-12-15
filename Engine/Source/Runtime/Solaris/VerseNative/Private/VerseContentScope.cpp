// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseContentScope.h"
#include "Async/TransactionallySafeMutex.h"
#include "Containers/Set.h"
#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeLock.h"
#include "UObject/GCObject.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "VerseTask.h"
#include "VerseTaskGroup.h"
#include "VerseVM/VVMContentScope.h"
#include "VerseVM/VVMTaskGroup.h"

static int32 GVerseContentScopeMaxActorQuota = 20000;
static FAutoConsoleVariableRef CVerseContentScopeMaxActorQuota(
	TEXT("Verse.ContentScope.ActorQuota"),
	GVerseContentScopeMaxActorQuota,
	TEXT("Limit per content scope for spawning actors\n"),
	ECVF_Default
);

namespace verse
{

class FContentScopeImpl;

/** Batches all live content scopes behind one FGCObject registration, avoiding UGCObjectReferencer::RemoveObject's O(n) array scan on teardown. */
class FContentScopeGCReferencer : public FGCObject
{
public:
	static FContentScopeGCReferencer& Get()
	{
		static FContentScopeGCReferencer Instance;
		return Instance;
	}

	void Register(FContentScopeImpl* Scope)
	{
		UE::TScopeLock Lock(ScopesMutex);
		Scopes.Add(Scope);
	}

	void Unregister(FContentScopeImpl* Scope)
	{
		UE::TScopeLock Lock(ScopesMutex);
		Scopes.Remove(Scope);
	}

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;

	virtual FString GetReferencerName() const override
	{
		return TEXT("verse::FContentScopeGCReferencer");
	}

private:
	FTransactionallySafeMutex ScopesMutex;
	TSet<FContentScopeImpl*> Scopes;
};

class FContentScopeImpl : public FContentScope
{
public:
	explicit FContentScopeImpl(const UObject* InInstantiationOuter)
		: FContentScope(InInstantiationOuter)
		, AvailableActors(GVerseContentScopeMaxActorQuota)
	{
		SetCreatorDebugNameFromObject(InInstantiationOuter);

		UE_LOGF(LogContentScope, Verbose, "ContentScope: Created [%p] | [%ls]", this, InInstantiationOuter ? *InInstantiationOuter->GetName() : TEXT("[Unknown]"));

		FContentScopeGCReferencer::Get().Register(this);

#if WITH_EDITOR
		FCoreUObjectDelegates::OnObjectsReplaced.AddRaw(this, &FContentScopeImpl::HandleObjectsReplaced);
		FCoreUObjectDelegates::OnObjectsReinstanced.AddRaw(this, &FContentScopeImpl::HandleObjectsReplaced);
#endif
	}

	virtual ~FContentScopeImpl() override
	{
		FContentScopeGCReferencer::Get().Unregister(this);

#if WITH_EDITOR
		FCoreUObjectDelegates::OnObjectsReplaced.RemoveAll(this);
		FCoreUObjectDelegates::OnObjectsReinstanced.RemoveAll(this);
#endif

		if (!WasTerminated())
		{
			// Terminating needs the game thread, but the Verse collector can drop the last reference.
			if (ensureMsgf(IsInGameThread(), TEXT("ContentScope [%p] destroyed off the game thread without being terminated"), this))
			{
				Terminate();
			}
		}
	}

	FContentScopeImpl(const FContentScopeImpl& Other) = delete;
	FContentScopeImpl(FContentScopeImpl&& Other) = default;

#if WITH_VERSE_BPVM
	virtual verse::task_group* GetTaskGroup() override
#else
	virtual Verse::VTaskGroup* GetTaskGroup() override
#endif
	{
		if (!TaskGroup && !bTerminated)
		{
			InitializeTaskGroup();
		}
		return TaskGroup.Get();
	}

	virtual bool HasActiveTasks() const override
	{
		return TaskGroup && TaskGroup->HasActiveTasks();
	}

	virtual bool HasContent() const override
	{
		if (AvailableActors < GVerseContentScopeMaxActorQuota)
		{
			return true;
		}

		return HasActiveTasks() || OnContentScopeCleanup.IsBound();
	}

	virtual void Terminate() override
	{
		UE_LOGF(LogContentScope, Verbose, "ContentScope: Terminated [%p] | [%ls (%ls)] HasContent: [%i]", this, InstantiationOuter.IsValid() ? *InstantiationOuter.Get()->GetName() : TEXT("[Unknown]"), *GetCreatorDebugName(), HasContent() ? 1 : 0);

		bTerminated = true;
		OnContentScopeCleanup.Broadcast(bTerminated);
		OnContentScopeCleanup.Clear();

		TerminateTaskGroup();
	}

	virtual void ResetTerminationState() override
	{
		if (bTerminated)
		{
			bTerminated = false;
			InitializeTaskGroup();
		}
	}

	virtual bool ReserveActorFromQuota() override
	{
		if (AvailableActors > 0)
		{
			AvailableActors--;
			return true;
		}
		else
		{
			return false;
		}
	}

	virtual bool CanReserveActorFromQuota() const override
	{
		return AvailableActors > 0;
	}

	virtual void ReleaseActorToQuota() override { AvailableActors++; }

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override
	{
#if WITH_VERSE_BPVM
		Collector.AddReferencedObject(TaskGroup);
#else
		Collector.AddReferencedVerseValue(TaskGroup);
#endif
	}

	virtual FString GetReferencerName() const override
	{
		return CreatorDebugName;
	}

private:
#if WITH_VERSE_BPVM
	void InitializeTaskGroup()
	{
		static int RootTaskGroupNameCounter = 0;
		FName Name("RootTaskGroup");
		Name.SetNumber(RootTaskGroupNameCounter++);

		TaskGroup = NewObject<task_group>(GetTransientPackage(), Name);
		TaskGroup->Initialize();
	}
#else
	AUTORTFM_OPEN void InitializeTaskGroup()
	{
		Verse::FRunningContext Context = Verse::FRunningContextPromise{};
		TaskGroup.SetTransactionally(Context, Verse::VTaskGroup::New(Context));
	}
#endif

	void TerminateTaskGroup()
	{
#if WITH_VERSE_BPVM
		// During the exit purge the task group has already been destroyed, so only drop the pointer.
		if (GExitPurge)
		{
			TaskGroup = nullptr;
			return;
		}

		if (TaskGroup != nullptr)
		{
			TaskGroup->TerminateAll();

			task_group* LocalTaskGroup = TaskGroup;
			TaskGroup = nullptr;

			// Note: we're capturing a raw pointer to LocalTaskGroup here in a lambda that will run when the last FContentScopeGuard is popped.
			// This relies on the invariant that UE garbage collection will not run and free the task_group while there is a FContentScopeGuard active.
			FContentScopeGuard::OnInactive([LocalTaskGroup]
				{
					LocalTaskGroup->Shutdown();
				});
		}
#else
		if (TaskGroup != nullptr)
		{
			// Task termination is transactionally-unsafe.
			UE_AUTORTFM_ONCOMMIT(this)
			{
				Verse::FAllocationContext Context = Verse::FAllocationContextPromise{};
				TaskGroup->TerminateAll(Context);
				TaskGroup.Reset();
			};
		}
#endif // WITH_VERSE_BPVM
	}


#if WITH_EDITOR
	void HandleObjectsReplaced(const TMap<UObject*, UObject*>& OldToNewInstanceMap)
	{
#if WITH_VERSE_BPVM
		if (UObject* const* Replaced = OldToNewInstanceMap.Find(TaskGroup))
		{
			bool WasInitialized = TaskGroup->IsInitialized();

			if (WasInitialized)
			{
				TaskGroup->Shutdown();
			}

			TaskGroup = Cast<verse::task_group>(*Replaced);

			if (WasInitialized)
			{
				TaskGroup->Initialize();
			}
		}
#else
		// VTaskGroups aren't UObjects, so they can't be affected by UObject replacement.
#endif
	}
#endif

#if WITH_VERSE_BPVM
	TObjectPtr<verse::task_group> TaskGroup;
#else
	Verse::TWriteBarrier<Verse::VTaskGroup> TaskGroup;
#endif
	int32 AvailableActors = 0;
};

void FContentScopeGCReferencer::AddReferencedObjects(FReferenceCollector& Collector)
{
	UE::TScopeLock Lock(ScopesMutex);
	for (FContentScopeImpl* Scope : Scopes)
	{
		Scope->AddReferencedObjects(Collector);
	}
}

TSharedRef<FContentScope> MakeContentScope(const UObject* InstantiationOuter)
{
	return MakeShared<FContentScopeImpl>(InstantiationOuter);
}

FTransientContentScopeGuard::FTransientContentScopeGuard(UObject* InInstantiationOuter)
	: ContentScope(MakeContentScope(InInstantiationOuter))
	, ScopeGuard(InPlace, ContentScope.ToSharedRef())
{
}

FTransientContentScopeGuard::~FTransientContentScopeGuard()
{
	ScopeGuard.Reset();
	FContentScopeGuard::ScheduleTerminateContentScope(ContentScope.ToSharedRef());
}

} // namespace verse
