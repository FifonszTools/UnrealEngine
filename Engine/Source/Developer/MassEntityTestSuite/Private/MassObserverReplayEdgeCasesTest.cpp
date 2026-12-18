// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/EntityManager.h"
#include "Mass/ExecutionContext.h"
#include "Mass/ObserverManager.h"
#include "Mass/ObserverNotificationTypes.h"
#include "MassEntityTestTypes.h"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::Test::ObserverReplayEdgeCases
{
struct FReplayEdgeCaseTestBase : FEntityTestBase
{
	int32 ObservedCount = 0;

	void AddCountingObserver(const EMassObservedOperationFlags Operation)
	{
		UMassTestProcessorBase* Observer = NewTestProcessor<UMassTestProcessorBase>(EntityManager);
		Observer->EntityQuery.AddRequirement<FTestFragment_Float>(EMassFragmentAccess::ReadOnly);
		Observer->ForEachEntityChunkExecutionFunction = [CountPtr = &ObservedCount](FMassExecutionContext& Context)
			{
				*CountPtr += Context.GetNumEntities();
			};
		EntityManager->GetObserverManager().AddObserverInstance(FTestFragment_Float::StaticStruct(), Operation, Observer);
	}
};

struct FSingleCreateDestroyedUnderLock : FReplayEdgeCaseTestBase
{
	virtual bool InstantTest() override
	{
		AddCountingObserver(EMassObservedOperationFlags::CreateEntity);
		{
			TSharedRef<FMassObserverManager::FObserverLock> ObserversLock = EntityManager->GetOrMakeObserversLock();
			const FMassEntityHandle Entity = EntityManager->CreateEntity(FloatsArchetype);
			EntityManager->DestroyEntity(Entity);
		}
		AITEST_EQUAL("An entity created and destroyed under one lock is never announced", ObservedCount, 0);

		// control in its own lock: a second create in the scope above would turn the single-handle entry into a collection
		{
			TSharedRef<FMassObserverManager::FObserverLock> ObserversLock = EntityManager->GetOrMakeObserversLock();
			EntityManager->CreateEntity(FloatsArchetype);
		}
		AITEST_EQUAL("An entity created under a lock and kept is announced once", ObservedCount, 1);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSingleCreateDestroyedUnderLock, "System.Mass.Observer.Replay.SingleCreateDestroyedUnderLock");

struct FSingleAddDestroyedUnderLock : FReplayEdgeCaseTestBase
{
	virtual bool InstantTest() override
	{
		const FMassEntityHandle Entity = EntityManager->CreateEntity(IntsArchetype);
		const FMassEntityHandle Survivor = EntityManager->CreateEntity(IntsArchetype);
		// no Destroy observer is registered, so DestroyEntity does not drain the buffered Add
		AddCountingObserver(EMassObservedOperationFlags::AddElement);
		{
			TSharedRef<FMassObserverManager::FObserverLock> ObserversLock = EntityManager->GetOrMakeObserversLock();
			EntityManager->AddFragmentToEntity(Entity, FTestFragment_Float::StaticStruct());
			EntityManager->DestroyEntity(Entity);
		}
		AITEST_EQUAL("A buffered single-entity Add whose entity is gone by the release reaches no observer", ObservedCount, 0);

		// control in its own lock: a second Add in the scope above would coalesce into a collection entry
		{
			TSharedRef<FMassObserverManager::FObserverLock> ObserversLock = EntityManager->GetOrMakeObserversLock();
			EntityManager->AddFragmentToEntity(Survivor, FTestFragment_Float::StaticStruct());
		}
		AITEST_EQUAL("A buffered single-entity Add whose entity survives reaches the observer once", ObservedCount, 1);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSingleAddDestroyedUnderLock, "System.Mass.Observer.Replay.SingleAddDestroyedUnderLock");

struct FCreationContextCoversOnlyItsOwnEntities : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		TArray<FMassEntityHandle> ContextEntities;
		TArray<FMassEntityHandle> EntitiesInContext;
		{
			TSharedRef<FMassObserverManager::FObserverLock> ObserversLock = EntityManager->GetOrMakeObserversLock();
			// created under the plain lock, before any creation context exists
			EntityManager->CreateEntity(FloatsArchetype);

			TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext = EntityManager->BatchCreateEntities(FloatsArchetype, 2, ContextEntities);
			for (const FMassArchetypeEntityCollection& Collection : CreationContext->GetEntityCollections(*EntityManager.Get()))
			{
				Collection.ExportEntityHandles(EntitiesInContext);
			}
		}
		AITEST_EQUAL("BatchCreateEntities created the requested entities", ContextEntities.Num(), 2);
		AITEST_EQUAL("The creation context's collections list as many entities as it created", EntitiesInContext.Num(), ContextEntities.Num());
		for (const FMassEntityHandle Entity : ContextEntities)
		{
			AITEST_TRUE("Every entity created through the context is in its collections", EntitiesInContext.Contains(Entity));
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FCreationContextCoversOnlyItsOwnEntities, "System.Mass.Observer.Replay.CreationContextCoversOnlyItsOwnEntities");

// Reaching the end is part of the evidence where DO_CHECK is enabled:
// a lock still attached at its release replays its single-handle Create entry into the emptied entity storage, failing its initialization check.
struct FLockHeldAcrossDeinitialize : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		bool bLockedBeforeDeinitialize = false;
		bool bLockedAfterDeinitialize = true;
		bool bFreshLockAfterDeinitialize = false;
		{
			TSharedRef<FMassObserverManager::FObserverLock> ObserversLock = EntityManager->GetOrMakeObserversLock();
			EntityManager->CreateEntity(FloatsArchetype);
			bLockedBeforeDeinitialize = EntityManager->GetObserverManager().IsLocked();
			EntityManager->Deinitialize();
			bLockedAfterDeinitialize = EntityManager->GetObserverManager().IsLocked();
			// what a re-initialized manager would get: a new lock, not the one held across Deinitialize
			TSharedRef<FMassObserverManager::FObserverLock> LockAfterDeinitialize = EntityManager->GetOrMakeObserversLock();
			bFreshLockAfterDeinitialize = (&LockAfterDeinitialize.Get() != &ObserversLock.Get());
		}
		AITEST_TRUE("The held lock is the manager's active lock before Deinitialize", bLockedBeforeDeinitialize);
		AITEST_FALSE("Deinitialize detaches the live observer lock", bLockedAfterDeinitialize);
		AITEST_TRUE("A lock requested after Deinitialize is not the detached one", bFreshLockAfterDeinitialize);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLockHeldAcrossDeinitialize, "System.Mass.Observer.Replay.LockHeldAcrossDeinitialize");

struct FCreationContextHeldAcrossDeinitialize : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		bool bLockedBeforeDeinitialize = false;
		bool bLockedAfterDeinitialize = true;
		bool bFreshContextAfterDeinitialize = false;
		{
			TArray<FMassEntityHandle> Entities;
			TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext = EntityManager->BatchCreateEntities(FloatsArchetype, 2, Entities);
			bLockedBeforeDeinitialize = EntityManager->GetObserverManager().IsLocked();
			EntityManager->Deinitialize();
			bLockedAfterDeinitialize = EntityManager->GetObserverManager().IsLocked();
			// released first, through ReleaseCreationHandle and an empty Create replay on the deinitialized manager
			TSharedRef<FMassEntityManager::FEntityCreationContext> ContextAfterDeinitialize = EntityManager->GetOrMakeCreationContext();
			bFreshContextAfterDeinitialize = (&ContextAfterDeinitialize.Get() != &CreationContext.Get());
		}
		AITEST_TRUE("The creation context holds the manager's active lock before Deinitialize", bLockedBeforeDeinitialize);
		AITEST_FALSE("Deinitialize detaches the creation context's observer lock", bLockedAfterDeinitialize);
		AITEST_TRUE("A creation context requested after Deinitialize is not the detached one", bFreshContextAfterDeinitialize);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FCreationContextHeldAcrossDeinitialize, "System.Mass.Observer.Replay.CreationContextHeldAcrossDeinitialize");

} // namespace UE::Mass::Test::ObserverReplayEdgeCases

UE_ENABLE_OPTIMIZATION_SHIP
