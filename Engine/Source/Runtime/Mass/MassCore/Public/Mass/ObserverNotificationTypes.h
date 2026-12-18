// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/EntityHandle.h"
#include "Misc/TVariant.h"
#include "Mass/EntityCollection.h"
#include "Mass/ArchetypeTypes.h"

#define UE_API MASSCORE_API

#define UE_CHECK_OWNER_THREADID() checkf(OwnerThreadId == FPlatformTLS::GetCurrentThreadId(), TEXT("%hs: all FObserverLock operations are expected to be run in a single thread"), __FUNCTION__)

struct FMassObserverManager;
namespace UE::Mass
{
	struct FProcessingContext;
	namespace ObserverManager
	{
		enum class
		UE_DEPRECATED(5.7, "The type is no longer being used, replaced by EMassObservedOperation")
		EObservedOperationNotification : uint8
		{
			Add = static_cast<uint8>(EMassObservedOperation::Add),
			Remove = static_cast<uint8>(EMassObservedOperation::Remove),
			Create
		};

		/**
		 * One additive operation (CreateEntity or AddElement) performed while an FObserverLock was active, as the registered observers see it.
		 * It carries what the lock needs to send the notification later: the operation, the observed types it touched, and the entities.
		 * Removals are never buffered here: they are delivered immediately on the game thread outside processing, or rejected otherwise.
		 */
		struct FBufferedNotification
		{
			struct FEmptyComposition
			{
			};
			EMassObservedOperation Type;
			/**
			 * Set once this lock no longer owes the notification: it was sent ahead of the release
			 * (see FMassObserverManager::DrainAddElementNotifications) or handed to the lock an observer took during the release replay.
			 * Entries stay in place because a live creation context indexes this array.
			 * The release replay skips flagged entries.
			 */
			bool bReplayed = false;
			FMassElementBitSet CompositionChange;
			using FEntitiesContainer = TVariant<FEntityCollection, FMassEntityHandle>;
			FEntitiesContainer AffectedEntities;

			FBufferedNotification(const EMassObservedOperation InType, FMassElementBitSet&& Composition, FEntitiesContainer&& Entities)
				: Type(InType)
				, CompositionChange(Forward<FMassElementBitSet>(Composition))
				, AffectedEntities(MoveTemp(Entities))
			{
				CheckAdditiveOperation(InType);
			}

			template<typename TEntities>
			FBufferedNotification(const EMassObservedOperation InType, FMassElementBitSet&& Composition, TEntities&& Entities)
				: Type(InType)
				, CompositionChange(MoveTemp(Composition))
				, AffectedEntities(TInPlaceType<typename TDecay<TEntities>::Type>(), Forward<TEntities>(Entities))
			{
				CheckAdditiveOperation(InType);
			}

			FBufferedNotification(const EMassObservedOperation InType, FMassElementBitSet&& Composition, const FMassArchetypeEntityCollection& Entities)
				: Type(InType)
				, CompositionChange(MoveTemp(Composition))
				, AffectedEntities(TInPlaceType<typename TDecay<FEntityCollection>::Type>(), Entities)
			{
				CheckAdditiveOperation(InType);
			}

			template<typename TEntities>
			FBufferedNotification(const EMassObservedOperation InType, TEntities&& Entities)
				: Type(InType)
				, AffectedEntities(TInPlaceType<typename TDecay<TEntities>::Type>(), Forward<TEntities>(Entities))
			{
				CheckAdditiveOperation(InType);
			}

			FBufferedNotification(const EMassObservedOperation InType, const FMassArchetypeEntityCollection& Entities)
				: Type(InType)
				, AffectedEntities(TInPlaceType<typename TDecay<FEntityCollection>::Type>(), Entities)
			{
				CheckAdditiveOperation(InType);
			}

			bool IsCreationNotification() const
			{
				return Type == EMassObservedOperation::CreateEntity;
			}

