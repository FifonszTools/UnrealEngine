// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntityStreamingSubsystem.h"
#include "AutoRTFM.h"
#include "EntityContainerInterface.h"
#include "Streaming/EntityStreamingStateMachine.h"
#include "Streaming/EntityStreamingContainerSpatialIndex.h"
#include "Streaming/EntityStreamingAssetUserData.h"
#include "Streaming/Entity/EntityStreamingCellEntity.h"
#include "Streaming/EntityStreamingCellInstance.h"
#include "EntityStreamingLog.h"
#include "Entity.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "GameFramework/PlayerController.h"
#include "Misc/ScopeLock.h"
#include "StreamingComponent.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(EntityStreamingSubsystem)

#if WITH_EDITOR
#include "AssetRegistry/AssetRegistryHelpers.h"
#include "HAL/FileManager.h"
#include "LevelEditor.h"
#include "LevelEditorViewport.h"
#include "SLevelViewport.h"

#include "Compiler/GraphCompiler.h"
#include "Compiler/ProcDumpHText.h"
#include "Compiler/ProcLHGrid.h"
#include "Compiler/ProcMergeAssets.h"
#include "Compiler/ProcSplitFilters.h"
#endif // WITH_EDITOR

#if UE_ENABLE_DEBUG_DRAWING
#include "DrawDebugHelpers.h"
#endif // UE_ENABLE_DEBUG_DRAWING

namespace UE::EntityStreaming::Config
{
#if WITH_EDITOR
	static bool bEntityStreamingEnable = true;
	static FAutoConsoleVariableRef CVarEntityStreamingEnable(
		TEXT("Entity.Streaming.Enable"),
		bEntityStreamingEnable,
		TEXT("Enable the entity streaming subsystem (on by default). When enabled, the subsystem only does work for worlds containing a verse::streaming_component."),
		ECVF_Default);
#endif // WITH_EDITOR
};

namespace UE::EntityStreaming
{
#if WITH_EDITOR
	bool IsEntityStreamingEnabled()
	{
		return UE::EntityStreaming::Config::bEntityStreamingEnable;
	}

	bool IsEntityStreamingEnabledForWorld(TNotNull<const UWorld*> InWorld)
	{
		for (AActor* Actor : InWorld->PersistentLevel->Actors)
		{
			if (IsValid(Actor))
			{
				if (IEntityContainerInterface* EntityContainerInterface = Cast<IEntityContainerInterface>(Actor))
				{
					if (EntityContainerInterface->GetContainedEntity()->HasComponentOfType<verse::streaming_component>())
					{
						return true;
					}
				}
			}
		}
		return false;
	}
#endif // WITH_EDITOR
};

#if WITH_EDITOR
TArray<TWeakObjectPtr<UEntityStreamingSubsystem>> UEntityStreamingSubsystem::EditorInstances;
#endif // WITH_EDITOR

UEntityStreamingSubsystem::UEntityStreamingSubsystem(const FObjectInitializer& ObjectInitializer)
	: NetMode(GetWorld() ? GetWorld()->GetNetMode() : ENetMode::NM_Standalone)
{
#if WITH_EDITOR
	if (HasAnyFlags(RF_ClassDefaultObject) && !HasAnyFlags(RF_ImmutableDefaultObject) && IsRunningCookCommandlet() && UE::EntityStreaming::IsEntityStreamingEnabled())
	{
		FWorldCookPackageSplitter::RegisterCookPackageSubSplitterFactory(
			GetClass(),
			{
				.ShouldSplit =
					[](TNotNull<const UWorld*> World) -> bool
        			{
						return UE::EntityStreaming::IsEntityStreamingEnabledForWorld(World);
					},
				.MakeInstance =
					[](TNotNull<const UWorld*> World) -> FWorldCookPackageSplitter::ISubSplitter*
        			{
						TNotNull<UEntityStreamingSubsystem*> EntityStreamingSubsystem = World->GetSubsystemChecked<UEntityStreamingSubsystem>();
						return EntityStreamingSubsystem->MakeCookPackageSplitter();
					},
				.ReleaseInstance = 
					[](TNotNull<const UWorld*> World, TNotNull<FWorldCookPackageSplitter::ISubSplitter*> CookPackageSplitter)
					{
						TNotNull<UEntityStreamingSubsystem*> EntityStreamingSubsystem = World->GetSubsystemChecked<UEntityStreamingSubsystem>();
						return EntityStreamingSubsystem->ReleaseCookPackageSplitter(CookPackageSplitter);
					}
			});
	}
#endif // WITH_EDITOR
}

