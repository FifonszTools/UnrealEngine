// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "InstancedActorsManager.h"
#include "InstancedActorsData.h"
#include "InstancedActorsDebug.h"
#include "InstancedActorsComponent.h"
#include "InstancedActorsCustomVersion.h"
#include "InstancedActorsIteration.h"
#include "InstancedActorsModifierVolumeComponent.h"
#include "InstancedActorsSettingsTypes.h"
#include "InstancedActorsSettings.h"
#include "InstancedActorsSubsystem.h"
#include "InstancedActorsRepresentationActorManagement.h"
#include "ActorPartition/ActorPartitionSubsystem.h"
#include "Algo/NoneOf.h"
#include "Algo/Sort.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMesh.h"
#include "EngineUtils.h"
#include "HAL/PlatformTime.h"
#include "JsonDomBuilder.h"
#include "MassActorSubsystem.h"
#include "MassCommonFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/ObserverManager.h"
#include "MassEntitySubsystem.h"
#include "Mass/EntityView.h"
#include "Mass/ExecutionContext.h"
#include "MassRepresentationFragments.h"
#include "MassRepresentationSubsystem.h"
#include "MassSpawnerSubsystem.h"
#include "Math/NumericLimits.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/UObjectGlobals.h"

#include <atomic>

#if WITH_EDITOR
#include "UObject/ObjectSaveContext.h"
#endif

#include "Net/Iris/ReplicationSystem/ReplicationSystemUtil.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(InstancedActorsManager)

DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("Detailed Instance Count"), STAT_DetailedInstanceCount, STATGROUP_InstancedActorsRendering);
DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("Medium Instance Count"), STAT_MediumInstanceCount, STATGROUP_InstancedActorsRendering);
DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("Low Instance Count"), STAT_LowLODInstanceCount, STATGROUP_InstancedActorsRendering);
DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("Off Instance Count"), STAT_OffInstanceCount, STATGROUP_InstancedActorsRendering);

namespace UE::InstancedActors
{
	namespace CVars
	{
		bool bEnableExperimentalInstanceInjection = false;
		FAutoConsoleVariableRef CVarEnableExperimentalInstanceInjection(
			TEXT("IA.EnableExperimentalInstanceInjection"),
			bEnableExperimentalInstanceInjection,
			TEXT("Enable experimental server authored instance injection with replication, without persistence"),
			ECVF_Cheat);

		bool bDeferSpawnEntities = true;
		FAutoConsoleVariableRef CVarDeferSpawnEntities(
			TEXT("IA.DeferSpawnEntities"),
			bDeferSpawnEntities,
			TEXT("When enabled, Instanced Actor Managers will defer their entity spawning from BeginPlay to UInstancedActorsSubsystem::Tick.")
			TEXT("This can allow modifier volumes to pre-registered with IAMs for cheaper pre-spawn modification. Also allows for amortized ")
			TEXT("entity spawning with IA.DeferSpawnEntities.MaxTimePerTick"),
			ECVF_Default);

		bool bEnablePersistence = true;
		FAutoConsoleVariableRef CVarEnablePersistence(
			TEXT("IA.EnablePersistence"),
			bEnablePersistence,
			TEXT("When enabled, Instanced Actor destroyed state will persist in the saved game"),
			ECVF_Default);

		bool bInstanceCollisionsOnClient = true;
		FAutoConsoleVariableRef CVarCollisionsOnClient(
			TEXT("IA.InstanceCollisionsOnClient"),
			bInstanceCollisionsOnClient,
			TEXT("When enabled, Instanced Actor Manager ISMC's will be created with collision enabled on clients"),
			ECVF_Default);

		bool bInstanceCollisionsOnServer = true;
		FAutoConsoleVariableRef CVarInstanceCollisionsOnServer(
			TEXT("IA.InstanceCollisionsOnServer"),
			bInstanceCollisionsOnServer,
			TEXT("When enabled, Instanced Actor Manager ISMC's will be created with collision enabled on server"),
			ECVF_Default);

		int32 WorldPositionOffsetDisableDistance = 0;
		FAutoConsoleVariableRef CVarWorldPositionOffsetDisableDistance(
			TEXT("IA.WorldPositionOffsetDisableDistance"),
			WorldPositionOffsetDisableDistance,
			TEXT("WorldPositionOffsetDisableDistance which is set on the ISM components"),
			ECVF_Default);

		float WorldPositionOffsetDisableDistanceScale = 1.0;
		FAutoConsoleVariableRef CVarWorldPositionOffsetDisableDistanceScale(
			TEXT("IA.WorldPositionOffsetDisableDistanceScale"),
			WorldPositionOffsetDisableDistanceScale,
			TEXT("Scale the value of WorldPositionOffsetDisableDistance which is coming from IA.WorldPositionOffsetDisableDistance or set on the FInstancedActorsSettings"),
			ECVF_Default);

		bool bOverrideCastFarShadow = false;
		FAutoConsoleVariableRef CVarOverrideCastFarShadow(
			TEXT("IA.OverrideCastFarShadow"),
			bOverrideCastFarShadow,
			TEXT("Option to override 'Cast Far Shadow' flag to match Distance Field Shadows coverage."),
			ECVF_Default);

		bool bInstantHydrationViaPhysicsQueriesEnabled = true;
		FAutoConsoleVariableRef CVarInstantHydrationViaPhysicsQueriesEnabled(
			TEXT("IA.InstantHydrationViaPhysicsQueriesEnabled"),
			bInstantHydrationViaPhysicsQueriesEnabled,
			TEXT("Whether Instanced Actors react to engine physics queries like LWI does"),
			ECVF_Default);
	} // namespace CVars

#if !UE_BUILD_SHIPPING
	namespace Cmds
	{
		void CompactInstances(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
		{
			for (TActorIterator<AInstancedActorsManager> MangerIt(World); MangerIt; ++MangerIt)
			{
				AInstancedActorsManager* Manager = *MangerIt;
				check(Manager);

				Manager->CompactInstances(Ar);
			}
		}

		static FAutoConsoleCommand CompactInstancesCommand(
			TEXT("IA.CompactInstances"),
			TEXT("Removing instances from their managers simply invalidates their transforms, which ")
			TEXT("requires additional runtime cost to skip these invalidated instances during spawning. ")
			TEXT("This function fully removes these instances, compacting the instance lists and removing the ")
			TEXT("additional runtime cost. This does however result in reordering of instances, invalidating ")
			TEXT("any held FInstancedActorsInstanceHandle's"),
			FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(CompactInstances));
	}  // namespace Cmds
#endif // !UE_BUILD_SHIPPING

	template <>
	bool PassesBoundsTest<FSphere>(const FSphere& QueryBounds, EBoundsTestType BoundsTestType, const FInstancedActorsInstanceHandle& InstanceHandle, const FTransform& InstanceTransform)
	{
		switch (BoundsTestType)
		{
		case EBoundsTestType::Intersect:
			{
				// Cheap test first
				if (QueryBounds.IsInside(InstanceTransform.GetLocation()))
				{
					return true;
				}
				
				const FBox& InstancedActorBounds = InstanceHandle.GetInstanceActorData()->GetCachedLocalBounds();
				const FSphere TransformedSphere = QueryBounds.TransformBy(InstanceTransform.Inverse());
				return FMath::SphereAABBIntersection(TransformedSphere, InstancedActorBounds);
			}
		case EBoundsTestType::Enclosed:
			{
				// Cheap test first
				if (!QueryBounds.IsInside(InstanceTransform.GetLocation()))
				{
					return false;
				}
				
				const FBox& InstancedActorBounds = InstanceHandle.GetInstanceActorData()->GetCachedLocalBounds();
				const FSphere TransformedSphere = QueryBounds.TransformBy(InstanceTransform.Inverse());
				return QueryBounds.IsInside(InstancedActorBounds.Min) && QueryBounds.IsInside(InstancedActorBounds.Max);
			}
		default:
			ensureMsgf(false, TEXT("Unexpected BoundsTestType: %i"), (int)BoundsTestType);
			break;
		}

		return false;
	}

	template <>
	bool PassesBoundsTest<FBox>(const FBox& QueryBounds, EBoundsTestType BoundsTestType, const FInstancedActorsInstanceHandle& InstanceHandle, const FTransform& InstanceTransform)
	{
		switch (BoundsTestType)
		{
		case EBoundsTestType::Intersect:
			{
				// Cheap test first
				if (QueryBounds.IsInside(InstanceTransform.GetLocation()))
				{
					return true;
				}
				
				const FBox InstancedActorBounds = InstanceHandle.GetInstanceActorData()->GetCachedLocalBounds().TransformBy(InstanceTransform);
				return QueryBounds.Intersect(InstancedActorBounds);
			}
		case EBoundsTestType::Enclosed:
			{
				// Cheap test first
				if (!QueryBounds.IsInside(InstanceTransform.GetLocation()))
				{
					return false;
				}
				
				const FBox InstancedActorBounds = InstanceHandle.GetInstanceActorData()->GetCachedLocalBounds().TransformBy(InstanceTransform);
				return QueryBounds.IsInside(InstancedActorBounds);
			}
		default:
			ensureMsgf(false, TEXT("Unexpected BoundsTestType: %i"), (int)BoundsTestType);
			break;
		}
		
		return false;
	}

} // namespace InstancedActors

//-----------------------------------------------------------------------------
// AInstancedActorsManager
//-----------------------------------------------------------------------------
AInstancedActorsManager::AInstancedActorsManager()
{
	InstancedActorsDataClass = UInstancedActorsData::StaticClass();
	bReplicateUsingRegisteredSubObjectList = true;
	bReplicates = true;
	SetNetDormancy(DORM_DormantAll);
	// @todo need default implementation of GUID and set it here via SetSavedActorGUID
}

void AInstancedActorsManager::OnReplicationStartedForIris(const FOnReplicationStartedParams& Params)
{
	Super::OnReplicationStartedForIris(Params);

	// This actor is configured to use spatial prioritization in Iris. If it's too far from
	// a player's position it will replicate to their client less frequently. This becomes a 
	// problem when destroying instanced actors because the client needs to receive both
	// the actor destruction notification and instanced actor destruction notification
	// at the same time. If the aren't received at the same time then the instanced actor's
	// mesh may still be visible for a period of time after destroying the actor.
	//
	// Fixing the priority to 1.0 means that it will always have the maximum priority and
	// replicated at the maximum configured frequency.
	UE::Net::FReplicationSystemUtil::SetStaticPriority(this, 1.0f);
}

void AInstancedActorsManager::BeginPlay()
{
	if (ActivationState == EInstanceActivationState::Stopped)
	{
		ActivationState = EInstanceActivationState::NotRequested;
	}

	UWorld* World = GetWorld();
	check(World);

	Super::BeginPlay();

	if (IsActorBeingDestroyed() || ActivationState == EInstanceActivationState::Stopped)
	{
		return;
	}

#if WITH_EDITORONLY_DATA
	if (bIsEditorOnlyActor && World && World->IsPlayInEditor())
	{
		Destroy();
		return;
	}
#endif

	TRACE_CPUPROFILER_EVENT_SCOPE(AInstancedActorsManager::BeginPlay);

	UE_LOGF(LogInstancedActors, Verbose, "%ls (%d instances) BeginPlay", *GetPathName(), GetNumValidInstances());
	UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!ensure(EntitySubsystem))
	{
		UE_LOGF(LogInstancedActors, Error, "%ls BeginPlay fail due to missing UMassEntitySubsystem", *GetPathName());
		return;
	}
	MassEntityManager = EntitySubsystem->GetMutableEntityManager().AsShared();

	// Mass availability gates registration attempts, not the recording of registration intent
	checkf(ManagerHandle.IsValid() == false, TEXT("We don't expect IAMs to be registered before their BeginPlay."));

	// Initial bounds for consumers while waiting, refreshed at registration after preparation
	InstanceBounds = CalculateLocalInstanceBounds().TransformBy(GetActorTransform());

	if (ActivationState == EInstanceActivationState::NotRequested && ShouldAutomaticallyRegister())
	{
		ActivationState = EInstanceActivationState::Requested;
	}
	TryRegisterWithSubsystem();
}

bool AInstancedActorsManager::CanCreateInjectedInstanceData() const
{
	const bool bIsSourceReady = HasActorBegunPlay() && bHasSetupLoadedInstances;
	const bool bIsEndingPlay = IsActorBeingDestroyed() || ActivationState == EInstanceActivationState::Stopped;
	return HasAuthority() && bIsSourceReady && !bIsEndingPlay && !bIsIteratingInstanceData;
}

bool AInstancedActorsManager::OwnsInjectedInstanceData(const UInstancedActorsData& InstanceData) const
{
	return IsValid(&InstanceData) && InstanceData.IsInjectedInstanceData() && InstanceData.GetOuter() == this && PerActorClassInstanceData.Contains(&InstanceData);
}

bool AInstancedActorsManager::HasReadyInjectedInstanceTemplate(const UInstancedActorsData& InstanceData, const UMassSpawnerSubsystem& Spawner) const
{
	return InstanceData.ExemplarActorData.IsValid() && InstanceData.EntityTemplateID.IsValid()
		&& Spawner.GetMassEntityTemplate(InstanceData.EntityTemplateID) != nullptr;
}

bool AInstancedActorsManager::CanExecuteInjectedInstanceWork(const UInstancedActorsData& InstanceData) const
{
	const bool bIsManagerActive = HasActorBegunPlay() && bHasSetupLoadedInstances && !IsActorBeingDestroyed() && ActivationState == EInstanceActivationState::Started;
	const bool bHasActiveRegistration = ManagerHandle.IsValid() && IsValid(InstancedActorSubsystem) && InstancedActorSubsystem->IsInitialized();
	if (!bIsManagerActive || !bHasActiveRegistration || !MassEntityManager.IsValid() || bIsIteratingInstanceData)
	{
		return false;
	}

	return !MassEntityManager->RequiresDeferredCommands() && !MassEntityManager->GetObserverManager().IsLocked() && OwnsInjectedInstanceData(InstanceData);
}

FBox AInstancedActorsManager::GetManagerCellBoundsInWorldSpace() const
{
	const FTransform& ManagerTransform = GetActorTransform();
	if (!ManagerCellBounds.IsValid || !ManagerToCellTransform.IsValid() || !ManagerTransform.IsValid()
		|| ManagerToCellTransform.GetScale3D().GetAbsMin() <= UE_SMALL_NUMBER
		|| ManagerTransform.GetScale3D().GetAbsMin() <= UE_SMALL_NUMBER)
	{
		return FBox(ForceInit);
	}

	return ManagerCellBounds.TransformBy(ManagerToCellTransform.ToInverseMatrixWithScale() * ManagerTransform.ToMatrixWithScale());
}

bool AInstancedActorsManager::IsInsideManagerCell(const FVector& ManagerLocalPosition) const
{
	const FVector CellPosition = ManagerToCellTransform.TransformPosition(ManagerLocalPosition);

	// The upper boundary belongs to the next cell
	return ManagerCellBounds.IsValid
		&& CellPosition.X >= ManagerCellBounds.Min.X && CellPosition.X < ManagerCellBounds.Max.X
		&& CellPosition.Y >= ManagerCellBounds.Min.Y && CellPosition.Y < ManagerCellBounds.Max.Y
		&& CellPosition.Z >= ManagerCellBounds.Min.Z && CellPosition.Z < ManagerCellBounds.Max.Z;
}

FInstancedActorsInstanceHandle AInstancedActorsManager::InjectActorInstance(TSubclassOf<AActor> SourceActorClass, FTransform InstanceTransform, bool bWorldSpace, const FInstancedActorsTagSet& AdditionalInstanceTags)
{
	return InjectActorInstanceRange(SourceActorClass, MakeArrayView(&InstanceTransform, 1), bWorldSpace, AdditionalInstanceTags);
}

TArray<FInstancedActorsInstanceHandle> AInstancedActorsManager::InjectActorInstances(TSubclassOf<AActor> SourceActorClass, TConstArrayView<FTransform> InstanceTransforms, bool bWorldSpace, const FInstancedActorsTagSet& AdditionalInstanceTags)
{
	TArray<FInstancedActorsInstanceHandle> InstanceHandles;
	InstanceHandles.SetNum(InstanceTransforms.Num());
	const FInstancedActorsInstanceHandle FirstInstance = InjectActorInstanceRange(SourceActorClass, InstanceTransforms, bWorldSpace, AdditionalInstanceTags);
	if (FirstInstance.IsValid())
	{
		UInstancedActorsData& InstanceData = FirstInstance.GetInstanceActorDataChecked();
		for (int32 Index = 0; Index < InstanceHandles.Num(); ++Index)
		{
			InstanceHandles[Index] = FInstancedActorsInstanceHandle(InstanceData, FInstancedActorsInstanceIndex(FirstInstance.GetIndex() + Index));
		}
	}
	return InstanceHandles;
}

