// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "InstanceData/InstanceDataManager.h"
#include "InstanceData/InstanceUpdateChangeSet.h"
#include "InstancedStaticMeshSceneProxyDesc.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityQuery.h"
#include "Mass/EntityView.h"
#include "Mass/ExecutionContext.h"
#include "Mass/Executor.h"
#include "Mass/ProcessingContext.h"
#include "MassEntitySubsystem.h"
#include "Materials/Material.h"
#include "Mesh/MassEngineDynamicISMGroupUtils.h"
#include "Mesh/MassEngineISMGroupUtils.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Mesh/MassEngineRenderISMProcessors.h"
#include "Mesh/MassRenderStateHelper.h"
#include "Mesh/MassRenderStateTeardown.h"
#include "Mesh/MassISMRenderStateHelper.h"
#include "Misc/App.h"
#include "Misc/ScopeExit.h"
#include "RenderingThread.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MassEngine::Private::DynamicISMGroupTests
{

using UE::MassEngine::Mesh::ApplyDynamicISMGroupDelta;
using UE::MassEngine::Mesh::CreateDynamicISMGroupEntity;
using UE::MassEngine::Mesh::CreateISMGroupEntity;
using UE::MassEngine::Mesh::DestroyISMGroupEntity;
using UE::MassEngine::Mesh::FMassDynamicISMGroupCreationParams;
using UE::MassEngine::Mesh::FMassISMDeltaBatchUpdate;
using UE::MassEngine::Mesh::FMassISMDenseBatchUpdate;
using UE::MassEngine::Mesh::FMassISMGroupCreationParams;
using UE::MassEngine::Mesh::FMassISMGroupVisualInfo;
using UE::MassEngine::Mesh::InvalidateDynamicISMGroupRenderState;
using UE::MassEngine::Mesh::SetISMGroupTransform;
using UE::MassEngine::Mesh::TryGetISMGroupVisualInfo;
using UE::MassEngine::Mesh::UpdateDynamicISMGroupDense;

static TSharedRef<FMassEntityManager> CreateStandaloneEntityManager()
{
	const TSharedRef<FMassEntityManager> EntityManager = MakeShared<FMassEntityManager>(nullptr);
	EntityManager->Initialize(FMassEntityManagerStorageInitParams(TInPlaceType<FMassEntityManager_InitParams_Concurrent>()));
	return EntityManager;
}

} // namespace UE::MassEngine::Private::DynamicISMGroupTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEngineDynamicISMGroupEmptyAndDenseTest
	, "System.Engine.Mass.MassEngine.ISM.DynamicGroup.EmptyPersistenceAndDenseTransitions"
	, EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMassEngineDynamicISMGroupEmptyAndDenseTest::RunTest(const FString& Parameters)
{
	using namespace UE::MassEngine::Private::DynamicISMGroupTests;

	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Engine cube mesh"), Mesh);

	const TSharedRef<FMassEntityManager> EntityManager = CreateStandaloneEntityManager();

	FMassDynamicISMGroupCreationParams Params;
	Params.StaticMesh = Mesh;
	Params.bUseDeltaManager = false;
	Params.VisualizationFlags.CastShadow = false;

	const FMassEntityHandle GroupEntity = CreateDynamicISMGroupEntity(*EntityManager, MoveTemp(Params));
	UTEST_TRUE(TEXT("Dynamic dense group handle is valid"), GroupEntity.IsValid());
	ON_SCOPE_EXIT
	{
		if (EntityManager->IsEntityValid(GroupEntity))
		{
			DestroyISMGroupEntity(*EntityManager, GroupEntity);
		}
	};
	UTEST_TRUE(TEXT("Dynamic dense group is built synchronously"), EntityManager->IsEntityBuilt(GroupEntity));
	UTEST_NULL(TEXT("Dynamic dense group omits FTransformFragment"), EntityManager->GetFragmentDataPtr<FTransformFragment>(GroupEntity));

	const FMassRenderISMFragment* RenderISM = EntityManager->GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("FMassRenderISMFragment exists"), RenderISM);
	UTEST_EQUAL(TEXT("Mode is DynamicDense"), RenderISM->GroupMode, EMassISMGroupMode::DynamicDense);
	UTEST_EQUAL(TEXT("Starts with zero live instances"), RenderISM->NumLiveInstances, 0);
	UTEST_TRUE(TEXT("Bounds authored flag is set for dynamic groups"), RenderISM->bBoundsAuthored);
	UTEST_FALSE(TEXT("SetISMGroupTransform rejects built dynamic group outside processing")
		, SetISMGroupTransform(*EntityManager, GroupEntity, FTransform(FVector(100.0, 0.0, 0.0))));

	// Verify SetISMGroupTransform rejects a built dynamic group up front even during processing (RequiresDeferredCommands),
	// and drops a move queued against a dynamic group whose build is still deferred once commands flush.
	const FTransform DeferredInitialTransform(FVector(10.0, 20.0, 30.0));
	bool bBuiltRejectedDuringProcessing = true;
	bool bDeferredMoveQueued = false;
	FMassEntityHandle DeferredGroupEntity;
	{
		const FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager->NewProcessingScope();
		bBuiltRejectedDuringProcessing = SetISMGroupTransform(*EntityManager, GroupEntity, FTransform(FVector(200.0, 0.0, 0.0)));

		FMassDynamicISMGroupCreationParams DeferredParams;
		DeferredParams.StaticMesh = Mesh;
		DeferredParams.GroupTransform = DeferredInitialTransform;
		DeferredParams.bUseDeltaManager = false;
		DeferredGroupEntity = CreateDynamicISMGroupEntity(*EntityManager, MoveTemp(DeferredParams));
		bDeferredMoveQueued = SetISMGroupTransform(*EntityManager, DeferredGroupEntity, FTransform(FVector(900.0, 0.0, 0.0)));
	}
	ON_SCOPE_EXIT
	{
		if (EntityManager->IsEntityValid(DeferredGroupEntity))
		{
			DestroyISMGroupEntity(*EntityManager, DeferredGroupEntity);
			EntityManager->FlushCommands();
		}
	};
	UTEST_FALSE(TEXT("SetISMGroupTransform rejects built dynamic group up front during processing"), bBuiltRejectedDuringProcessing);
	UTEST_TRUE(TEXT("Deferred dynamic group handle is valid"), DeferredGroupEntity.IsValid());
	UTEST_FALSE(TEXT("Deferred dynamic group is unbuilt before flush"), EntityManager->IsEntityBuilt(DeferredGroupEntity));
	UTEST_TRUE(TEXT("SetISMGroupTransform queues move on unbuilt deferred dynamic group"), bDeferredMoveQueued);

	EntityManager->FlushCommands();
	UTEST_TRUE(TEXT("Deferred dynamic group is built after flush"), EntityManager->IsEntityBuilt(DeferredGroupEntity));
	UTEST_NULL(TEXT("Deferred dynamic group omits FTransformFragment"), EntityManager->GetFragmentDataPtr<FTransformFragment>(DeferredGroupEntity));
	const FMassRenderISMFragment* DeferredRenderISM = EntityManager->GetFragmentDataPtr<FMassRenderISMFragment>(DeferredGroupEntity);
	UTEST_NOT_NULL(TEXT("Deferred dynamic group has FMassRenderISMFragment"), DeferredRenderISM);
	UTEST_TRUE(TEXT("Deferred move dropped at flush; GroupTransform unchanged")
		, DeferredRenderISM->GroupTransform.Equals(DeferredInitialTransform));
	DestroyISMGroupEntity(*EntityManager, DeferredGroupEntity);

	const FMassPrimitiveRenderStateFragment* RenderState = EntityManager->GetFragmentDataPtr<FMassPrimitiveRenderStateFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("FMassPrimitiveRenderStateFragment exists"), RenderState);
	UTEST_TRUE(TEXT("FMassPrimitiveRenderStateFragment has helper"), RenderState->HasRenderStateHelper());
	const FMassDynamicDenseISMRenderStateHelper& Helper =
		static_cast<const FMassDynamicDenseISMRenderStateHelper&>(RenderState->GetRenderStateHelper());
	UTEST_FALSE(TEXT("Empty dynamic group gates out proxy creation"), Helper.ShouldCreateRenderState());

	// Transition 0 -> 2 before any proxy exists: stages pending dense batch.
	FMassISMDenseBatchUpdate Batch;
	Batch.Transforms = { FTransform(FVector(10.0, 0.0, 0.0)), FTransform(FVector(20.0, 0.0, 0.0)) };
	Batch.PrevTransforms = { FTransform(FVector(5.0, 0.0, 0.0)), FTransform(FVector(15.0, 0.0, 0.0)) };
	Batch.CustomDataFloats = { 1.0f, 2.0f, 3.0f, 4.0f };
	Batch.NumCustomDataFloats = 2;
	Batch.LocalBounds = FBoxSphereBounds(FBox(FVector(-50.0), FVector(100.0)));
	Batch.WorldBounds = Batch.LocalBounds;
	UTEST_TRUE(TEXT("UpdateDynamicISMGroupDense stages initial 2 instances"), UpdateDynamicISMGroupDense(*EntityManager, GroupEntity, Batch));

	UTEST_EQUAL(TEXT("NumLiveInstances updated to 2"), RenderISM->NumLiveInstances, 2);
	UTEST_TRUE(TEXT("Pending dense batch staged while no proxy exists"), Helper.HasPendingDenseBatch());
	UTEST_EQUAL(TEXT("Pending transforms count is 2"), Helper.GetPendingDenseTransforms().Num(), 2);
	UTEST_EQUAL(TEXT("Pending prev transforms count is 2"), Helper.GetPendingDensePrevTransforms().Num(), 2);
	UTEST_EQUAL(TEXT("Pending custom data count is 4"), Helper.GetPendingDenseCustomData().Num(), 4);

	FMassISMGroupVisualInfo VisualInfo;
	UTEST_TRUE(TEXT("TryGetISMGroupVisualInfo succeeds"), TryGetISMGroupVisualInfo(*EntityManager, GroupEntity, VisualInfo));
	UTEST_EQUAL(TEXT("VisualInfo static mesh matches"), VisualInfo.StaticMesh, static_cast<const UStaticMesh*>(Mesh));
	UTEST_EQUAL(TEXT("VisualInfo live count is 2"), VisualInfo.NumLiveInstances, 2);
	UTEST_TRUE(TEXT("VisualInfo is visible in game"), VisualInfo.bIsVisibleInGame);

	// Transition 2 -> 0 before proxy creation must clear the staged pending batch (no stale proxy build).
	FMassISMDenseBatchUpdate EmptyBatch;
	UTEST_TRUE(TEXT("UpdateDynamicISMGroupDense clears to 0"), UpdateDynamicISMGroupDense(*EntityManager, GroupEntity, EmptyBatch));
	UTEST_EQUAL(TEXT("NumLiveInstances back to 0"), RenderISM->NumLiveInstances, 0);
	UTEST_FALSE(TEXT("Pending dense batch cleared on 0-instance update"), Helper.HasPendingDenseBatch());
	UTEST_EQUAL(TEXT("Pending transforms cleared"), Helper.GetPendingDenseTransforms().Num(), 0);
	UTEST_TRUE(TEXT("Group entity stays alive when empty"), EntityManager->IsEntityActive(GroupEntity));

	DestroyISMGroupEntity(*EntityManager, GroupEntity);
	UTEST_FALSE(TEXT("Group entity destroyed cleanly"), EntityManager->IsEntityValid(GroupEntity));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEngineDynamicISMGroupManagedDeltaTest
	, "System.Engine.Mass.MassEngine.ISM.DynamicGroup.ManagedDeltaSwapRemoveAndCustomDataStride"
	, EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMassEngineDynamicISMGroupManagedDeltaTest::RunTest(const FString& Parameters)
{
	using namespace UE::MassEngine::Private::DynamicISMGroupTests;

	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Engine cube mesh"), Mesh);

	const TSharedRef<FMassEntityManager> EntityManager = CreateStandaloneEntityManager();

	FMassDynamicISMGroupCreationParams Params;
	Params.StaticMesh = Mesh;
	Params.bUseDeltaManager = true;

	const FMassEntityHandle GroupEntity = CreateDynamicISMGroupEntity(*EntityManager, MoveTemp(Params));
	UTEST_TRUE(TEXT("Dynamic managed group handle is valid"), GroupEntity.IsValid());
	ON_SCOPE_EXIT
	{
		if (EntityManager->IsEntityValid(GroupEntity))
		{
			DestroyISMGroupEntity(*EntityManager, GroupEntity);
		}
	};

	const FMassRenderISMFragment* RenderISM = EntityManager->GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
	const FMassPrimitiveRenderStateFragment* RenderState = EntityManager->GetFragmentDataPtr<FMassPrimitiveRenderStateFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("FMassRenderISMFragment exists"), RenderISM);
	UTEST_NOT_NULL(TEXT("FMassPrimitiveRenderStateFragment exists"), RenderState);
	UTEST_TRUE(TEXT("FMassPrimitiveRenderStateFragment has helper"), RenderState->HasRenderStateHelper());
	UTEST_EQUAL(TEXT("Mode is DynamicManaged"), RenderISM->GroupMode, EMassISMGroupMode::DynamicManaged);
	UTEST_NULL(TEXT("Dynamic managed group omits FTransformFragment"), EntityManager->GetFragmentDataPtr<FTransformFragment>(GroupEntity));
	const FMassDynamicManagedISMRenderStateHelper& Helper =
		static_cast<const FMassDynamicManagedISMRenderStateHelper&>(RenderState->GetRenderStateHelper());
	UTEST_NOT_NULL(TEXT("InstanceDataManager created privately on helper"), Helper.GetInstanceDataManager());

	const TArray<FTransform> InitialTransforms =
		{
			FTransform(FVector(100.0, 0.0, 0.0)),
			FTransform(FVector(200.0, 0.0, 0.0)),
			FTransform(FVector(300.0, 0.0, 0.0)),
		};
	const TArray<float> InitialCustomData =
		{
			1.0f, 10.0f,
			2.0f, 20.0f,
			3.0f, 30.0f,
		};
	TArray<FPrimitiveInstanceId> AddedIds;
	FMassISMDeltaBatchUpdate AddDelta;
	AddDelta.AddTransforms = InitialTransforms;
	AddDelta.AddCustomDataFloats = InitialCustomData;
	AddDelta.NumCustomDataFloatsPerInstance = 2;
	UTEST_TRUE(TEXT("ApplyDynamicISMGroupDelta adds 3 instances"), ApplyDynamicISMGroupDelta(*EntityManager, GroupEntity, AddDelta, &AddedIds));

	UTEST_EQUAL(TEXT("3 IDs returned"), AddedIds.Num(), 3);
	UTEST_EQUAL(TEXT("3 managed transforms"), Helper.GetManagedTransforms().Num(), 3);
	UTEST_EQUAL(TEXT("6 managed custom floats"), Helper.GetManagedCustomData().Num(), 6);

	// Remove middle instance (index 1).
	// The last instance (index 2: loc 300, floats 3/30) swaps into index 1.
	const FPrimitiveInstanceId RemoveList[] = { AddedIds[1] };
	FMassISMDeltaBatchUpdate RemoveDelta;
	RemoveDelta.RemoveIds = RemoveList;
	UTEST_TRUE(TEXT("ApplyDynamicISMGroupDelta removes middle instance"), ApplyDynamicISMGroupDelta(*EntityManager, GroupEntity, RemoveDelta));

	UTEST_EQUAL(TEXT("2 managed transforms after remove"), Helper.GetManagedTransforms().Num(), 2);
	UTEST_EQUAL(TEXT("4 managed custom floats after stride-aware swap-remove"), Helper.GetManagedCustomData().Num(), 4);
	UTEST_TRUE(TEXT("Index 1 holds swapped instance 2 transform"), Helper.GetManagedTransforms()[1].GetLocation().Equals(FVector(300.0, 0.0, 0.0)));
	UTEST_EQUAL(TEXT("Index 1 custom float 0 matches instance 2"), Helper.GetManagedCustomData()[2], 3.0f);
	UTEST_EQUAL(TEXT("Index 1 custom float 1 matches instance 2"), Helper.GetManagedCustomData()[3], 30.0f);

	// Grow custom-data stride from 2 to 4.
	// Existing instances retain their first 2 floats and zero-pad the rest.
	const FTransform ExtraTransforms[] = { FTransform(FVector(400.0, 0.0, 0.0)) };
	const float ExtraCustomData[] = { 4.0f, 40.0f, 400.0f, 4000.0f };
	TArray<FPrimitiveInstanceId> ExtraIds;
	FMassISMDeltaBatchUpdate ResizeDelta;
	ResizeDelta.AddTransforms = ExtraTransforms;
	ResizeDelta.AddCustomDataFloats = ExtraCustomData;
	ResizeDelta.NumCustomDataFloatsPerInstance = 4;
	UTEST_TRUE(TEXT("ApplyDynamicISMGroupDelta resizes stride to 4"), ApplyDynamicISMGroupDelta(*EntityManager, GroupEntity, ResizeDelta, &ExtraIds));

	UTEST_EQUAL(TEXT("3 managed transforms after resize add"), Helper.GetManagedTransforms().Num(), 3);
	UTEST_EQUAL(TEXT("Stride updated to 4"), Helper.GetManagedNumCustomDataFloats(), 4);
	UTEST_EQUAL(TEXT("12 managed custom floats"), Helper.GetManagedCustomData().Num(), 12);
	UTEST_EQUAL(TEXT("Existing slot 1 retained float 0"), Helper.GetManagedCustomData()[4], 3.0f);
	UTEST_EQUAL(TEXT("Existing slot 1 retained float 1"), Helper.GetManagedCustomData()[5], 30.0f);
	UTEST_EQUAL(TEXT("Existing slot 1 zero-padded float 2"), Helper.GetManagedCustomData()[6], 0.0f);
	UTEST_EQUAL(TEXT("New slot 2 float 3"), Helper.GetManagedCustomData()[11], 4000.0f);

	// Remove remaining instances using their persistent FPrimitiveInstanceIds (not stale indices).
	const FPrimitiveInstanceId RemainingIds[] = { AddedIds[0], AddedIds[2], ExtraIds[0] };
	FMassISMDeltaBatchUpdate ClearDelta;
	ClearDelta.RemoveIds = RemainingIds;
	UTEST_TRUE(TEXT("ApplyDynamicISMGroupDelta removes remaining IDs"), ApplyDynamicISMGroupDelta(*EntityManager, GroupEntity, ClearDelta));

	UTEST_EQUAL(TEXT("0 managed transforms after removing all IDs"), Helper.GetManagedTransforms().Num(), 0);
	UTEST_EQUAL(TEXT("0 managed custom floats after removing all IDs"), Helper.GetManagedCustomData().Num(), 0);

	DestroyISMGroupEntity(*EntityManager, GroupEntity);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEngineDynamicISMGroupSubIndicesAndRandomIDsTest
	, "System.Engine.Mass.MassEngine.ISM.DynamicGroup.PendingDenseSubIndicesAndRandomIDs"
	, EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMassEngineDynamicISMGroupSubIndicesAndRandomIDsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MassEngine::Private::DynamicISMGroupTests;

	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Engine cube mesh"), Mesh);

	const TSharedRef<FMassEntityManager> EntityManager = CreateStandaloneEntityManager();

	FMassDynamicISMGroupCreationParams Params;
	Params.StaticMesh = Mesh;
	Params.bUseDeltaManager = false;
	Params.InstancingRandomSeed = 42;

	const FMassEntityHandle GroupEntity = CreateDynamicISMGroupEntity(*EntityManager, MoveTemp(Params));
	UTEST_TRUE(TEXT("Dynamic dense group handle is valid"), GroupEntity.IsValid());
	ON_SCOPE_EXIT
	{
		if (EntityManager->IsEntityValid(GroupEntity))
		{
			DestroyISMGroupEntity(*EntityManager, GroupEntity);
		}
	};

	const FMassRenderISMFragment* RenderISM = EntityManager->GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
	const FMassPrimitiveRenderStateFragment* RenderState = EntityManager->GetFragmentDataPtr<FMassPrimitiveRenderStateFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("FMassRenderISMFragment exists"), RenderISM);
	UTEST_NOT_NULL(TEXT("FMassPrimitiveRenderStateFragment exists"), RenderState);
	UTEST_TRUE(TEXT("FMassPrimitiveRenderStateFragment has helper"), RenderState->HasRenderStateHelper());
	const FMassDynamicDenseISMRenderStateHelper& Helper =
		static_cast<const FMassDynamicDenseISMRenderStateHelper&>(RenderState->GetRenderStateHelper());

	const FMassEntityHandle IntersectionEntity(7, 3);

	// Stage 0 -> 4 dense batch with shared EntityHandle and distinct SubIndices.
	FMassISMDenseBatchUpdate Batch;
	Batch.Transforms =
		{
			FTransform(FVector(10.0, 0.0, 0.0)),
			FTransform(FVector(20.0, 0.0, 0.0)),
			FTransform(FVector(30.0, 0.0, 0.0)),
			FTransform(FVector(40.0, 0.0, 0.0)),
		};
	Batch.InstanceEntityHandles = { IntersectionEntity, IntersectionEntity, IntersectionEntity, IntersectionEntity };
	Batch.InstanceSubIndices = { 0u, 1u, 2u, 3u };
	Batch.LocalBounds = FBoxSphereBounds(FBox(FVector(-50.0), FVector(100.0)));
	Batch.WorldBounds = Batch.LocalBounds;
	UTEST_TRUE(TEXT("UpdateDynamicISMGroupDense stages sub-indices"), UpdateDynamicISMGroupDense(*EntityManager, GroupEntity, Batch));

	UTEST_EQUAL(TEXT("NumLiveInstances updated to 4"), RenderISM->NumLiveInstances, 4);
	UTEST_EQUAL(TEXT("PendingDenseEntityHandles staged"), Helper.GetPendingDenseEntityHandles().Num(), 4);
	UTEST_EQUAL(TEXT("PendingDenseSubIndices staged"), Helper.GetPendingDenseSubIndices().Num(), 4);
	UTEST_EQUAL(TEXT("PendingDenseSubIndices[0]"), Helper.GetPendingDenseSubIndices()[0], 0u);
	UTEST_EQUAL(TEXT("PendingDenseSubIndices[1]"), Helper.GetPendingDenseSubIndices()[1], 1u);
	UTEST_EQUAL(TEXT("PendingDenseSubIndices[2]"), Helper.GetPendingDenseSubIndices()[2], 2u);
	UTEST_EQUAL(TEXT("PendingDenseSubIndices[3]"), Helper.GetPendingDenseSubIndices()[3], 3u);

	// Verify BuildDenseInstanceRandomIDs produces distinct IDs for SubIndex 0..3 and stays bit-identical for SubIndex 0 vs empty.
	const TArray<FInstancedStaticMeshRandomSeed> NoAdditionalSeeds;
	const TArray<FMassEntityHandle> FourHandles = { IntersectionEntity, IntersectionEntity, IntersectionEntity, IntersectionEntity };
	const TArray<uint32> FourSubIndices = { 0u, 1u, 2u, 3u };
	TArray<float> SubRandomIDs;
	FMassDynamicDenseISMRenderStateHelper::BuildDenseInstanceRandomIDs(4, 42, NoAdditionalSeeds, FourHandles, FourSubIndices, SubRandomIDs);
	UTEST_EQUAL(TEXT("Generated 4 random IDs"), SubRandomIDs.Num(), 4);
	for (int32 Index = 0; Index < SubRandomIDs.Num(); ++Index)
	{
		UTEST_TRUE(TEXT("Random ID in [0, 1)"), SubRandomIDs[Index] >= 0.0f && SubRandomIDs[Index] < 1.0f);
		for (int32 OtherIndex = Index + 1; OtherIndex < SubRandomIDs.Num(); ++OtherIndex)
		{
			UTEST_NOT_EQUAL(TEXT("Sub-instances of same entity get distinct PerInstanceRandom IDs")
				, BitCast<uint32>(SubRandomIDs[Index]), BitCast<uint32>(SubRandomIDs[OtherIndex]));
		}
	}

	const TArray<FMassEntityHandle> SingleHandle = { IntersectionEntity };
	const TArray<uint32> ZeroSubIndex = { 0u };
	const TArray<uint32> EmptySubIndices;
	TArray<float> RandomIDWithZeroSubIndex;
	TArray<float> RandomIDWithEmptySubIndices;
	FMassDynamicDenseISMRenderStateHelper::BuildDenseInstanceRandomIDs(1, 42, NoAdditionalSeeds, SingleHandle
		, ZeroSubIndex, RandomIDWithZeroSubIndex);
	FMassDynamicDenseISMRenderStateHelper::BuildDenseInstanceRandomIDs(1, 42, NoAdditionalSeeds, SingleHandle
		, EmptySubIndices, RandomIDWithEmptySubIndices);
	UTEST_EQUAL(TEXT("SubIndex 0 random ID is bit-identical to empty SubIndices")
		, BitCast<uint32>(RandomIDWithZeroSubIndex[0]), BitCast<uint32>(RandomIDWithEmptySubIndices[0]));

	// Transition 4 -> 0 before proxy creation must clear PendingDenseSubIndices as well.
	FMassISMDenseBatchUpdate EmptyBatch;
	UTEST_TRUE(TEXT("UpdateDynamicISMGroupDense clears to 0"), UpdateDynamicISMGroupDense(*EntityManager, GroupEntity, EmptyBatch));
	UTEST_EQUAL(TEXT("PendingDenseSubIndices cleared on 0-instance update"), Helper.GetPendingDenseSubIndices().Num(), 0);

	DestroyISMGroupEntity(*EntityManager, GroupEntity);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEngineInstanceDataManagerCustomDataStrideFlushTest
	, "System.Engine.Mass.MassEngine.ISM.DynamicGroup.InstanceDataManagerCustomDataStrideFlush"
	, EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMassEngineInstanceDataManagerCustomDataStrideFlushTest::RunTest(const FString& Parameters)
{
	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Engine cube mesh"), Mesh);

	FInstanceDataManager DataManager(nullptr);
	const FPrimitiveInstanceId InstanceId = DataManager.Add(0);
	UTEST_TRUE(TEXT("Added instance ID is valid"), InstanceId.IsValid());

	const TArray<FTransform> Transforms = { FTransform(FVector(50.0, 0.0, 0.0)) };
	TArray<float> CustomData = { 1.0f, 2.0f };

	auto MakeSourceDesc = [&Mesh, &Transforms, &CustomData](const int32 Stride)
	{
		FInstanceDataManagerSourceDataDesc SourceDesc;
		SourceDesc.PrimitiveLocalToWorld = FMatrix::Identity;
		SourceDesc.ComponentMobility = EComponentMobility::Movable;
		SourceDesc.MeshBounds = Mesh->GetBounds();
		SourceDesc.PrimitiveMaterialDesc.bAnyMaterialHasPerInstanceCustomData = Stride > 0;
		SourceDesc.NumInstances = Transforms.Num();
		SourceDesc.NumCustomDataFloats = Stride;
		SourceDesc.Flags.bHasPerInstanceCustomData = Stride > 0;
		SourceDesc.BuildChangeSet = [&Transforms, &CustomData, Stride](FInstanceUpdateChangeSet& ChangeSet)
		{
			ChangeSet.GetTransformWriter().Gather([&Transforms](const int32 Index) -> FRenderTransform
			{
				return FRenderTransform(Transforms[Index].ToMatrixWithScale());
			});
			if (ChangeSet.Flags.bHasPerInstanceCustomData)
			{
				ChangeSet.GetCustomDataWriter().Gather(TArrayView<const float>(CustomData), Stride);
			}
		};
		return SourceDesc;
	};

	UTEST_TRUE(TEXT("Initial FlushChanges with stride 2 succeeds"), DataManager.FlushChanges(MakeSourceDesc(2)));
	TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe> Proxy = DataManager.GetOrCreateProxy();
	UTEST_TRUE(TEXT("Proxy created on initial flush"), Proxy.IsValid());
	if (FInstanceDataUpdateTaskInfo* TaskInfo = Proxy->GetUpdateTaskInfo())
	{
		TaskInfo->WaitForUpdateCompletion();
	}
	UTEST_EQUAL(TEXT("Proxy has 2 custom floats after initial flush"), Proxy->GeInstanceSceneDataBuffers()->GetNumCustomDataFloats(), 2);
	Proxy.Reset();

	// Grow custom-data stride from 2 to 4 without calling NumCustomDataChanged() externally.
	// FlushChanges must detect the stride change against its cached NumCustomDataFloats.
	CustomData = { 1.0f, 2.0f, 3.0f, 4.0f };
	UTEST_TRUE(TEXT("FlushChanges detects stride change 2 -> 4"), DataManager.FlushChanges(MakeSourceDesc(4)));
	Proxy = DataManager.GetOrCreateProxy();
	UTEST_TRUE(TEXT("Proxy valid after stride change flush"), Proxy.IsValid());
	if (FInstanceDataUpdateTaskInfo* TaskInfo = Proxy->GetUpdateTaskInfo())
	{
		TaskInfo->WaitForUpdateCompletion();
	}
	UTEST_EQUAL(TEXT("Proxy updated to 4 custom floats after stride change"), Proxy->GeInstanceSceneDataBuffers()->GetNumCustomDataFloats(), 4);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEngineDynamicISMGroupNoTransformFragmentRenderTest
	, "System.Engine.Mass.MassEngine.ISM.DynamicGroup.NoTransformFragmentProxyLifecycle"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
bool FMassEngineDynamicISMGroupNoTransformFragmentRenderTest::RunTest(const FString& Parameters)
{
	using namespace UE::MassEngine::Private::DynamicISMGroupTests;

	if (GEngine == nullptr)
	{
		AddError(TEXT("GEngine is required for DynamicGroup.NoTransformFragmentProxyLifecycle"));
		return false;
	}

	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Engine cube mesh"), Mesh);

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, TEXT("MassEngineDynamicISMNoTransformTestWorld"));
	UTEST_NOT_NULL(TEXT("Created test UWorld"), World);
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	ON_SCOPE_EXIT
	{
		World->EndPlay(EEndPlayReason::Destroyed);
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	UTEST_NOT_NULL(TEXT("UMassEntitySubsystem"), EntitySubsystem);
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	const FTransform DenseGroupTransform(FVector(1000.0, 2000.0, 3000.0));
	const FTransform ManagedGroupTransform(FVector(-500.0, 250.0, 100.0));
	const FTransform AuthoredGroupTransform(FVector(50.0, 60.0, 70.0));
	const FTransform AuthoredMovedTransform(FVector(150.0, 160.0, 170.0));
	const FTransform AutoISMTestTransform(FVector(77.0, 88.0, 99.0));

	FMassDynamicISMGroupCreationParams DenseParams;
	DenseParams.StaticMesh = Mesh;
	DenseParams.GroupTransform = DenseGroupTransform;
	DenseParams.bUseDeltaManager = false;
	const FMassEntityHandle DenseGroup = CreateDynamicISMGroupEntity(EntityManager, MoveTemp(DenseParams));

	FMassDynamicISMGroupCreationParams ManagedParams;
	ManagedParams.StaticMesh = Mesh;
	ManagedParams.GroupTransform = ManagedGroupTransform;
	ManagedParams.bUseDeltaManager = true;
	const FMassEntityHandle ManagedGroup = CreateDynamicISMGroupEntity(EntityManager, MoveTemp(ManagedParams));

	FMassISMGroupCreationParams AuthoredParams;
	AuthoredParams.StaticMesh = Mesh;
	AuthoredParams.GroupTransform = AuthoredGroupTransform;
	AuthoredParams.SetInstanceTransforms(TConstArrayView<FTransform>(&FTransform::Identity, 1));
	const FMassEntityHandle AuthoredGroup = CreateISMGroupEntity(EntityManager, MoveTemp(AuthoredParams));

	// Also spawn an auto-ISM candidate entity to verify auto-ISM groups omit FTransformFragment and render from GroupTransform.
	const TStrongObjectPtr<UMaterial> ISMMaterial(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	ISMMaterial->SetUsageByFlag(MATUSAGE_InstancedStaticMeshes, true);
	FMassElementBitSet CandidateComposition;
	CandidateComposition.Add<FTransformFragment>();
	CandidateComposition.Add<FMassRenderISMCandidateTag>();
	CandidateComposition.Add<FMassStaticMeshFragment>();
	CandidateComposition.Add<FMassVisualizationMeshFragment>();
	CandidateComposition.Add<FMassOverrideMaterialsFragment>();
	FMassOverrideMaterialsFragment OverrideMaterials;
	OverrideMaterials.OverrideMaterials.Init(ISMMaterial.Get(), Mesh->GetStaticMaterials().Num());
	FMassArchetypeSharedFragmentValues CandidateSharedValues;
	CandidateSharedValues.Add(EntityManager.GetOrCreateConstSharedFragment(FMassStaticMeshFragment(Mesh)));
	CandidateSharedValues.Add(EntityManager.GetOrCreateConstSharedFragment(FMassVisualizationMeshFragment()));
	CandidateSharedValues.Add(EntityManager.GetOrCreateConstSharedFragment(OverrideMaterials));
	CandidateSharedValues.Sort();
	TArray<FMassEntityHandle> CandidateEntities;
	EntityManager.BatchCreateEntities(EntityManager.CreateArchetype(CandidateComposition), CandidateSharedValues, /*Count*/1, CandidateEntities);
	UTEST_EQUAL(TEXT("Created 1 auto-ISM candidate entity"), CandidateEntities.Num(), 1);
	const FMassEntityHandle AutoISMInstance = CandidateEntities[0];
	EntityManager.GetFragmentDataChecked<FTransformFragment>(AutoISMInstance).SetTransform(FTransform(FVector(10.0, 20.0, 30.0)));

	UMassInstantiateStaticMeshAndCreateISMRenderStateProcessor* InstantiateProcessor =
		NewObject<UMassInstantiateStaticMeshAndCreateISMRenderStateProcessor>(World);
	InstantiateProcessor->CallInitialize(World, EntityManager.AsShared());
	{
		UE::Mass::FProcessingContext ProcessingContext(EntityManager, /*InDeltaSeconds*/0.0f);
		UE::Mass::Executor::Run(*InstantiateProcessor, ProcessingContext);
	}
	const FMassRenderISMLinkFragment* AutoISMLink =
		FMassEntityView(EntityManager, AutoISMInstance).GetConstSharedFragmentDataPtr<FMassRenderISMLinkFragment>();
	UTEST_NOT_NULL(TEXT("Auto-ISM candidate linked to auto-ISM group"), AutoISMLink);
	const FMassEntityHandle AutoISMGroup = AutoISMLink->LinkedEntityHandle;

	UTEST_TRUE(TEXT("DenseGroup valid"), DenseGroup.IsValid());
	UTEST_TRUE(TEXT("ManagedGroup valid"), ManagedGroup.IsValid());
	UTEST_TRUE(TEXT("AuthoredGroup valid"), AuthoredGroup.IsValid());
	UTEST_TRUE(TEXT("AutoISMGroup valid"), EntityManager.IsEntityValid(AutoISMGroup));
	ON_SCOPE_EXIT
	{
		DestroyISMGroupEntity(EntityManager, DenseGroup);
		DestroyISMGroupEntity(EntityManager, ManagedGroup);
		DestroyISMGroupEntity(EntityManager, AuthoredGroup);
		if (EntityManager.IsEntityValid(AutoISMInstance))
		{
			EntityManager.DestroyEntity(AutoISMInstance);
		}
		UE::MassEngine::Mesh::DestroyAllRenderStateEntities(EntityManager);
		World->SendAllEndOfFrameUpdates();
		FlushRenderingCommands();
	};

	// 1. Composition check: synthetic and auto-ISM groups omit FTransformFragment; authored SlotBacked keeps it.
	UTEST_NULL(TEXT("DynamicDense omits FTransformFragment"), EntityManager.GetFragmentDataPtr<FTransformFragment>(DenseGroup));
	UTEST_NULL(TEXT("DynamicManaged omits FTransformFragment"), EntityManager.GetFragmentDataPtr<FTransformFragment>(ManagedGroup));
	UTEST_NULL(TEXT("Auto-ISM group omits FTransformFragment"), EntityManager.GetFragmentDataPtr<FTransformFragment>(AutoISMGroup));
	UTEST_NOT_NULL(TEXT("Authored SlotBacked keeps FTransformFragment"), EntityManager.GetFragmentDataPtr<FTransformFragment>(AuthoredGroup));

	// Verify auto-ISM defaults GroupTransform to Identity, then override it to prove GetRenderPose reads GroupTransform.
	FMassRenderISMFragment& AutoISMRenderISM = EntityManager.GetFragmentDataChecked<FMassRenderISMFragment>(AutoISMGroup);
	UTEST_TRUE(TEXT("Auto-ISM group defaults GroupTransform to Identity"), AutoISMRenderISM.GroupTransform.Equals(FTransform::Identity));
	AutoISMRenderISM.GroupTransform = AutoISMTestTransform;

	// Verify SetISMGroupTransform keeps FMassRenderISMFragment::GroupTransform in sync on authored SlotBacked groups.
	UTEST_TRUE(TEXT("SetISMGroupTransform moves authored SlotBacked group")
		, SetISMGroupTransform(EntityManager, AuthoredGroup, AuthoredMovedTransform));
	UTEST_TRUE(TEXT("Authored SlotBacked GroupTransform stays in sync after SetISMGroupTransform")
		, EntityManager.GetFragmentDataChecked<FMassRenderISMFragment>(AuthoredGroup).GroupTransform.Equals(AuthoredMovedTransform));

	// 2. Transform-only query must skip synthetic dynamic and auto-ISM groups and match only AuthoredGroup + AutoISMInstance.
	FMassEntityQuery TransformOnlyQuery(EntityManager.AsShared());
	TransformOnlyQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	int32 MatchedCount = 0;
	bool bMatchedAuthored = false;
	bool bMatchedAutoISMInstance = false;
	bool bMatchedSynthetic = false;
	FMassExecutionContext QueryContext(EntityManager, 0.0f);
	TransformOnlyQuery.ForEachEntityChunk(QueryContext
		, [DenseGroup, ManagedGroup, AutoISMGroup, AuthoredGroup, AutoISMInstance
			, &MatchedCount, &bMatchedAuthored, &bMatchedAutoISMInstance, &bMatchedSynthetic](FMassExecutionContext& Context)
		{
			for (const FMassEntityHandle Entity : Context.GetEntities())
			{
				++MatchedCount;
				bMatchedAuthored |= (Entity == AuthoredGroup);
				bMatchedAutoISMInstance |= (Entity == AutoISMInstance);
				bMatchedSynthetic |= (Entity == DenseGroup || Entity == ManagedGroup || Entity == AutoISMGroup);
			}
		});
	UTEST_TRUE(TEXT("Transform-only query matches authored SlotBacked group"), bMatchedAuthored);
	UTEST_TRUE(TEXT("Transform-only query matches auto-ISM instance entity"), bMatchedAutoISMInstance);
	UTEST_FALSE(TEXT("Transform-only query excludes synthetic dynamic and auto-ISM group entities"), bMatchedSynthetic);
	UTEST_EQUAL(TEXT("Transform-only query matches exactly AuthoredGroup + AutoISMInstance"), MatchedCount, 2);

	// 3. Populate both dynamic groups and verify proxy creation, transform/matrix reporting, update, and invalidation/rebuild.
	FMassISMDenseBatchUpdate DenseBatch;
	DenseBatch.Transforms = { FTransform(FVector(10.0, 0.0, 0.0)), FTransform(FVector(20.0, 0.0, 0.0)) };
	DenseBatch.LocalBounds = FBoxSphereBounds(FBox(FVector(-50.0), FVector(100.0)));
	DenseBatch.WorldBounds = DenseBatch.LocalBounds.TransformBy(DenseGroupTransform);
	UTEST_TRUE(TEXT("UpdateDynamicISMGroupDense succeeds"), UpdateDynamicISMGroupDense(EntityManager, DenseGroup, DenseBatch));

	const FTransform ManagedInstanceTransforms[] = { FTransform(FVector(30.0, 0.0, 0.0)) };
	TArray<FPrimitiveInstanceId> ManagedIds;
	FMassISMDeltaBatchUpdate ManagedDelta;
	ManagedDelta.AddTransforms = ManagedInstanceTransforms;
	UTEST_TRUE(TEXT("ApplyDynamicISMGroupDelta succeeds"), ApplyDynamicISMGroupDelta(EntityManager, ManagedGroup, ManagedDelta, &ManagedIds));
	UTEST_EQUAL(TEXT("ManagedDelta returned 1 ID"), ManagedIds.Num(), 1);

	World->SendAllEndOfFrameUpdates();
	FlushRenderingCommands();

	const FMassPrimitiveRenderStateFragment& DenseRS = EntityManager.GetFragmentDataChecked<FMassPrimitiveRenderStateFragment>(DenseGroup);
	const FMassPrimitiveRenderStateFragment& ManagedRS = EntityManager.GetFragmentDataChecked<FMassPrimitiveRenderStateFragment>(ManagedGroup);
	const FMassPrimitiveRenderStateFragment& AutoISMRS = EntityManager.GetFragmentDataChecked<FMassPrimitiveRenderStateFragment>(AutoISMGroup);
	const FMassISMRenderStateHelperBase& DenseHelper =
		static_cast<const FMassISMRenderStateHelperBase&>(DenseRS.GetRenderStateHelper());
	const FMassISMRenderStateHelperBase& ManagedHelper =
		static_cast<const FMassISMRenderStateHelperBase&>(ManagedRS.GetRenderStateHelper());
	const FMassISMRenderStateHelperBase& AutoISMHelper =
		static_cast<const FMassISMRenderStateHelperBase&>(AutoISMRS.GetRenderStateHelper());

	UTEST_TRUE(TEXT("DynamicDense visited and tagged by create pass without FTransformFragment")
		, EntityManager.GetArchetypeComposition(EntityManager.GetArchetypeForEntity(DenseGroup)).Contains<FMassSceneProxyCreatedTag>());
	UTEST_TRUE(TEXT("DynamicDense helper transform matches GroupTransform"), DenseHelper.GetTransform().Equals(DenseGroupTransform));
	UTEST_TRUE(TEXT("DynamicDense helper render matrix matches GroupTransform")
		, DenseHelper.GetRenderMatrix().Equals(DenseGroupTransform.ToMatrixWithScale()));

	UTEST_TRUE(TEXT("DynamicManaged visited and tagged by create pass without FTransformFragment")
		, EntityManager.GetArchetypeComposition(EntityManager.GetArchetypeForEntity(ManagedGroup)).Contains<FMassSceneProxyCreatedTag>());
	UTEST_TRUE(TEXT("DynamicManaged helper transform matches GroupTransform"), ManagedHelper.GetTransform().Equals(ManagedGroupTransform));
	UTEST_TRUE(TEXT("DynamicManaged helper render matrix matches GroupTransform")
		, ManagedHelper.GetRenderMatrix().Equals(ManagedGroupTransform.ToMatrixWithScale()));

	UTEST_TRUE(TEXT("Auto-ISM group visited and tagged by create pass without FTransformFragment")
		, EntityManager.GetArchetypeComposition(EntityManager.GetArchetypeForEntity(AutoISMGroup)).Contains<FMassSceneProxyCreatedTag>());
	UTEST_TRUE(TEXT("Auto-ISM helper transform matches GroupTransform"), AutoISMHelper.GetTransform().Equals(AutoISMTestTransform));
	UTEST_TRUE(TEXT("Auto-ISM helper render matrix matches GroupTransform")
		, AutoISMHelper.GetRenderMatrix().Equals(AutoISMTestTransform.ToMatrixWithScale()));

	if (FApp::CanEverRender())
	{
		UTEST_TRUE(TEXT("DynamicDense proxy created without FTransformFragment"), DenseHelper.IsRenderStateCreated());
		UTEST_NOT_NULL(TEXT("DynamicDense SceneProxy is non-null"), DenseHelper.GetSceneProxy());
		UTEST_TRUE(TEXT("DynamicManaged proxy created without FTransformFragment"), ManagedHelper.IsRenderStateCreated());
		UTEST_NOT_NULL(TEXT("DynamicManaged SceneProxy is non-null"), ManagedHelper.GetSceneProxy());
		UTEST_TRUE(TEXT("Auto-ISM proxy created without FTransformFragment"), AutoISMHelper.IsRenderStateCreated());
		UTEST_NOT_NULL(TEXT("Auto-ISM SceneProxy is non-null"), AutoISMHelper.GetSceneProxy());
	}

	// 4. Steady-state update + invalidation/rebuild through UMassRenderStateDirtyUpdateProcessor and UMassCreateRenderStateProcessor.
	FMassISMDenseBatchUpdate DenseUpdateBatch;
	DenseUpdateBatch.Transforms = { FTransform(FVector(40.0, 0.0, 0.0)) };
	DenseUpdateBatch.LocalBounds = FBoxSphereBounds(FBox(FVector(-50.0), FVector(100.0)));
	DenseUpdateBatch.WorldBounds = DenseUpdateBatch.LocalBounds.TransformBy(DenseGroupTransform);
	UTEST_TRUE(TEXT("Steady-state UpdateDynamicISMGroupDense succeeds"), UpdateDynamicISMGroupDense(EntityManager, DenseGroup, DenseUpdateBatch));

	InvalidateDynamicISMGroupRenderState(EntityManager, DenseGroup);
	InvalidateDynamicISMGroupRenderState(EntityManager, ManagedGroup);
	World->SendAllEndOfFrameUpdates();
	FlushRenderingCommands();

	UTEST_TRUE(TEXT("DynamicDense re-tagged after invalidation without FTransformFragment")
		, EntityManager.GetArchetypeComposition(EntityManager.GetArchetypeForEntity(DenseGroup)).Contains<FMassSceneProxyCreatedTag>());
	UTEST_TRUE(TEXT("DynamicManaged re-tagged after invalidation without FTransformFragment")
		, EntityManager.GetArchetypeComposition(EntityManager.GetArchetypeForEntity(ManagedGroup)).Contains<FMassSceneProxyCreatedTag>());
	if (FApp::CanEverRender())
	{
		UTEST_TRUE(TEXT("DynamicDense proxy rebuilt after invalidation without FTransformFragment"), DenseHelper.IsRenderStateCreated());
		UTEST_TRUE(TEXT("DynamicManaged proxy rebuilt after invalidation without FTransformFragment"), ManagedHelper.IsRenderStateCreated());
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
