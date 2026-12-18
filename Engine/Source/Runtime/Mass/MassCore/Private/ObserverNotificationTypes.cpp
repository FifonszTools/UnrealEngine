// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/ObserverNotificationTypes.h"
#include "Mass/ObserverManager.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityUtils.h"

namespace UE::Mass::ObserverManager
{
	namespace Private
	{
		TSharedRef<FObserverLock> GetDummyObserverLock()
		{
			static TSharedRef<FObserverLock> DummyObserverLock = MakeShareable(new FObserverLock());
			return DummyObserverLock;
		}
	} // namespace Private

	//-----------------------------------------------------------------------------
	// FObserverLock
	//-----------------------------------------------------------------------------
	FObserverLock::FObserverLock(FMassObserverManager& ObserverManager)
		: OwnerThreadId(FPlatformTLS::GetCurrentThreadId())
	#if WITH_MASSENTITY_DEBUG
		, LockSerialNumber(ObserverManager.LockedNotificationSerialNumber)
	#endif // WITH_MASSENTITY_DEBUG
		, WeakEntityManager(ObserverManager.EntityManager.AsWeak())
	{
		++ObserverManager.LocksCount;
	}

	FObserverLock::~FObserverLock()
	{
		TSharedPtr<FMassEntityManager> SharedEntityManager = WeakEntityManager.Pin();
		if (UNLIKELY(!SharedEntityManager))
		{
			return;
		}

		--SharedEntityManager->GetObserverManager().LocksCount;
		checkf(SharedEntityManager->GetObserverManager().LocksCount >= 0
			, TEXT("%hs: the lock count has become unbalanced."), __FUNCTION__);
		SharedEntityManager->GetObserverManager().ResumeExecution(*this);
	}

	void FObserverLock::ForceUpdateCurrentThreadID()
	{
		OwnerThreadId = FPlatformTLS::GetCurrentThreadId();
	}

	void FObserverLock::RebuildCreatedEntityCaches()
	{
		checkf(IsInGameThread(), TEXT("%hs: the created-entity sets are read by replays and removal filters, which run on the game thread only."), __FUNCTION__);

		// appends may run on worker threads during off-thread creation
		UE::TScopeLock ScopeLock(NotificationLock);
		if (bCreatedEntityCachesValid && CreatedEntityCachesSerial == CreateSerial)
		{
			return;
		}
		bCreatedEntityCachesValid = true;
		CreatedEntityCachesSerial = CreateSerial;
		CreatedEntitiesCache.Reset();
		PendingCreationCache.Reset();

		for (const FBufferedNotification& Entry : BufferedNotifications)
		{
			if (Entry.Type != EMassObservedOperation::CreateEntity)
			{
				continue;
			}
			const TConstArrayView<FMassEntityHandle> Handles = Entry.AffectedEntities.IsType<FEntityCollection>()
				? Entry.AffectedEntities.Get<FEntityCollection>().GetEntityHandlesView()
				: MakeArrayView(&Entry.AffectedEntities.Get<FMassEntityHandle>(), 1);
			CreatedEntitiesCache.Append(Handles);
			if (Entry.bReplayed == false)
			{
				PendingCreationCache.Append(Handles);
			}
		}
	}

	const TSet<FMassEntityHandle>& FObserverLock::GetCreatedEntities()
	{
		RebuildCreatedEntityCaches();
		return CreatedEntitiesCache;
	}

	const TSet<FMassEntityHandle>& FObserverLock::GetEntitiesPendingCreation()
	{
		RebuildCreatedEntityCaches();
		return PendingCreationCache;
	}

	void FObserverLock::MarkReplayed(const int32 EntryIndex)
	{
		checkf(IsInGameThread(), TEXT("%hs: replays run on the game thread only."), __FUNCTION__);

		FBufferedNotification& Entry = BufferedNotifications[EntryIndex];
		if (Entry.bReplayed)
		{
			return;
		}
		Entry.bReplayed = true;
		if (Entry.Type == EMassObservedOperation::CreateEntity)
		{
			// the entities leave the pending set but stay in the created set
			++CreateSerial;
		}
		while (FirstUnreplayedIndex < BufferedNotifications.Num() && BufferedNotifications[FirstUnreplayedIndex].bReplayed)
		{
			++FirstUnreplayedIndex;
		}
	}