#if WITH_EDITOR
void UEntityStreamingSubsystem::BeginDestroy()
{
	if (HasAnyFlags(RF_ClassDefaultObject) && !HasAnyFlags(RF_ImmutableDefaultObject) && IsRunningCookCommandlet() && UE::EntityStreaming::IsEntityStreamingEnabled())
	{
		FWorldCookPackageSplitter::UnregisterCookPackageSubSplitterFactory(GetClass());
	}

	Super::BeginDestroy();
}
#endif // WITH_EDITOR

bool UEntityStreamingSubsystem::ShouldCreateSubsystem(UObject* InOuter) const
{
	if (Super::ShouldCreateSubsystem(InOuter))
	{
		UWorld* World = CastChecked<UWorld>(InOuter);
		if (World->IsGameWorld() && !World->IsPlayInEditor())
		{
			// We can't tell here if the world will stream entities. The streaming data can be on a level that is streamed in later, like a UEFN island.
			// The subsystem does nothing until a level with streaming data is added to the world.
			return true;
		}
#if WITH_EDITOR
		return UE::EntityStreaming::IsEntityStreamingEnabled();
#endif // WITH_EDITOR
	}
	return false;
}

bool UEntityStreamingSubsystem::DoesSupportWorldType(const EWorldType::Type InWorldType) const
{
	return InWorldType == EWorldType::Game || InWorldType == EWorldType::Editor || InWorldType == EWorldType::PIE || (IsRunningCookCommandlet() && InWorldType == EWorldType::Inactive);
}

void UEntityStreamingSubsystem::PostInitialize()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UEntityStreamingSubsystem::PostInitialize);
	Super::PostInitialize();
	UWorld* World = GetWorld();

#if WITH_EDITOR
	EWorldType::Type WorldType = World->WorldType;
	if (WorldType == EWorldType::Editor)
	{
		EditorInstances.Add(this);
	}
	else if (World->WorldType == EWorldType::Inactive)
	{
		check(IsRunningCookCommandlet());

		if (UE::EntityStreaming::IsEntityStreamingEnabledForWorld(World))
		{
			FContainerInstance ContainerInstance = GenerateStreaming(EStreamingGenerationType::Cooking, World->PersistentLevel);

			if (ContainerInstance.ContainerInterface)
			{
				EntityContainersStreamingData.Emplace(World->PersistentLevel) = MoveTemp(ContainerInstance);
			}
		}
	}
	else if (WorldType == EWorldType::PIE || WorldType == EWorldType::Game)
	{
		IEntityContainerInterface::OnAddEntitiesToScene.AddUObject(this, &UEntityStreamingSubsystem::OnAddEntitiesToScene);
		IEntityContainerInterface::OnRemoveEntitiesFromScene.AddUObject(this, &UEntityStreamingSubsystem::OnRemoveEntitiesFromScene);
		FWorldDelegates::LevelRemovedFromWorld.AddUObject(this, &UEntityStreamingSubsystem::OnLevelRemovedFromWorld);

		StreamingStateInterface = MakeUnique<FEntityStreamingStateMachine>(World->PersistentLevel);
	}
#else
	IEntityContainerInterface::OnAddEntitiesToScene.AddUObject(this, &UEntityStreamingSubsystem::OnAddEntitiesToScene);
	IEntityContainerInterface::OnRemoveEntitiesFromScene.AddUObject(this, &UEntityStreamingSubsystem::OnRemoveEntitiesFromScene);
	FWorldDelegates::LevelRemovedFromWorld.AddUObject(this, &UEntityStreamingSubsystem::OnLevelRemovedFromWorld);

	StreamingStateInterface = MakeUnique<FEntityStreamingStateMachine>(World->PersistentLevel);