FInstancedActorsInstanceHandle AInstancedActorsManager::InjectActorInstanceRange(TSubclassOf<AActor> SourceActorClass, TConstArrayView<FTransform> InstanceTransforms, bool bWorldSpace, const FInstancedActorsTagSet& AdditionalInstanceTags)
{
	check(IsInGameThread());
	if (!UE::InstancedActors::CVars::bEnableExperimentalInstanceInjection)
	{
		return FInstancedActorsInstanceHandle();
	}
	if (!CanCreateInjectedInstanceData() || ActivationState == EInstanceActivationState::Initializing)
	{
		const double Now = FPlatformTime::Seconds();
		if (Now >= NextInjectionRejectionLogTime)
		{
			NextInjectionRejectionLogTime = Now + 5.0;
			UE_LOGF(LogInstancedActors, Warning, "%ls rejected injection of %d instances of %ls: manager cannot accept requests (authority=%d, begunPlay=%d, loadedData=%d, endingPlay=%d, iterating=%d, initializing=%d)",
				*GetPathName(), InstanceTransforms.Num(), *GetNameSafe(SourceActorClass.Get()), HasAuthority(), HasActorBegunPlay(), bHasSetupLoadedInstances,
				IsActorBeingDestroyed() || ActivationState == EInstanceActivationState::Stopped, bIsIteratingInstanceData, ActivationState == EInstanceActivationState::Initializing);
		}
		return FInstancedActorsInstanceHandle();
	}
	const bool bIsUsableSourceClass = IsValid(SourceActorClass.Get()) && !SourceActorClass->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists);
	if (!GetWorld()->IsGameWorld() || !bIsUsableSourceClass)
	{
		return FInstancedActorsInstanceHandle();
	}
	constexpr int32 MaxInjectedInstances = int32(FInstancedActorsInstanceIndex::INSTANCED_INDEX_MAX) + 1;
	if (InstanceTransforms.IsEmpty() || InstanceTransforms.Num() > MaxInjectedInstances)
	{
		// One source cannot index more records than this, so the batch can never be accepted
		if (!InstanceTransforms.IsEmpty())
		{
			UE_LOGF(LogInstancedActors, Warning, "%ls rejected injection of %d instances of %ls: one source holds at most %d records", *GetPathName(), InstanceTransforms.Num(), *GetNameSafe(SourceActorClass.Get()), MaxInjectedInstances);
		}
		return FInstancedActorsInstanceHandle();
	}
	const FTransform ManagerTransform = GetActorTransform();
	if (bWorldSpace && (!ManagerTransform.IsValid() || ManagerTransform.GetScale3D().GetAbsMin() <= UE_SMALL_NUMBER))
	{
		return FInstancedActorsInstanceHandle();
	}
	if (!ManagerCellBounds.IsValid)
	{
		UE_LOGF(LogInstancedActors, Warning, "%ls has no saved manager cell bounds", *GetPathName());
		return FInstancedActorsInstanceHandle();
	}

	// Own the input before construction can change the caller's storage
	TArray<FTransform> LocalTransforms;
	LocalTransforms.Append(InstanceTransforms.GetData(), InstanceTransforms.Num());
	for (int32 Index = 0; Index < LocalTransforms.Num(); ++Index)
	{
		FTransform& InstanceTransform = LocalTransforms[Index];
		if (!InstanceTransform.IsValid() || !UE::InstancedActors::Utils::IsValidInstanceTransform(InstanceTransform))
		{
			return FInstancedActorsInstanceHandle();
		}
		if (bWorldSpace)
		{
			InstanceTransform = InstanceTransform.GetRelativeTransform(ManagerTransform);
			if (!InstanceTransform.IsValid() || !UE::InstancedActors::Utils::IsValidInstanceTransform(InstanceTransform))
			{
				return FInstancedActorsInstanceHandle();
			}
		}
		if (!IsInsideManagerCell(InstanceTransform.GetLocation()))
		{
			UE_LOGF(LogInstancedActors, Warning, "%ls rejected injection of %ls: input %d at manager local position %ls is outside its saved ownership cell",
				*GetPathName(), *GetNameSafe(SourceActorClass.Get()), Index, *InstanceTransform.GetLocation().ToString());
			return FInstancedActorsInstanceHandle();
		}
	}
	UInstancedActorsData* InstanceData = GetOrCreateInjectedInstanceData(SourceActorClass, AdditionalInstanceTags);
	if (!InstanceData)
	{
		return FInstancedActorsInstanceHandle();
	}
	const TWeakObjectPtr<UInstancedActorsData> WeakInstanceData = InstanceData;
	FlushNetDormancy();
	InstanceData = WeakInstanceData.Get();
	if (!InstanceData || !CanCreateInjectedInstanceData() || ActivationState == EInstanceActivationState::Initializing || !OwnsInjectedInstanceData(*InstanceData))
	{
		return FInstancedActorsInstanceHandle();
	}
	const FInstancedActorsInstanceIndex InstanceIndex = InstanceData->AppendInjectedLocalTransforms(MoveTemp(LocalTransforms));
	if (!InstanceIndex.IsValid() || !RequestSpawnPendingInjectedInstances(*InstanceData))
	{
		return FInstancedActorsInstanceHandle();
	}
	return FInstancedActorsInstanceHandle(*InstanceData, InstanceIndex);
}

bool AInstancedActorsManager::RequestSpawnPendingInjectedInstances(UInstancedActorsData& InstanceData)
{
	check(IsInGameThread());
	const bool bCanRequest = HasAuthority() && !IsActorBeingDestroyed() && ActivationState != EInstanceActivationState::Stopped;
	if (!bCanRequest || !OwnsInjectedInstanceData(InstanceData))
	{
		return false;
	}

	const int32 RequestedEnd = InstanceData.InjectedLocalTransforms.Num();
	if (RequestedEnd > InstanceData.NumInstances)
	{
		PendingInjectedInstanceSpawns.FindOrAdd(&InstanceData) = RequestedEnd;
		if (IsValid(InstancedActorSubsystem))
		{
			InstancedActorSubsystem->RequestDeferredInjectedInstanceWork(*this);
		}
	}
	return true;
}

bool AInstancedActorsManager::RequestMaterializeReplicatedInjectedInstanceData(UInstancedActorsData& InstanceData)
{
	check(IsInGameThread());
	const bool bCanRequest = !HasAuthority() && !InstanceData.bDetachedFromReplication && !IsActorBeingDestroyed() && ActivationState != EInstanceActivationState::Stopped;
	const bool bIsInjectedDataForThisManager = IsValid(&InstanceData) && InstanceData.IsInjectedInstanceData() && InstanceData.GetOuter() == this;
	if (!bCanRequest || !bIsInjectedDataForThisManager)
	{
		return false;
	}
	const FInstancedActorsInjectedSource& Source = InstanceData.GetInjectedSource();
	if (!Source.SourceActorClass || Source.InstanceDataSlot < 0 || Source.InstanceDataSlot > MAX_uint16)
	{
		return false;
	}
	if (PerActorClassInstanceData.IsValidIndex(Source.InstanceDataSlot) && PerActorClassInstanceData[Source.InstanceDataSlot] && PerActorClassInstanceData[Source.InstanceDataSlot] != &InstanceData)
	{
		UE_LOGF(LogInstancedActors, Warning, "%ls rejected replicated IAD %ls at slot %d, already occupied by %ls",
			*GetPathName(), *InstanceData.GetPathName(), Source.InstanceDataSlot, *GetPathNameSafe(PerActorClassInstanceData[Source.InstanceDataSlot].Get()));
		return false;
	}
	if (const TObjectPtr<UInstancedActorsData>* Pending = PendingReplicatedInjectedInstanceDataBySlot.Find(Source.InstanceDataSlot); Pending && Pending->Get() != &InstanceData)
	{
		UE_LOGF(LogInstancedActors, Warning, "%ls rejected replicated IAD %ls at slot %d, already requested by %ls",
			*GetPathName(), *InstanceData.GetPathName(), Source.InstanceDataSlot, *GetPathNameSafe(Pending->Get()));
		return false;
	}
	// Use the server slot so actor handles resolve to the same IAD on both peers
	PendingReplicatedInjectedInstanceDataBySlot.FindOrAdd(Source.InstanceDataSlot) = &InstanceData;
	if (IsValid(InstancedActorSubsystem))
	{
		InstancedActorSubsystem->RequestDeferredInjectedInstanceWork(*this);
	}
	return true;
}

void AInstancedActorsManager::CancelMaterializeReplicatedInjectedInstanceData(UInstancedActorsData& InstanceData)
{
	check(IsInGameThread());
	const int32 Slot = InstanceData.GetInjectedSource().InstanceDataSlot;
	if (const TObjectPtr<UInstancedActorsData>* Pending = PendingReplicatedInjectedInstanceDataBySlot.Find(Slot); Pending && Pending->Get() == &InstanceData)
	{
		PendingReplicatedInjectedInstanceDataBySlot.Remove(Slot);
	}
}

void AInstancedActorsManager::UnregisterReplicatedInjectedInstanceData(UInstancedActorsData& InstanceData)
{
	CancelMaterializeReplicatedInjectedInstanceData(InstanceData);
	const int32 Slot = InstanceData.GetInjectedSource().InstanceDataSlot;
	if (PerActorClassInstanceData.IsValidIndex(Slot) && PerActorClassInstanceData[Slot] == &InstanceData)
	{
		PerActorClassInstanceData[Slot] = nullptr;
		for (auto It = ISMComponentToInstanceDataMap.CreateIterator(); It; ++It)
		{
			if (It.Value() == Slot)
			{
				It.RemoveCurrent();
			}
		}

		// Shrink the indexed bounds to the remaining sources
		// With none left the invalid box is indexed at the origin cell, where registration already puts empty managers,
		// so this manager stays a grid candidate there
		const FBox PreviousBounds = InstanceBounds;
		InstanceBounds = CalculateLocalInstanceBounds().TransformBy(GetActorTransform());
		if (ManagerHandle.IsValid() && IsValid(InstancedActorSubsystem))
		{
			InstancedActorSubsystem->UpdateManagerSpatialIndex(*this, PreviousBounds);
		}
	}
}

void AInstancedActorsManager::MaterializePendingReplicatedInjectedInstanceData()
{
	const bool bCanProcessRequests = !HasAuthority() && bHasSetupLoadedInstances && ActivationState == EInstanceActivationState::Started && !IsActorBeingDestroyed();
	const bool bCanRunMassCallbacks = MassEntityManager.IsValid() && !MassEntityManager->RequiresDeferredCommands() && !MassEntityManager->GetObserverManager().IsLocked();
	if (!bCanProcessRequests || !bCanRunMassCallbacks || bIsIteratingInstanceData)
	{
		return;
	}

	// Callbacks can add or cancel requests, iterate a copy of the slot keys
	TArray<int32> Slots;
	PendingReplicatedInjectedInstanceDataBySlot.GetKeys(Slots);
	Slots.Sort();
	for (int32 Slot : Slots)
	{
		if (ActivationState != EInstanceActivationState::Started || MassEntityManager->RequiresDeferredCommands() || MassEntityManager->GetObserverManager().IsLocked())
		{
			break;
		}
		const TObjectPtr<UInstancedActorsData>* Pending = PendingReplicatedInjectedInstanceDataBySlot.Find(Slot);
		if (!Pending)
		{
			continue;
		}
		UInstancedActorsData* InstanceData = Pending->Get();
		if (!IsValid(InstanceData))
		{
			PendingReplicatedInjectedInstanceDataBySlot.Remove(Slot);
			continue;
		}
		if (PerActorClassInstanceData.IsValidIndex(Slot) && PerActorClassInstanceData[Slot] && PerActorClassInstanceData[Slot] != InstanceData)
		{
			UE_LOGF(LogInstancedActors, Warning, "%ls discarded pending replicated IAD %ls at slot %d, already occupied by %ls",
				*GetPathName(), *InstanceData->GetPathName(), Slot, *GetPathNameSafe(PerActorClassInstanceData[Slot].Get()));
			PendingReplicatedInjectedInstanceDataBySlot.Remove(Slot);
			continue;
		}
		// Keep server slots stable even when other injected sources are absent
		if (!PerActorClassInstanceData.IsValidIndex(Slot))
		{
			PerActorClassInstanceData.SetNum(Slot + 1);
		}
		PerActorClassInstanceData[Slot] = InstanceData;
		// Reconciliation can destroy entities, use the same callback boundary as spawning
		ActivationState = EInstanceActivationState::Initializing;
		InstanceData->ImportReplicatedInjectedTransforms();
		if (ActivationState == EInstanceActivationState::Initializing)
		{
			ActivationState = bHasSpawnedEntities ? EInstanceActivationState::Started : EInstanceActivationState::Requested;
		}
		if (!IsValid(InstanceData) || InstanceData->bReplicatedInjectedTransformsNeedImport)
		{
			continue;
		}
		auto IsCurrentRequest = [this, Slot, InstanceData]()
		{
			const TObjectPtr<UInstancedActorsData>* Current = PendingReplicatedInjectedInstanceDataBySlot.Find(Slot);
			return Current && *Current == InstanceData;
		};
		const bool bHasPendingInstances = InstanceData->NumInstances < InstanceData->InjectedLocalTransforms.Num() || InstanceData->PendingReplicatedInjectedSpawns.Contains(true);
		if (bHasPendingInstances && IsCurrentRequest() && InitializeInjectedInstanceData(*InstanceData))
		{
			// Initialization callbacks can replace the request or receive newer state
			if (IsCurrentRequest())
			{
				if (InstanceData->bReplicatedInjectedTransformsNeedImport)
				{
					continue;
				}
				SpawnPendingInjectedInstances(*InstanceData, InstanceData->InjectedLocalTransforms.Num() - InstanceData->NumInstances);
			}
		}
		// Callbacks may receive more records, remove the request only after those are consumed too
		if (IsValid(InstanceData) && IsCurrentRequest() && InstanceData->NumInstances == InstanceData->InjectedLocalTransforms.Num() && InstanceData->AreAllReplicatedInjectedTransformsImported())
		{
			PendingReplicatedInjectedInstanceDataBySlot.Remove(Slot);
		}
	}
}

void AInstancedActorsManager::ExecutePendingInjectedInstanceWork(UInstancedActorsSubsystem& Subsystem)
{
	check(IsInGameThread());
	if (ActivationState != EInstanceActivationState::Started || InstancedActorSubsystem != &Subsystem || !Subsystem.IsInitialized() || bIsIteratingInstanceData)
	{
		return;
	}
	if (!MassEntityManager.IsValid() || MassEntityManager->RequiresDeferredCommands() || MassEntityManager->GetObserverManager().IsLocked())
	{
		return;
	}
	MaterializePendingReplicatedInjectedInstanceData();
	// Visit a snapshot once so callbacks can request other sources
	const auto RequestsSnapshot = PendingInjectedInstanceSpawns;
	for (const auto& Request : RequestsSnapshot)
	{
		if (ActivationState != EInstanceActivationState::Started || InstancedActorSubsystem != &Subsystem || !Subsystem.IsInitialized())
		{
			break;
		}
		UInstancedActorsData* InstanceData = Request.Key.Get();
		if (!InstanceData)
		{
			PendingInjectedInstanceSpawns.Remove(Request.Key);
			continue;
		}
		if (Request.Value > InstanceData->NumInstances && TryInitializeInjectedInstanceData(*InstanceData))
		{
			TrySpawnPendingInjectedInstances(*InstanceData, Request.Value - InstanceData->NumInstances);
		}
		// Callbacks may extend the requested count, check it again before removing the request
		if (const int32* RequestedEnd = PendingInjectedInstanceSpawns.Find(Request.Key); RequestedEnd && *RequestedEnd <= InstanceData->NumInstances)
		{
			PendingInjectedInstanceSpawns.Remove(Request.Key);
		}
	}
}

bool AInstancedActorsManager::TrySpawnPendingInjectedInstances(UInstancedActorsData& InstanceData, int32 NumInstanceSlots)
{
	return HasAuthority() && SpawnPendingInjectedInstances(InstanceData, NumInstanceSlots);
}

