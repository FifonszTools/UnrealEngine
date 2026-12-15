// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassDebuggerSubsystem.h"
#include "Mass/Debugger.h"
#include "Mass/EntityManager.h"
#include "MassSimulationSubsystem.h"
#if WITH_MASSGAMEPLAY_DEBUG && WITH_EDITORONLY_DATA
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Mass/CommandBuffer.h"
#include "Mass/Commands.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityQuery.h"
#include "Mass/ExecutionContext.h"
#include "MassEntitySubsystem.h"
#include "Materials/MaterialInterface.h"
#include "Mesh/MassEngineDynamicISMGroupUtils.h"
#include "Mesh/MassEngineISMGroupUtils.h"
#endif // WITH_MASSGAMEPLAY_DEBUG && WITH_EDITORONLY_DATA

#include UE_INLINE_GENERATED_CPP_BY_NAME(MassDebuggerSubsystem)

// Register the FMassSystem wrapper so Mass processor subsystem requirements resolve to it.
UE_DEFINE_MASS_SUBSYSTEM_WRAPPER(UMassDebuggerSubsystem, FMassSystem_MassDebuggerSubsystem);

#if WITH_MASSGAMEPLAY_DEBUG
#if WITH_EDITORONLY_DATA
namespace UE::Mass::Debug::Private
{
	static FTransform ApplyDebugVisAlignment(const FTransform& EntityTransform)
	{
		// @todo: remove this code once the asset is exported with correct alignment SM_Mannequin.uasset
		FTransform AlignedTransform = EntityTransform;
		const FQuat FromEngineToSM(FVector::UpVector, -HALF_PI);
		AlignedTransform.SetRotation(FromEngineToSM * AlignedTransform.GetRotation());
		return AlignedTransform;
	}

	static bool AreTransformsEqual(const TConstArrayView<FTransform> Left, const TConstArrayView<FTransform> Right)
	{
		if (Left.Num() != Right.Num())
		{
			return false;
		}
		for (int32 Index = 0; Index < Left.Num(); ++Index)
		{
			if (!Left[Index].Equals(Right[Index], KINDA_SMALL_NUMBER))
			{
				return false;
			}
		}
		return true;
	}

	static FBoxSphereBounds ComputeDenseInstanceBounds(const UStaticMesh* StaticMesh, const TConstArrayView<FTransform> Transforms)
	{
		check(StaticMesh != nullptr);
		const FBox MeshBox = StaticMesh->GetBoundingBox();
		const int32 NumInstances = Transforms.Num();
		if (NumInstances == 0)
		{
			return FBoxSphereBounds(ForceInitToZero);
		}

		FBox LocalBox(ForceInit);
		if (MeshBox.IsValid)
		{
			for (const FTransform& Transform : Transforms)
			{
				LocalBox += MeshBox.TransformBy(Transform);
			}
		}
		else
		{
			for (const FTransform& Transform : Transforms)
			{
				LocalBox += Transform.GetLocation();
			}
		}

		return FBoxSphereBounds(LocalBox.IsValid ? LocalBox : FBox(ForceInitToZero));
	}
	static UMassEntitySubsystem* FindInitializedEntitySubsystem(const UWorld* World)
	{
		if (UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(World))
		{
			// Check subsystem initialization rather than World->bIsTearingDown so world teardown still destroys MassEngine groups.
			// Calls arriving after UMassEntitySubsystem::Deinitialize return nullptr.
			if (EntitySubsystem->GetInitializationState().bInitializeCalled)
			{
				return EntitySubsystem;
			}
		}
		return nullptr;
	}
} // namespace UE::Mass::Debug::Private
#endif // WITH_EDITORONLY_DATA

void UMassDebuggerSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Collection.InitializeDependency(UMassSimulationSubsystem::StaticClass());
	Super::Initialize(Collection);

	OnEntitySelectedHandle = FMassDebugger::OnEntitySelectedDelegate.AddUObject(this, &UMassDebuggerSubsystem::OnEntitySelected);

	OverrideSubsystemTraits<UMassDebuggerSubsystem>(Collection);
}