#endif // WITH_EDITOR

	// The server loads everything
	if (NetMode != NM_Standalone && NetMode != NM_Client)
	{
		StreamContexts.Add(
		{
			.Location = FVector::ZeroVector,
			.Rotation = FRotator::ZeroRotator,
			.Velocity = FVector::ZeroVector,
			.Radius = MAX_dbl,
			.bInit = true
		});
	}
}

void UEntityStreamingSubsystem::Deinitialize()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UEntityStreamingSubsystem::Deinitialize);

	UpdateStreamingTask.Wait();

	// A load in flight reports to the state machine, from the loading thread too. Its context belongs to its cell, which is destroyed after
	// the state machine: stop its callbacks first.
	for (const TPair<FObjectKey, FContainerInstance>& ContainerInstance : EntityContainersStreamingData)
	{
		TArray<FStreamingCellInstance*> CellsInTransit;
		if (ContainerInstance.Value.ContainerInterface)
		{
			ContainerInstance.Value.ContainerInterface->GetCellsInTransit(CellsInTransit);
		}

		for (FStreamingCellInstance* Cell : CellsInTransit)
		{
			if (Cell->StreamingContext)
			{
				Cell->StreamingContext->Abandon();
			}
		}
	}

	// The state machine goes next: its queues and its initializers point to cells of the containers, and an initializer uses its cell
	// when it is destroyed. Nothing uses it after this, see the checks in OnUpdateStreamingState() and OnFlushStreaming().
	StreamingStateInterface.Reset();

	{
		UE::TScopeLock Lock(EntityContainersStreamingDataLock);
		EntityContainersStreamingData.Empty();
	}

	IEntityContainerInterface::OnAddEntitiesToScene.RemoveAll(this);
	IEntityContainerInterface::OnRemoveEntitiesFromScene.RemoveAll(this);
	FWorldDelegates::LevelRemovedFromWorld.RemoveAll(this);

	Super::Deinitialize();

#if WITH_EDITOR
	EditorInstances.RemoveSingleSwap(this);
#endif // WITH_EDITOR
}

void UEntityStreamingSubsystem::OnAddEntitiesToScene(TNotNull<IEntityContainerInterface*> InEntityContainer)
{
	UWorld* World = GetWorld();
	const UObject* ContainerObject = InEntityContainer->GetContainerObject();
	ULevel* ContainerLevel = ContainerObject->GetTypedOuter<ULevel>();
	
	if (World != ContainerLevel->GetWorld())
	{
		return;
	}

	// A level entity sends this notification on every attempt to add its entities while its scene add is deferred.
	if (EntityContainersStreamingData.Contains(ContainerLevel))
	{
		return;
	}

#if WITH_EDITOR
	EWorldType::Type WorldType = World->WorldType;
	check(WorldType == EWorldType::PIE || WorldType == EWorldType::Game);

	if (InEntityContainer->GetContainedEntity()->HasComponentOfType<verse::streaming_component>())
	{
		EStreamingGenerationType StreamingGenerationType;

		if (WorldType == EWorldType::PIE)
		{
			StreamingGenerationType = EStreamingGenerationType::PlayInEditor;
		}
		else
		{
			StreamingGenerationType = EStreamingGenerationType::EditorGame;
		}

		FContainerInstance ContainerInstance = GenerateStreaming(StreamingGenerationType, ContainerLevel);
		
		if (ContainerInstance.ContainerInterface)
		{
			verse::entity* Entity = InEntityContainer->GetContainedEntity();
			ContainerInstance.ContainerInterface->Entities.Append(FEntityOwnedEntitiesAccess::Get(Entity));
			FEntityOwnedEntitiesAccess::Get(Entity).Empty();
		}

		{
			WaitForUpdateStreamingTask();
			UE::TScopeLock Lock(EntityContainersStreamingDataLock);
			EntityContainersStreamingData.Emplace(ContainerLevel) = MoveTemp(ContainerInstance);
		}
	}
#else
	if (UEntityStreamingAssetUserData* EntityStreamingAssetUserData = ContainerLevel->GetAssetUserData<UEntityStreamingAssetUserData>())
	{
		FContainerInstance ContainerInstance;
		ContainerInstance.ContainerInterface = MakeUnique<FEntityStreamingContainerSpatialIndex>(EntityStreamingAssetUserData);
		ContainerInstance.CellInterface = MakeUnique<FEntityStreamingCellEntity>(ContainerLevel);

		{
			WaitForUpdateStreamingTask();
			UE::TScopeLock Lock(EntityContainersStreamingDataLock);
			EntityContainersStreamingData.Emplace(ContainerLevel) = MoveTemp(ContainerInstance);
		}

		UE_LOGF(LogEntityStreaming, Log, "Streaming the entities of level '%ls' in %d cells", *ContainerLevel->GetPackage()->GetName(), EntityStreamingAssetUserData->StreamingCells.Num());
	}
#endif // WITH_EDITOR
}