bool AInstancedActorsManager::SpawnPendingInjectedInstances(UInstancedActorsData& InstanceData, int32 NumInstanceSlots)
{
	check(IsInGameThread());
	if (!CanExecuteInjectedInstanceWork(InstanceData))
	{
		return false;
	}

	UMassSpawnerSubsystem* Spawner = GetWorld()->GetSubsystem<UMassSpawnerSubsystem>();
	if (!Spawner || !HasReadyInjectedInstanceTemplate(InstanceData, *Spawner))
	{
		return false;
	}
	if (NumInstanceSlots < 0 || NumInstanceSlots > InstanceData.InjectedLocalTransforms.Num() - InstanceData.NumInstances)
	{
		return false;
	}
	TArray<int32> InstanceIndices;
	if (HasAuthority())
	{
		for (int32 Index = InstanceData.NumInstances; Index < InstanceData.NumInstances + NumInstanceSlots; ++Index)
		{
			if (InstanceData.IsInjectedInstanceLive(FInstancedActorsInstanceIndex(Index)))
			{
				InstanceIndices.Add(Index);
			}
		}
	}
	else
	{
		// A later chunk can arrive before an earlier range, so the suffix cursor is not sufficient
		for (TConstSetBitIterator<> It(InstanceData.PendingReplicatedInjectedSpawns); It; ++It)
		{
			InstanceIndices.Add(It.GetIndex());
		}
	}
	const bool bHasPendingWork = NumInstanceSlots > 0 || !InstanceIndices.IsEmpty();
	const bool bCanAppendEntitySlots = InstanceData.InstanceTransforms.IsEmpty() && (InstanceData.Entities.IsEmpty() || InstanceData.Entities.Num() == InstanceData.NumInstances);
	if (!bHasPendingWork || !bCanAppendEntitySlots)
	{
		return false;
	}

	// Keep source storage stable through spawn callbacks
	ActivationState = EInstanceActivationState::Initializing;
	const FBox PreviousBounds = InstanceBounds;
	for (int32 Index : InstanceIndices)
	{
		InstanceData.Bounds += InstanceData.CalculateBoundsForTransforms(MakeArrayView(InstanceData.InjectedLocalTransforms).Slice(Index, 1));
	}
	InstanceBounds = CalculateLocalInstanceBounds().TransformBy(GetActorTransform());
	// Creation callbacks must see this batch in spatial queries
	InstancedActorSubsystem->UpdateManagerSpatialIndex(*this, PreviousBounds);
	InstanceData.SpawnInjectedInstanceBatch(*Spawner, NumInstanceSlots, InstanceIndices);
	if (!HasAuthority() && ActivationState == EInstanceActivationState::Initializing && bHasSpawnedEntities)
	{
		InstanceData.ApplyReplicatedStateAfterBatchSpawn(InstanceIndices);
	}
	if (ActivationState == EInstanceActivationState::Initializing)
	{
		ActivationState = bHasSpawnedEntities ? EInstanceActivationState::Started : EInstanceActivationState::Requested;
	}
	return true;
}

bool AInstancedActorsManager::TryInitializeInjectedInstanceData(UInstancedActorsData& InstanceData)
{
	return HasAuthority() && InitializeInjectedInstanceData(InstanceData);
}

bool AInstancedActorsManager::InitializeInjectedInstanceData(UInstancedActorsData& InstanceData)
{
	check(IsInGameThread());
	if (!CanExecuteInjectedInstanceWork(InstanceData))
	{
		return false;
	}

	UMassSpawnerSubsystem* Spawner = GetWorld()->GetSubsystem<UMassSpawnerSubsystem>();
	if (!Spawner)
	{
		return false;
	}
	if (InstanceData.ExemplarActorData.IsValid())
	{
		return HasReadyInjectedInstanceTemplate(InstanceData, *Spawner);
	}

	// The Initializing state blocks recursive initialization and subsystem migration
	ActivationState = EInstanceActivationState::Initializing;
	InstanceData.Initialize();
	if (ActivationState == EInstanceActivationState::Initializing)
	{
		ActivationState = bHasSpawnedEntities ? EInstanceActivationState::Started : EInstanceActivationState::Requested;
	}
	return ActivationState == EInstanceActivationState::Started && IsValid(&InstanceData) && HasReadyInjectedInstanceTemplate(InstanceData, *Spawner);
}

UInstancedActorsData* AInstancedActorsManager::GetOrCreateInjectedInstanceData(TSubclassOf<AActor> SourceActorClass, const FInstancedActorsTagSet& AdditionalInstanceTags)
{
	check(IsInGameThread());
	if (!SourceActorClass || !CanCreateInjectedInstanceData() || ActivationState == EInstanceActivationState::Initializing)
	{
		return nullptr;
	}

	const FInstancedActorsTagSet SourceTags = AdditionalInstanceTags;
	auto FindInjectedData = [this, SourceActorClass, &SourceTags]()->UInstancedActorsData *
	{
		for (UInstancedActorsData* InstanceData : PerActorClassInstanceData)
		{
			if (!InstanceData)
			{
				continue;
			}
			check(IsValid(InstanceData));
			if (InstanceData->IsInjectedInstanceData() && InstanceData->GetInjectedSourceActorClass() == SourceActorClass && InstanceData->GetAdditionalTags() == SourceTags)
			{
				return InstanceData;
			}
		}
		return nullptr;
	};
	if (UInstancedActorsData* ExistingData = FindInjectedData())
	{
		return ExistingData;
	}

	TStrongObjectPtr<UInstancedActorsData> NewInstanceData = CreateInjectedInstanceData(SourceActorClass, SourceTags);
	if (!NewInstanceData || !CanCreateInjectedInstanceData() || ActivationState == EInstanceActivationState::Initializing)
	{
		return nullptr;
	}
	FlushNetDormancy();
	if (!IsValid(NewInstanceData.Get()) || !CanCreateInjectedInstanceData() || ActivationState == EInstanceActivationState::Initializing)
	{
		return nullptr;
	}
	// Construction and dormancy callbacks may have added matching data
	if (UInstancedActorsData* ExistingData = FindInjectedData())
	{
		return ExistingData;
	}

	uint32 NewID = NextInstanceDataID;
	for (const UInstancedActorsData* InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		NewID = FMath::Max(NewID, uint32(InstanceData->GetInstanceDataID()) + 1);
	}
	if (NewID > MAX_uint16 || PerActorClassInstanceData.Num() > MAX_uint16)
	{
		// Source IDs replicate as uint16 and slots pack into 16 bits in composite instance handles, neither is reused
		UE_LOGF(LogInstancedActors, Warning, "%ls cannot create an injected source for %ls: next source ID %u or slot %d is past the uint16 limit", *GetPathName(), *GetNameSafe(SourceActorClass.Get()), NewID, PerActorClassInstanceData.Num());
		return nullptr;
	}

	// No callbacks between ID assignment and insertion into PerActorClassInstanceData
	NewInstanceData->ID = uint16(NewID);
	NewInstanceData->InjectedSource.AdditionalTags = NewInstanceData->AdditionalTags;
	NewInstanceData->InjectedSource.InstanceDataID = NewInstanceData->ID;
	NewInstanceData->InjectedSource.InstanceDataSlot = PerActorClassInstanceData.Add(NewInstanceData.Get());
	AddReplicatedSubObject(NewInstanceData.Get());
	return NewInstanceData.Get();
}

TStrongObjectPtr<UInstancedActorsData> AInstancedActorsManager::CreateInjectedInstanceData(TSubclassOf<AActor> SourceActorClass, const FInstancedActorsTagSet& AdditionalInstanceTags)
{
	check(IsInGameThread());
	const TSubclassOf<UInstancedActorsData> DataClass = InstancedActorsDataClass;
	const bool bCanConstructData = SourceActorClass && DataClass && !DataClass->HasAnyClassFlags(CLASS_Abstract);
	if (!bCanConstructData || !CanCreateInjectedInstanceData())
	{
		return nullptr;
	}

	// Own inputs before subclass construction can reenter
	const FInstancedActorsTagSet SourceTags = AdditionalInstanceTags;
	TStrongObjectPtr<UInstancedActorsData> InstanceData(NewObject<UInstancedActorsData>(this, DataClass, NAME_None, RF_Transient));
	if (!IsValid(InstanceData.Get()) || !CanCreateInjectedInstanceData())
	{
		return nullptr;
	}

	InstanceData->bInjectedInstanceData = true;
	InstanceData->InjectedSource.SourceActorClass = SourceActorClass;
	InstanceData->ActorClass = SourceActorClass;
	InstanceData->AdditionalTags = SourceTags;
	InstanceData->InstanceDeltas.Initialize(*InstanceData);
	return InstanceData;
}

void AInstancedActorsManager::RequestRegistration()
{
	check(IsInGameThread());
	if (ActivationState == EInstanceActivationState::Stopped || IsActorBeingDestroyed())
	{
		return;
	}
	if (ActivationState == EInstanceActivationState::NotRequested)
	{
		ActivationState = EInstanceActivationState::Requested;
	}
	TryRegisterWithSubsystem();
}

void AInstancedActorsManager::TryRegisterWithSubsystem(UInstancedActorsSubsystem* TargetSubsystem)
{
	check(IsInGameThread());
	if (!HasRegistrationRequest() || !MassEntityManager.IsValid() || IsActorBeingDestroyed())
	{
		return;
	}
	if (!TargetSubsystem)
	{
		TargetSubsystem = IsValid(InstancedActorSubsystem) ? InstancedActorSubsystem.Get() : nullptr;
		if (!TargetSubsystem)
		{
			if (UWorld* World = GetWorld())
			{
				TargetSubsystem = UE::InstancedActors::Utils::GetInstancedActorsSubsystem(*World);
			}
		}
	}
	if (IsValid(TargetSubsystem) && (!ManagerHandle.IsValid() || InstancedActorSubsystem != TargetSubsystem))
	{
		// AddManager would ensure on this through CanRegisterWithSubsystem
		if (TargetSubsystem->GetWorld() != GetWorld())
		{
			UE_LOGF(LogInstancedActors, Warning, "%ls asked to register with %ls, which belongs to another world; ignored", *GetPathName()
				, *TargetSubsystem->GetPathName());
			return;
		}
		TargetSubsystem->AddManager(*this);
	}
}

bool AInstancedActorsManager::HasRegistrationRequest() const
{
	return ActivationState == EInstanceActivationState::Requested || ActivationState == EInstanceActivationState::Initializing || ActivationState == EInstanceActivationState::Started;
}

void AInstancedActorsManager::RefreshInstanceBoundsForRegistration()
{
	check(IsInGameThread());
	if (!ManagerHandle.IsValid())
	{
		InstanceBounds = CalculateLocalInstanceBounds().TransformBy(GetActorTransform());
	}
}

bool AInstancedActorsManager::CanRegisterWithSubsystem(const UInstancedActorsSubsystem& TargetSubsystem) const
{
	const bool bCanChangeRegistration = HasRegistrationRequest() && ActivationState != EInstanceActivationState::Initializing && !IsActorBeingDestroyed();
	if (!TargetSubsystem.IsInitialized() || !bCanChangeRegistration || !MassEntityManager.IsValid())
	{
		return false;
	}
	// a subsystem tracks its own world's managers only
	if (TargetSubsystem.GetWorld() != GetWorld())
	{
		return false;
	}
	if (ManagerHandle.IsValid())
	{
		return IsValid(InstancedActorSubsystem) && InstancedActorSubsystem->IsInitialized() && InstancedActorSubsystem != &TargetSubsystem;
	}
	return ActivationState == EInstanceActivationState::Requested && !IsValid(InstancedActorSubsystem);
}

bool AInstancedActorsManager::CanInitializeInstances() const
{
	const bool bHasActiveRegistration = ManagerHandle.IsValid() && IsValid(InstancedActorSubsystem) && InstancedActorSubsystem->IsInitialized();
	return ActivationState == EInstanceActivationState::Requested && bHasActiveRegistration && MassEntityManager.IsValid() && !IsActorBeingDestroyed();
}

void AInstancedActorsManager::OnAddedToSubsystem(UInstancedActorsSubsystem& InInstancedActorSubsystem, FInstancedActorsManagerHandle InManagerHandle)
{
	TGuardValue<bool> IterationGuard(bIsIteratingInstanceData, true);

	if (IsValid(InstancedActorSubsystem) && (InstancedActorSubsystem != &InInstancedActorSubsystem))
	{
		// we need to unregister from the previous subsystem first
		DespawnAllEntities();
		// and let registered modifiers go
		RemoveAllModifierVolumes();
		
		// Since the old IASubsystem is part of a different exemplar world, to be safe we should release the IADs' references to their
		// exemplar actors, since they were spawned under that old world
		for (TObjectPtr<UInstancedActorsData>& InstanceData : PerActorClassInstanceData)
		{
			if (!InstanceData)
			{
				continue;
			}
			InstanceData->ExemplarActorData.Reset();
		}

		InstancedActorSubsystem->RemoveManager(ManagerHandle);
		InstancedActorSubsystem = nullptr;
		ManagerHandle.Reset();
	}
	
	checkf(!IsValid(InstancedActorSubsystem), TEXT("Manager %s has already been added to a %s"), *GetPathName(), *InstancedActorSubsystem->GetName());
	checkf(!ManagerHandle.IsValid(), TEXT("Manager %s has already been added to a UInstancedActorsSubsystem"), *GetPathName());
	check(InManagerHandle.IsValid());

	InstancedActorSubsystem = &InInstancedActorSubsystem;
	ManagerHandle = InManagerHandle;
	if (!HasAuthority())
	{
		// Received state survives local teardown, restart processing without waiting for another network update
		for (UInstancedActorsData* InstanceData : PerActorClassInstanceData)
		{
			if (!InstanceData)
			{
				continue;
			}
			if (InstanceData->IsInjectedInstanceData())
			{
				RequestMaterializeReplicatedInjectedInstanceData(*InstanceData);
			}
		}
	}
	InInstancedActorSubsystem.RequestDeferredInjectedInstanceWork(*this);

#if WITH_INSTANCEDACTORS_DEBUG
	// the hash grid and InstanceBounds keep the transform of the registration: a registered manager that moves is not supported
	if (USceneComponent* Root = GetRootComponent())
	{
		Root->TransformUpdated.RemoveAll(this);
		Root->TransformUpdated.AddWeakLambda(this, [this, RegisteredTransform = GetActorTransform()](USceneComponent*, EUpdateTransformFlags, ETeleportType)
		{
			// TransformUpdated is also broadcast for a teleport to an unchanged transform
			if (ManagerHandle.IsValid() && !GetActorTransform().Equals(RegisteredTransform))
			{
				UE_VLOG_UELOGF(this, LogInstancedActors, Error, "Instanced Actor Manager (%ls) has moved since initial registration (registered bounds: %ls). Movable managers are not supported", *GetPathName(), *InstanceBounds.ToString());
			}
		});
	}
#endif // WITH_INSTANCEDACTORS_DEBUG

	// Find overlapping modifiers that have already been registered with InstancedActorSubsystem. Modifier volumes that register after this
	// will latently add their modifiers to overlapping managers in their UInstancedActorsModifierVolumeComponent::OnAddedToSubsystem
	InstancedActorSubsystem->ForEachModifierVolume(InstanceBounds, [this](UInstancedActorsModifierVolumeComponent& ModifierVolume)
		{
			AddModifierVolume(ModifierVolume);
			return true; 
		});

	if (UE::InstancedActors::CVars::bDeferSpawnEntities)
	{
		InstancedActorSubsystem->RequestDeferredSpawnEntities(ManagerHandle);
	}
	else
	{
		InitializeModifyAndSpawnEntities();
	}
}

void AInstancedActorsManager::OnSubsystemDeinitializing(UInstancedActorsSubsystem& Subsystem)
{
	TGuardValue<bool> IterationGuard(bIsIteratingInstanceData, true);

	check(IsInGameThread());
	if (InstancedActorSubsystem != &Subsystem)
	{
		return;
	}
	checkf(!Subsystem.IsInitialized(), TEXT("%s: the subsystem must begin deinitialization before detaching managers"), *GetPathName());
	checkf(ActivationState != EInstanceActivationState::Initializing, TEXT("%s: subsystem deinitialization must not interrupt instance initialization"), *GetPathName());

	Subsystem.CancelDeferredSpawnEntitiesRequest(ManagerHandle);
	DespawnAllEntities();
	RemoveAllModifierVolumes();
	for (TObjectPtr<UInstancedActorsData>& InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		InstanceData->ExemplarActorData.Reset();
	}
	Subsystem.RemoveManager(ManagerHandle);
	ManagerHandle.Reset();
	InstancedActorSubsystem = nullptr;
}