void UMassDebuggerSubsystem::PreDeinitialize()
{
#if WITH_EDITORONLY_DATA
	bIsDeinitializing = true;
	// Destroy MassEngine ISM group entities before SubsystemCollection::Deinitialize runs.
	// PreDeinitialize covers both Game/PIE worlds and Editor worlds destroyed without EndPlay.
	ClearDebugVisuals();
	DebugVisGatherQuery = FMassEntityQuery();
#endif // WITH_EDITORONLY_DATA
	Super::PreDeinitialize();
}

void UMassDebuggerSubsystem::Deinitialize()
{
	FMassDebugger::OnEntitySelectedDelegate.Remove(OnEntitySelectedHandle);
#if WITH_EDITORONLY_DATA
	bIsDeinitializing = true;
	ClearDebugVisuals();
	DebugVisGatherQuery = FMassEntityQuery();
	VisualDataGroups.Reset();
	VisualDataTable.Reset();
#endif // WITH_EDITORONLY_DATA
	Super::Deinitialize();
}

void UMassDebuggerSubsystem::OnEntitySelected(const FMassEntityManager& EntityManager, const FMassEntityHandle EntityHandle)
{
	if (EntityManager.GetWorld() == GetWorld())
	{
		SetSelectedEntity(EntityHandle);
	}
}

void UMassDebuggerSubsystem::ForEachShape(EMassEntityDebugShape Shape, const TFunctionRef<void(const FShapeDesc&)> Function) const
{
	UE_MT_SCOPED_READ_ACCESS(MTDetector);

	for (const FShapeDesc& Desc : Shapes[static_cast<uint8>(Shape)])
	{
		Function(Desc);
	}
}

void UMassDebuggerSubsystem::ResetDebugShapes()
{
	UE_MT_SCOPED_WRITE_ACCESS(MTDetector);

	// get ready to receive new debug info
	for (TArray<FShapeDesc>& Array : Shapes)
	{
		Array.Reset();
	}
}

void UMassDebuggerSubsystem::SetSelectedEntity(const FMassEntityHandle InSelectedEntity)
{
	UE_MT_SCOPED_WRITE_ACCESS(MTDetector);

	SelectedEntity = InSelectedEntity;
	SelectedEntityDetails.Empty();
}

void UMassDebuggerSubsystem::AppendSelectedEntityInfo(const FString& Info)
{
	UE_MT_SCOPED_WRITE_ACCESS(MTDetector);

	if (UpdateFrameNumber != GFrameNumber)
	{
		SelectedEntityDetails.Empty();
		UpdateFrameNumber = GFrameNumber;
	}

	SelectedEntityDetails += Info;
}

#if WITH_EDITORONLY_DATA
const FMassEntityManager* UMassDebuggerSubsystem::FindEntityManager() const
{
	const UMassEntitySubsystem* EntitySubsystem = UE::Mass::Debug::Private::FindInitializedEntitySubsystem(GetWorld());
	return EntitySubsystem != nullptr ? &EntitySubsystem->GetEntityManager() : nullptr;
}

FMassEntityManager* UMassDebuggerSubsystem::FindMutableEntityManager()
{
	UMassEntitySubsystem* EntitySubsystem = UE::Mass::Debug::Private::FindInitializedEntitySubsystem(GetWorld());
	return EntitySubsystem != nullptr ? &EntitySubsystem->GetMutableEntityManager() : nullptr;
}

uint16 UMassDebuggerSubsystem::AddDebugVisType(const FAgentDebugVisualization& Data)
{
	check(IsInGameThread());
	const int32 Index = VisualDataTable.Add(Data);
	VisualDataGroups.AddDefaulted();
	check(Index <= static_cast<int32>(MAX_int16));
	check(VisualDataGroups.Num() == VisualDataTable.Num());
	return static_cast<uint16>(Index);
}

void UMassDebuggerSubsystem::ClearDebugVisuals()
{
	check(IsInGameThread());
	FMassEntityManager* EntityManager = FindMutableEntityManager();
	for (FDebugVisGroupData& Group : VisualDataGroups)
	{
		if (Group.GroupEntity.IsValid() && EntityManager != nullptr)
		{
			UE::MassEngine::Mesh::DestroyISMGroupEntity(*EntityManager, Group.GroupEntity);
		}
		Group.GroupEntity = FMassEntityHandle();
		Group.PublishedTransforms.Reset();
		Group.ScratchTransforms.Reset();
		Group.bDirty = false;
		Group.bNeedsGather = false;
		Group.bHasValidMesh = false;
	}
}