void UEntityStreamingSubsystem::OnRemoveEntitiesFromScene(TNotNull<IEntityContainerInterface*> InEntityContainer)
{
	UWorld* World = GetWorld();
	const UObject* ContainerObject = InEntityContainer->GetContainerObject();
	ULevel* ContainerLevel = ContainerObject->GetTypedOuter<ULevel>();

	if (World != ContainerLevel->GetWorld())
	{
		return;
	}

#if WITH_EDITOR
	EWorldType::Type WorldType = World->WorldType;
	check(WorldType == EWorldType::PIE || WorldType == EWorldType::Game);
#endif // WITH_EDITOR

	RemoveContainer(ContainerLevel);
}

void UEntityStreamingSubsystem::OnLevelRemovedFromWorld(ULevel* InLevel, UWorld* InWorld)
{
	// A null level means every level of the world is going away: Deinitialize() handles that.
	if (InLevel && InWorld == GetWorld())
	{
		RemoveContainer(InLevel);
	}
}

void UEntityStreamingSubsystem::RemoveContainer(TNotNull<ULevel*> InLevel)
{
	ULevel* Level = InLevel;

	if (!EntityContainersStreamingData.Contains(Level))
	{
		return;
	}

	// The state machine queues and the async loader refer to the cells that are loading, loaded, or being initialized or uninitialized.
	// They have to forget those cells before the container is destroyed.
	if (AutoRTFM::IsClosed())
	{
		// The state machine cannot work in the closed code of a transaction, so do it outside and retry, as OnFlushStreaming() does.
		AutoRTFM::Open([this, Level]()
		{
			UpdateStreamingTask.Wait();

			if (HasCellsInTransit(Level))
			{
				AutoRTFM::OnRetry<AutoRTFM::EOpenBehavior::SameAsClosed>([WeakThis = TWeakObjectPtr<UEntityStreamingSubsystem>(this), WeakLevel = TWeakObjectPtr<ULevel>(Level)]()
				{
					UEntityStreamingSubsystem* This = WeakThis.Get();
					ULevel* RetriedLevel = WeakLevel.Get();
					const UWorld* World = This ? This->GetWorld() : nullptr;
					if (World && RetriedLevel)
					{
						UE_LOGF(LogEntityStreaming, Display, "Removing a level with streaming entity cells in transit is causing Verse to abort and retry.");

						if (World->GetLevels().Contains(RetriedLevel))
						{
							// The level is back: the transaction removes its container when it runs again, or the level keeps streaming.
							This->DiscardCellsInTransit(RetriedLevel);
						}
						else
						{
							// The level left the world for good, and nothing will say so again.
							This->RemoveContainer(RetriedLevel);
						}
					}
				});
				AutoRTFM::CascadingRetryTransaction();
			}
		});

		// Not reached when the transaction is retried: it is aborted on the way back to the closed code.
	}
	else
	{
		// Outside a transaction, or in its open code, where the removal of the level is not rolled back either.
		DiscardCellsInTransit(Level);
	}

	UE::TScopeLock Lock(EntityContainersStreamingDataLock);
	EntityContainersStreamingData.Remove(Level);
}