void AInstancedActorsManager::InitializeModifyAndSpawnEntities()
{
	check(IsInGameThread());
	if (!ensureMsgf(CanInitializeInstances(), TEXT("%s: cannot initialize: activationState=%d, handleValid=%d, subsystemValid=%d, MassValid=%d, destroying=%d"), *GetPathName(), int32(ActivationState), ManagerHandle.IsValid(), IsValid(InstancedActorSubsystem), MassEntityManager.IsValid(), IsActorBeingDestroyed()))
	{
		return;
	}
	// Creation observers must run before modifiers and initial deltas
	if (MassEntityManager->RequiresDeferredCommands() || MassEntityManager->GetObserverManager().IsLocked())
	{
		InstancedActorSubsystem->RequestDeferredSpawnEntities(ManagerHandle);
		return;
	}

	ActivationState = EInstanceActivationState::Initializing;
	// Consume the pending request only once initialization actually starts, before invoking callbacks.
	InstancedActorSubsystem->CancelDeferredSpawnEntitiesRequest(ManagerHandle);

	if (InstancedActorLocationQuery.IsInitialized() == false)
	{
		InstancedActorLocationQuery.Initialize(MassEntityManager.ToSharedRef());
		InstancedActorLocationQuery.AddRequirement<FInstancedActorsFragment>(EMassFragmentAccess::ReadOnly);
		InstancedActorLocationQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	}

	// Debug draw managers as they load
#if WITH_INSTANCEDACTORS_DEBUG
	UE::InstancedActors::Debug::DebugDrawManager(UE::InstancedActors::Debug::CVars::DebugManagerLoading, *this);
	UE::InstancedActors::Debug::DebugDrawAllInstanceLocations(UE::InstancedActors::Debug::CVars::DebugInstanceLoading, ELogVerbosity::Verbose, *this, TOptional<FColor>(), /*LogOwner*/ this);
	UE::InstancedActors::Debug::LogInstanceCountsOnScreen(UE::InstancedActors::Debug::CVars::DebugInstanceLoading, *this);
#endif // WITH_INSTANCEDACTORS_DEBUG

	// Initialize all PerActorClassInstanceData before executing modifiers
	// - Compile and cache settings (ensures they're accessible by modifiers)
	// - Add default visualization
	// - Create entity template
	for (TObjectPtr<UInstancedActorsData>& InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		InstanceData->Initialize();
	}

	// Run pending modifiers that can run pre-entity spawn
	TryRunPendingModifiers();

	// SpawnEntities for all PerActorClassInstanceData
	for (TObjectPtr<UInstancedActorsData>& InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		InstanceData->SpawnEntities();
	}
	bHasSpawnedEntities = true;

	// Try running still-pending modifiers that require entities / must run after SpawnEntities
	TryRunPendingModifiers();

	// If InitializeModifyAndSpawnEntities was deferred, we may have already received persistence deltas to apply so we try and apply
	// any here, now that we've spawned entities to apply them to.
	for (TObjectPtr<UInstancedActorsData>& InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		InstanceData->ApplyInstanceDeltas();
	}

	// Run virtual callback to let inheritors know that we've initialized/modified/spawned entities
	OnInitializeModifyAndSpawnEntities();

	// Keep EndPlay state if a callback stopped the manager
	if (ActivationState == EInstanceActivationState::Initializing)
	{
		ActivationState = EInstanceActivationState::Started;
	}
}

void AInstancedActorsManager::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	ActivationState = EInstanceActivationState::Stopped;
	DespawnAllEntities();

	if (MassEntityManager.IsValid())
	{
		for (TObjectPtr<UInstancedActorsData>& InstanceData : PerActorClassInstanceData)
		{
			if (!InstanceData)
			{
				continue;
			}
			InstanceData->Deinitialize();
		}
	}
	else
	{
		UE_LOGF(LogInstancedActors, Log, "%ls EndPlay (reason %d) skipping instance data deinitialization, BeginPlay never acquired a MassEntityManager", *GetPathName(), (int)EndPlayReason);
	}

	// Deregister with UInstancedActorsSubsystem
	if (InstancedActorSubsystem)
	{
		check(ManagerHandle.IsValid());
		InstancedActorSubsystem->RemoveManager(ManagerHandle);
		ManagerHandle.Reset();
		InstancedActorSubsystem = nullptr;
	}
	check(!ManagerHandle.IsValid());

	// Remove modifier volumes
	for (TWeakObjectPtr<UInstancedActorsModifierVolumeComponent>& WeakModifierVolume : ModifierVolumes)
	{
		if (UInstancedActorsModifierVolumeComponent* ModifierVolume = WeakModifierVolume.Get())
		{
			ModifierVolume->OnRemovedFromManager(*this);
		}
	}
	ModifierVolumes.Reset();
	PendingModifierVolumes.Reset();
	PendingModifierVolumeModifiers.Reset();

	MassEntityManager.Reset();

	Super::EndPlay(EndPlayReason);
}

bool AInstancedActorsManager::IsHLODRelevant() const
{
	return false;
}

void AInstancedActorsManager::PostLoad()
{
	Super::PostLoad();

	SetupLoadedInstances();

	if (UE::InstancedActors::CVars::bEnableExperimentalInstanceInjection && !ManagerCellBounds.IsValid)
	{
		if (const UWorld* World = GetWorld(); World && World->IsGameWorld())
		{
			UE_LOGF(LogInstancedActors, Warning, "%ls has no saved manager cell bounds and cannot receive injected instances. Resave this manager in its source map and recook packaged content.", *GetPathName());
		}
	}
}

void AInstancedActorsManager::SetupLoadedInstances()
{
	if (bHasSetupLoadedInstances)
	{
		return;
	}
	
	bHasSetupLoadedInstances = true;

	// @todo need default implementation of GUID and set it here via SetSavedActorGUID

	for (UInstancedActorsData* InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		REDIRECT_OBJECT_TO_VLOG(InstanceData, this);
		// This should be added on client and server, this needs to be added on the client to allow replays to work.
		AddReplicatedSubObject(InstanceData);
	}
}

void AInstancedActorsManager::Serialize(FStructuredArchive::FRecord Record)
{
	TGuardValue<bool> IterationGuard(bIsIteratingInstanceData, true);

	TRACE_CPUPROFILER_EVENT_SCOPE(AInstancedActorsManager::Serialize);

	FArchive& UnderlyingArchive = Record.GetUnderlyingArchive();

	UnderlyingArchive.UsingCustomVersion(FInstancedActorsCustomVersion::GUID);

	// Persistence data serialization
	if (UnderlyingArchive.IsSaveGame())
	{
		if (!UE::InstancedActors::CVars::bEnablePersistence)
		{
			return;
		}

		check(HasAuthority());

		if (!UnderlyingArchive.IsLoading() && !UnderlyingArchive.IsSaving() && UnderlyingArchive.IsObjectReferenceCollector())
		{
			// Early out for SaveGame object reference collection as we don't serialize out any object refs in IAM persistence data
			// @todo Allow a mechanism for UInstancedActorsComponent's to do so if they need (they don't currently)
			return;
		}

		UE_CLOGF(UnderlyingArchive.IsLoading(), LogInstancedActors, Verbose, "%ls loading persistent data", *GetPathName());
		UE_CLOGF(!UnderlyingArchive.IsLoading(), LogInstancedActors, Verbose, "%ls saving persistent data", *GetPathName());

		if (UnderlyingArchive.IsLoading())
		{
			FlushNetDormancy();
		}

		// Store / retrieve world real time at serialization
		UWorld* World = GetWorld();
		check(World);
		const FDateTime TimeNow = FDateTime::UtcNow();
		FDateTime SerializedTime = TimeNow;
		Record << SA_VALUE(TEXT("Time"), SerializedTime);
		
		int64 TimeDelta = UnderlyingArchive.IsLoading() ? (TimeNow - SerializedTime).GetTotalSeconds() : 0;
		if (!ensure(TimeDelta >= 0))
		{
			TimeDelta = 0;
		}

		// Injected source identities are not stable across sessions
		TArray<UInstancedActorsData*> PersistentInstanceDatas;
		if (!UnderlyingArchive.IsLoading())
		{
			for (UInstancedActorsData* InstanceData : PerActorClassInstanceData)
			{
				if (!InstanceData)
				{
					continue;
				}
				if (!InstanceData->IsInjectedInstanceData())
				{
					PersistentInstanceDatas.Add(InstanceData);
				}
			}
		}

		int32 NumInstanceDatas = PersistentInstanceDatas.Num();
		FStructuredArchiveArray InstanceDataArray = Record.EnterArray(TEXT("InstanceData"), NumInstanceDatas);

		for (int32 InstanceDataIndex = 0; InstanceDataIndex < NumInstanceDatas; ++InstanceDataIndex)
		{
			FStructuredArchiveRecord InstanceDataRecord = InstanceDataArray.EnterElement().EnterRecord();

			UInstancedActorsData* InstanceData = nullptr;
			if (UnderlyingArchive.IsLoading())
			{
				// Find IAD for ID
				uint16 InstanceDataID;
				InstanceDataRecord << SA_VALUE(TEXT("ID"), InstanceDataID);
				InstanceData = FindInstanceDataByID(InstanceDataID);
				if (InstanceData && InstanceData->IsInjectedInstanceData())
				{
					InstanceData = nullptr;
				}

				if (InstanceData == nullptr)
				{
					UE_LOGF(LogInstancedActors, Warning, "%ls - no IAD found with ID %u to restore persistent data. Data will be ignored and expunged on re-save", *GetPathName(), InstanceDataID);
				}
			}
			else
			{
				// Save ID for later matchup
				check(PersistentInstanceDatas.IsValidIndex(InstanceDataIndex));
				InstanceData = PersistentInstanceDatas[InstanceDataIndex];
				check(IsValid(InstanceData));
				InstanceDataRecord << SA_VALUE(TEXT("ID"), InstanceData->ID);
			}

			// Serialize / deserialize IAD persistence data
			// Note: This is performed even if InstanceData = nullptr to seek the archive past the saved data
			SerializeInstancePersistenceData(InstanceDataRecord, InstanceData, TimeDelta);

			if (UnderlyingArchive.IsError())
			{
				return;
			}
		}
	}
	else
	{
#if WITH_EDITOR
		// Capture editor bounds even when WP duplicates through an actor container
		if (UnderlyingArchive.IsSaving() && UnderlyingArchive.HasAnyPortFlags(PPF_DuplicateForPIE) && GetWorld() && !GetWorld()->IsGameWorld())
		{
			UpdateManagerCellBounds();
		}
#endif
		Super::Serialize(Record);
	}
}

void AInstancedActorsManager::SerializeInstancePersistenceData(FStructuredArchive::FRecord Record, UInstancedActorsData* InstanceData, int64 TimeDelta) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AInstancedActorsManager::SerializeInstancePersistenceData);

	FArchive& UnderlyingArchive = Record.GetUnderlyingArchive();
	check(UnderlyingArchive.IsSaveGame());

	// Note: InstanceData may be nullptr when loading, if there were persitence records saved for IAD's that have since been removed. In this case
	// we still need to ensure the archive is seeked past this data to safely ignore it.
	if (InstanceData == nullptr)
	{
		check(UnderlyingArchive.IsLoading());
	}

	// Note: Rather than serializing a flat array of InstanceDelta's directly as an Array Of Structs, we instead serialize a Struct Of Arrays
	//       to optimize for the common case where we have lots of destroyed instances where rather than storing an array of instances with
	//       true / false for destroyed state, we can just have an array of destroyed instane indices, factoring out the extra byte for destroyed
	//       state.
	// @todo: In hindsight we could / should just intrinisically have separate arrays / 'delta lists' of Destroyed Instances and Lifecycle Changes.

	// Destroyed instance indices
	int32 NumDestroyedInstances = InstanceData ? InstanceData->InstanceDeltas.GetNumDestroyedInstanceDeltas() : 0;
	FStructuredArchive::FArray DestroyedInstancesArray = Record.EnterArray(TEXT("DestroyedInstances"), NumDestroyedInstances);

	if (UnderlyingArchive.IsLoading())
	{
		constexpr int32 MaxInstances = int32(FInstancedActorsInstanceIndex::INSTANCED_INDEX_MAX) + 1;
		if (!ensureMsgf(NumDestroyedInstances >= 0 && NumDestroyedInstances <= MaxInstances,
			TEXT("Invalid destroyed instance count (%d) in persistence archive for %s. Aborting corrupted persistence archive read. Persistence data may be lost as a result."),
			NumDestroyedInstances, *GetPathName()))
		{
			UnderlyingArchive.SetError();
			return;
		}

		// NumInstances preserves the slot count when SpawnEntities empties InstanceTransforms without spawning entities
		const int32 NumInstances = InstanceData ? FMath::Max(InstanceData->GetNumInstances(), int32(InstanceData->NumInstances)) : 0;
		int32 NumSkippedOutOfRange = 0;

		for (int32 ArrayIndex = 0; ArrayIndex < NumDestroyedInstances; ++ArrayIndex)
		{
			FInstancedActorsInstanceIndex DestroyedInstanceIndex;
			DestroyedInstancesArray << DestroyedInstanceIndex;

			if (!ensureMsgf(!UnderlyingArchive.GetError(), TEXT("Error reading DestroyedInstancesArray element. Aborting corrupted persistence archive read. Persistence data may be lost as a result.")))
			{
				return;
			}

			if (InstanceData)
			{
				if (DestroyedInstanceIndex.IsValid() && DestroyedInstanceIndex.GetIndex() < NumInstances)
				{
					const bool bNewlyDestroyed = InstanceData->InstanceDeltas.SetInstanceDestroyed(DestroyedInstanceIndex);
					ensure(bNewlyDestroyed);
				}
				else
				{
					++NumSkippedOutOfRange;
				}
			}
		}

		if (NumSkippedOutOfRange > 0)
		{
			UE_LOGF(LogInstancedActors, Warning, "%ls - ignored %d out-of-range destroyed instance persistence entr%ls (saved count: %d, current NumInstances: %d) for %ls. Ignored entries will be expunged on re-save",
				*GetPathName(), NumSkippedOutOfRange, NumSkippedOutOfRange == 1 ? TEXT("y") : TEXT("ies"), NumDestroyedInstances, NumInstances, *InstanceData->GetDebugName(/*bCompact*/ true));
		}
	}
	else
	{
		check(InstanceData);

		int32 NumDestroyedInstancesWritten = 0;
		const TArray<FInstancedActorsDelta>& InstanceDeltas = InstanceData->InstanceDeltas.GetInstanceDeltas();
		for (const FInstancedActorsDelta& Delta : InstanceDeltas)
		{
			if (Delta.IsDestroyed())
			{
				FInstancedActorsInstanceIndex DestroyedInstanceIndex = Delta.GetInstanceIndex();
				DestroyedInstancesArray << DestroyedInstanceIndex;
				++NumDestroyedInstancesWritten;
			}
		}
		ensureMsgf(NumDestroyedInstancesWritten == NumDestroyedInstances, TEXT("AInstancedActorsManager::SerializeInstancePersistenceData: Expectations are for the Number of Instances destroyed to match the number of Instances marked to be destroyed in serialization"));
	}

	// Allow UInstancedActorComponents (IAC's) to extend persistence
	//
	// IAC persistence entries are written out with an ID & size header so they can be matched up with their
	// serialization implementation when read back later or safely skipped if the IAC has since been removed
	// from ActorClass
	TMap<uint32, UInstancedActorsComponent*, TInlineSetAllocator<2>> IACsByPersistenceID;
	TMap<UInstancedActorsComponent*, uint32, TInlineSetAllocator<2>> IACPersistenceIDs;
	int32 NumPersistedIACs = 0;
	if (InstanceData)
	{
		TSharedPtr<UE::InstancedActors::FExemplarActorData> ExemplarActorData = GetInstancedActorSubsystemChecked().GetOrCreateExemplarActor(InstanceData->ActorClass);
		const AActor* const ExemplarActor = ExemplarActorData->Actor.Get();
		check(ExemplarActor);
		ExemplarActor->ForEachComponent<UInstancedActorsComponent>(/*bIncludeFromChildActors*/ false, [&](UInstancedActorsComponent* InstancedActorComponent)
			{
				// Skip IAC's that don't want / need serialization. When writing this ensures we don't waste space by writing empty entries.
				if (InstancedActorComponent->ShouldSerializeInstancePersistenceData(UnderlyingArchive, InstanceData, TimeDelta))
				{
					const uint32 IACPersistenceID = InstancedActorComponent->GetInstancePersistenceDataID();
					if (ensureMsgf(IACPersistenceID != 0, TEXT("UInstancedActorsComponent classes implementing ShouldSerializeInstancePersistenceData (%s) must also implement GetInstancePersistenceDataID and return a non-zero value"), *InstancedActorComponent->GetClass()->GetPathName()))
					{
						IACsByPersistenceID.Add(IACPersistenceID, InstancedActorComponent);
						IACPersistenceIDs.Add(InstancedActorComponent, IACPersistenceID);
						++NumPersistedIACs;
					}
				} });
	}
	FStructuredArchiveArray InstancedActorComponentDataArray = Record.EnterArray(TEXT("InstancedActorComponentData"), NumPersistedIACs);
	if (UnderlyingArchive.IsLoading())
	{
		for (int32 IACIndex = 0; IACIndex < NumPersistedIACs; ++IACIndex)
		{
			FStructuredArchiveRecord InstancedActorComponentDataRecord = InstancedActorComponentDataArray.EnterElement().EnterRecord();

			// Find matching IAC by ID
			uint32 IACPersistenceID = 0;
			int32 IACPersistenceDataSize = -1;
			InstancedActorComponentDataRecord << SA_VALUE(TEXT("IACPersistenceID"), IACPersistenceID);
			InstancedActorComponentDataRecord << SA_VALUE(TEXT("IACPersistenceDataSize"), IACPersistenceDataSize);

			if (!ensureMsgf(IACPersistenceDataSize >= 0, TEXT("Expected valid positive data size in bytes >= 0. Found: %d. Aborting persistence archive read. Persistence data may be lost as a result."), IACPersistenceDataSize))
			{
				UnderlyingArchive.SetError();
				return;
			}

			// Read data block with matching IAC
			if (UInstancedActorsComponent** InstancedActorComponent = IACsByPersistenceID.Find(IACPersistenceID))
			{
				check(InstanceData);

				const int64 IACPersistenceDataStartOffset = UnderlyingArchive.Tell();

				// Deserialize IAC data
				(*InstancedActorComponent)->SerializeInstancePersistenceData(InstancedActorComponentDataRecord, InstanceData, TimeDelta);

				if (UnderlyingArchive.IsError())
				{
					return;
				}

				const int64 IACPersistenceDataEndOffset = UnderlyingArchive.Tell();
				const int32 IACPersistenceDataSizeRead = IntCastChecked<int32>(IACPersistenceDataEndOffset - IACPersistenceDataStartOffset);

				// Make sure we read the full block
				if (!ensure(IACPersistenceDataSizeRead == IACPersistenceDataSize))
				{
					UnderlyingArchive.Seek(IACPersistenceDataStartOffset + IACPersistenceDataSize);
				}
			}
			else
			{
				// Skip IAC data block which we no longer have a matching IAC to read with
				UE_CLOGF(!InstanceData, LogInstancedActors, Error, "No UInstancedActorComponent with PersistenceID %u found due to no IAD found to get exemplar for! Skipping this IAC data block which will be lost on resave!", IACPersistenceID);
				UE_CLOGF(InstanceData, LogInstancedActors, Error, "No UInstancedActorComponent with PersistenceID %u found in %ls ExemplarActor. Skipping this IAC data block which will be lost on resave!", IACPersistenceID, *InstanceData->ActorClass->GetPathName());
				UnderlyingArchive.Seek(UnderlyingArchive.Tell() + IACPersistenceDataSize);
			}

			if (UnderlyingArchive.IsError())
			{
				return;
			}
		}
	}
	else
	{
		int32 NumPersistedIACWritten = 0;
		for (const auto& IACPersistenceIDsItem : IACPersistenceIDs)
		{
			UInstancedActorsComponent* InstancedActorComponent = IACPersistenceIDsItem.Key;
			uint32 IACPersistenceID = IACPersistenceIDsItem.Value;

			FStructuredArchiveRecord InstancedActorComponentDataRecord = InstancedActorComponentDataArray.EnterElement().EnterRecord();

			// Write ID and size header to match up the right IAC type on load later, or seek past the size
			InstancedActorComponentDataRecord << SA_VALUE(TEXT("IACPersistenceID"), IACPersistenceID);

			// Write placeholder size for now which we'll seek back to and update
			const int64 IACPersistenceDataSizeOffset = UnderlyingArchive.Tell();
			int32 IACPersistenceDataSize = 0;
			InstancedActorComponentDataRecord << SA_VALUE(TEXT("IACPersistenceDataSize"), IACPersistenceDataSize);

			// Write the IAC data
			const int64 IACPersistenceDataStartOffset = UnderlyingArchive.Tell();
			InstancedActorComponent->SerializeInstancePersistenceData(InstancedActorComponentDataRecord, InstanceData, TimeDelta);
			const int64 IACPersistenceDataEndOffset = UnderlyingArchive.Tell();
			IACPersistenceDataSize = IntCastChecked<int32>(IACPersistenceDataEndOffset - IACPersistenceDataStartOffset);
			ensure(IACPersistenceDataSize >= 0);

			// Seek back and re-write the size now we know what it is
			if (!UnderlyingArchive.IsTextFormat())
			{
				UnderlyingArchive.Seek(IACPersistenceDataSizeOffset);
				UnderlyingArchive << IACPersistenceDataSize;
				UnderlyingArchive.Seek(IACPersistenceDataEndOffset);
			}

			++NumPersistedIACWritten;
		}
		check(NumPersistedIACWritten == NumPersistedIACs);
	}
}