UStaticMesh* UMassDebuggerSubsystem::GetDebugVisStaticMesh(const int32 VisualType) const
{
	check(IsInGameThread());
	if (!VisualDataTable.IsValidIndex(VisualType))
	{
		return nullptr;
	}

	UStaticMesh* Mesh = VisualDataTable[VisualType].Mesh.Get();
	return IsValid(Mesh) ? Mesh : nullptr;
}

int32 UMassDebuggerSubsystem::GetDebugVisGroupEntityCount() const
{
	check(IsInGameThread());
	const FMassEntityManager* EntityManager = FindEntityManager();
	if (EntityManager == nullptr)
	{
		return 0;
	}

	int32 Count = 0;
	for (const FDebugVisGroupData& Group : VisualDataGroups)
	{
		if (EntityManager->IsEntityActive(Group.GroupEntity))
		{
			++Count;
		}
	}
	return Count;
}

FMassEntityHandle UMassDebuggerSubsystem::GetDebugVisGroupEntity(const int32 VisualType) const
{
	check(IsInGameThread());
	return VisualDataGroups.IsValidIndex(VisualType) ? VisualDataGroups[VisualType].GroupEntity : FMassEntityHandle();
}

TConstArrayView<FTransform> UMassDebuggerSubsystem::GetDebugVisInstanceTransforms(const int32 VisualType) const
{
	check(IsInGameThread());
	if (!VisualDataGroups.IsValidIndex(VisualType))
	{
		return TConstArrayView<FTransform>();
	}
	return MakeConstArrayView(VisualDataGroups[VisualType].PublishedTransforms);
}

void UMassDebuggerSubsystem::MarkDebugVisTypeDirty(const int32 VisualType)
{
	check(IsInGameThread());
	if (bIsDeinitializing)
	{
		return;
	}
	if (VisualDataGroups.IsValidIndex(VisualType))
	{
		VisualDataGroups[VisualType].bNeedsGather = true;
		VisualDataGroups[VisualType].bDirty = true;
	}
}

bool UMassDebuggerSubsystem::HasDirtyDebugVisuals() const
{
	check(IsInGameThread());
	for (const FDebugVisGroupData& Group : VisualDataGroups)
	{
		if (Group.bDirty || Group.bNeedsGather)
		{
			return true;
		}
	}
	return false;
}

bool UMassDebuggerSubsystem::HasDebugVisTypes() const
{
	check(IsInGameThread());
	return !VisualDataTable.IsEmpty();
}

int32 UMassDebuggerSubsystem::GetNumDebugVisTypes() const
{
	check(IsInGameThread());
	return VisualDataTable.Num();
}

void UMassDebuggerSubsystem::BeginDebugVisGather()
{
	check(IsInGameThread());
	check(VisualDataGroups.Num() == VisualDataTable.Num());
	for (int32 TypeIndex = 0; TypeIndex < VisualDataGroups.Num(); ++TypeIndex)
	{
		FDebugVisGroupData& Group = VisualDataGroups[TypeIndex];
		Group.ScratchTransforms.Reset();
		Group.bHasValidMesh = IsValid(VisualDataTable[TypeIndex].Mesh.Get());
	}
}

void UMassDebuggerSubsystem::RecordDebugVisTransform(const int32 VisualType, const FTransform& EntityTransform)
{
	if (VisualDataGroups.IsValidIndex(VisualType) && VisualDataGroups[VisualType].bHasValidMesh)
	{
		VisualDataGroups[VisualType].ScratchTransforms.Add(UE::Mass::Debug::Private::ApplyDebugVisAlignment(EntityTransform));
	}
}

bool UMassDebuggerSubsystem::EndDebugVisGather()
{
	check(IsInGameThread());
	bool bAnyDirty = false;
	for (int32 TypeIndex = 0; TypeIndex < VisualDataGroups.Num(); ++TypeIndex)
	{
		FDebugVisGroupData& Group = VisualDataGroups[TypeIndex];
		const bool bTransformsChanged = !UE::Mass::Debug::Private::AreTransformsEqual(Group.PublishedTransforms, Group.ScratchTransforms);
		if (bTransformsChanged)
		{
			Swap(Group.PublishedTransforms, Group.ScratchTransforms);
			Group.bDirty = true;
		}
		else
		{
			const bool bShouldHaveGroup = Group.bHasValidMesh && !Group.PublishedTransforms.IsEmpty();
			if (bShouldHaveGroup != Group.GroupEntity.IsValid())
			{
				Group.bDirty = true;
			}
		}
		Group.bNeedsGather = false;
		bAnyDirty |= Group.bDirty;
	}
	return bAnyDirty;
}