bool UEntityStreamingSubsystem::HasCellsInTransit(TNotNull<const ULevel*> InLevel) const
{
	const ULevel* Level = InLevel;
	const FContainerInstance* ContainerInstance = EntityContainersStreamingData.Find(Level);

	TArray<FStreamingCellInstance*> CellsInTransit;
	if (ContainerInstance && ContainerInstance->ContainerInterface)
	{
		ContainerInstance->ContainerInterface->GetCellsInTransit(CellsInTransit);
	}

	return !CellsInTransit.IsEmpty();
}

void UEntityStreamingSubsystem::DiscardCellsInTransit(TNotNull<const ULevel*> InLevel)
{
	// The update task keeps using the cells it gathered after it releases the lock.
	UpdateStreamingTask.Wait();

	const ULevel* Level = InLevel;
	const FContainerInstance* ContainerInstance = EntityContainersStreamingData.Find(Level);

	TArray<FStreamingCellInstance*> CellsInTransit;
	if (ContainerInstance && ContainerInstance->ContainerInterface)
	{
		ContainerInstance->ContainerInterface->GetCellsInTransit(CellsInTransit);
	}

	if (!CellsInTransit.IsEmpty() && ensure(StreamingStateInterface))
	{
		StreamingStateInterface->DiscardCells_GameThread(CellsInTransit);
	}
}

void UEntityStreamingSubsystem::WaitForUpdateStreamingTask()
{
	// Waiting has nothing to roll back, and this can be reached from a Verse transaction. A lock taken in a transaction is only released
	// when the transaction ends: a task still running then would block on the container lock, and a later wait for it would never return.
	AutoRTFM::Open([this]()
	{
		UpdateStreamingTask.Wait();
	});
}

TStatId UEntityStreamingSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UEntityStreamingSubsystem, STATGROUP_Tickables);
}

void UEntityStreamingSubsystem::Tick(float InDeltaTime)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UEntityStreamingSubsystem::Tick);

	if (EntityContainersStreamingData.IsEmpty())
	{
		return;
	}

	const UWorld* World = GetWorld();

#if STATS
	SCOPE_CYCLE_COUNTER_STATID(World->IsGameWorld() ? GET_STATID(STAT_ES_TickGameSubsystem) : GET_STATID(STAT_ES_TickEditorSubsystem));
#endif //STATS

	DeltaSeconds = InDeltaTime;

	if (DeltaSeconds > 0.0)
	{
		if (NetMode == NM_Standalone || NetMode == NM_Client)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(GatherStreamingContexts);

			TArray<IEntityStreamingContainerInterface::FStreamContext> LocalStreamContexts = MoveTemp(StreamContexts);
			StreamContexts.Reserve(LocalStreamContexts.Num());

			for (FConstPlayerControllerIterator ControllerIt = GetWorld()->GetPlayerControllerIterator(); ControllerIt; ++ControllerIt)
			{
				if (APlayerController* PlayerActor = ControllerIt->Get())
				{
					FVector Location;
					FRotator Rotation;
					double Radius = 50000;
					PlayerActor->GetActorEyesViewPoint(Location, Rotation);
					check(Radius >= 0);

					IEntityStreamingContainerInterface::FStreamContext* ExistingContext = nullptr;
					if (int32* ExistingIndex = StreamContextSourceMap.Find(PlayerActor))
					{
						ExistingContext = &LocalStreamContexts[*ExistingIndex];
					}

					const int32 StreamContextIndex = StreamContexts.Add(
					{
						.Location = Location,
						.Rotation = Rotation,
						.Velocity = ExistingContext ? ((Location - ExistingContext->Location) / DeltaSeconds) : FVector::ZeroVector,
						.Radius = Radius,
						.bInit = true
					});

					StreamContextSourceMap.Add(PlayerActor, StreamContextIndex);

#if UE_ENABLE_DEBUG_DRAWING
					if (UE::EntityStreaming::Config::DebugDraw)
					{
						const IEntityStreamingContainerInterface::FStreamContext& StreamContext = StreamContexts[StreamContextIndex];
						const FStaticSpatialIndex::FSphere LoadingSphere(StreamContext.Location, StreamContext.Radius);
						DrawDebugSphere(GetWorld(), LoadingSphere.Center, LoadingSphere.Radius, 10, FColor::Silver);
					}
#endif // UE_ENABLE_DEBUG_DRAWING
				}
			}

			// Cleanup invalid player controllers
			for (TMap<TWeakObjectPtr<APlayerController>, int32>::TIterator It(StreamContextSourceMap); It; ++It)
			{
				if (!It->Key.IsValid())
				{
					It.RemoveCurrent();
				}
			}
		}
	}