#if WITH_EDITOR
void AInstancedActorsManager::UpdateManagerCellBounds()
{
	ManagerCellBounds.Init();
	ManagerRuntimeGrid = GetRuntimeGrid();
	bHasSavedManagerRuntimeGrid = true;
	ManagerToCellTransform = GetActorTransform();
	if (!ManagerToCellTransform.IsValid() || ManagerToCellTransform.GetScale3D().GetAbsMin() <= UE_SMALL_NUMBER)
	{
		return;
	}

	FBox EditorBounds;
	GetStreamingBounds(ManagerCellBounds, EditorBounds);
}

void AInstancedActorsManager::PreSave(FObjectPreSaveContext SaveContext)
{
	// Cook relocates actors into cell worlds without the source world's partition
	if (!SaveContext.IsCooking() && GetWorld() && !GetWorld()->IsGameWorld())
	{
		UpdateManagerCellBounds();
	}
	Super::PreSave(SaveContext);
}

void AInstancedActorsManager::GetStreamingBounds(FBox& OutRuntimeBounds, FBox& OutEditorBounds) const
{
	UWorld* World = GetWorld();
	check(World);

	if (World->IsPartitionedWorld())
	{
		UActorPartitionSubsystem::FCellCoord CellCoord = UActorPartitionSubsystem::FCellCoord::GetCellCoord(GetActorLocation(), GetLevel(), GetGridSize());
		OutRuntimeBounds = OutEditorBounds = UActorPartitionSubsystem::FCellCoord::GetCellBounds(CellCoord, GetGridSize());
	}
	else
	{
		OutRuntimeBounds = OutEditorBounds = FBox(FVector(-HALF_WORLD_MAX), FVector(HALF_WORLD_MAX));
	}
}

uint32 AInstancedActorsManager::GetDefaultGridSize(UWorld* InWorld) const
{
	return GetDefault<UInstancedActorsProjectSettings>()->GridSize;
}

FGuid AInstancedActorsManager::GetGridGuid() const
{
	return ManagerGridGuid;
}

void AInstancedActorsManager::SetGridGuid(const FGuid& InGuid)
{
	ManagerGridGuid = InGuid;
}

UInstancedActorsData* AInstancedActorsManager::CreateNextInstanceActorData(TSubclassOf<AActor> ActorClass, const FInstancedActorsTagSet& AdditionalInstanceTags)
{
	check(InstancedActorsDataClass);

	const FString InstanceDataNameStr = FString::Printf(TEXT("InstancedActorsData_%s"), *ActorClass->GetFName().ToString());
	const FName UniqueName = MakeUniqueObjectName(this, InstancedActorsDataClass, FName(InstanceDataNameStr));
	UInstancedActorsData* NewInstanceData = NewObject<UInstancedActorsData>(this, InstancedActorsDataClass, UniqueName);
	// @todo it's conceivable the NextInstanceDataID will overflow. We need to use some handle system in place instead. 
	NewInstanceData->ID = NextInstanceDataID++;
	NewInstanceData->ActorClass = ActorClass;
	NewInstanceData->AdditionalTags = AdditionalInstanceTags;
	check(Algo::NoneOf(PerActorClassInstanceData, [NewInstanceData](UInstancedActorsData* InstanceData)
		{
			return InstanceData && InstanceData->ID == NewInstanceData->ID;
		}));

	return NewInstanceData;
}

UInstancedActorsData& AInstancedActorsManager::GetOrCreateActorInstanceData(TSubclassOf<AActor> ActorClass, const FInstancedActorsTagSet& AdditionalInstanceTags, bool bCreateEditorPreviewISMCs)
{
	checkf(HasActorBegunPlay() == false, TEXT("AInstancedActorsManager doesn't yet support runtime addition of instances"));

	TObjectPtr<UInstancedActorsData>* InstanceData = PerActorClassInstanceData.FindByPredicate([ActorClass, AdditionalInstanceTags](TObjectPtr<UInstancedActorsData> InstanceData)
		{ 
			return InstanceData && InstanceData->ActorClass == ActorClass && InstanceData->AdditionalTags == AdditionalInstanceTags;
		});

	if (InstanceData != nullptr)
	{
		check(IsValid(*InstanceData));
		return **InstanceData;
	}

	UInstancedActorsData* NewInstanceData = CreateNextInstanceActorData(ActorClass, AdditionalInstanceTags);
	PerActorClassInstanceData.Add(NewInstanceData);

	if (bCreateEditorPreviewISMCs)
	{
		// Get or create exemplar actor to derive entities from
		UWorld* World = GetWorld();
		check(World);
		UInstancedActorsSubsystem* EditorInstancedActorSubsystem = UE::InstancedActors::Utils::GetInstancedActorsSubsystem(*World);
		check(EditorInstancedActorSubsystem);
		// @todo For performance reasons it would be helpful to be able to cache this into UInstancedActorsData::ExemplarActorData
		// This would mean that undo-ing a conversion of actors to IAM in Editor will not clear or destroy the exemplar actor/map entry,
		// which is the reason for the sanity-check of the actor ptr in UInstancedActorsSubsystem::GetOrCreateExemplarActor().
		// We need to also investigate why converting the IAM to actors (destroying the IAM) does not seem to trigger GC on the UInstancedActorsData
		TSharedPtr<UE::InstancedActors::FExemplarActorData> ExemplarActorData = EditorInstancedActorSubsystem->GetOrCreateExemplarActor(ActorClass);
		const AActor* const ExemplarActor = ExemplarActorData->Actor.Get();
		check(ExemplarActor);

		// Create stand-in 'editor only' ISMC's to preview instances in the level editor. These will be stripped
		// out at cook time and in PostLoad for game worlds (PIE)
		FInstancedActorsVisualizationDesc DefaultVisualization = EditorInstancedActorSubsystem->CreateVisualDescriptionFromActor(*ExemplarActor);
		CreateISMComponents(DefaultVisualization, NewInstanceData->SharedSettings, NewInstanceData->EditorPreviewISMComponents, /*bEditorPreviewISMCs*/ true);

		// In editor, register the default visualization so the preview ISM components can access relative transform info.
		// This visualization info is only used for editor preview. At runtime, all visualization descriptions are reconstructed.
		NewInstanceData->SetEditorPreviewVisualization(DefaultVisualization);

		// Add EditorPreviewISMComponents to the known ISMComponent-to-InstanceData map (ISMComponentToInstanceDataMap)
		// so that we can identify Instanced Actors instances by ISM instance id coming from one of the EditorPreviewISMComponents
		// (like when the instance is clicked in the editor).
		// @see ActorInstanceHandleFromFSMInstanceId
		RegisterInstanceDatasComponents(*NewInstanceData, NewInstanceData->EditorPreviewISMComponents);

		// Allow subclasses to customize the freshly created preview ISMCs (e.g. apply material overrides).
		NewInstanceData->OnEditorPreviewISMCsCreated();
	}

	// Cache asset bounds for use during instance population
	NewInstanceData->CachedLocalBounds = CalculateBounds(ActorClass);
	ensure(NewInstanceData->CachedLocalBounds.IsValid);

	return *NewInstanceData;
}

void AInstancedActorsManager::PreRegisterAllComponents()
{
	Super::PreRegisterAllComponents();

	for (UInstancedActorsData* InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		// Modify the ISMCs here since the components might have been serialized before this change.
		for (TObjectPtr<UInstancedStaticMeshComponent> ISMComponent : InstanceData->EditorPreviewISMComponents)
		{
			if (ISMComponent == nullptr)
			{
				ensureAlwaysMsgf(false, TEXT("UInstancedActorsData has a null EditorPreviewISMComponents element: %s"), *InstanceData->GetDebugName(/*bCompact*/ false));
				continue;
			}

			SetUpEditorPreviewISMComponent(ISMComponent);
		}

		// Add EditorPreviewISMComponents to the known ISMComponent-to-InstanceData map (ISMComponentToInstanceDataMap)
		// so that we can identify Instanced Actors instances by ISM instance id coming from one of the EditorPreviewISMComponents
		// (like when the instance is clicked in the editor). 
		// @see ActorInstanceHandleFromFSMInstanceId 
		RegisterInstanceDatasComponents(*InstanceData, InstanceData->EditorPreviewISMComponents);
	}
}

FInstancedActorsInstanceHandle AInstancedActorsManager::AddActorInstance(TSubclassOf<AActor> ActorClass, FTransform InstanceTransform, bool bWorldSpace, const FInstancedActorsTagSet& AdditionalInstanceTags)
{
	UInstancedActorsData& InstanceData = GetOrCreateActorInstanceData(ActorClass, AdditionalInstanceTags);
	return InstanceData.AddInstance(InstanceTransform, bWorldSpace);
}

bool AInstancedActorsManager::RemoveActorInstance(const FInstancedActorsInstanceHandle& InstanceToRemove)
{
	if (ensureMsgf(IsValidInstance(InstanceToRemove), TEXT("DeleteActorInstance called for invalid InstanceHandle (%s) for this manager (%s)"), *InstanceToRemove.GetDebugName(), *GetName()))
	{
		return InstanceToRemove.InstancedActorData->RemoveInstance(InstanceToRemove);
	}

	return false;
}
#endif // WITH_EDITOR

UInstancedActorsData* AInstancedActorsManager::FindInstanceDataByID(uint16 InstanceDataID) const
{
	// Shortcut for the usual case where no IAD's have been deleted
	if (PerActorClassInstanceData.IsValidIndex(InstanceDataID) && PerActorClassInstanceData[InstanceDataID])
	{
		UInstancedActorsData* InstanceData = PerActorClassInstanceData[InstanceDataID];
		check(IsValid(InstanceData));

		if (InstanceData->ID == InstanceDataID)
		{
			return InstanceData;
		}
	}

	// An IAD must have been removed, affecting the array ordering, brute force search instead
	for (UInstancedActorsData* InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		check(IsValid(InstanceData));

		if (InstanceData->ID == InstanceDataID)
		{
			return InstanceData;
		}
	}

	return nullptr;
}

void AInstancedActorsManager::RuntimeRemoveAllInstances()
{
	TGuardValue<bool> IterationGuard(bIsIteratingInstanceData, true);

	for (TObjectPtr<UInstancedActorsData> InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		InstanceData->RuntimeRemoveAllInstances();
	}
}

void AInstancedActorsManager::DespawnAllEntities()
{
	TGuardValue<bool> IterationGuard(bIsIteratingInstanceData, true);

	if (HasSpawnedEntities())
	{
		// DespawnEntities for all PerActorClassInstanceData
		for (TObjectPtr<UInstancedActorsData> InstanceData : PerActorClassInstanceData)
		{
			if (!InstanceData)
			{
				continue;
			}
			InstanceData->DespawnEntities();
		}
		bHasSpawnedEntities = false;
	}
	// Cleanup permits another initialization, but must not undo EndPlay
	if (ActivationState == EInstanceActivationState::Started)
	{
		ActivationState = EInstanceActivationState::Requested;
	}
}

void AInstancedActorsManager::DespawnAllEntities(bool /*bIsSwitchingSubsystems*/)
{
	DespawnAllEntities();
}

bool AInstancedActorsManager::ForEachInstanceData(TFunctionRef<bool(UInstancedActorsData&)> Operation) const
{
	check(IsInGameThread());
	TGuardValue<bool> IterationGuard(bIsIteratingInstanceData, true);
	for (UInstancedActorsData* InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		check(IsValid(InstanceData));
		if (!Operation(*InstanceData))
		{
			return false;
		}
	}
	return true;
}

bool AInstancedActorsManager::ForEachInstance(FInstanceOperationFunc Operation) const
{
	FScopedInstancedActorsIterationContext IterationContext;

	return ForEachInstance(Operation, IterationContext);
}