bool UMassDebuggerSubsystem::GatherDebugVisTransforms(FMassEntityQuery& Query, FMassExecutionContext& Context)
{
	check(IsInGameThread());
	if (bIsDeinitializing)
	{
		return false;
	}

	BeginDebugVisGather();

	Query.ForEachEntityChunk(Context, [this](FMassExecutionContext& ChunkContext)
	{
		const int32 NumEntities = ChunkContext.GetNumEntities();
		const TConstArrayView<FTransformFragment> LocationList = ChunkContext.GetFragmentView<FTransformFragment>();
		const TConstArrayView<FSimDebugVisFragment> DebugVisList = ChunkContext.GetFragmentView<FSimDebugVisFragment>();

		for (int32 Index = 0; Index < NumEntities; ++Index)
		{
			RecordDebugVisTransform(DebugVisList[Index].VisualType, LocationList[Index].GetTransform());
		}
	});

	return EndDebugVisGather();
}

void UMassDebuggerSubsystem::GatherDebugVisTransforms(FMassEntityManager& EntityManager)
{
	check(IsInGameThread());
	if (bIsDeinitializing)
	{
		return;
	}

	if (DebugVisGatherQuery.GetEntityManager().Get() != &EntityManager)
	{
		DebugVisGatherQuery = FMassEntityQuery(EntityManager.AsShared());
		DebugVisGatherQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
		DebugVisGatherQuery.AddRequirement<FSimDebugVisFragment>(EMassFragmentAccess::ReadOnly);
		DebugVisGatherQuery.AddTagRequirement<FMassDebuggableTag>(EMassFragmentPresence::All);
	}

	FMassExecutionContext GatherContext(EntityManager);
	GatherDebugVisTransforms(DebugVisGatherQuery, GatherContext);
}

void UMassDebuggerSubsystem::RequestDeferredDebugVisFlush(FMassEntityManager& EntityManager)
{
	check(IsInGameThread());
	RequestDeferredDebugVisFlush(EntityManager.Defer());
}

void UMassDebuggerSubsystem::RequestDeferredDebugVisFlush(FMassCommandBuffer& CommandBuffer)
{
	check(IsInGameThread());
	if (bDeferredFlushPending || bIsDeinitializing)
	{
		return;
	}

	bDeferredFlushPending = true;
	const TWeakObjectPtr<UMassDebuggerSubsystem> WeakDebugger(this);
	CommandBuffer.PushCommand<FMassDeferredCommand<EMassCommandOperationType::Set>>(
		[WeakDebugger](FMassEntityManager& InEntityManager)
		{
			if (UMassDebuggerSubsystem* StrongDebugger = WeakDebugger.Get())
			{
				StrongDebugger->bDeferredFlushPending = false;
				StrongDebugger->FlushDebugVisuals(InEntityManager);
			}
		});
}