#if UE_ENABLE_DEBUG_DRAWING
	if (UE::EntityStreaming::Config::DebugDraw)
	{
		UE::TScopeLock Lock(EntityContainersStreamingDataLock);
		for (const TPair<FObjectKey, FContainerInstance>& EntityContainerStreamingDataEntry : EntityContainersStreamingData)
		{
			EntityContainerStreamingDataEntry.Value.ContainerInterface->DebugDraw();
		}
	}
#endif // UE_ENABLE_DEBUG_DRAWING
}

void UEntityStreamingSubsystem::OnUpdateStreamingState()
{
	// The gather task and state machine are AutoRTFM hazards inside a transaction; OnFlushStreaming retries outside it.
	if (AutoRTFM::IsTransactional())
	{
		return;
	}

	if (DeltaSeconds <= 0.0)
	{
		return;
	}

	if (!StreamingStateInterface)
	{
		return;
	}

	// Every game world has this subsystem, and most of them never stream an entity.
	if (EntityContainersStreamingData.IsEmpty())
	{
		return;
	}

	StreamingStateInterface->UpdateStreamingState_GameThread(UpdateStreamingTaskFrame);

	if (UpdateStreamingTask.IsCompleted())
	{
		IEntityStreamingContainerInterface::FUpdateStreamingStateContext Context = 
		{
			.NetMode = NetMode,
			.DeltaSeconds = DeltaSeconds,
			.StreamContexts = GetWorld()->bIsTearingDown ? TArrayView<IEntityStreamingContainerInterface::FStreamContext>() : StreamContexts
		};

		{
			UE::TScopeLock Lock(EntityContainersStreamingDataLock);
			for (const TPair<FObjectKey, FContainerInstance>& EntityContainerStreamingDataEntry : EntityContainersStreamingData)
			{
				EntityContainerStreamingDataEntry.Value.ContainerInterface->UpdateStreaming(Context);
			}
		}

		auto UpdateStreamingWork = [this]()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(GatherIntersectingCells);

			TSet<FStreamingCellInstance*> UnloadedIntersectingSet;
			TSet<FStreamingCellInstance*> InitializedNonIntersectingSet;

			UpdateStreamingTaskFrame++;

			{
				UE::TScopeLock Lock(EntityContainersStreamingDataLock);
				for (const TPair<FObjectKey, FContainerInstance>& EntityContainerStreamingDataEntry : EntityContainersStreamingData)
				{
					// Keep gathering while cells are loaded, so they unload once every source left the container.
					// A streaming filter state that changed is a reason to gather too: the cells it allows are wanted wherever the sources are.
					bool bShouldBeActive = EntityContainerStreamingDataEntry.Value.ContainerInterface->IsActive() || EntityContainerStreamingDataEntry.Value.ContainerInterface->HasStreamedCells()
						|| EntityContainerStreamingDataEntry.Value.ContainerInterface->HasPendingFilterChange();

					if (!bShouldBeActive)
					{
						IEntityStreamingContainerInterface::FSpatialDesc SpatialDesc;
						EntityContainerStreamingDataEntry.Value.ContainerInterface->GetSpatialDesc(SpatialDesc);

						for (const IEntityStreamingContainerInterface::FStreamContext& StreamContext : StreamContexts)
						{
							const FVector LocalLocation = SpatialDesc.LocalToWorld.InverseTransformPosition(StreamContext.Location);
							if (FMath::SphereAABBIntersection(LocalLocation, FMath::Square(StreamContext.Radius), SpatialDesc.LocalBounds))
							{
								bShouldBeActive = true;
								break;
							}
						}
					}

					if (bShouldBeActive)
					{
						TRACE_CPUPROFILER_EVENT_SCOPE(UEntityStreamingSubsystem::OnUpdateStreamingState);
						SCOPE_CYCLE_COUNTER(STAT_ES_UpdateStreamingState);

						EntityContainerStreamingDataEntry.Value.ContainerInterface->GatherIntersectingCells(UpdateStreamingTaskFrame, UnloadedIntersectingSet, InitializedNonIntersectingSet);
					}
				}
			}

			{
				TRACE_CPUPROFILER_EVENT_SCOPE(SortIntersectingCells);

				UnloadedIntersectingSet.Sort(
					[](const FStreamingCellInstance& CellA, const FStreamingCellInstance& CellB)
					{
						return CellA.MinSortingPriority < CellB.MinSortingPriority;
					});
			}

			StreamingStateInterface->UpdateStreamingState_TaskThread(UpdateStreamingTaskFrame, UnloadedIntersectingSet, InitializedNonIntersectingSet);
		};

		if (bIsFlushingStreaming)
		{
			UpdateStreamingWork();
		}
		else
		{
			UpdateStreamingTask = UE::Tasks::Launch(TEXT("UEntityStreamingSubsystem::OnUpdateStreamingState"), MoveTemp(UpdateStreamingWork));
		}
	}
}