bool AInstancedActorsManager::ForEachInstance(FInstanceOperationFunc Operation, FInstancedActorsIterationContext& IterationContext, TOptional<FInstancedActorDataPredicateFunc> InstancedActorDataPredicate) const
{
	check(IsInGameThread());
	TGuardValue<bool> IterationGuard(bIsIteratingInstanceData, true);

	FInstancedActorsInstanceHandle InstanceHandle;

	bool bContinue = true;

	// After SpawnEntities, we must operate on Mass entities
	if (HasSpawnedEntities())
	{
		check(MassEntityManager.IsValid());

		for (TObjectPtr<UInstancedActorsData> InstanceData : PerActorClassInstanceData)
		{
			if (!InstanceData)
			{
				continue;
			}
			// InstancedActorDataPredicate filter PerActorClassInstanceData
			check(IsValid(InstanceData));
			if (InstancedActorDataPredicate.IsSet())
			{
				const bool bPassedPredicate = ::Invoke(*InstancedActorDataPredicate, *InstanceData);
				if (!bPassedPredicate)
				{
					continue;
				}
			}

			InstanceHandle.InstancedActorData = InstanceData;

			TArray<FMassArchetypeEntityCollection> EntityCollections;
			UE::Mass::Utils::CreateEntityCollections(*MassEntityManager, InstanceData->Entities, FMassArchetypeEntityCollection::NoDuplicates, EntityCollections);

			FMassExecutionContext ExecutionContext(*MassEntityManager);
			InstancedActorLocationQuery.ForEachEntityChunkInCollections(EntityCollections, ExecutionContext, [&IterationContext, &InstanceHandle, &Operation, &bContinue](FMassExecutionContext& Context)
				{
					if (!bContinue)
					{
						return;
					}

					TConstArrayView<FInstancedActorsFragment> InstancedActorFragments = Context.GetFragmentView<FInstancedActorsFragment>();
					TConstArrayView<FTransformFragment> TransformsFragments = Context.GetFragmentView<FTransformFragment>();
					for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
					{
						const FTransformFragment& TransformFragment = TransformsFragments[EntityIt];

						const FInstancedActorsFragment& InstancedActorFragment = InstancedActorFragments[EntityIt];
						InstanceHandle.Index = InstancedActorFragment.InstanceIndex;

						// Execute operation
						bContinue = Operation(InstanceHandle, TransformFragment.GetTransform(), IterationContext);
						if (!bContinue)
						{
							return;
						}
					}
				});

			if (!bContinue)
			{
				break;
			}
		}
	}
	// Before begin play, iterate source InstanceTransforms list
	else
	{
		const FVector ManagerLocation = GetActorLocation();
		const FTransform& ManagerTransform = GetActorTransform();
		const bool bApplyManagerTranslationOnly = (GetActorQuat().IsIdentity() && GetActorScale().Equals(FVector::OneVector));

		for (TObjectPtr<UInstancedActorsData> InstanceData : PerActorClassInstanceData)
		{
			if (!InstanceData)
			{
				continue;
			}
			// InstancedActorDataPredicate filter PerActorClassInstanceData
			check(IsValid(InstanceData));
			if (InstancedActorDataPredicate.IsSet())
			{
				const bool bPassedPredicate = ::Invoke(*InstancedActorDataPredicate, *InstanceData);
				if (!bPassedPredicate)
				{
					continue;
				}
			}

			InstanceHandle.InstancedActorData = InstanceData;

			uint16 InstanceIndex = 0;
			for (const FTransform& InstanceTransform : InstanceData->InstanceTransforms)
			{
				if (UE::InstancedActors::Utils::IsValidInstanceTransform(InstanceTransform))
				{
					InstanceHandle.Index = FInstancedActorsInstanceIndex(InstanceIndex);

					// Compute world space transform
					FTransform WorldSpaceInstanceTransform = InstanceTransform;
					if (bApplyManagerTranslationOnly)
					{
						WorldSpaceInstanceTransform.AddToTranslation(ManagerLocation);
					}
					else
					{
						WorldSpaceInstanceTransform *= ManagerTransform;
					}

					// Execute operation
					bContinue = Operation(InstanceHandle, WorldSpaceInstanceTransform, IterationContext);
					if (!bContinue)
					{
						break;
					}
				}

				++InstanceIndex;
			}

			if (!bContinue)
			{
				break;
			}
		}
	}

	return bContinue;
}

template <typename TBoundsType>
bool AInstancedActorsManager::ForEachInstance(const TBoundsType& QueryBounds, FInstanceOperationFunc Operation) const
{
	FScopedInstancedActorsIterationContext IterationContext;

	return ForEachInstance(QueryBounds, Operation, IterationContext);
}

template <typename TBoundsType>
bool AInstancedActorsManager::ForEachInstance(const TBoundsType& QueryBounds, FInstanceOperationFunc Operation, FInstancedActorsIterationContext& IterationContext, TOptional<FInstancedActorDataPredicateFunc> InstancedActorDataPredicate) const
{
	return ForEachInstance([&QueryBounds, &Operation](const FInstancedActorsInstanceHandle& InstanceHandle, const FTransform& InstanceTransform, FInstancedActorsIterationContext& IterationContext)
		{
			if (UE::InstancedActors::PassesBoundsTest(QueryBounds, UE::InstancedActors::EBoundsTestType::Intersect, InstanceHandle, InstanceTransform))
			{
				return Operation(InstanceHandle, InstanceTransform, IterationContext);
			}
			return true;
		},
		IterationContext, InstancedActorDataPredicate);
}

// Instantiate FBox and FSphere implementations
template bool AInstancedActorsManager::ForEachInstance<FBox>(const FBox& QueryBounds, AInstancedActorsManager::FInstanceOperationFunc Operation) const;
template bool AInstancedActorsManager::ForEachInstance<FSphere>(const FSphere& QueryBounds, AInstancedActorsManager::FInstanceOperationFunc Operation) const;

template<>
UE::InstancedActors::EInsideBoundsTestResult AInstancedActorsManager::IsInstanceInsideBounds<FBox>(const FBox& QueryBounds
	, const FInstancedActorsInstanceHandle& InstanceHandle, const FTransform& InstanceTransform)
{
	if (QueryBounds.IsInside(InstanceTransform.GetLocation()))
	{
		return UE::InstancedActors::EInsideBoundsTestResult::OverlapLocation;
	}

	// More expensive bounds test.
	const FBox InstancedActorBounds = InstanceHandle.InstancedActorData->CachedLocalBounds.TransformBy(InstanceTransform);
	if (QueryBounds.Intersect(InstancedActorBounds))
	{
		return UE::InstancedActors::EInsideBoundsTestResult::OverlapBounds;
	}

	return UE::InstancedActors::EInsideBoundsTestResult::NotInside;
}

template<>
UE::InstancedActors::EInsideBoundsTestResult AInstancedActorsManager::IsInstanceInsideBounds<FSphere>(const FSphere& QueryBounds, const FInstancedActorsInstanceHandle& InstanceHandle, const FTransform& InstanceTransform)
{
	if (QueryBounds.IsInside(InstanceTransform.GetLocation()))
	{
		return UE::InstancedActors::EInsideBoundsTestResult::OverlapLocation;
	}

	// More expensive bounds test.
	const FBox& InstancedActorBounds = InstanceHandle.InstancedActorData->CachedLocalBounds;
	const FSphere TransformedSphere = QueryBounds.TransformBy(InstanceTransform.Inverse());
	if (FMath::SphereAABBIntersection(TransformedSphere, InstancedActorBounds))
	{
		return UE::InstancedActors::EInsideBoundsTestResult::OverlapBounds;
	}

	return UE::InstancedActors::EInsideBoundsTestResult::NotInside;
}

bool AInstancedActorsManager::HasInstancesOfClass(const FBox& InQueryBounds, TSubclassOf<AActor> ActorClass
	, const bool bTestActorsIfSpawned, const EInstancedActorsBulkLODMask AllowedLODs) const
{
	check(IsInGameThread());

	using UE::InstancedActors::EInsideBoundsTestResult;

	ensure(ActorClass);
	check(InstancedActorSubsystem);

	FScopedInstancedActorsIterationContext IterationContext;
	bool bHasInstance = false;

	// The predicate is a function reference, so the lambda must outlive the iteration below
	const auto InstancedActorDataMaskBody = [AllowedLODs, ActorClass](const UInstancedActorsData& InstancedActorData)
		{
			return ((int(AllowedLODs) & (1 << int(InstancedActorData.GetBulkLOD()))) != 0)
				&& InstancedActorData.ActorClass->IsChildOf(ActorClass);
		};
	TOptional<AInstancedActorsManager::FInstancedActorDataPredicateFunc> InstancedActorDataMask;
	InstancedActorDataMask.Emplace(InstancedActorDataMaskBody);

	struct FQueryBounds
	{
		FBox QueryBounds;
		FVector Center;
		FVector Extent;
		FCollisionShape CollistionShape;

		FQueryBounds(const FBox& InQueryBounds)
			: QueryBounds(InQueryBounds)
		{
			InQueryBounds.GetCenterAndExtents(Center, Extent);
			CollistionShape = FCollisionShape::MakeBox(Extent);
		}
	};
	FQueryBounds CachedQueryBounds(InQueryBounds);

	ForEachInstance([Manager = this, CachedQueryBounds, ActorClass, &bHasInstance, InstancedActorSubsystem=InstancedActorSubsystem, bTestActorsIfSpawned](const FInstancedActorsInstanceHandle& InstanceHandle, const FTransform& InstanceTransform, FInstancedActorsIterationContext& IterationContext)
		{
			const EInsideBoundsTestResult OverlapResult = Manager->IsInstanceInsideBounds(CachedQueryBounds.QueryBounds, InstanceHandle, InstanceTransform);
			
			// the only case we care about, representation bounds overlap without overlapping the actual instance location
			if (OverlapResult == EInsideBoundsTestResult::OverlapBounds && bTestActorsIfSpawned)
			{
				// we want to check if the given entity has an actor representation, and if so then test the actor itself
				UInstancedActorsData& OwningInstanceData = InstanceHandle.GetInstanceActorDataChecked();
				if (AActor* Actor = Manager->GetActorForInstance(OwningInstanceData, InstanceHandle.GetIndex()))
				{
					bHasInstance = false;

					TArray<UPrimitiveComponent*> OutComponents;
					Actor->GetComponents(UPrimitiveComponent::StaticClass(), OutComponents, /*bIncludeFromChildActors=*/true);
					for (UPrimitiveComponent* Component : OutComponents)
					{
						if (Component->OverlapComponent(CachedQueryBounds.Center, FQuat::Identity, CachedQueryBounds.CollistionShape))
						{
							bHasInstance = true;
							break;
						}
					}
				}
				else
				{
					// if the bounds overlap but there's no actor we need to say it's a hit, since we cannot rule that out.
					bHasInstance = true;
				}
			}
			else 
			{
				bHasInstance = (OverlapResult != EInsideBoundsTestResult::NotInside);
			}
				
			UE_IFVLOG
			(
				if (bHasInstance || OverlapResult == EInsideBoundsTestResult::OverlapBounds)
				{
					const FBox InstancedActorBounds = InstanceHandle.InstancedActorData->CachedLocalBounds.TransformBy(InstanceTransform);
					UE_VLOG_BOX(Manager, LogInstancedActors, Log, InstancedActorBounds, bHasInstance ? FColor::Red : FColor::Green
						, TEXT("Instance of class %s"), *GetNameSafe(InstanceHandle.InstancedActorData->ActorClass));
				}
			);

			const bool bContinue = !bHasInstance;
			return bContinue;
		}
		, IterationContext, InstancedActorDataMask);

	return bHasInstance;
}

void AInstancedActorsManager::AuditInstances(FOutputDevice& Ar, bool bDebugDraw, float DebugDrawDuration) const
{
	UWorld* World = GetWorld();
	const bool bInGameWorld = World->IsGameWorld();

	FRandomStream RandomStream(GetUniqueID());

#if WITH_EDITOR
	Ar.Logf(TEXT("%s (%s)"), *GetActorLabel(), *GetName());
#else
	Ar.Logf(TEXT("%s"), *GetName());
#endif

	Ar.Logf(TEXT("\tLevel: %s"), *GetLevel()->GetPathName());
	Ar.Logf(TEXT("\tLevel Transform: %s"), *GetLevelTransform().ToString());
	Ar.Logf(TEXT("\tLocation: %s"), *GetActorLocation().ToString());
	Ar.Logf(TEXT("\tNum Instances: %d"), GetNumValidInstances());
#if WITH_EDITOR
	Ar.Logf(TEXT("\tRuntime grid: %s"), *GetRuntimeGrid().ToString());
#endif

#if UE_ENABLE_DEBUG_DRAWING
	if (bDebugDraw)
	{
		// Draw manager center and extent
		FVector BoundsCenter;
		FVector BoundsExtent;
		GetActorBounds(/*bOnlyCollidingComponents*/ false, BoundsCenter, BoundsExtent);
		DrawDebugBox(World, BoundsCenter, BoundsExtent, FColor::White, /*bPersistentLines*/ DebugDrawDuration == -1.0f, DebugDrawDuration);
		DrawDebugPoint(World, GetActorLocation(), 100.0f, FColor::White, /*bPersistentLines*/ DebugDrawDuration == -1.0f, DebugDrawDuration);

#if WITH_EDITOR
		// Draw streaming bounds
		FBox RuntimeBounds;
		FBox EditorBounds;
		GetStreamingBounds(RuntimeBounds, EditorBounds);
		DrawDebugBox(World, RuntimeBounds.GetCenter(), RuntimeBounds.GetExtent(), FColor::Orange, /*bPersistentLines*/ DebugDrawDuration == -1.0f, DebugDrawDuration);
#endif // WITH_EDITOR
	}
#endif // UE_ENABLE_DEBUG_DRAWING

	const FVector ManagerLocation = GetActorLocation();
	const FTransform& ManagerTransform = GetActorTransform();
	const bool bApplyManagerTranslationOnly = (GetActorQuat().IsIdentity() && GetActorScale().Equals(FVector::OneVector));
	for (UInstancedActorsData* InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		Ar.Logf(TEXT("\t%s"), *InstanceData->GetDebugName(/*bCompact*/ true));
		if (bInGameWorld)
		{
			const FInstancedActorsSettings* Settings = InstanceData->GetSettingsPtr<const FInstancedActorsSettings>();
			Ar.Logf(TEXT("\t\tSettings: %s"), Settings ? *Settings->DebugToString() : TEXT("?"));
		}
		Ar.Logf(InstanceData->NumValidInstances > 0 ? ELogVerbosity::Log : ELogVerbosity::Warning, TEXT("\t\tNum Instances: %u"), InstanceData->NumValidInstances);
		if (InstanceData->GetNumFreeInstances() > 0)
		{
			Ar.Logf(ELogVerbosity::Warning, TEXT("\t\tNum Free Instances: %d - these incur extra runtime cost! Consider running IA.CompactInstances console command"), InstanceData->GetNumFreeInstances());
		}
		if (!InstanceData->Bounds.IsValid)
		{
			Ar.Logf(ELogVerbosity::Error, TEXT("\t\t%s has invalid bounds (%s)"), *InstanceData->GetDebugName(/*bCompact*/ false), *InstanceData->Bounds.ToString());
		}
		else
		{
			Ar.Logf(TEXT("\t\tLocal Bounds: %s"), *InstanceData->Bounds.ToString());
		}

		for (uint8 VisualizationIndex = 0; VisualizationIndex < InstanceData->InstanceVisualizations.Num(); ++VisualizationIndex)
		{
			if (const FInstancedActorsVisualizationInfo* Visualization = InstanceData->GetVisualization(VisualizationIndex))
			{
				FString VisualizationString;
				FInstancedActorsVisualizationInfo::StaticStruct()->ExportText(VisualizationString, Visualization, /*Defaults*/ nullptr, /*OwnerObject*/ InstanceData, PPF_None, /*ExportRootScope*/ nullptr);
				Ar.Logf(TEXT("\t\tVisualization %u: %s"), VisualizationIndex, *VisualizationString);
			}
		}

		const int32 NumDeltas = InstanceData->InstanceDeltas.GetInstanceDeltas().Num();
		if (NumDeltas > 0)
		{
			Ar.Logf(TEXT("\t\tNum Deltas: %d (Destroyed: %u, Lifecycle Phases: %u)"), NumDeltas, InstanceData->InstanceDeltas.GetNumDestroyedInstanceDeltas(), InstanceData->InstanceDeltas.GetNumLifecyclePhaseDeltas());
		}

#if UE_ENABLE_DEBUG_DRAWING
		if (bDebugDraw)
		{
			FColor InstanceTypeColor = InstanceData->ActorClass ? FColor::MakeRandomSeededColor(InstanceData->ActorClass->GetUniqueID()) : FColor::Black;

			// Draw random colored point for each instance with 20cm jitter to show overlapped instances
			for (const FTransform& InstanceTransform : InstanceData->InstanceTransforms)
			{
				if (UE::InstancedActors::Utils::IsValidInstanceTransform(InstanceTransform))
				{
					FVector WorldLocation = bApplyManagerTranslationOnly ? ManagerLocation + InstanceTransform.GetLocation() : ManagerTransform.TransformPosition(InstanceTransform.GetLocation());
					FVector JitteredWorldLocation = WorldLocation + RandomStream.VRand() * 20.0f;
					FColor InstanceColor = FLinearColor(RandomStream.GetFraction(), RandomStream.GetFraction(), RandomStream.GetFraction()).ToFColor(true);
					DrawDebugLine(World, WorldLocation, JitteredWorldLocation, InstanceColor, /*bPersistentLines*/ DebugDrawDuration == -1.0f, DebugDrawDuration);
					DrawDebugPoint(World, JitteredWorldLocation, 50.0f, InstanceTypeColor, /*bPersistentLines*/ DebugDrawDuration == -1.0f, DebugDrawDuration);
				}
			}
		}
#endif
	}
}

void AInstancedActorsManager::CompactInstances(FOutputDevice& Ar)
{
	if (const UWorld* World = GetWorld(); World && World->IsGameWorld())
	{
		Ar.Logf(ELogVerbosity::Warning, TEXT("Instance compaction is not supported in game worlds"));
		return;
	}

	Modify();

	for (UInstancedActorsData* InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		const int32 NumFreeInstances = InstanceData->GetNumFreeInstances();
		if (NumFreeInstances > 0)
		{
			Ar.Logf(TEXT("Compacting %s by fully removing %d free indices"), *InstanceData->GetDebugName(), InstanceData->GetNumFreeInstances());

			int32 NumInstancesRemoved = 0;
			for (int32 Index = 0; Index < InstanceData->InstanceTransforms.Num();)
			{
				if (!UE::InstancedActors::Utils::IsValidInstanceTransform(InstanceData->InstanceTransforms[Index]))
				{
					InstanceData->InstanceTransforms.RemoveAtSwap(Index);
					++NumInstancesRemoved;
				}
				else
				{
					++Index;
				}
			}
			check(NumInstancesRemoved == NumFreeInstances);

			InstanceData->NumValidInstances = InstanceData->InstanceTransforms.Num();

#if WITH_EDITOR
			InstanceData->RepopulateEditorInstancePreviews();
#endif
		}
	}
}