			void AddHandle(const FMassEntityHandle EntityHandle)
			{
				FEntityCollection* StoredCollection = AffectedEntities.TryGet<FEntityCollection>();
				if (StoredCollection == nullptr)
				{
					StoredCollection = &ConvertStoredHandleToCollection(TConstArrayView<FMassEntityHandle>());
				}
				StoredCollection->AddHandle(EntityHandle);
			}

			inline void AppendEntities(const FMassEntityHandle EntityHandle)
			{
				AddHandle(EntityHandle);
			}

			void AppendEntities(const FEntityCollection& InEntities)
			{
				AppendEntities(InEntities.GetEntityHandlesView());
			}

			void AppendEntities(const TConstArrayView<FMassEntityHandle> InEntityHandles)
			{
				if (FEntityCollection* StoredCollection = AffectedEntities.TryGet<FEntityCollection>())
				{
					StoredCollection->AppendHandles(InEntityHandles);
				}
				else
				{
					ConvertStoredHandleToCollection(InEntityHandles);
				}
			}

			void AppendEntities(const TConstArrayView<FMassEntityHandle> InEntityHandles, FMassArchetypeEntityCollection&& EntityCollection)
			{
				if (FEntityCollection* StoredCollection = AffectedEntities.TryGet<FEntityCollection>())
				{
					StoredCollection->AppendHandles(InEntityHandles, Forward<FMassArchetypeEntityCollection>(EntityCollection));
				}
				else
				{
					ConvertStoredHandleToCollection(InEntityHandles);
					// we're ignoring EntityCollection since the collections will need to be rebuilt anyway,
					// due to AffectedEntities already containing some data before this call
				}
			}

			template<typename T> requires std::is_same_v<typename TDecay<T>::Type, FMassArchetypeEntityCollection>
			void AppendEntities(T&& InEntityCollection)
			{
				if (FEntityCollection* StoredCollection = AffectedEntities.TryGet<FEntityCollection>())
				{
					StoredCollection->AppendCollection(Forward<T>(InEntityCollection));
				}
				else
				{
					ConvertStoredHandleToCollection(Forward<T>(InEntityCollection));
				}
			}

			void DirtyAffectedEntities()
			{
				if (FEntityCollection* StoredCollection = AffectedEntities.TryGet<FEntityCollection>())
				{
					StoredCollection->MarkDirty();
				}
			}

			static bool AreCompositionsEqual(const FMassElementBitSet& A, const FMassElementBitSet& B)
			{
				return A.IsEquivalent(B);
			}

		private:
			static void CheckAdditiveOperation(const EMassObservedOperation InType)
			{
				checkf(InType == EMassObservedOperation::CreateEntity || InType == EMassObservedOperation::AddElement
					, TEXT("FBufferedNotification only buffers additive operations (CreateEntity, AddElement), got %d."), static_cast<int32>(InType));
			}

			template<typename TEntities>
			FEntityCollection& ConvertStoredHandleToCollection(TEntities&& InEntities)
			{
				// AffectedEntities holds a single handle. We need to extract it and emplace a FEntityCollection instance
				const FMassEntityHandle StoredHandle = AffectedEntities.Get<FMassEntityHandle>();
				AffectedEntities.Emplace<FEntityCollection>(Forward<TEntities>(InEntities));
				FEntityCollection& StoredEntities = AffectedEntities.Get<FEntityCollection>();
				StoredEntities.AddHandle(StoredHandle);
				return StoredEntities;
			}
		};

		/** Simple handle type representing a entity creation notification as stored by FObserverLock */
		struct FCreationNotificationHandle
		{
			bool IsSet() const
			{
				return OpIndex != INDEX_NONE;
			}

			operator int() const
			{
				return OpIndex;
			}

		private:
			friend FMassObserverManager;

			/**
			 * set upon creation to the value of LockedNotificationSerialNumber.
			 * This property's value is checked when the creation handle gets "released" via
			 * FMassObserverManager::ReleaseCreationHandle
			 */
			uint32 SerialNumber = 0;

			int32 OpIndex = INDEX_NONE;
		};