void UEntityStreamingSubsystem::OnFlushStreaming()
{
	// The OnRetry flush below bypasses UWorld::FlushLevelStreaming's nesting guard; a nested flush should not happen, and if it does, the outer flush finishes the work.
	if (!ensure(!bIsFlushingStreaming))
	{
		return;
	}

	// Streaming cannot progress inside a transaction, so flush outside it and retry, as FlushLoading does for pending loads.
	if (AutoRTFM::IsTransactional())
	{
		AutoRTFM::Open([this]()
		{
			if (StreamingStateInterface.IsValid() && (!UpdateStreamingTask.IsCompleted() || HasPendingStreamingWork()))
			{
				AutoRTFM::OnRetry<AutoRTFM::EOpenBehavior::SameAsClosed>([WeakThis = TWeakObjectPtr<UEntityStreamingSubsystem>(this)]()
				{
					if (UEntityStreamingSubsystem* This = WeakThis.Get())
					{
						UE_LOGF(LogEntityStreaming, Display, "A blocking entity streaming flush is causing Verse to abort and retry.");
						This->OnFlushStreaming();
						UE_LOGF(LogEntityStreaming, Display, "Entity streaming flush has completed after Verse aborted, and we are now retrying.");
					}
				});
				AutoRTFM::CascadingRetryTransaction();
			}
		});
		return;
	}

	if (StreamingStateInterface.IsValid())
	{
		// Every game world has this subsystem, and most of them never stream an entity.
		// Verse can flush streaming from inside a transaction, and streaming work is not safe there.
		if (EntityContainersStreamingData.IsEmpty())
		{
			return;
		}

		TRACE_CPUPROFILER_EVENT_SCOPE(UEntityStreamingSubsystem::OnFlushStreaming);

		TGuardValue<double> GuardDeltaSeconds(DeltaSeconds, MAX_dbl);
		TGuardValue<bool> GuardIsFlushingStreaming(bIsFlushingStreaming, true);

		StreamingStateInterface->SetIsFlushingStreaming_GameThread(true);

		bool bWorkToDo = true;
		do
		{
			Tick(MAX_flt);
			OnUpdateStreamingState();
			UpdateStreamingTask.Wait();
			FlushAsyncLoading();

			bWorkToDo = HasPendingStreamingWork();
		}
		while (bWorkToDo);

		StreamingStateInterface->SetIsFlushingStreaming_GameThread(false);
	}
}

bool UEntityStreamingSubsystem::HasPendingStreamingWork()
{
	UE::TScopeLock Lock(EntityContainersStreamingDataLock);
	for (const TPair<FObjectKey, FContainerInstance>& EntityContainerStreamingDataEntry : EntityContainersStreamingData)
	{
		if (EntityContainerStreamingDataEntry.Value.ContainerInterface->IsActive())
		{
			return true;
		}
	}
	return false;
}