void UMassDebuggerSubsystem::FlushDebugVisuals(FMassEntityManager& EntityManager)
{
	check(IsInGameThread());
	check(VisualDataGroups.Num() == VisualDataTable.Num());

	const UWorld* World = GetWorld();
	if (bIsDeinitializing || World == nullptr || World->GetNetMode() == NM_DedicatedServer)
	{
		for (FDebugVisGroupData& Group : VisualDataGroups)
		{
			Group.PublishedTransforms.Reset();
			Group.ScratchTransforms.Reset();
			Group.bDirty = false;
			Group.bNeedsGather = false;
		}
		return;
	}

	bool bAnyNeedsGather = false;
	for (const FDebugVisGroupData& Group : VisualDataGroups)
	{
		if (Group.bNeedsGather)
		{
			bAnyNeedsGather = true;
			break;
		}
	}
	if (bAnyNeedsGather)
	{
		GatherDebugVisTransforms(EntityManager);
	}

	const bool bCanCreateGroups = !World->bIsTearingDown;
	bool bNeedsDeferredFlush = false;

	for (int32 TypeIndex = 0; TypeIndex < VisualDataGroups.Num(); ++TypeIndex)
	{
		FDebugVisGroupData& Group = VisualDataGroups[TypeIndex];
		if (!Group.bDirty)
		{
			continue;
		}

		const FAgentDebugVisualization& VisualData = VisualDataTable[TypeIndex];
		const UStaticMesh* StaticMesh = VisualData.Mesh.Get();
		if (Group.PublishedTransforms.IsEmpty() || !IsValid(StaticMesh))
		{
			if (Group.GroupEntity.IsValid())
			{
				UE::MassEngine::Mesh::DestroyISMGroupEntity(EntityManager, Group.GroupEntity);
				Group.GroupEntity = FMassEntityHandle();
			}
			Group.bDirty = false;
			continue;
		}

		if (!bCanCreateGroups)
		{
			Group.bDirty = false;
			continue;
		}

		if (!EntityManager.IsEntityValid(Group.GroupEntity))
		{
			UE::MassEngine::Mesh::FMassDynamicISMGroupCreationParams GroupParams;
			GroupParams.StaticMesh = StaticMesh;
			GroupParams.VisualizationFlags.CastShadow = false;
			GroupParams.VisualizationFlags.CastDynamicShadow = false;
			GroupParams.VisualizationFlags.CastStaticShadow = false;
			GroupParams.VisualizationFlags.CastContactShadow = false;
			GroupParams.VisualizationFlags.AffectDistanceFieldLighting = false;
			GroupParams.VisualizationFlags.AffectDynamicIndirectLighting = false;
			GroupParams.VisualizationFlags.VisibleInReflections = false;
			GroupParams.VisualizationFlags.VisibleInRayTracing = false;
			GroupParams.VisualizationFlags.ReceivesDecals = false;
			GroupParams.VisualizationFlags.UseAsOccluder = false;
			GroupParams.VisualizationFlags.Mobility = EComponentMobility::Movable;
			const uint32 ClampedNearCull = FMath::Min<uint32>(VisualData.VisualNearCullDistance, static_cast<uint32>(MAX_int32));
			const uint32 ClampedFarCull = FMath::Min<uint32>(VisualData.VisualFarCullDistance, static_cast<uint32>(MAX_int32));
			GroupParams.InstanceStartCullDistance = static_cast<int32>(ClampedNearCull);
			GroupParams.InstanceEndCullDistance = static_cast<int32>(ClampedFarCull);
			GroupParams.bUseDeltaManager = false;
			if (IsValid(VisualData.MaterialOverride))
			{
				GroupParams.OverrideMaterials.Add(VisualData.MaterialOverride);
			}

			Group.GroupEntity = UE::MassEngine::Mesh::CreateDynamicISMGroupEntity(EntityManager, MoveTemp(GroupParams));
			if (!Group.GroupEntity.IsValid())
			{
				Group.bDirty = false;
				continue;
			}
		}

		if (!EntityManager.IsEntityBuilt(Group.GroupEntity) || EntityManager.RequiresDeferredCommands())
		{
			bNeedsDeferredFlush = true;
			continue;
		}

		UE::MassEngine::Mesh::FMassISMDenseBatchUpdate Batch;
		Batch.Transforms = Group.PublishedTransforms;
		const FBoxSphereBounds Bounds = UE::Mass::Debug::Private::ComputeDenseInstanceBounds(StaticMesh, Batch.Transforms);
		Batch.LocalBounds = Bounds;
		Batch.WorldBounds = Bounds;

		const bool bUpdated = UE::MassEngine::Mesh::UpdateDynamicISMGroupDense(EntityManager, Group.GroupEntity, Batch);
		ensureMsgf(bUpdated, TEXT("UpdateDynamicISMGroupDense failed for built debug-vis group entity %s"), *Group.GroupEntity.DebugGetDescription());
		Group.bDirty = false;
	}

	if (bNeedsDeferredFlush)
	{
		RequestDeferredDebugVisFlush(EntityManager);
	}
}
#endif // WITH_EDITORONLY_DATA
#endif // WITH_MASSGAMEPLAY_DEBUG