		/**
		 * Created through FMassObserverManager::GetOrMakeObserverLock.
		 * While it is alive, additive observer notifications are buffered and sent at its release through FMassObserverManager::ResumeExecution.
		 * Removals are never buffered: see FMassObserverManager::OnCompositionChanged.
		 * The buffer bookkeeping lives here: the created-entity sets, the replayed flags and the hand-off to another lock.
		 *
		 * There's a special path for freshly created entities, see FCreationContext for more details.
		 */
		struct FObserverLock
		{
			FObserverLock() = default;
			UE_API ~FObserverLock();

			TWeakPtr<FMassEntityManager> GetWeakEntityManager() const
			{
				return WeakEntityManager;
			}

			void MarkCreationNotificationDirty(FCreationNotificationHandle CreationHandle)
			{
				ensureMsgf(CreationHandle == CreationNotificationIndex, TEXT("Given creation handle doesn't match this Lock's data"));
				checkf(BufferedNotifications.IsValidIndex(CreationHandle), TEXT("Given CreationHandle doesn't match stored notifications"));
				BufferedNotifications[CreationHandle].DirtyAffectedEntities();
			}

			const FBufferedNotification& GetCreationNotification(FCreationNotificationHandle CreationHandle) const
			{
				ensureMsgf(CreationHandle == CreationNotificationIndex, TEXT("Given creation handle doesn't match this Lock's data"));
				checkf(BufferedNotifications.IsValidIndex(CreationHandle), TEXT("Given CreationHandle doesn't match stored notifications"));

				return BufferedNotifications[CreationHandle];
			}

			FTransactionallySafeCriticalSection& GetNotificationLock()
			{
				return NotificationLock;
			}

		private:
			UE_API explicit FObserverLock(FMassObserverManager& ObserverManager);

			int32 GetOrCreateCreationNotification()
			{
				UE::TScopeLock ScopeLock(NotificationLock);
				++CreateSerial;

				if (CreationNotificationIndex == INDEX_NONE)
				{
					CreationNotificationIndex = BufferedNotifications.Num();
					BufferedNotifications.Emplace(EMassObservedOperation::CreateEntity, UE::Mass::FEntityCollection());
				}
				return CreationNotificationIndex;
			}

			/**
			 * Starts a new creation notification for a new FCreationContext, leaving any current one in place as a standalone entry.
			 * The current one may hold entities created under this lock before the context existed; those stay out of the context's handle, while entities created during the context's lifetime join it.
			 * @param InArgs Arguments forwarded to the UE::Mass::FEntityCollection constructor seeding the new notification.
			 * @return Index of the new notification within BufferedNotifications.
			 */
			template<typename... TArgs>
			int32 StartCreationContextNotification(TArgs&&... InArgs)
			{
				UE::TScopeLock ScopeLock(NotificationLock);
				++CreateSerial;

				CreationNotificationIndex = BufferedNotifications.Num();
				BufferedNotifications.Emplace(EMassObservedOperation::CreateEntity, UE::Mass::FEntityCollection(Forward<TArgs>(InArgs)...));
				return CreationNotificationIndex;
			}

			bool ReleaseCreationNotification(FCreationNotificationHandle CreationHandle)
			{
				UE::TScopeLock ScopeLock(NotificationLock);

				checkf(BufferedNotifications.IsValidIndex(CreationHandle), TEXT("Given CreationHandle doesn't match stored notifications"));

				int32 CreationHandleOpIndex = CreationHandle;
				if (CreationNotificationIndex == CreationHandleOpIndex)
				{
					CreationNotificationIndex = INDEX_NONE;
					return true;
				}
				// else
				ensureMsgf(CreationHandle == CreationNotificationIndex, TEXT("Given creation handle doesn't match this Lock's data"));
				return false;
			}

			int32 AddCreatedEntity(FMassEntityHandle CreatedEntity)
			{
				UE::TScopeLock ScopeLock(NotificationLock);
				++CreateSerial;

				if (CreationNotificationIndex == INDEX_NONE)
				{
					CreationNotificationIndex = BufferedNotifications.Num();
					BufferedNotifications.Emplace(EMassObservedOperation::CreateEntity, CreatedEntity);
				}
				else
				{
					BufferedNotifications[CreationNotificationIndex].AddHandle(CreatedEntity);
				}

				return CreationNotificationIndex;
			}