void UEntityStreamingSubsystem::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);

	UEntityStreamingSubsystem* EntityStreamingSubsystem = CastChecked<UEntityStreamingSubsystem>(InThis);

	UE::TScopeLock Lock(EntityStreamingSubsystem->EntityContainersStreamingDataLock);
	for (TPair<FObjectKey, FContainerInstance>& EntityContainerStreamingDataEntry : EntityStreamingSubsystem->EntityContainersStreamingData)
	{
		EntityContainerStreamingDataEntry.Value.ContainerInterface->AddReferencedObjects(Collector);
		EntityContainerStreamingDataEntry.Value.CellInterface->AddReferencedObjects(Collector);
	}
}

#if WITH_EDITOR
UEntityStreamingSubsystem::FContainerInstance UEntityStreamingSubsystem::GenerateStreaming(EStreamingGenerationType InType, ULevel* InLevel)
{
	FProcDumpHText ProcDumpNodeGraph(TEXT("NodeGraph"));
	FProcLHGrid ProcLHGrid;
	FProcSplitFilters ProcSplitFilters;
	FProcMergeAssets ProcMergeAssets;
	FProcDumpHText ProcDumpdNodeGraphOptimized(TEXT("NodeGraphOptimized"));

	//@todo_es: the compiler should work on a single entity container, not a world/level
	FGraphCompiler::FParams CompilerParams = 
	{
		.Type = InType,
		.Processors = 
		{
			&ProcDumpNodeGraph,
			&ProcLHGrid,
			&ProcSplitFilters,
			&ProcMergeAssets,
			&ProcDumpdNodeGraphOptimized
		},
	};

	UWorld* World = InLevel->GetTypedOuter<UWorld>();

	if (InType == EStreamingGenerationType::PlayInEditor)
	{
		const FString EditorWorldName = UWorld::RemovePIEPrefix(World->GetName());
		for (const TWeakObjectPtr<UEntityStreamingSubsystem>& EditorInstance : EditorInstances)
		{
			if (const UEntityStreamingSubsystem* EditorSubsystem = EditorInstance.Get())
			{
				if (EditorSubsystem->GetWorld()->GetName() == EditorWorldName)
				{
					World = EditorSubsystem->GetWorld();
					break;
				}
			}
		}
	}

	FTopLevelAssetPath WorldAssetPath(World);
	FGraphCompiler GraphCompiler(WorldAssetPath, CompilerParams);

	if (GraphCompiler.Compile())
	{
		FContainerInstance ContainerInstance;
		ContainerInstance.CellInterface = MakeUnique<FEntityStreamingCellEntity>(InLevel);

		UEntityStreamingAssetUserData* EntityStreamingAssetUserData = ContainerInstance.CellInterface->Link(GraphCompiler.GetCompiledGraphTree(), InType);

		ContainerInstance.ContainerInterface = MakeUnique<FEntityStreamingContainerSpatialIndex>(EntityStreamingAssetUserData);

		if (InType == EStreamingGenerationType::PlayInEditor || InType == EStreamingGenerationType::EditorGame)
		{
			ContainerInstance.ContainerInterface->InitStreaming(InType);
		}

		return MoveTemp(ContainerInstance);
	}

	return FContainerInstance();
}

FWorldCookPackageSplitter::ISubSplitter* UEntityStreamingSubsystem::MakeCookPackageSplitter()
{
	UE::TScopeLock Lock(EntityContainersStreamingDataLock);
	if (FContainerInstance* StreamingInterface = EntityContainersStreamingData.Find(GetWorld()->PersistentLevel))
	{
		return StreamingInterface->CellInterface->MakeCookPackageSplitter();
	}
	return nullptr;
}

void UEntityStreamingSubsystem::ReleaseCookPackageSplitter(FWorldCookPackageSplitter::ISubSplitter* CookPackageSplitter)
{
	UE::TScopeLock Lock(EntityContainersStreamingDataLock);
	if (FContainerInstance* StreamingInterface = EntityContainersStreamingData.Find(GetWorld()->PersistentLevel))
	{
		StreamingInterface->CellInterface->ReleaseCookPackageSplitter(CookPackageSplitter);
	}
}
#endif // WITH_EDITOR