int32 AInstancedActorsManager::GetNumValidInstances() const
{
	int32 InstanceCountTotal = 0;
	for (UInstancedActorsData* InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		InstanceCountTotal += InstanceData->NumValidInstances;
	}

	return InstanceCountTotal;
}

bool AInstancedActorsManager::HasAnyValidInstances() const
{
	for (UInstancedActorsData* InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		if (InstanceData->NumValidInstances > 0)
		{
			return true;
		}
	}

	return false;
}

bool AInstancedActorsManager::IsValidInstance(const FInstancedActorsInstanceHandle& InstanceHandle) const
{
	return InstanceHandle.IsValid() && InstanceHandle.GetManager() == this && InstanceHandle.InstancedActorData->IsValidInstance(InstanceHandle);
}

void AInstancedActorsManager::AddModifierVolume(UInstancedActorsModifierVolumeComponent& ModifierVolume)
{
	check(!ModifierVolumes.Contains(&ModifierVolume));

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	UE_LOGF(LogInstancedActors, Verbose, "%ls @ %ls adding modifier volume %ls @ %ls", *GetPathName(), *GetActorLocation().ToString(), *ModifierVolume.GetReadableName(), *ModifierVolume.GetComponentLocation().ToString());
#endif

	ModifierVolumes.Add(&ModifierVolume);
	PendingModifierVolumes.Add(true);
	PendingModifierVolumeModifiers.Add(TBitArray<>(true, ModifierVolume.Modifiers.Num()));

	ModifierVolume.OnAddedToManager(*this);

	// If this volume is being added latently after InitializeModifyAndSpawnEntities, it will have missed
	// TryRunPendingModifiers so re-run this now. Prior to InitializeModifyAndSpawnEntities we simply
	// register the volume as pending for later processing in InitializeModifyAndSpawnEntities.
	if (HasSpawnedEntities())
	{
		TryRunPendingModifiers();
	}
}

void AInstancedActorsManager::RemoveModifierVolume(UInstancedActorsModifierVolumeComponent& ModifierVolume)
{
	check(ModifierVolumes.Contains(&ModifierVolume));

#if WITH_INSTANCEDACTORS_DEBUG
	UE_LOGF(LogInstancedActors, Verbose, "%ls @ %ls removing modifier volume %ls @ %ls", *GetPathName(), *GetActorLocation().ToString(), *ModifierVolume.GetReadableName(), *ModifierVolume.GetComponentLocation().ToString());
#endif

	int32 ModifierVolumeIndex = ModifierVolumes.IndexOfByKey(&ModifierVolume);
	ModifierVolumes.RemoveAtSwap(ModifierVolumeIndex);
	PendingModifierVolumes.RemoveAtSwap(ModifierVolumeIndex);
	PendingModifierVolumeModifiers.RemoveAtSwap(ModifierVolumeIndex);

	ModifierVolume.OnRemovedFromManager(*this);
}

bool AInstancedActorsManager::HasModifierVolume(const UInstancedActorsModifierVolumeComponent& ModifierVolume) const
{
	return ModifierVolumes.Contains(&ModifierVolume);
}

void AInstancedActorsManager::RemoveAllModifierVolumes()
{
	for (TWeakObjectPtr<UInstancedActorsModifierVolumeComponent> WeakVolumeComponent : ModifierVolumes)
	{
		if (UInstancedActorsModifierVolumeComponent* VolumeComponent = WeakVolumeComponent.Get())
		{
			VolumeComponent->OnRemovedFromManager(*this);
		}
	}
	
	ModifierVolumes.Reset();
	PendingModifierVolumes.Reset();
	PendingModifierVolumeModifiers.Reset();
}

void AInstancedActorsManager::TryRunPendingModifiers()
{
	TGuardValue<bool> IterationGuard(bIsIteratingInstanceData, true);

	for (TBitArray<>::FIterator PendingModifierVolumeIt(PendingModifierVolumes); PendingModifierVolumeIt; ++PendingModifierVolumeIt)
	{
		if (PendingModifierVolumeIt.GetValue())
		{
			const int32 ModifierVolumeIndex = PendingModifierVolumeIt.GetIndex();
			check(ModifierVolumes.IsValidIndex(ModifierVolumeIndex));
			UInstancedActorsModifierVolumeComponent* PendingModifierVolume = ModifierVolumes[ModifierVolumeIndex].Get();
			if (ensure(IsValid(PendingModifierVolume)))
			{
				check(PendingModifierVolumeModifiers.IsValidIndex(ModifierVolumeIndex));
				TBitArray<>& PendingModifiers = PendingModifierVolumeModifiers[ModifierVolumeIndex];

				const bool bRanAllPendingModifiers = PendingModifierVolume->TryRunPendingModifiers(*this, PendingModifiers);

				// Clear whole volume dirty state (false) if all modifiers ran, set dirty (true) otherwise
				PendingModifierVolumeIt.GetValue() = !bRanAllPendingModifiers;
			}
		}
	}
}

FBox AInstancedActorsManager::CalculateBounds(TSubclassOf<AActor> ActorClass)
{
	if (const UStaticMeshComponent* SourceStaticMeshComponent = AActor::GetActorClassDefaultComponent<UStaticMeshComponent>(ActorClass))
	{
		if (UStaticMesh* StaticMesh = SourceStaticMeshComponent->GetStaticMesh())
		{
			return StaticMesh->GetBoundingBox();
		}
	}

	// Return 0-sized valid bounds for non-mesh assets so we can still instance them by
	// location.
	return FBox(FVector::ZeroVector, FVector::ZeroVector);
}

void AInstancedActorsManager::UpdateInstanceStats(int32 InstanceCount, EInstancedActorsBulkLOD LODMode, bool Increment)
{
#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	InstanceCount = Increment ? InstanceCount : -InstanceCount;

	// dec stats on current render mode
	switch (LODMode)
	{
	case EInstancedActorsBulkLOD::Detailed:
	{
		INC_DWORD_STAT_BY(STAT_DetailedInstanceCount, InstanceCount);
		break;
	}
	case EInstancedActorsBulkLOD::Medium:
	{
		INC_DWORD_STAT_BY(STAT_MediumInstanceCount, InstanceCount);
		break;
	}
	case EInstancedActorsBulkLOD::Low:
	{
		INC_DWORD_STAT_BY(STAT_LowLODInstanceCount, InstanceCount);
		break;
	}
	case EInstancedActorsBulkLOD::Off:
	{
		INC_DWORD_STAT_BY(STAT_OffInstanceCount, InstanceCount);
		break;
	}
	}
#endif // !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
}

void AInstancedActorsManager::RequestPersistentDataSave()
{
	if (!UE::InstancedActors::CVars::bEnablePersistence)
	{
		return;
	}

	RequestActorSave(this);
}

void AInstancedActorsManager::OnPersistentDataRestored()
{
	TGuardValue<bool> IterationGuard(bIsIteratingInstanceData, true);

	if (!UE::InstancedActors::CVars::bEnablePersistence)
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(AInstancedActorsManager::OnPersistentDataRestored);

	for (TObjectPtr<UInstancedActorsData> InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}

		InstanceData->OnPersistentDataRestored();
	}
}

FBox AInstancedActorsManager::CalculateLocalInstanceBounds() const
{
	FBox Bounds(ForceInit);
	for (TObjectPtr<UInstancedActorsData> InstanceData : PerActorClassInstanceData)
	{
		if (!InstanceData)
		{
			continue;
		}
		Bounds += InstanceData->Bounds;
	}
	return Bounds;
}

void AInstancedActorsManager::RegisterInstanceDatasComponents(const UInstancedActorsData& InstanceData, TConstArrayView<TObjectPtr<UInstancedStaticMeshComponent>> Components)
{
	const int32 InstanceDataIndex = PerActorClassInstanceData.IndexOfByKey(&InstanceData);
	if (!ensureMsgf(InstanceDataIndex != INDEX_NONE, TEXT("%s: cannot register components for %s not stored in this manager"), *GetPathName(), *InstanceData.GetPathName()))
	{
		return;
	}
	for (TObjectPtr<UInstancedStaticMeshComponent> Component : Components)
	{
		ISMComponentToInstanceDataMap.Add(Component, InstanceDataIndex);
	}
}

void AInstancedActorsManager::UnregisterInstanceDatasComponent(UInstancedStaticMeshComponent& Component)
{
	// Replication detach may already have retired the component routing
	ISMComponentToInstanceDataMap.Remove(&Component);
}

void AInstancedActorsManager::CreateISMComponents(const FInstancedActorsVisualizationDesc& VisualizationDesc, FConstSharedStruct SharedSettings
	, TArray<TObjectPtr<UInstancedStaticMeshComponent>>& OutComponents, const bool bEditorPreviewISMCs)
{
	const bool bEnableInstanceCollision = (GetNetMode() == NM_Client) 
		? UE::InstancedActors::CVars::bInstanceCollisionsOnClient
		: UE::InstancedActors::CVars::bInstanceCollisionsOnServer;

	const FInstancedActorsSettings* Settings = SharedSettings.GetPtr<const FInstancedActorsSettings>();

	for (const FISMComponentDescriptor& ISMCDescriptor : VisualizationDesc.ISMComponentDescriptors)
	{
		UInstancedStaticMeshComponent* ISMComponent = NewObject<UInstancedStaticMeshComponent>(this);
		// the following two checks are meant to catch unexpected reuse of existing UInstancedStaticMeshComponent (which can happen if the generated name is being used already).
		checkf(ISMComponent->GetOwner() == this, TEXT("Newly created ISM component seems to be a reused one - it has a different owner,\nexpected: %s,\nactual: %s"), *GetNameSafe(ISMComponent->GetOwner()), *GetName());
		checkf(ISMComponent->GetAttachParent() == nullptr, TEXT("Newly created ISM component already has a non-null attach parent: %s"), *ISMComponent->GetAttachParent()->GetName());

		ISMCDescriptor.InitComponent(ISMComponent);

		// IA enforced overrides
		ISMComponent->SetMobility(EComponentMobility::Stationary);
		ISMComponent->SetupAttachment(RootComponent);

		// @todo Add support for non-replay NM_Standalone where we should use bInstanceCollisionsOnServer
		ISMComponent->bDisableCollision = !bEnableInstanceCollision;

		// Note: The base profile doesn't use Physics, only Query, but some use cases might rely on physics
		// so we need the IAM's to ensure that is turned on.
		// Note: Setting both bDisableCollision and ECollisionEnabled::NoCollision when disabling collision, to
		// 		 avoid confusion of conflicting values.
		ISMComponent->SetCollisionEnabled(bEnableInstanceCollision ? ECollisionEnabled::QueryAndPhysics : ECollisionEnabled::NoCollision);

		// Use conservative bounds to decrease bounds calculation cost when we have high instance counts.
		ISMComponent->SetUseConservativeBounds(true);
		// Compute fast local bounds works with the above setting so that the conservative bounds are used wheen calculating local bounds.
		ISMComponent->bComputeFastLocalBounds = true;

		static FName NAME_StatsCategoryLightWeightInstance("LightWeightInstance");
		ISMComponent->SetMeshDrawCommandStatsCategory(NAME_StatsCategoryLightWeightInstance);

		// Set the default world position offset disable distance
		ISMComponent->WorldPositionOffsetDisableDistance = UE::InstancedActors::CVars::WorldPositionOffsetDisableDistance * UE::InstancedActors::CVars::WorldPositionOffsetDisableDistanceScale;

		// Settings overrides
		ensureMsgf(Settings != nullptr || bEditorPreviewISMCs, TEXT("CreateISMComponents called for runtime component creation without FInstancedActorsSettings"));
		if (Settings)
		{
			if (Settings->bOverride_bCanEverAffectNavigation)
			{
				ISMComponent->SetCanEverAffectNavigation(Settings->bCanEverAffectNavigation);
			}
			else
			{
				// By default IAMs should affect navigation.
				ISMComponent->SetCanEverAffectNavigation(true);
			}

			// Optional settings
			if (Settings->bOverride_bInstancesCastShadows)
			{
				ISMComponent->SetCastShadow(Settings->bInstancesCastShadows);
			}

			if (Settings->bOverride_WorldPositionOffsetDisableDistance)
			{
				ISMComponent->WorldPositionOffsetDisableDistance = Settings->WorldPositionOffsetDisableDistance * UE::InstancedActors::CVars::WorldPositionOffsetDisableDistanceScale;
			}

			if (Settings->bOverride_AffectDistanceFieldLighting)
			{
				ISMComponent->bAffectDistanceFieldLighting = Settings->GetAffectDistanceFieldLighting();
			}
		}

		if (UE::InstancedActors::CVars::bOverrideCastFarShadow)
		{
			ISMComponent->bCastFarShadow = ISMComponent->bAffectDistanceFieldLighting;
		}

		// Editor preview overrides
		if (bEditorPreviewISMCs)
		{
			SetUpEditorPreviewISMComponent(ISMComponent);
		}

		ISMComponent->PrecachePSOs();

		ISMComponent->RegisterComponent();

		OutComponents.Add(ISMComponent);
	}
}

void AInstancedActorsManager::SetUpEditorPreviewISMComponent(TNotNull<UInstancedStaticMeshComponent*> ISMComponent)
{
#if WITH_EDITORONLY_DATA
	ISMComponent->SetIsVisualizationComponent(false);
#endif //WITH_EDITORONLY_DATA
	ISMComponent->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	ISMComponent->bSelectable = true;
	ISMComponent->bHasPerInstanceHitProxies = true;
	ISMComponent->bIsEditorOnly = true;
}

//-----------------------------------------------------------------------------
// AInstancedActorsManager IActorInstanceManagerInterface overrides
//-----------------------------------------------------------------------------
int32 AInstancedActorsManager::ConvertCollisionIndexToInstanceIndex(int32 InIndex, const UPrimitiveComponent* RelevantComponent) const
{
	QUICK_SCOPE_CYCLE_COUNTER(IA_ConvertCollisionIndexToInstanceIndex);

	// Plain CVar and index reads, safe before the thread gate so disabled hydration never warns
	if (UE::InstancedActors::CVars::bInstantHydrationViaPhysicsQueriesEnabled == false || InIndex == INDEX_NONE)
	{
		return INDEX_NONE;
	}

	if (!IsInGameThread() && !IsInParallelGameThread())
	{
		static std::atomic<bool> bLoggedOffThreadResolve{false};
		if (!bLoggedOffThreadResolve.exchange(true, std::memory_order_relaxed))
		{
			// Do not inspect UObjects on the rejected worker thread
			UE_LOGF(LogInstancedActors, Warning, "Rejected off-thread InstancedActors collision resolve (manager=%p, component=%p, index=%d), callers must run on the game thread or a tagged parallel game thread", this, RelevantComponent, InIndex);
		}
		return INDEX_NONE;
	}

#if WITH_EDITOR
	const UWorld* World = GetWorld();
	if (World != nullptr && !World->IsGameWorld())
	{
		// In Editor non-game worlds the manager relies only EditorPreviewISMComponents
		// and InstancedActorData doesn't have InstanceVisualizations created.
		return INDEX_NONE;
	}
#endif // WITH_EDITOR

	checkf(RelevantComponent, TEXT("RelevantComponent is required to not be null for Instanced Actors"));

	const UInstancedStaticMeshComponent* AsISMComponent = Cast<UInstancedStaticMeshComponent>(RelevantComponent);
	if (AsISMComponent == nullptr)
	{
		return INDEX_NONE;
	}

	if (const int32* InstanceDataIndex = ISMComponentToInstanceDataMap.Find(AsISMComponent))
	{
		check(PerActorClassInstanceData.IsValidIndex(*InstanceDataIndex));
		if (!PerActorClassInstanceData[*InstanceDataIndex])
		{
			return INDEX_NONE;
		}
		const int32 EntityIndex = PerActorClassInstanceData[*InstanceDataIndex]->GetEntityIndexFromCollisionIndex(*AsISMComponent, InIndex);
		return EntityIndex != INDEX_NONE
			? FInstancedActorsInstanceIndex::BuildCompositeIndex(*InstanceDataIndex, EntityIndex)
			: INDEX_NONE;
	}

	return INDEX_NONE;
}