			int32 AddCreatedEntities(const TConstArrayView<FMassEntityHandle> InCreatedEntities, FMassArchetypeEntityCollection&& InEntityCollection)
			{
				UE::TScopeLock ScopeLock(NotificationLock);
				++CreateSerial;

				if (CreationNotificationIndex == INDEX_NONE)
				{
					CreationNotificationIndex = BufferedNotifications.Num();
					BufferedNotifications.Emplace(EMassObservedOperation::CreateEntity
						, UE::Mass::FEntityCollection(InCreatedEntities, Forward<FMassArchetypeEntityCollection>(InEntityCollection)));
				}
				else
				{
					BufferedNotifications[CreationNotificationIndex].AppendEntities(InCreatedEntities, Forward<FMassArchetypeEntityCollection>(InEntityCollection));
				}

				return CreationNotificationIndex;
			}

			template<typename T> requires std::is_same_v<typename TDecay<T>::Type, FMassArchetypeEntityCollection>
			int32 AddCreatedEntitiesCollection(T&& InEntityCollection)
			{
				UE::TScopeLock ScopeLock(NotificationLock);
				++CreateSerial;

				if (CreationNotificationIndex == INDEX_NONE)
				{
					CreationNotificationIndex = BufferedNotifications.Num();
					BufferedNotifications.Emplace(EMassObservedOperation::CreateEntity, UE::Mass::FEntityCollection(Forward<T>(InEntityCollection)));
				}
				else
				{
					BufferedNotifications[CreationNotificationIndex].AppendEntities<T>(InEntityCollection);
				}

				return CreationNotificationIndex;
			}

			template<typename TEntities>
			void AddNotification(const EMassObservedOperation OperationType, TEntities&& Entities, FMassElementBitSet&& OverlapBitSet)
			{
				UE::TScopeLock ScopeLock(NotificationLock);

				// a replayed tail entry has already been sent and takes no more entities
				if (BufferedNotifications.Num()
					&& BufferedNotifications.Last().bReplayed == false
					&& BufferedNotifications.Last().Type == OperationType
					&& FBufferedNotification::AreCompositionsEqual(BufferedNotifications.Last().CompositionChange, OverlapBitSet))
				{
					BufferedNotifications.Last().AppendEntities(Forward<TEntities>(Entities));
				}
				else
				{
					BufferedNotifications.Emplace(OperationType, MoveTemp(OverlapBitSet), Forward<TEntities>(Entities));
				}
			}

			friend FMassObserverManager;
			/** To be called in case of processor forking. */
			UE_API void ForceUpdateCurrentThreadID();

			/**
			 * Identifies the thread where given FObserverLock instance was created. All subsequent operations are
			 * expected to be run in the same thread.
			 */
			uint32 OwnerThreadId;

			/**
			 * Entities listed by the Create entries, replayed ones included: a Create that went out, or moved here from a released lock, still covers its entities' Adds.
			 * Rebuilt when a Create entry changed; the rebuild walks the buffer under NotificationLock, since appends may come from worker threads during off-thread creation.
			 * Game thread only, checked: the sets are read by the replays and the removal filter, which never run elsewhere.
			 */
			UE_API const TSet<FMassEntityHandle>& GetCreatedEntities();

			/**
			 * Entities whose Create entry has not been replayed yet.
			 * Create-pipeline observers have had nothing sent for them, so they are excluded from Remove delivery.
			 * An observer registered for AddElement and RemoveElement but not CreateEntity can still receive an early Add
			 * and never receives the Remove (tracked in UE-424196).
			 */
			UE_API const TSet<FMassEntityHandle>& GetEntitiesPendingCreation();

			/** Marks the entry as no longer owed by this lock and advances the replay cursor past the replayed prefix. */
			UE_API void MarkReplayed(int32 EntryIndex);