	void FObserverLock::TransferUnreplayedTo(FObserverLock& Target)
	{
		checkf(&Target != this, TEXT("%hs: a lock cannot hand its buffer to itself."), __FUNCTION__);
		checkf(IsInGameThread(), TEXT("%hs: replays run on the game thread only."), __FUNCTION__);

		Target.BufferedNotifications.Reserve(Target.BufferedNotifications.Num() + BufferedNotifications.Num() - FirstUnreplayedIndex);
		for (int32 EntryIndex = 0; EntryIndex < BufferedNotifications.Num(); ++EntryIndex)
		{
			FBufferedNotification& Entry = BufferedNotifications[EntryIndex];
			if (Entry.bReplayed)
			{
				// a replayed Create still covers its entities' Adds, so Target gets a flagged copy for its dedup
				if (Entry.Type == EMassObservedOperation::CreateEntity)
				{
					FBufferedNotification& Copy = Target.BufferedNotifications.Emplace_GetRef(Entry.Type, FMassElementBitSet()
						, FBufferedNotification::FEntitiesContainer(Entry.AffectedEntities));
					Copy.bReplayed = true;
					++Target.CreateSerial;
				}
				continue;
			}
			if (Entry.Type == EMassObservedOperation::CreateEntity)
			{
				++Target.CreateSerial;
			}
			Target.BufferedNotifications.Emplace(MoveTemp(Entry));
			Entry.bReplayed = true;
		}
		++CreateSerial;
		FirstUnreplayedIndex = BufferedNotifications.Num();
		DrainCursor = FirstUnreplayedIndex;
	}

	//-----------------------------------------------------------------------------
	// FCreationContext
	//-----------------------------------------------------------------------------
	FCreationContext::FCreationContext()
		: Lock(Private::GetDummyObserverLock())
	{
	}

	FCreationContext::~FCreationContext()
	{
		if (CreationHandle.IsSet())
		{
			if (TSharedPtr<FMassEntityManager> SharedEntityManager = Lock->GetWeakEntityManager().Pin())
			{
				SharedEntityManager->GetObserverManager().ReleaseCreationHandle(CreationHandle);
			}
		}
	}

	TSharedRef<FCreationContext> FCreationContext::DebugCreateDummyCreationContext()
	{
		return MakeShareable(new FCreationContext());
	}

	TArray<FMassArchetypeEntityCollection> FCreationContext::GetEntityCollections(const FMassEntityManager& InEntityManager) const
	{
		TArray<FMassArchetypeEntityCollection> OutCollections;

		// if the creation handle isn't set there are no creation ops we know about
		if (CreationHandle.IsSet())
		{
			UE::TScopeLock ScopeLock(Lock->GetNotificationLock());

			const FBufferedNotification& Notification = Lock->GetCreationNotification(CreationHandle);

			if (const UE::Mass::FEntityCollection* CreatedEntities = Notification.AffectedEntities.TryGet<FEntityCollection>())
			{
				OutCollections.Append(CreatedEntities->GetUpToDatePerArchetypeCollections(InEntityManager));
			}
			else
			{
				const FMassEntityHandle EntityHandle = Notification.AffectedEntities.Get<FMassEntityHandle>();

				UE::Mass::Utils::CreateEntityCollections(InEntityManager, MakeArrayView(&EntityHandle, 1)
					, FMassArchetypeEntityCollection::NoDuplicates
					, OutCollections);
			}
		}

		return OutCollections;
	}

	bool FCreationContext::DebugAreEntityCollectionsUpToDate() const
	{
		if (CreationHandle.IsSet())
		{
			const FBufferedNotification& Notification = Lock->GetCreationNotification(CreationHandle);

			// collections can be not up to date only if we're storing multiple entities (i.e. not a single handle)
			if (const UE::Mass::FEntityCollection* CreatedEntities = Notification.AffectedEntities.TryGet<FEntityCollection>())
			{
				return CreatedEntities->IsUpToDate();
			}
		}

		return true;
	}
} // namespace UE::Mass::ObserverManager