AActor* AInstancedActorsManager::FindActorInternal(const FActorInstanceHandle& Handle, FMassEntityView& OutEntityView, const bool bEnsureOnMissingInstanceDataOrMassEntity) const
{
#if WITH_EDITOR
	const UWorld* World = GetWorld();
	if (World != nullptr && !World->IsGameWorld() && Handle.IsValid() == false)
	{
		// In Editor non-game worlds the manager only creates preview ISM components which
		// are not fully setup with Mass so we simply return this manager as the instance's actor.
		return const_cast<AInstancedActorsManager*>(this);
	}
#endif // WITH_EDITOR

	if (UE::InstancedActors::CVars::bInstantHydrationViaPhysicsQueriesEnabled == false || Handle.IsValid() == false)
	{
		return nullptr;
	}

	if (AActor* CachedActor = Handle.GetCachedActor())
	{
		return CachedActor;
	}

	if (IsNetMode(NM_Client))
	{
		// On clients, where we don't spawn actors directly, we simply return this manager as the
		// instance's actor.
		return const_cast<AInstancedActorsManager*>(this);
	}

	const int32 CompositeIndex = Handle.GetInstanceIndex();
	const int32 InstancedActorDataIndex = FInstancedActorsInstanceIndex::ExtractInstanceDataID(CompositeIndex);
	const FInstancedActorsInstanceIndex InternalInstanceIndex = FInstancedActorsInstanceIndex(FInstancedActorsInstanceIndex::ExtractInternalInstanceIndex(CompositeIndex));

	if (PerActorClassInstanceData.IsValidIndex(InstancedActorDataIndex) && PerActorClassInstanceData[InstancedActorDataIndex])
	{
		const UInstancedActorsData* InstanceData = PerActorClassInstanceData[InstancedActorDataIndex];
		check(IsValid(InstanceData));

		if (InstanceData->CanHydrate())
		{
			const FMassEntityHandle EntityHandle = InstanceData->GetEntityHandleForIndex(InternalInstanceIndex);
			// note that it's possible that InternalInstanceIndex points at a no-longer-valid entity, if
			// the entity got already destroyed due to other responses to the physics query that
			// generated the given FActorInstanceHandle handle. This can easily be reproduced if actors
			// get destroyed as a result of being hit.
			if (EntityHandle.IsValid())
			{
				const FMassEntityManager& EntityManager = GetMassEntityManagerChecked();
				OutEntityView = FMassEntityView::TryMakeView(EntityManager, EntityHandle);
				if (OutEntityView.IsValid())
				{
					if (FMassActorFragment* ActorFragment = OutEntityView.GetFragmentDataPtr<FMassActorFragment>())
					{
						return ActorFragment->GetMutable();
					}
				}
#if DO_ENSURE
				else
				{
					ensureMsgf(!bEnsureOnMissingInstanceDataOrMassEntity, TEXT("Unable to fetch a valid FMassEntityView for entity handle [%s]"), *EntityHandle.DebugGetDescription());
				}
#endif // DO_ENSURE
			}
		}
	}
#if DO_ENSURE
	else
	{
		ensureMsgf(!bEnsureOnMissingInstanceDataOrMassEntity, TEXT("Unable to fetch a valid UInstancedActorsData for index [%d]"), InstancedActorDataIndex);
	}
#endif // DO_ENSURE

	return nullptr;
}

AActor* AInstancedActorsManager::GetActorForInstance(const UInstancedActorsData& InstanceData, const int32 InstancedActorIndex) const
{
	const FMassEntityHandle EntityHandle = InstanceData.GetEntityHandleForIndex(InstancedActorIndex);
	// note that it's possible that InstancedActorIndex points at a no-longer-valid entity
	if (EntityHandle.IsValid())
	{
		const FMassEntityManager& EntityManager = GetMassEntityManagerChecked();
		if (FMassActorFragment* ActorFragment = EntityManager.GetFragmentDataPtr<FMassActorFragment>(EntityHandle))
		{
			return ActorFragment->GetMutable();
		}
	}
	return nullptr;
}

AActor* AInstancedActorsManager::FindActor(const FActorInstanceHandle& Handle)
{
	FMassEntityView EntityView;
	return FindActorInternal(Handle, EntityView, /*bEnsureOnMissingInstanceDataOrMassEntity=*/false);
}

AActor* AInstancedActorsManager::FindOrCreateActor(const FActorInstanceHandle& Handle)
{
	FMassEntityView EntityView;
	AActor* Actor = FindActorInternal(Handle, EntityView, /*bEnsureOnMissingInstanceDataOrMassEntity=*/true);

	// Create missing actor from Mass if we have a valid EntityView
	if (Actor == nullptr && EntityView.IsValid())
	{
#if WITH_INSTANCEDACTORS_DEBUG
		{
			const int32 CompositeIndex = Handle.GetInstanceIndex();
			const int32 InstancedActorDataIndex = FInstancedActorsInstanceIndex::ExtractInstanceDataID(CompositeIndex);
			const FInstancedActorsInstanceIndex InternalInstanceIndex = FInstancedActorsInstanceIndex(FInstancedActorsInstanceIndex::ExtractInternalInstanceIndex(CompositeIndex));
			const UInstancedActorsData* InstanceData = PerActorClassInstanceData.IsValidIndex(InstancedActorDataIndex) ? PerActorClassInstanceData[InstancedActorDataIndex].Get() : nullptr;
			ensureMsgf(InstanceData && InstanceData->CanHydrate()
				, TEXT("We're about to spawn an actor while the relevant IAD %s has been configured to not hydrate its instances")
				, InstanceData ? *InstanceData->GetDebugName() : TEXT("NONE"));
		}
#endif // WITH_INSTANCEDACTORS_DEBUG

		UMassRepresentationSubsystem* RepresentationSubsystem = EntityView.GetSharedFragmentData<FMassRepresentationSubsystemSharedFragment>().GetRepresentationSubsystem();
		const FMassRepresentationParameters& RepresentationParams = EntityView.GetConstSharedFragmentData<FMassRepresentationParameters>();
		UInstancedActorsRepresentationActorManagement* RepresentationActorManagement = CastChecked<UInstancedActorsRepresentationActorManagement>(RepresentationParams.GetCachedRepresentationActorManagement());

		Actor = RepresentationActorManagement->FindOrInstantlySpawnActor(*RepresentationSubsystem, GetMassEntityManagerChecked(), EntityView);

#if DO_ENSURE
		if (Actor == nullptr)
		{
			const int32 CompositeIndex = Handle.GetInstanceIndex();
			const int32 InstancedActorDataIndex = FInstancedActorsInstanceIndex::ExtractInstanceDataID(CompositeIndex);
			const FInstancedActorsInstanceIndex InternalInstanceIndex = FInstancedActorsInstanceIndex(FInstancedActorsInstanceIndex::ExtractInternalInstanceIndex(CompositeIndex));
			const UInstancedActorsData* InstanceData = PerActorClassInstanceData[InstancedActorDataIndex];
			ensureMsgf(Actor, TEXT("Failed spawning actor for %s actor instance handle %d (Instance Index: %d)"), *InstanceData->GetDebugName(), CompositeIndex, InternalInstanceIndex.GetIndex());
		}
#endif // DO_ENSURE
	}

	// If we failed to spawn an actor, return ourselves as the hit / overlapped actor for InstanceHandle.
	// @todo Validate with Mieszko if this comment is wrong or if the return value should be 'this' if Actor is still nullptr
	return Actor;
}

UClass* AInstancedActorsManager::GetRepresentedClass(const int32 InstanceIndex) const
{
	if (UE::InstancedActors::CVars::bInstantHydrationViaPhysicsQueriesEnabled == false || InstanceIndex == INDEX_NONE)
	{
		return nullptr;
	}

	// On clients, where we don't spawn actors directly, we simply return this manager as the
	// FActorInstanceHandle's actor.
	if (IsNetMode(NM_Client))
	{
		return GetClass();
	}

	const int32 InstanceDataID = FInstancedActorsInstanceIndex::ExtractInstanceDataID(InstanceIndex);
	return ensure(PerActorClassInstanceData.IsValidIndex(InstanceDataID)) && PerActorClassInstanceData[InstanceDataID]
		? PerActorClassInstanceData[InstanceDataID]->ActorClass
		: nullptr;
}

ULevel* AInstancedActorsManager::GetLevelForInstance(const int32 InstanceIndex) const
{
	return GetLevel();
}

FTransform AInstancedActorsManager::GetTransform(const FActorInstanceHandle& Handle) const
{
	if (AActor* CachedActor = Handle.GetCachedActor())
	{
		return CachedActor->GetTransform();
	}

	return FTransform();
}

// END AInstancedActorsManager IActorInstanceManagerInterface overrides

//~ Begin ISMInstanceManager Overrides

FText AInstancedActorsManager::GetSMInstanceDisplayName(const FSMInstanceId& InstanceId) const
{
#if WITH_EDITOR
	FText TypeName = InstanceId.ISMComponent ? FText::FromString(InstanceId.ISMComponent->GetName()) : FText();
	FText OwnerDisplayName = FText::FromString(GetActorLabel());

	const FInstancedActorsInstanceHandle InstanceHandle = ActorInstanceHandleFromFSMInstanceId(InstanceId);
	if (ensure(InstanceHandle.IsValid()))
	{
		const UInstancedActorsData& InstanceData = InstanceHandle.GetInstanceActorDataChecked();
		OwnerDisplayName = FText::FromString(InstanceData.GetManagerChecked().GetActorLabel());

		FName TypeFName = InstanceData.ActorClass->GetFName();
		if (InstanceData.ActorClass->ClassGeneratedBy)
		{
			TypeFName = InstanceData.ActorClass->ClassGeneratedBy->GetFName();
		}
		TypeName = FText::FromName(TypeFName);
	}

	return FText::Format(NSLOCTEXT("InstancedActorsManager", "DisplayNameFmt", "{0}.{1}[{2}]"), OwnerDisplayName, TypeName, InstanceId.InstanceIndex);
#else
	return FText();
#endif
}

FText AInstancedActorsManager::GetSMInstanceTooltip(const FSMInstanceId& InstanceId) const
{
	// Not sure what would be better as a tool tip. This is useful at least since the names can get too long for the details panel.
	return GetSMInstanceDisplayName(InstanceId);
}

bool AInstancedActorsManager::CanEditSMInstance(const FSMInstanceId& InstanceId) const
{
#if WITH_EDITORONLY_DATA
	return !bLockInstanceLocation;
#else
	return false;
#endif
}

bool AInstancedActorsManager::CanMoveSMInstance(const FSMInstanceId& InstanceId, const ETypedElementWorldType InWorldType) const
{
#if WITH_EDITORONLY_DATA
	return !bLockInstanceLocation;
#else
	return false;
#endif
}

bool AInstancedActorsManager::GetSMInstanceTransform(const FSMInstanceId& InstanceId, FTransform& OutInstanceTransform, bool bWorldSpace) const
{
#if WITH_EDITOR
	const FInstancedActorsInstanceHandle InstanceHandle = ActorInstanceHandleFromFSMInstanceId(InstanceId);
	if (ensure(InstanceHandle.IsValid()))
	{
		const UInstancedActorsData& InstanceData = InstanceHandle.GetInstanceActorDataChecked();
		const FTransform InstanceTransform = InstanceData.InstanceTransforms[InstanceHandle.GetIndex()];
		OutInstanceTransform = bWorldSpace ? InstanceTransform * GetActorTransform() : InstanceTransform;
		return true;
	}
#endif

	return false;
}

bool AInstancedActorsManager::SetSMInstanceTransform(const FSMInstanceId& InstanceId, const FTransform& InstanceTransform, bool bWorldSpace, bool bMarkRenderStateDirty, bool bTeleport)
{
#if WITH_EDITOR
#if WITH_EDITORONLY_DATA
	if (bLockInstanceLocation)
	{
		return false;
	}
#endif

	// Don't allow people to move an IA outside of this IAMs streaming bounds.
	FBox RuntimeBounds;
	FBox EditorBounds;
	GetStreamingBounds(RuntimeBounds, EditorBounds);
	FTransform WorldTransform = bWorldSpace ? InstanceTransform : (InstanceTransform * GetActorTransform());
	if (!RuntimeBounds.IsInside(WorldTransform.GetLocation()))
	{
#if ENABLE_DRAW_DEBUG
		FColor BoundsColor(255, 20, 20, 125);
		DrawDebugSolidBox(GetWorld(), RuntimeBounds, BoundsColor, FTransform::Identity);
		DrawDebugBox(GetWorld(), RuntimeBounds.GetCenter(), RuntimeBounds.GetExtent(), FColor::Red);
#endif
		return false;
	}

	const FInstancedActorsInstanceHandle InstanceHandle = ActorInstanceHandleFromFSMInstanceId(InstanceId);
	if (ensure(InstanceHandle.IsValid()))
	{
		InstanceHandle.GetInstanceActorDataChecked().SetInstanceTransform(InstanceHandle, InstanceTransform, bWorldSpace);
		return true;
	}
#endif

	return false;
}

void AInstancedActorsManager::NotifySMInstanceMovementStarted(const FSMInstanceId& InstanceId)
{
#if WITH_EDITOR
	if (ensure(IsValid(InstanceId.ISMComponent)))
	{
		ISMInstanceManager* InstanceManager = InstanceId.ISMComponent;
		InstanceManager->NotifySMInstanceMovementStarted(InstanceId);
	}
#endif
}

void AInstancedActorsManager::NotifySMInstanceMovementOngoing(const FSMInstanceId& InstanceId)
{
#if WITH_EDITOR
	if (ensure(IsValid(InstanceId.ISMComponent)))
	{
		ISMInstanceManager* InstanceManager = InstanceId.ISMComponent;
		InstanceManager->NotifySMInstanceMovementOngoing(InstanceId);
	}
#endif
}

void AInstancedActorsManager::NotifySMInstanceMovementEnded(const FSMInstanceId& InstanceId)
{
#if WITH_EDITOR
	if (ensure(IsValid(InstanceId.ISMComponent)))
	{
		ISMInstanceManager* InstanceManager = InstanceId.ISMComponent;
		InstanceManager->NotifySMInstanceMovementEnded(InstanceId);
	}
#endif
}

void AInstancedActorsManager::NotifySMInstanceSelectionChanged(const FSMInstanceId& InstanceId, const bool bIsSelected)
{
#if WITH_EDITOR
	if (ensure(IsValid(InstanceId.ISMComponent)))
	{
		ISMInstanceManager* InstanceManager = InstanceId.ISMComponent;
		InstanceManager->NotifySMInstanceSelectionChanged(InstanceId, bIsSelected);
	}
#endif
}

bool AInstancedActorsManager::DeleteSMInstances(TArrayView<const FSMInstanceId> InstanceIds)
{
#if WITH_EDITOR
	Modify();
	for (const FSMInstanceId& InstanceId : InstanceIds)
	{
		if (ensure(IsValid(InstanceId.ISMComponent)))
		{
			InstanceId.ISMComponent->Modify();
		}

		const FInstancedActorsInstanceHandle InstanceHandle = ActorInstanceHandleFromFSMInstanceId(InstanceId);
		if (ensure(InstanceHandle.IsValid()))
		{
			RemoveActorInstance(InstanceHandle);
		}
	}
#endif
	return false;
}

bool AInstancedActorsManager::DuplicateSMInstances(TArrayView<const FSMInstanceId> InstanceIds, TArray<FSMInstanceId>& OutNewInstanceIds)
{
	bool bDidDuplicate = false;
#if WITH_EDITOR
	Modify();
	for (const FSMInstanceId& InstanceId : InstanceIds)
	{
		const FInstancedActorsInstanceHandle InstanceHandle = ActorInstanceHandleFromFSMInstanceId(InstanceId);
		if (ensure(InstanceHandle.IsValid()))
		{
			UInstancedActorsData& InstanceData = InstanceHandle.GetInstanceActorDataChecked();
			const FTransform InstanceTransform = InstanceData.InstanceTransforms[InstanceHandle.GetIndex()];
			FInstancedActorsInstanceHandle IAMHandle = InstanceData.AddInstance(InstanceTransform, false);
			OutNewInstanceIds.Add(FSMInstanceId{ InstanceId.ISMComponent, IAMHandle.GetIndex() });
			bDidDuplicate = true;
		}
	}
#endif
	return bDidDuplicate;
}

FInstancedActorsInstanceHandle AInstancedActorsManager::ActorInstanceHandleFromFSMInstanceId(const FSMInstanceId& InstanceId) const
{
	if (const int32* InstanceDataIndex = ISMComponentToInstanceDataMap.Find(InstanceId.ISMComponent))
	{
		UInstancedActorsData* const InstanceData = PerActorClassInstanceData.IsValidIndex(*InstanceDataIndex) ? PerActorClassInstanceData[*InstanceDataIndex].Get() : nullptr;
		if (ensure(InstanceData != nullptr) && ensure(InstanceId.InstanceIndex != INDEX_NONE))
		{
			return FInstancedActorsInstanceHandle(*InstanceData, FInstancedActorsInstanceIndex(InstanceId.InstanceIndex));
		}
	}

	UE_LOGF(LogInstancedActors, Error, "%ls - no Instanced Actor found for %ls index %d.", *GetPathName(), *InstanceId.ISMComponent->GetName(), InstanceId.InstanceIndex);
	return FInstancedActorsInstanceHandle();
}
//~ End ISMInstanceManager Overrides