			/** Index of the first entry the release replay still owes; everything before it is replayed or handed off. */
			int32 GetFirstUnreplayedIndex() const
			{
				return FirstUnreplayedIndex;
			}

			/**
			 * Hands the entries this lock still owes to Target, in order, with copies of the Create entries already replayed so Target's Add replays keep their dedup.
			 * The moved entries stay here flagged as replayed: a live creation context indexes this array.
			 * Caller holds Target's NotificationLock; game thread only, checked.
			 */
			UE_API void TransferUnreplayedTo(FObserverLock& Target);

			UE_API void RebuildCreatedEntityCaches();

			int32 CreationNotificationIndex = INDEX_NONE;

			int32 FirstUnreplayedIndex = 0;

			/**
			 * Where the next drain starts scanning: every entry before it is replayed or a Create.
			 * Kept apart from FirstUnreplayedIndex because a live creation context's Create entry stays unreplayed for the lock's lifetime.
			 */
			int32 DrainCursor = 0;

			/**
			 * Bumped by every change to a Create entry's entity list, so the caches below are rebuilt when it moved.
			 * Appends bump it under NotificationLock, they may come from worker threads during off-thread creation.
			 * The replay-side bumps (MarkReplayed, TransferUnreplayedTo) run on the game thread with no processing in flight, the only regime that replays.
			 * Workers append only under the phase lock, which the coordinator releases after the executors have closed the processing window.
			 */
			uint32 CreateSerial = 0;
			uint32 CreatedEntityCachesSerial = 0;

	#if WITH_MASSENTITY_DEBUG
			uint32 LockSerialNumber = 0;
	#endif // WITH_MASSENTITY_DEBUG

			bool bCreatedEntityCachesValid = false;
			FMassArchetypeEntityCollection::EDuplicatesHandling CollectionCreationDuplicatesHandling = FMassArchetypeEntityCollection::EDuplicatesHandling::NoDuplicates;

			TSet<FMassEntityHandle> CreatedEntitiesCache;
			TSet<FMassEntityHandle> PendingCreationCache;

			TArray<FBufferedNotification> BufferedNotifications;

			/**
			 * Point to outer EntityManager. Used to obtain ObserverManager in type's destructor.
			 * FMassObserverManager::DeInitialize resets it to detach a live lock, so the destructor sends nothing.
			 */
			TWeakPtr<FMassEntityManager> WeakEntityManager;

			FTransactionallySafeCriticalSection NotificationLock;
		};

		/**
		 * A dedicated structure for ensuring the "on entities creation" observers get notified only once all other
		 * initialization operations are done and this creation context instance gets released.
		 */
		struct FCreationContext
		{
			UE_API TArray<FMassArchetypeEntityCollection> GetEntityCollections(const FMassEntityManager& EntityManager) const;

			/** Function for debugging/testing purposes. We don't expect users to ever call it, always get collections via GetEntityCollections */
			UE_API bool DebugAreEntityCollectionsUpToDate() const;

			UE_API ~FCreationContext();

			static UE_API TSharedRef<FCreationContext> DebugCreateDummyCreationContext();

		private:
			/**
			 *	Called in response to composition mutating operation - these operations invalidate stored collections
			 */
			void MarkDirty()
			{
				Lock->MarkCreationNotificationDirty(CreationHandle);
			}

			UE_API FCreationContext();

			FCreationContext(TSharedRef<FObserverLock>&& InLock)
				: Lock(Forward<TSharedRef<FObserverLock>>(InLock))
			{
			}
			FCreationContext(const TSharedRef<FObserverLock>& InLock)
				: Lock(InLock)
			{
			}

			TSharedRef<FObserverLock> GetObserverLock() const
			{
				return Lock;
			}

			bool IsValid() const
			{
				return CreationHandle.IsSet();
			}

			friend FMassObserverManager;
			TSharedRef<FObserverLock> Lock;
			FCreationNotificationHandle CreationHandle;
		};
	} // namespace UE::Mass::ObserverManager
} // namespace UE::Mass

#undef UE_CHECK_OWNER_THREADID

#undef UE_API
