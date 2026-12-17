// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "InstancedStaticMeshSceneProxyDesc.h"
#include "InstanceDataSceneProxy.h"
#include "Mass/EntityManager.h"
#include "MassEndOfFrameSubsystem.h"
#include "MassEntitySubsystem.h"
#include "MassRepresentationSubsystem.h"
#include "MassRepresentationTypes.h"
#include "MassVisualizationComponent.h"
#include "MassVisualizer.h"
#include "Mesh/MassEngineDynamicISMGroupUtils.h"
#include "Mesh/MassEngineISMGroupUtils.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Mesh/MassRenderStateHelper.h"
#include "Misc/App.h"
#include "PrimitiveSceneProxy.h"
#include "RenderingThread.h"

namespace MassRepresentationISMTests
{

struct FScopedUseMassEngineISMCVar
{
	IConsoleVariable* CVar = nullptr;
	EConsoleVariableFlags PrevSetBy = ECVF_SetByConstructor;
	bool bPrevValue = false;
	bool bHasOverride = false;

	bool Initialize(FAutomationTestBase& Test)
	{
		CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.representation.UseMassEngineISM"));
		if (CVar == nullptr)
		{
			Test.AddError(TEXT("mass.representation.UseMassEngineISM CVar not found"));
			return false;
		}
		bPrevValue = CVar->GetBool();
		PrevSetBy = static_cast<EConsoleVariableFlags>(CVar->GetFlags() & ECVF_SetByMask);
		return true;
	}

	void Set(const bool bEnable)
	{
		if (CVar != nullptr)
		{
			CVar->Set(bEnable, ECVF_SetByConsole);
			bHasOverride = true;
		}
	}

	bool Get() const
	{
		return CVar != nullptr && CVar->GetBool();
	}

	~FScopedUseMassEngineISMCVar()
	{
		if (CVar != nullptr && bHasOverride)
		{
			CVar->Unset(ECVF_SetByConsole);
			if (PrevSetBy == ECVF_SetByConsole)
			{
				CVar->Set(bPrevValue, ECVF_SetByConsole);
			}
		}
	}
};

struct FScopedMassRepresentationTestWorld
{
	UWorld* World = nullptr;
	FWorldContext* WorldContext = nullptr;
	UMassEntitySubsystem* EntitySubsystem = nullptr;
	UMassRepresentationSubsystem* RepSubsystem = nullptr;
	UMassEndOfFrameSubsystem* EndOfFrameSubsystem = nullptr;
	UMassVisualizationComponent* VisComp = nullptr;

	bool Initialize(FAutomationTestBase& Test)
	{
		if (GEngine == nullptr)
		{
			Test.AddError(TEXT("GEngine is required for MassRepresentation ISM world tests"));
			return false;
		}

		World = UWorld::CreateWorld(EWorldType::Game, false, TEXT("MassRepISMTestWorld"));
		if (World == nullptr)
		{
			Test.AddError(TEXT("Failed to create test UWorld"));
			return false;
		}

		WorldContext = &GEngine->CreateNewWorldContext(EWorldType::Game);
		WorldContext->SetCurrentWorld(World);
		World->InitializeActorsForPlay(FURL());
		World->BeginPlay();

		EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
		RepSubsystem = World->GetSubsystem<UMassRepresentationSubsystem>();
		EndOfFrameSubsystem = World->GetSubsystem<UMassEndOfFrameSubsystem>();
		VisComp = RepSubsystem != nullptr ? RepSubsystem->GetVisualizationComponent() : nullptr;
		if (EntitySubsystem == nullptr || RepSubsystem == nullptr || EndOfFrameSubsystem == nullptr || VisComp == nullptr)
		{
			Test.AddError(TEXT("Failed to resolve Mass representation test subsystems or UMassVisualizationComponent"));
			return false;
		}
		return true;
	}

	~FScopedMassRepresentationTestWorld()
	{
		if (World != nullptr)
		{
			World->EndPlay(EEndPlayReason::Destroyed);
			if (GEngine != nullptr)
			{
				GEngine->DestroyWorldContext(World);
			}
			World->DestroyWorld(false);
			World = nullptr;
		}
	}
};

struct FTestPlaybackCustomData
{
	float Values[5] = { 1.0f, 10.0f, 1.5f, 1.0f, 0.25f };
};

static int32 CountOwnedISMComponents(const AActor* Visualizer)
{
	if (Visualizer == nullptr)
	{
		return 0;
	}
	TArray<UInstancedStaticMeshComponent*> Components;
	Visualizer->GetComponents<UInstancedStaticMeshComponent>(Components);
	return Components.Num();
}

} // namespace MassRepresentationISMTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassRepresentationMovableMassEngineISMTest
	, "System.Mass.Representation.MassEngineISM.MovableCreatesZeroISMCsAndDrivesDynamicDenseGroup"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
bool FMassRepresentationMovableMassEngineISMTest::RunTest(const FString& Parameters)
{
	using namespace MassRepresentationISMTests;

	FScopedUseMassEngineISMCVar ScopedCVar;
	if (!ScopedCVar.Initialize(*this))
	{
		return false;
	}
	ScopedCVar.Set(true);
	UTEST_TRUE(TEXT("mass.representation.UseMassEngineISM enabled"), ScopedCVar.Get());

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UStaticMesh* SphereMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	UTEST_NOT_NULL(TEXT("Cube mesh"), CubeMesh);
	UTEST_NOT_NULL(TEXT("Sphere mesh"), SphereMesh);

	FScopedMassRepresentationTestWorld TestWorld;
	if (!TestWorld.Initialize(*this))
	{
		return false;
	}

	UMassEntitySubsystem* EntitySubsystem = TestWorld.EntitySubsystem;
	UMassRepresentationSubsystem* RepSubsystem = TestWorld.RepSubsystem;
	UMassEndOfFrameSubsystem* EndOfFrameSubsystem = TestWorld.EndOfFrameSubsystem;
	UMassVisualizationComponent* VisComp = TestWorld.VisComp;

	// Register a 2-mesh LOD desc mirroring CitySample Crowd (near [0, 2.1), far [2.1, 4.0)) with null ISMComponentClass.
	FStaticMeshInstanceVisualizationDesc Desc;
	FMassStaticMeshInstanceVisualizationMeshDesc& NearMesh = Desc.Meshes.AddDefaulted_GetRef();
	NearMesh.Mesh = CubeMesh;
	NearMesh.ISMComponentClass = nullptr;
	NearMesh.MinLODSignificance = 0.0f;
	NearMesh.MaxLODSignificance = 2.1f;

	FMassStaticMeshInstanceVisualizationMeshDesc& FarMesh = Desc.Meshes.AddDefaulted_GetRef();
	FarMesh.Mesh = SphereMesh;
	FarMesh.ISMComponentClass = nullptr;
	FarMesh.MinLODSignificance = 2.1f;
	FarMesh.MaxLODSignificance = 4.0f;

	const FStaticMeshInstanceVisualizationDescHandle DescHandle = RepSubsystem->FindOrAddStaticMeshDesc(Desc);
	UTEST_TRUE(TEXT("Desc registered without ISMComponentClass when UseMassEngineISM is on"), DescHandle.IsValid());

	VisComp->BeginVisualChanges();
	UTEST_EQUAL(TEXT("Zero UInstancedStaticMeshComponents created on AMassVisualizer"), CountOwnedISMComponents(VisComp->GetOwner()), 0);

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	FMassEntityHandle NearGroupEntity;
	{
		FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
		FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
		UTEST_TRUE(TEXT("FMassInstancedStaticMeshInfo is valid with MassEngine backend"), Info.IsValid());
		UTEST_EQUAL(TEXT("Two LOD significance ranges built"), Info.GetLODSignificanceRangesNum(), 2);

		// Batch 2 entities in near LOD with PrevTransform + 8 custom data floats (5 playback + 3 RGB via WriteCustomDataFloatsAtStartIndex).
		const FMassEntityHandle EntityA(1, 1);
		const FMassEntityHandle EntityB(2, 1);
		const FTransform CurA(FVector(100.0, 0.0, 0.0));
		const FTransform PrevA(FVector(90.0, 0.0, 0.0));
		const FTransform CurB(FVector(200.0, 0.0, 0.0));
		const FTransform PrevB(FVector(190.0, 0.0, 0.0));
		const FTestPlaybackCustomData PlaybackData;
		float ColorFloats[3] = { 0.25f, 0.5f, 0.75f };

		Info.AddBatchedTransform(EntityA, CurA, PrevA, 0.5f);
		Info.AddBatchedCustomData(PlaybackData, 0.5f, -1.0f, 3);
		Info.WriteCustomDataFloatsAtStartIndex(0, MakeArrayView(ColorFloats, 3), 0.5f, 8, 5);

		Info.AddBatchedTransform(EntityB, CurB, PrevB, 0.5f);
		Info.AddBatchedCustomData(PlaybackData, 0.5f, -1.0f, 3);
		Info.WriteCustomDataFloatsAtStartIndex(0, MakeArrayView(ColorFloats, 3), 0.5f, 8, 5);

		VisComp->EndVisualChanges();
		EndOfFrameSubsystem->SendEndOfFrameUpdates();
		FlushRenderingCommands();

		const FMassLODSignificanceRange* NearRange = Info.GetLODSignificanceRange(0.5f);
		UTEST_NOT_NULL(TEXT("Near LOD range exists"), NearRange);
		UTEST_FALSE(TEXT("Near LOD range has static mesh refs"), NearRange->StaticMeshRefs.IsEmpty());
		const FISMCSharedDataKey NearKey = NearRange->StaticMeshRefs[0];
		UTEST_TRUE(TEXT("Near LOD ref key is a MassEngine entity"), NearKey.IsMassEntity());
		NearGroupEntity = NearKey.GetMassEntity();
		UTEST_TRUE(TEXT("Near group entity is active"), EntityManager.IsEntityActive(NearGroupEntity));

		const FMassRenderISMFragment* NearISM = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(NearGroupEntity);
		UTEST_NOT_NULL(TEXT("Near group FMassRenderISMFragment exists"), NearISM);
		UTEST_EQUAL(TEXT("Near group has 2 live instances"), NearISM->NumLiveInstances, 2);

		if (FApp::CanEverRender())
		{
			const FMassPrimitiveRenderStateFragment* RenderState =
				EntityManager.GetFragmentDataPtr<FMassPrimitiveRenderStateFragment>(NearGroupEntity);
			UTEST_NOT_NULL(TEXT("Near group render state fragment"), RenderState);
			UTEST_TRUE(TEXT("Near group has render state helper"), RenderState->HasRenderStateHelper());
			UTEST_TRUE(TEXT("Scene proxy created on same frame"), RenderState->GetRenderStateHelper().IsRenderStateCreated());
		}

		// Next frame with 0 batched entities transitions N -> 0 without destroying the group entity.
		VisComp->BeginVisualChanges();
		VisComp->EndVisualChanges();
		EndOfFrameSubsystem->SendEndOfFrameUpdates();
		FlushRenderingCommands();

		UTEST_TRUE(TEXT("Group entity survives 0-instance frame"), EntityManager.IsEntityActive(NearGroupEntity));
		NearISM = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(NearGroupEntity);
		UTEST_NOT_NULL(TEXT("Near group fragment after 0-instance frame"), NearISM);
		UTEST_EQUAL(TEXT("NumLiveInstances dropped to 0"), NearISM->NumLiveInstances, 0);

		VisComp->BeginVisualChanges();
		Info.AddBatchedTransform(EntityA, CurA, PrevA, 0.5f);
		VisComp->EndVisualChanges();
		EndOfFrameSubsystem->SendEndOfFrameUpdates();
		FlushRenderingCommands();

		NearISM = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(NearGroupEntity);
		UTEST_NOT_NULL(TEXT("Near group fragment after repopulate"), NearISM);
		UTEST_EQUAL(TEXT("NumLiveInstances restored to 1"), NearISM->NumLiveInstances, 1);
	}

	// Invalidate render state then drop to 0 before recreate: must gate out proxy creation instead of attaching stale DataProxy.
	VisComp->DirtyVisuals();
	VisComp->BeginVisualChanges();
	VisComp->EndVisualChanges();
	EndOfFrameSubsystem->SendEndOfFrameUpdates();
	FlushRenderingCommands();

	if (FApp::CanEverRender())
	{
		const FMassPrimitiveRenderStateFragment* RenderState =
			EntityManager.GetFragmentDataPtr<FMassPrimitiveRenderStateFragment>(NearGroupEntity);
		UTEST_NOT_NULL(TEXT("Near group render state fragment after dirty+empty"), RenderState);
		UTEST_TRUE(TEXT("Near group has render state helper after dirty+empty"), RenderState->HasRenderStateHelper());
		UTEST_FALSE(TEXT("Empty group after DirtyVisuals stays gated out"), RenderState->GetRenderStateHelper().IsRenderStateCreated());
	}

	{
		FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
		FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
		VisComp->BeginVisualChanges();
		Info.AddBatchedTransform(FMassEntityHandle(1, 1), FTransform(FVector(100.0, 0.0, 0.0)), FTransform(FVector(90.0, 0.0, 0.0)), 0.5f);
		VisComp->EndVisualChanges();
	}
	EndOfFrameSubsystem->SendEndOfFrameUpdates();
	FlushRenderingCommands();

	if (FApp::CanEverRender())
	{
		const FMassPrimitiveRenderStateFragment* RenderState =
			EntityManager.GetFragmentDataPtr<FMassPrimitiveRenderStateFragment>(NearGroupEntity);
		UTEST_NOT_NULL(TEXT("Near group render state fragment after repopulate"), RenderState);
		UTEST_TRUE(TEXT("Near group has render state helper after repopulate"), RenderState->HasRenderStateHelper());
		UTEST_TRUE(TEXT("Scene proxy recreated after gated-out empty state"), RenderState->GetRenderStateHelper().IsRenderStateCreated());
	}

	// RemoveVisualDesc destroys the MassEngine group entities cleanly even when World->bIsTearingDown is set.
	TestWorld.World->BeginTearingDown();
	RepSubsystem->RemoveVisualDesc(DescHandle);
	EndOfFrameSubsystem->SendEndOfFrameUpdates();
	UTEST_FALSE(TEXT("Near group entity destroyed during teardown"), EntityManager.IsEntityValid(NearGroupEntity));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassRepresentationStationaryAndExternalISMCTest
	, "System.Mass.Representation.MassEngineISM.StationaryManagedDeltaAndExternalISMCCoexistence"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
bool FMassRepresentationStationaryAndExternalISMCTest::RunTest(const FString& Parameters)
{
	using namespace MassRepresentationISMTests;

	FScopedUseMassEngineISMCVar ScopedCVar;
	if (!ScopedCVar.Initialize(*this))
	{
		return false;
	}
	ScopedCVar.Set(true);
	UTEST_TRUE(TEXT("mass.representation.UseMassEngineISM enabled"), ScopedCVar.Get());

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Cube mesh"), CubeMesh);

	FScopedMassRepresentationTestWorld TestWorld;
	if (!TestWorld.Initialize(*this))
	{
		return false;
	}

	UMassEntitySubsystem* EntitySubsystem = TestWorld.EntitySubsystem;
	UMassRepresentationSubsystem* RepSubsystem = TestWorld.RepSubsystem;
	UMassEndOfFrameSubsystem* EndOfFrameSubsystem = TestWorld.EndOfFrameSubsystem;
	UMassVisualizationComponent* VisComp = TestWorld.VisComp;

	// Stationary Mass-owned desc (bRequiresExternalInstanceIDTracking = true) -> DynamicManagedGroup, 0 ISMCs created.
	FStaticMeshInstanceVisualizationDesc StationaryDesc;
	FMassStaticMeshInstanceVisualizationMeshDesc& MeshDesc = StationaryDesc.Meshes.AddDefaulted_GetRef();
	MeshDesc.Mesh = CubeMesh;
	MeshDesc.Mobility = EComponentMobility::Stationary;
	MeshDesc.bRequiresExternalInstanceIDTracking = true;
	MeshDesc.MinLODSignificance = 0.0f;
	MeshDesc.MaxLODSignificance = 4.0f;
	StationaryDesc.CustomDataFloats = { 0.5f, 0.75f };

	const FStaticMeshInstanceVisualizationDescHandle StationaryHandle = RepSubsystem->FindOrAddStaticMeshDesc(StationaryDesc);
	UTEST_TRUE(TEXT("Stationary desc registered"), StationaryHandle.IsValid());

	VisComp->BeginVisualChanges();
	UTEST_EQUAL(TEXT("Zero ISMCs created for stationary MassEngine desc"), CountOwnedISMComponents(VisComp->GetOwner()), 0);

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	FMassEntityHandle GroupEntity;
	{
		FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
		FMassInstancedStaticMeshInfo& StationaryInfo = ISMInfos[StationaryHandle.ToIndex()];
		FMassLODSignificanceRange* Range = StationaryInfo.GetLODSignificanceRange(0.0f);
		UTEST_NOT_NULL(TEXT("Stationary LOD range exists"), Range);
		UTEST_FALSE(TEXT("Stationary LOD range has static mesh refs"), Range->StaticMeshRefs.IsEmpty());

		GroupEntity = Range->StaticMeshRefs[0].GetMassEntity();
		const FMassRenderISMFragment* RenderISM = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
		UTEST_NOT_NULL(TEXT("Stationary group FMassRenderISMFragment exists"), RenderISM);
		UTEST_EQUAL(TEXT("Stationary group uses DynamicManaged"), RenderISM->GroupMode, EMassISMGroupMode::DynamicManaged);

		const FMassEntityHandle EntityA(10, 1);
		const FMassEntityHandle EntityB(11, 1);
		Range->AddInstance(EntityA, FTransform(FVector(10.0, 0.0, 0.0)));
		Range->AddBatchedCustomDataFloats(StationaryDesc.CustomDataFloats, {});
		Range->AddInstance(EntityB, FTransform(FVector(20.0, 0.0, 0.0)));
		Range->AddBatchedCustomDataFloats(StationaryDesc.CustomDataFloats, {});

		VisComp->EndVisualChanges();
		EndOfFrameSubsystem->SendEndOfFrameUpdates();
		FlushRenderingCommands();

		UE::MassEngine::Mesh::FMassISMGroupVisualInfo VisualInfo;
		UTEST_TRUE(TEXT("Stationary visual info after add"), UE::MassEngine::Mesh::TryGetISMGroupVisualInfo(EntityManager, GroupEntity, VisualInfo));
		UTEST_EQUAL(TEXT("2 stationary instances live"), VisualInfo.NumLiveInstances, 2);

		VisComp->BeginVisualChanges();
		StationaryInfo.RemoveInstance(EntityA, 0.0f);
		VisComp->EndVisualChanges();
		EndOfFrameSubsystem->SendEndOfFrameUpdates();
		FlushRenderingCommands();

		UTEST_TRUE(TEXT("Stationary visual info after remove")
			, UE::MassEngine::Mesh::TryGetISMGroupVisualInfo(EntityManager, GroupEntity, VisualInfo));
		UTEST_EQUAL(TEXT("1 stationary instance left after removal"), VisualInfo.NumLiveInstances, 1);
	}

	// Verify external-ISMC registration (InstancedActors path) still coexists when UseMassEngineISM is on.
	UInstancedStaticMeshComponent* ExternalISMC = NewObject<UInstancedStaticMeshComponent>(VisComp->GetOwner());
	ExternalISMC->SetStaticMesh(CubeMesh);
	ExternalISMC->RegisterComponent();
	const FStaticMeshInstanceVisualizationDescHandle ExternalHandle = RepSubsystem->AddVisualDescWithISMComponent(StationaryDesc, *ExternalISMC);
	UTEST_TRUE(TEXT("External ISMC desc registered alongside MassEngine desc"), ExternalHandle.IsValid());
	UTEST_NOT_NULL(TEXT("GetISMCSharedDataForInstancedStaticMesh resolves external ISMC")
		, RepSubsystem->GetISMCSharedDataForInstancedStaticMesh(ExternalISMC));

	RepSubsystem->RemoveVisualDesc(ExternalHandle);
	ExternalISMC->DestroyComponent();
	RepSubsystem->RemoveVisualDesc(StationaryHandle);
	EndOfFrameSubsystem->SendEndOfFrameUpdates();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassRepresentationForEachVisibleStaticMeshVisualTest
	, "System.Mass.Representation.MassEngineISM.ForEachVisibleStaticMeshVisualCoversBothBackends"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
bool FMassRepresentationForEachVisibleStaticMeshVisualTest::RunTest(const FString& Parameters)
{
	using namespace MassRepresentationISMTests;

	FScopedUseMassEngineISMCVar ScopedCVar;
	if (!ScopedCVar.Initialize(*this))
	{
		return false;
	}

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UStaticMesh* CylinderMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	UStaticMesh* SphereMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	UTEST_NOT_NULL(TEXT("Cube mesh"), CubeMesh);
	UTEST_NOT_NULL(TEXT("Cylinder mesh"), CylinderMesh);
	UTEST_NOT_NULL(TEXT("Sphere mesh"), SphereMesh);

	struct FMeshVisualCount
	{
		int32 Renderers = 0;
		int32 Instances = 0;
	};
	auto GatherCounts = [](const UMassVisualizationComponent& Comp) -> TMap<const UStaticMesh*, FMeshVisualCount>
	{
		TMap<const UStaticMesh*, FMeshVisualCount> Counts;
		Comp.ForEachVisibleStaticMeshVisual([&Counts](const UStaticMesh& Mesh, const int32 InstanceCount)
		{
			FMeshVisualCount& Entry = Counts.FindOrAdd(&Mesh);
			++Entry.Renderers;
			Entry.Instances += InstanceCount;
		});
		return Counts;
	};

	// Phase 1: UseMassEngineISM=0 (UInstancedStaticMeshComponent backend).
	ScopedCVar.Set(false);
	UTEST_FALSE(TEXT("mass.representation.UseMassEngineISM disabled for ISMC phase"), ScopedCVar.Get());
	{
		FScopedMassRepresentationTestWorld TestWorldISMC;
		if (!TestWorldISMC.Initialize(*this))
		{
			return false;
		}

		UMassRepresentationSubsystem* RepSubsystem = TestWorldISMC.RepSubsystem;
		UMassVisualizationComponent* VisComp = TestWorldISMC.VisComp;

		FStaticMeshInstanceVisualizationDesc Desc;
		FMassStaticMeshInstanceVisualizationMeshDesc& MeshDesc = Desc.Meshes.AddDefaulted_GetRef();
		MeshDesc.Mesh = CubeMesh;
		MeshDesc.ISMComponentClass = UInstancedStaticMeshComponent::StaticClass();
		MeshDesc.MinLODSignificance = 0.0f;
		MeshDesc.MaxLODSignificance = 4.0f;

		const FStaticMeshInstanceVisualizationDescHandle DescHandle = RepSubsystem->FindOrAddStaticMeshDesc(Desc);
		UTEST_TRUE(TEXT("ISMC phase desc registered"), DescHandle.IsValid());

		VisComp->BeginVisualChanges();
		UInstancedStaticMeshComponent* OwnedISMC = nullptr;
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
			Info.AddBatchedTransform(FMassEntityHandle(1, 1), FTransform(FVector(100.0, 0.0, 0.0)), FTransform(FVector(100.0, 0.0, 0.0)), 0.5f);
			Info.AddBatchedTransform(FMassEntityHandle(2, 1), FTransform(FVector(200.0, 0.0, 0.0)), FTransform(FVector(200.0, 0.0, 0.0)), 0.5f);
			const FMassLODSignificanceRange* Range = Info.GetLODSignificanceRange(0.5f);
			UTEST_NOT_NULL(TEXT("ISMC phase LOD range"), Range);
			UTEST_FALSE(TEXT("ISMC phase LOD range has static mesh refs"), Range->StaticMeshRefs.IsEmpty());
			OwnedISMC = Range->StaticMeshRefs[0].ResolveObjectPtrEvenIfGarbage();
		}
		VisComp->EndVisualChanges();

		UTEST_NOT_NULL(TEXT("ISMC phase created component"), OwnedISMC);

		TMap<const UStaticMesh*, FMeshVisualCount> Counts = GatherCounts(*VisComp);
		UTEST_EQUAL(TEXT("ISMC phase mesh count"), Counts.Num(), 1);
		UTEST_EQUAL(TEXT("ISMC phase cube renderers"), Counts.FindRef(CubeMesh).Renderers, 1);
		UTEST_EQUAL(TEXT("ISMC phase cube instances"), Counts.FindRef(CubeMesh).Instances, 2);

		// Empty frame preserves 0-instance renderer callback.
		VisComp->BeginVisualChanges();
		VisComp->EndVisualChanges();
		Counts = GatherCounts(*VisComp);
		UTEST_EQUAL(TEXT("ISMC phase 0-instance cube renderers"), Counts.FindRef(CubeMesh).Renderers, 1);
		UTEST_EQUAL(TEXT("ISMC phase 0-instance cube instances"), Counts.FindRef(CubeMesh).Instances, 0);

		// Repopulate 1 instance and verify visibility/registration filters.
		VisComp->BeginVisualChanges();
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			ISMInfos[DescHandle.ToIndex()].AddBatchedTransform(FMassEntityHandle(1, 1)
				, FTransform(FVector(100.0, 0.0, 0.0)), FTransform(FVector(100.0, 0.0, 0.0)), 0.5f);
		}
		VisComp->EndVisualChanges();

		OwnedISMC->SetVisibility(false);
		UTEST_EQUAL(TEXT("Invisible ISMC skipped"), GatherCounts(*VisComp).Num(), 0);
		OwnedISMC->SetVisibility(true);
		UTEST_EQUAL(TEXT("Restored visible ISMC reported"), GatherCounts(*VisComp).FindRef(CubeMesh).Instances, 1);

		OwnedISMC->SetHiddenInGame(true);
		UTEST_EQUAL(TEXT("HiddenInGame ISMC skipped"), GatherCounts(*VisComp).Num(), 0);
		OwnedISMC->SetHiddenInGame(false);
		UTEST_EQUAL(TEXT("Restored non-hidden ISMC reported"), GatherCounts(*VisComp).FindRef(CubeMesh).Instances, 1);

		OwnedISMC->UnregisterComponent();
		UTEST_EQUAL(TEXT("Unregistered ISMC skipped"), GatherCounts(*VisComp).Num(), 0);
		OwnedISMC->RegisterComponent();
		UTEST_EQUAL(TEXT("Re-registered ISMC reported"), GatherCounts(*VisComp).FindRef(CubeMesh).Instances, 1);

		RepSubsystem->RemoveVisualDesc(DescHandle);
	}

	// Phase 2: UseMassEngineISM=1 (DynamicDenseGroup + DynamicManagedGroup + external ISMC coexistence).
	ScopedCVar.Set(true);
	UTEST_TRUE(TEXT("mass.representation.UseMassEngineISM enabled for MassEngine phase"), ScopedCVar.Get());
	{
		FScopedMassRepresentationTestWorld TestWorldMassEngine;
		if (!TestWorldMassEngine.Initialize(*this))
		{
			return false;
		}

		UMassEntitySubsystem* EntitySubsystem = TestWorldMassEngine.EntitySubsystem;
		UMassRepresentationSubsystem* RepSubsystem = TestWorldMassEngine.RepSubsystem;
		UMassEndOfFrameSubsystem* EndOfFrameSubsystem = TestWorldMassEngine.EndOfFrameSubsystem;
		UMassVisualizationComponent* VisComp = TestWorldMassEngine.VisComp;

		FStaticMeshInstanceVisualizationDesc DenseDesc;
		FMassStaticMeshInstanceVisualizationMeshDesc& DenseMeshDesc = DenseDesc.Meshes.AddDefaulted_GetRef();
		DenseMeshDesc.Mesh = CubeMesh;
		DenseMeshDesc.ISMComponentClass = nullptr;
		DenseMeshDesc.MinLODSignificance = 0.0f;
		DenseMeshDesc.MaxLODSignificance = 4.0f;
		const FStaticMeshInstanceVisualizationDescHandle DenseHandle = RepSubsystem->FindOrAddStaticMeshDesc(DenseDesc);
		UTEST_TRUE(TEXT("Dense desc registered"), DenseHandle.IsValid());

		FStaticMeshInstanceVisualizationDesc ManagedDesc;
		FMassStaticMeshInstanceVisualizationMeshDesc& ManagedMeshDesc = ManagedDesc.Meshes.AddDefaulted_GetRef();
		ManagedMeshDesc.Mesh = CylinderMesh;
		ManagedMeshDesc.Mobility = EComponentMobility::Stationary;
		ManagedMeshDesc.bRequiresExternalInstanceIDTracking = true;
		ManagedMeshDesc.MinLODSignificance = 0.0f;
		ManagedMeshDesc.MaxLODSignificance = 4.0f;
		const FStaticMeshInstanceVisualizationDescHandle ManagedHandle = RepSubsystem->FindOrAddStaticMeshDesc(ManagedDesc);
		UTEST_TRUE(TEXT("Managed desc registered"), ManagedHandle.IsValid());

		UInstancedStaticMeshComponent* ExternalISMC = NewObject<UInstancedStaticMeshComponent>(VisComp->GetOwner());
		ExternalISMC->SetStaticMesh(SphereMesh);
		ExternalISMC->RegisterComponent();
		FStaticMeshInstanceVisualizationDesc ExternalDesc;
		FMassStaticMeshInstanceVisualizationMeshDesc& ExternalMeshDesc = ExternalDesc.Meshes.AddDefaulted_GetRef();
		ExternalMeshDesc.Mesh = SphereMesh;
		ExternalMeshDesc.Mobility = EComponentMobility::Stationary;
		ExternalMeshDesc.bRequiresExternalInstanceIDTracking = true;
		ExternalMeshDesc.MinLODSignificance = 0.0f;
		ExternalMeshDesc.MaxLODSignificance = 4.0f;
		const FStaticMeshInstanceVisualizationDescHandle ExternalHandle = RepSubsystem->AddVisualDescWithISMComponent(ExternalDesc, *ExternalISMC);
		UTEST_TRUE(TEXT("External ISMC desc registered"), ExternalHandle.IsValid());

		VisComp->BeginVisualChanges();
		FMassEntityHandle CubeGroupEntity;
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			FMassInstancedStaticMeshInfo& DenseInfo = ISMInfos[DenseHandle.ToIndex()];
			DenseInfo.AddBatchedTransform(FMassEntityHandle(1, 1), FTransform(FVector(100.0, 0.0, 0.0)), FTransform(FVector(100.0, 0.0, 0.0)), 0.5f);
			DenseInfo.AddBatchedTransform(FMassEntityHandle(2, 1), FTransform(FVector(200.0, 0.0, 0.0)), FTransform(FVector(200.0, 0.0, 0.0)), 0.5f);
			const FMassLODSignificanceRange* DenseRange = DenseInfo.GetLODSignificanceRange(0.5f);
			UTEST_NOT_NULL(TEXT("Dense LOD range"), DenseRange);
			UTEST_FALSE(TEXT("Dense LOD range has static mesh refs"), DenseRange->StaticMeshRefs.IsEmpty());
			UTEST_TRUE(TEXT("Dense ref key is MassEngine entity"), DenseRange->StaticMeshRefs[0].IsMassEntity());
			CubeGroupEntity = DenseRange->StaticMeshRefs[0].GetMassEntity();

			FMassInstancedStaticMeshInfo& ManagedInfo = ISMInfos[ManagedHandle.ToIndex()];
			FMassLODSignificanceRange* ManagedRange = ManagedInfo.GetLODSignificanceRange(0.5f);
			UTEST_NOT_NULL(TEXT("Managed LOD range"), ManagedRange);
			ManagedRange->AddInstance(FMassEntityHandle(10, 1), FTransform(FVector(10.0, 0.0, 0.0)));
			ManagedRange->AddInstance(FMassEntityHandle(11, 1), FTransform(FVector(20.0, 0.0, 0.0)));
			ManagedRange->AddInstance(FMassEntityHandle(12, 1), FTransform(FVector(30.0, 0.0, 0.0)));

			FMassInstancedStaticMeshInfo& ExternalInfo = ISMInfos[ExternalHandle.ToIndex()];
			FMassLODSignificanceRange* ExternalRange = ExternalInfo.GetLODSignificanceRange(0.5f);
			UTEST_NOT_NULL(TEXT("External ISMC LOD range"), ExternalRange);
			ExternalRange->AddInstance(FMassEntityHandle(20, 1), FTransform(FVector(50.0, 0.0, 0.0)));
		}
		VisComp->EndVisualChanges();
		EndOfFrameSubsystem->SendEndOfFrameUpdates();
		FlushRenderingCommands();

		TMap<const UStaticMesh*, FMeshVisualCount> Counts = GatherCounts(*VisComp);
		UTEST_EQUAL(TEXT("Coexistence mesh count"), Counts.Num(), 3);
		UTEST_EQUAL(TEXT("Dense Cube renderers"), Counts.FindRef(CubeMesh).Renderers, 1);
		UTEST_EQUAL(TEXT("Dense Cube instances"), Counts.FindRef(CubeMesh).Instances, 2);
		UTEST_EQUAL(TEXT("Managed Cylinder renderers"), Counts.FindRef(CylinderMesh).Renderers, 1);
		UTEST_EQUAL(TEXT("Managed Cylinder instances"), Counts.FindRef(CylinderMesh).Instances, 3);
		UTEST_EQUAL(TEXT("External Sphere renderers"), Counts.FindRef(SphereMesh).Renderers, 1);
		UTEST_EQUAL(TEXT("External Sphere instances"), Counts.FindRef(SphereMesh).Instances, 1);

		// Empty frame drops Dense Cube to 0 while preserving renderer callback and keeping Cylinder + Sphere intact.
		VisComp->BeginVisualChanges();
		VisComp->EndVisualChanges();
		EndOfFrameSubsystem->SendEndOfFrameUpdates();
		FlushRenderingCommands();

		Counts = GatherCounts(*VisComp);
		UTEST_EQUAL(TEXT("0-instance coexistence mesh count"), Counts.Num(), 3);
		UTEST_EQUAL(TEXT("0-instance Dense Cube renderers"), Counts.FindRef(CubeMesh).Renderers, 1);
		UTEST_EQUAL(TEXT("0-instance Dense Cube instances"), Counts.FindRef(CubeMesh).Instances, 0);
		UTEST_EQUAL(TEXT("Managed Cylinder unchanged"), Counts.FindRef(CylinderMesh).Instances, 3);
		UTEST_EQUAL(TEXT("External Sphere unchanged"), Counts.FindRef(SphereMesh).Instances, 1);

		// Repopulate Cube with 1 instance so visibility filtering runs on a live group.
		VisComp->BeginVisualChanges();
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			ISMInfos[DenseHandle.ToIndex()].AddBatchedTransform(FMassEntityHandle(1, 1)
				, FTransform(FVector(100.0, 0.0, 0.0)), FTransform(FVector(100.0, 0.0, 0.0)), 0.5f);
		}
		VisComp->EndVisualChanges();
		EndOfFrameSubsystem->SendEndOfFrameUpdates();
		FlushRenderingCommands();

		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

		// FMassRenderPrimitiveFragment::bIsVisible = false skips Cube group.
		FMassRenderPrimitiveFragment* RenderPrimitive = EntityManager.GetFragmentDataPtr<FMassRenderPrimitiveFragment>(CubeGroupEntity);
		UTEST_NOT_NULL(TEXT("Cube group FMassRenderPrimitiveFragment"), RenderPrimitive);
		RenderPrimitive->bIsVisible = false;
		Counts = GatherCounts(*VisComp);
		UTEST_FALSE(TEXT("Invisible MassEngine group skipped"), Counts.Contains(CubeMesh));
		UTEST_EQUAL(TEXT("Cylinder still reported when Cube invisible"), Counts.FindRef(CylinderMesh).Instances, 3);
		UTEST_EQUAL(TEXT("Sphere still reported when Cube invisible"), Counts.FindRef(SphereMesh).Instances, 1);

		RenderPrimitive->bIsVisible = true;
		Counts = GatherCounts(*VisComp);
		UTEST_EQUAL(TEXT("Restored visible MassEngine group reported"), Counts.FindRef(CubeMesh).Instances, 1);

		// FMassVisualizationMeshFragment::HiddenInGame = true via const-shared-fragment swap skips Cube group.
		const FMassVisualizationMeshFragment* OriginalVisMesh =
			EntityManager.GetConstSharedFragmentDataPtr<FMassVisualizationMeshFragment>(CubeGroupEntity);
		UTEST_NOT_NULL(TEXT("Cube group FMassVisualizationMeshFragment"), OriginalVisMesh);
		const FMassVisualizationMeshFragment RestoredVisMesh = *OriginalVisMesh;
		FMassVisualizationMeshFragment HiddenVisMesh = RestoredVisMesh;
		HiddenVisMesh.HiddenInGame = true;
		UTEST_TRUE(TEXT("Swapped HiddenInGame=true const shared fragment")
			, EntityManager.SwapConstSharedFragmentForEntity(CubeGroupEntity, EntityManager.GetOrCreateConstSharedFragment(HiddenVisMesh)));

		Counts = GatherCounts(*VisComp);
		UTEST_FALSE(TEXT("HiddenInGame MassEngine group skipped"), Counts.Contains(CubeMesh));
		UTEST_EQUAL(TEXT("Cylinder still reported when Cube hidden in game"), Counts.FindRef(CylinderMesh).Instances, 3);
		UTEST_EQUAL(TEXT("Sphere still reported when Cube hidden in game"), Counts.FindRef(SphereMesh).Instances, 1);

		UTEST_TRUE(TEXT("Restored HiddenInGame=false const shared fragment")
			, EntityManager.SwapConstSharedFragmentForEntity(CubeGroupEntity, EntityManager.GetOrCreateConstSharedFragment(RestoredVisMesh)));
		Counts = GatherCounts(*VisComp);
		UTEST_EQUAL(TEXT("Restored non-hidden MassEngine group reported"), Counts.FindRef(CubeMesh).Instances, 1);

		RepSubsystem->RemoveVisualDesc(ExternalHandle);
		ExternalISMC->DestroyComponent();
		RepSubsystem->RemoveVisualDesc(DenseHandle);
		RepSubsystem->RemoveVisualDesc(ManagedHandle);
		EndOfFrameSubsystem->SendEndOfFrameUpdates();

		UTEST_EQUAL(TEXT("All visuals removed -> zero callbacks"), GatherCounts(*VisComp).Num(), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassRepresentationSubInstanceBatchingParityTest
	, "System.Mass.Representation.MassEngineISM.SubInstanceBatchingParity"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
bool FMassRepresentationSubInstanceBatchingParityTest::RunTest(const FString& Parameters)
{
	using namespace MassRepresentationISMTests;

	FScopedUseMassEngineISMCVar ScopedCVar;
	if (!ScopedCVar.Initialize(*this))
	{
		return false;
	}

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Cube mesh"), CubeMesh);

	const FMassEntityHandle EntityA(101, 1);
	const FMassEntityHandle EntityB(102, 1);

	// Phase 1: Legacy ISMC backend (UseMassEngineISM=0).
	ScopedCVar.Set(false);
	UTEST_FALSE(TEXT("UseMassEngineISM disabled for legacy ISMC phase"), ScopedCVar.Get());
	{
		FScopedMassRepresentationTestWorld TestWorldISMC;
		if (!TestWorldISMC.Initialize(*this))
		{
			return false;
		}

		UMassRepresentationSubsystem* RepSubsystem = TestWorldISMC.RepSubsystem;
		UMassVisualizationComponent* VisComp = TestWorldISMC.VisComp;

		FStaticMeshInstanceVisualizationDesc Desc;
		FMassStaticMeshInstanceVisualizationMeshDesc& MeshDesc = Desc.Meshes.AddDefaulted_GetRef();
		MeshDesc.Mesh = CubeMesh;
		MeshDesc.ISMComponentClass = UInstancedStaticMeshComponent::StaticClass();
		MeshDesc.MinLODSignificance = 0.0f;
		MeshDesc.MaxLODSignificance = 4.0f;

		const FStaticMeshInstanceVisualizationDescHandle DescHandle = RepSubsystem->FindOrAddStaticMeshDesc(Desc);
		UTEST_TRUE(TEXT("ISMC phase desc registered"), DescHandle.IsValid());

		VisComp->BeginVisualChanges();
		UInstancedStaticMeshComponent* OwnedISMC = nullptr;
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
			const FMassLODSignificanceRange* Range = Info.GetLODSignificanceRange(0.5f);
			UTEST_NOT_NULL(TEXT("ISMC phase LOD range"), Range);
			UTEST_FALSE(TEXT("ISMC phase LOD range has static mesh refs"), Range->StaticMeshRefs.IsEmpty());
			OwnedISMC = Range->StaticMeshRefs[0].ResolveObjectPtrEvenIfGarbage();
			UTEST_NOT_NULL(TEXT("ISMC phase component"), OwnedISMC);

			// Frame 1: 4 lights for the same EntityA with SubInstanceIndex 0..3.
			for (uint32 SubIndex = 0; SubIndex < 4; ++SubIndex)
			{
				const FTransform T(FVector(100.0 * static_cast<double>(SubIndex + 1), 0.0, 0.0));
				const float CustomVal = 10.0f + static_cast<float>(SubIndex);
				Info.AddBatchedTransform(EntityA, T, T, 0.5f, -1.0f, SubIndex);
				Info.AddBatchedCustomData(CustomVal, 0.5f);
			}
		}
		VisComp->EndVisualChanges();

		UTEST_EQUAL(TEXT("ISMC renders all 4 sub-instances for EntityA"), OwnedISMC->GetInstanceCount(), 4);
		UTEST_EQUAL(TEXT("ISMC custom data float count"), OwnedISMC->NumCustomDataFloats, 1);

		auto VerifyISMCTransformsAndCustomData = [this, OwnedISMC](const TArray<double>& ExpectedXs
			, const TArray<float>& ExpectedFloats, const TCHAR* ContextLabel) -> bool
		{
			const int32 Count = OwnedISMC->GetInstanceCount();
			UTEST_EQUAL(ContextLabel, Count, ExpectedXs.Num());
			TArray<bool> Matched;
			Matched.Init(false, ExpectedXs.Num());
			for (int32 InstanceIdx = 0; InstanceIdx < Count; ++InstanceIdx)
			{
				FTransform InstanceTransform;
				UTEST_TRUE(ContextLabel, OwnedISMC->GetInstanceTransform(InstanceIdx, InstanceTransform, /*bWorldSpace=*/true));
				const float CustomFloat = OwnedISMC->PerInstanceSMCustomData.IsValidIndex(InstanceIdx)
					? OwnedISMC->PerInstanceSMCustomData[InstanceIdx]
					: -1.0f;
				bool bFound = false;
				for (int32 ExpIdx = 0; ExpIdx < ExpectedXs.Num(); ++ExpIdx)
				{
					if (!Matched[ExpIdx]
						&& FMath::IsNearlyEqual(InstanceTransform.GetLocation().X, ExpectedXs[ExpIdx], 0.1)
						&& FMath::IsNearlyEqual(CustomFloat, ExpectedFloats[ExpIdx]))
					{
						Matched[ExpIdx] = true;
						bFound = true;
						break;
					}
				}
				UTEST_TRUE(ContextLabel, bFound);
			}
			return true;
		};

		if (!VerifyISMCTransformsAndCustomData({ 100.0, 200.0, 300.0, 400.0 }, { 10.0f, 11.0f, 12.0f, 13.0f }, TEXT("Frame 1 ISMC 4 sub-instances")))
		{
			return false;
		}

		// Frame 2: Update all 4 lights + submit a same-frame duplicate of (EntityA, 1) (legacy-only dedup).
		VisComp->BeginVisualChanges();
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
			for (uint32 SubIndex = 0; SubIndex < 4; ++SubIndex)
			{
				const FTransform T(FVector(500.0 + 100.0 * static_cast<double>(SubIndex), 0.0, 0.0));
				const float CustomVal = 20.0f + static_cast<float>(SubIndex);
				Info.AddBatchedTransform(EntityA, T, T, 0.5f, -1.0f, SubIndex);
				Info.AddBatchedCustomData(CustomVal, 0.5f);
			}
			const FTransform DupT(FVector(9999.0, 0.0, 0.0));
			const float DupCustomVal = 99.0f;
			Info.AddBatchedTransform(EntityA, DupT, DupT, 0.5f, -1.0f, 1u);
			Info.AddBatchedCustomData(DupCustomVal, 0.5f);
		}
		VisComp->EndVisualChanges();

		if (!VerifyISMCTransformsAndCustomData({ 500.0, 600.0, 700.0, 800.0 }, { 20.0f, 21.0f, 22.0f, 23.0f }
			, TEXT("Frame 2 ISMC updated 4 sub-instances + same-frame dup dedup")))
		{
			return false;
		}

		// Frame 3: Partial removal (omit SubIndex 2).
		VisComp->BeginVisualChanges();
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
			for (const uint32 SubIndex : { 0u, 1u, 3u })
			{
				const FTransform T(FVector(500.0 + 100.0 * static_cast<double>(SubIndex), 0.0, 0.0));
				const float CustomVal = 30.0f + static_cast<float>(SubIndex);
				Info.AddBatchedTransform(EntityA, T, T, 0.5f, -1.0f, SubIndex);
				Info.AddBatchedCustomData(CustomVal, 0.5f);
			}
		}
		VisComp->EndVisualChanges();

		if (!VerifyISMCTransformsAndCustomData({ 500.0, 600.0, 800.0 }, { 30.0f, 31.0f, 33.0f }, TEXT("Frame 3 ISMC partial removal (3 left)")))
		{
			return false;
		}

		// Frame 4: Transition >0 -> 0-only (only EntityB with default SubIndex 0) must purge EntityA's SubInstanceToPrimitiveIdMap entries.
		VisComp->BeginVisualChanges();
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
			const FTransform TB(FVector(1200.0, 0.0, 0.0));
			const float CustomB = 40.0f;
			Info.AddBatchedTransform(EntityB, TB, TB, 0.5f);
			Info.AddBatchedCustomData(CustomB, 0.5f);
		}
		VisComp->EndVisualChanges();

		if (!VerifyISMCTransformsAndCustomData({ 1200.0 }, { 40.0f }, TEXT("Frame 4 ISMC >0 -> 0-only transition")))
		{
			return false;
		}

		// Frame 5: Transition 0-only -> >0 (only EntityA SubIndex 1 at slot 0), then add EntityB SubIndex 0 at slot 1.
		VisComp->BeginVisualChanges();
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
			const FTransform TA1(FVector(1500.0, 0.0, 0.0));
			const float CustomA1 = 50.0f;
			Info.AddBatchedTransform(EntityA, TA1, TA1, 0.5f, -1.0f, 1u);
			Info.AddBatchedCustomData(CustomA1, 0.5f);
		}
		VisComp->EndVisualChanges();
		UTEST_EQUAL(TEXT("Frame 5a ISMC 0-only -> >0 count"), OwnedISMC->GetInstanceCount(), 1);

		VisComp->BeginVisualChanges();
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
			const FTransform TA1(FVector(1500.0, 0.0, 0.0));
			const float CustomA1 = 50.0f;
			Info.AddBatchedTransform(EntityA, TA1, TA1, 0.5f, -1.0f, 1u);
			Info.AddBatchedCustomData(CustomA1, 0.5f);

			const FTransform TB(FVector(1200.0, 0.0, 0.0));
			const float CustomB = 40.0f;
			Info.AddBatchedTransform(EntityB, TB, TB, 0.5f);
			Info.AddBatchedCustomData(CustomB, 0.5f);
		}
		VisComp->EndVisualChanges();
		UTEST_EQUAL(TEXT("Frame 5b ISMC count"), OwnedISMC->GetInstanceCount(), 2);

		// Frame 6: Explicit Info.RemoveInstance(EntityA) while re-adding (EntityA, 1) and keeping (EntityB, 0).
		// ProcessRemoves clears (EntityA, 1) from SubInstanceToPrimitiveIdMap and swap-moves EntityB into slot 0.
		// Deferred add then appends (EntityA, 1) at slot 1.
		VisComp->BeginVisualChanges();
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
			Info.RemoveInstance(EntityA, 0.5f);
			const FTransform TA1New(FVector(1600.0, 0.0, 0.0));
			const float CustomA1New = 51.0f;
			Info.AddBatchedTransform(EntityA, TA1New, TA1New, 0.5f, -1.0f, 1u);
			Info.AddBatchedCustomData(CustomA1New, 0.5f);
			const FTransform TB(FVector(1200.0, 0.0, 0.0));
			const float CustomB = 40.0f;
			Info.AddBatchedTransform(EntityB, TB, TB, 0.5f);
			Info.AddBatchedCustomData(CustomB, 0.5f);
		}
		VisComp->EndVisualChanges();
		UTEST_EQUAL(TEXT("Frame 6 ISMC count after RemoveInstance + re-add"), OwnedISMC->GetInstanceCount(), 2);
		{
			FTransform Slot0Transform;
			FTransform Slot1Transform;
			UTEST_TRUE(TEXT("Frame 6 slot 0 transform"), OwnedISMC->GetInstanceTransform(0, Slot0Transform, /*bWorldSpace=*/true));
			UTEST_TRUE(TEXT("Frame 6 slot 1 transform"), OwnedISMC->GetInstanceTransform(1, Slot1Transform, /*bWorldSpace=*/true));
			UTEST_TRUE(TEXT("ProcessRemoves swapped EntityB into slot 0"), FMath::IsNearlyEqual(Slot0Transform.GetLocation().X, 1200.0, 0.1));
			UTEST_TRUE(TEXT("ProcessRemoves re-added (EntityA, 1) into slot 1"), FMath::IsNearlyEqual(Slot1Transform.GetLocation().X, 1600.0, 0.1));
		}

		// Explicit RemoveInstance with empty batch leaves 0 instances (both maps cleared).
		VisComp->BeginVisualChanges();
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
			Info.RemoveInstance(EntityA, 0.5f);
			Info.RemoveInstance(EntityB, 0.5f);
		}
		VisComp->EndVisualChanges();
		UTEST_EQUAL(TEXT("Frame 7 ISMC count after full RemoveInstance"), OwnedISMC->GetInstanceCount(), 0);

		RepSubsystem->RemoveVisualDesc(DescHandle);
	}

	// Phase 2: MassEngine DynamicDenseGroup backend (UseMassEngineISM=1).
	ScopedCVar.Set(true);
	UTEST_TRUE(TEXT("UseMassEngineISM enabled for MassEngine phase"), ScopedCVar.Get());
	{
		FScopedMassRepresentationTestWorld TestWorldMassEngine;
		if (!TestWorldMassEngine.Initialize(*this))
		{
			return false;
		}

		UMassEntitySubsystem* EntitySubsystem = TestWorldMassEngine.EntitySubsystem;
		UMassRepresentationSubsystem* RepSubsystem = TestWorldMassEngine.RepSubsystem;
		UMassEndOfFrameSubsystem* EndOfFrameSubsystem = TestWorldMassEngine.EndOfFrameSubsystem;
		UMassVisualizationComponent* VisComp = TestWorldMassEngine.VisComp;

		FStaticMeshInstanceVisualizationDesc Desc;
		FMassStaticMeshInstanceVisualizationMeshDesc& MeshDesc = Desc.Meshes.AddDefaulted_GetRef();
		MeshDesc.Mesh = CubeMesh;
		MeshDesc.ISMComponentClass = nullptr;
		MeshDesc.MinLODSignificance = 0.0f;
		MeshDesc.MaxLODSignificance = 4.0f;

		const FStaticMeshInstanceVisualizationDescHandle DescHandle = RepSubsystem->FindOrAddStaticMeshDesc(Desc);
		UTEST_TRUE(TEXT("MassEngine phase desc registered"), DescHandle.IsValid());

		VisComp->BeginVisualChanges();
		UTEST_EQUAL(TEXT("Zero ISMCs created in MassEngine phase"), CountOwnedISMComponents(VisComp->GetOwner()), 0);

		FMassEntityHandle GroupEntity;
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
			const FMassLODSignificanceRange* Range = Info.GetLODSignificanceRange(0.5f);
			UTEST_NOT_NULL(TEXT("MassEngine phase LOD range"), Range);
			UTEST_FALSE(TEXT("MassEngine phase LOD range has static mesh refs"), Range->StaticMeshRefs.IsEmpty());
			UTEST_TRUE(TEXT("Ref key is MassEngine entity"), Range->StaticMeshRefs[0].IsMassEntity());
			GroupEntity = Range->StaticMeshRefs[0].GetMassEntity();

			for (uint32 SubIndex = 0; SubIndex < 4; ++SubIndex)
			{
				const FTransform T(FVector(100.0 * static_cast<double>(SubIndex + 1), 0.0, 0.0));
				const float CustomVal = 10.0f + static_cast<float>(SubIndex);
				Info.AddBatchedTransform(EntityA, T, T, 0.5f, -1.0f, SubIndex);
				Info.AddBatchedCustomData(CustomVal, 0.5f);
			}
		}

		// Verify accumulated transforms, entity handles, sub-indices, and custom data before EndVisualChanges drains them.
		const FMassISMCSharedData* SharedData = RepSubsystem->GetISMCSharedDataForDescriptionIndex(DescHandle.ToIndex());
		UTEST_NOT_NULL(TEXT("Pre-EndVisualChanges SharedData exists"), SharedData);
		UTEST_EQUAL(TEXT("Pre-EndVisualChanges Transforms count"), SharedData->GetStaticMeshInstanceTransforms().Num(), 4);
		UTEST_EQUAL(TEXT("Pre-EndVisualChanges EntityHandles count"), SharedData->GetUpdateInstanceIds().Num(), 4);
		UTEST_EQUAL(TEXT("Pre-EndVisualChanges SubIndices count"), SharedData->GetUpdateSubInstanceIds().Num(), 4);
		UTEST_EQUAL(TEXT("Pre-EndVisualChanges CustomData count"), SharedData->GetStaticMeshInstanceCustomFloats().Num(), 4);
		for (int32 Index = 0; Index < 4; ++Index)
		{
			UTEST_EQUAL(TEXT("Pre-EndVisualChanges EntityHandle matches EntityA")
				, SharedData->GetUpdateInstanceIds()[Index], EntityA);
			UTEST_EQUAL(TEXT("Pre-EndVisualChanges SubIndex matches")
				, SharedData->GetUpdateSubInstanceIds()[Index], static_cast<uint32>(Index));
			UTEST_TRUE(TEXT("Pre-EndVisualChanges Transform X matches")
				, FMath::IsNearlyEqual(SharedData->GetStaticMeshInstanceTransforms()[Index].GetLocation().X
					, 100.0 * static_cast<double>(Index + 1), 0.1));
			UTEST_EQUAL(TEXT("Pre-EndVisualChanges CustomData matches")
				, SharedData->GetStaticMeshInstanceCustomFloats()[Index], 10.0f + static_cast<float>(Index));
		}

		VisComp->EndVisualChanges();

		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
		UE::MassEngine::Mesh::FMassISMGroupVisualInfo PreEOFInfo;
		UTEST_TRUE(TEXT("Pre-EOF TryGetISMGroupVisualInfo succeeds")
			, UE::MassEngine::Mesh::TryGetISMGroupVisualInfo(EntityManager, GroupEntity, PreEOFInfo));
		UTEST_EQUAL(TEXT("Pre-EOF NumLiveInstances is 4"), PreEOFInfo.NumLiveInstances, 4);

		// Post-SendEndOfFrameUpdates: verify live proxy transforms via WaitForUpdateCompletion + ReadView.
		EndOfFrameSubsystem->SendEndOfFrameUpdates();
		FlushRenderingCommands();

		const FMassRenderISMFragment* RenderISM = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
		UTEST_NOT_NULL(TEXT("Post-EOF FMassRenderISMFragment"), RenderISM);
		UTEST_EQUAL(TEXT("Post-EOF NumLiveInstances is 4"), RenderISM->NumLiveInstances, 4);

		if (FApp::CanEverRender())
		{
			UTEST_TRUE(TEXT("SceneProxyDesc has InstanceDataSceneProxy")
				, RenderISM->InstancedStaticMeshSceneProxyDesc.IsValid()
				&& RenderISM->InstancedStaticMeshSceneProxyDesc->InstanceDataSceneProxy.IsValid());
			FInstanceDataSceneProxy& DataProxy = *RenderISM->InstancedStaticMeshSceneProxyDesc->InstanceDataSceneProxy;
			if (FInstanceDataUpdateTaskInfo* TaskInfo = DataProxy.GetUpdateTaskInfo())
			{
				TaskInfo->WaitForUpdateCompletion();
			}
			const FInstanceSceneDataBuffers* Buffers = DataProxy.GeInstanceSceneDataBuffers();
			UTEST_NOT_NULL(TEXT("Live DataProxy buffers"), Buffers);
			const FInstanceSceneDataBuffers::FReadView ReadView = Buffers->GetReadView();
			UTEST_EQUAL(TEXT("Live proxy transform count is 4"), ReadView.InstanceToPrimitiveRelative.Num(), 4);
			for (int32 Index = 0; Index < ReadView.InstanceToPrimitiveRelative.Num(); ++Index)
			{
				const FVector3f Origin = ReadView.InstanceToPrimitiveRelative[Index].Origin;
				UTEST_TRUE(TEXT("Live proxy transform X matches")
					, FMath::IsNearlyEqual(Origin.X, 100.0f * static_cast<float>(Index + 1), 0.1f));
			}
		}

		// Update frame with 3 sub-instances (partial removal) and verify live proxy updates cleanly.
		VisComp->BeginVisualChanges();
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
			for (const uint32 SubIndex : { 0u, 1u, 3u })
			{
				const FTransform T(FVector(500.0 + 100.0 * static_cast<double>(SubIndex), 0.0, 0.0));
				const float CustomVal = 30.0f + static_cast<float>(SubIndex);
				Info.AddBatchedTransform(EntityA, T, T, 0.5f, -1.0f, SubIndex);
				Info.AddBatchedCustomData(CustomVal, 0.5f);
			}
		}
		VisComp->EndVisualChanges();
		EndOfFrameSubsystem->SendEndOfFrameUpdates();
		FlushRenderingCommands();

		RenderISM = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
		UTEST_NOT_NULL(TEXT("Post-update FMassRenderISMFragment"), RenderISM);
		UTEST_EQUAL(TEXT("Post-update NumLiveInstances is 3"), RenderISM->NumLiveInstances, 3);
		if (FApp::CanEverRender())
		{
			UTEST_TRUE(TEXT("Post-update SceneProxyDesc has InstanceDataSceneProxy")
				, RenderISM->InstancedStaticMeshSceneProxyDesc.IsValid()
				&& RenderISM->InstancedStaticMeshSceneProxyDesc->InstanceDataSceneProxy.IsValid());
			FInstanceDataSceneProxy& DataProxy = *RenderISM->InstancedStaticMeshSceneProxyDesc->InstanceDataSceneProxy;
			if (FInstanceDataUpdateTaskInfo* TaskInfo = DataProxy.GetUpdateTaskInfo())
			{
				TaskInfo->WaitForUpdateCompletion();
			}
			const FInstanceSceneDataBuffers* Buffers = DataProxy.GeInstanceSceneDataBuffers();
			UTEST_NOT_NULL(TEXT("Post-update live DataProxy buffers"), Buffers);
			const FInstanceSceneDataBuffers::FReadView ReadView = Buffers->GetReadView();
			UTEST_EQUAL(TEXT("Post-update live proxy transform count is 3"), ReadView.InstanceToPrimitiveRelative.Num(), 3);
		}

		RepSubsystem->RemoveVisualDesc(DescHandle);
		EndOfFrameSubsystem->SendEndOfFrameUpdates();
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassRepresentationCustomISMComponentClassFallbackAndLatchTest
	, "System.Mass.Representation.MassEngineISM.CustomISMClassFallbackAndCVarLatch"
	, EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMassRepresentationCustomISMComponentClassFallbackAndLatchTest::RunTest(const FString& Parameters)
{
	using namespace MassRepresentationISMTests;

	FScopedUseMassEngineISMCVar ScopedCVar;
	if (!ScopedCVar.Initialize(*this))
	{
		return false;
	}
	ScopedCVar.Set(true);

	FScopedMassRepresentationTestWorld TestWorld;
	if (!TestWorld.Initialize(*this))
	{
		return false;
	}

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UStaticMesh* SphereMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	UTEST_NOT_NULL(TEXT("Engine cube mesh"), CubeMesh);
	UTEST_NOT_NULL(TEXT("Engine sphere mesh"), SphereMesh);

	UMassRepresentationSubsystem* RepSubsystem = TestWorld.RepSubsystem;
	UMassVisualizationComponent* VisComp = TestWorld.VisComp;

	// Standard UInstancedStaticMeshComponent routes through MassEngine;
	// custom subclass (UHierarchicalInstancedStaticMeshComponent) falls back to ISMC.
	FStaticMeshInstanceVisualizationDesc StandardDesc;
	FMassStaticMeshInstanceVisualizationMeshDesc& StandardMesh = StandardDesc.Meshes.AddDefaulted_GetRef();
	StandardMesh.Mesh = CubeMesh;
	StandardMesh.ISMComponentClass = UInstancedStaticMeshComponent::StaticClass();
	StandardMesh.MinLODSignificance = 0.0f;
	StandardMesh.MaxLODSignificance = 4.0f;

	FStaticMeshInstanceVisualizationDesc CustomClassDesc;
	FMassStaticMeshInstanceVisualizationMeshDesc& CustomMesh = CustomClassDesc.Meshes.AddDefaulted_GetRef();
	CustomMesh.Mesh = CubeMesh;
	CustomMesh.ISMComponentClass = UHierarchicalInstancedStaticMeshComponent::StaticClass();
	CustomMesh.MinLODSignificance = 0.0f;
	CustomMesh.MaxLODSignificance = 4.0f;

	const FStaticMeshInstanceVisualizationDescHandle StandardHandle = RepSubsystem->FindOrAddStaticMeshDesc(StandardDesc);
	const FStaticMeshInstanceVisualizationDescHandle CustomHandle = RepSubsystem->FindOrAddStaticMeshDesc(CustomClassDesc);
	UTEST_TRUE(TEXT("Standard desc handle valid"), StandardHandle.IsValid());
	UTEST_TRUE(TEXT("Custom ISMC subclass desc handle valid"), CustomHandle.IsValid());
	UTEST_NOT_EQUAL(TEXT("Standard and custom class descs do not alias"), StandardHandle, CustomHandle);

	// Toggle CVar off mid-session: latched component must remain on MassEngine without corrupting pending or new descs.
	ScopedCVar.Set(false);

	FStaticMeshInstanceVisualizationDesc LateNullClassDesc;
	FMassStaticMeshInstanceVisualizationMeshDesc& LateMesh = LateNullClassDesc.Meshes.AddDefaulted_GetRef();
	LateMesh.Mesh = SphereMesh;
	LateMesh.ISMComponentClass = nullptr;
	LateMesh.MinLODSignificance = 0.0f;
	LateMesh.MaxLODSignificance = 4.0f;
	const FStaticMeshInstanceVisualizationDescHandle LateHandle = RepSubsystem->FindOrAddStaticMeshDesc(LateNullClassDesc);
	UTEST_TRUE(TEXT("Latched MassEngine subsystem validates null ISMComponentClass after CVar toggled off")
		, RepSubsystem->IsStaticMeshDescValid(LateNullClassDesc));
	UTEST_TRUE(TEXT("Latched MassEngine component still accepts null ISMComponentClass after CVar toggled off"), LateHandle.IsValid());

	VisComp->BeginVisualChanges();

	UTEST_EQUAL(TEXT("Exactly 1 ISMC created (only for custom HISM subclass)"), CountOwnedISMComponents(VisComp->GetOwner()), 1);
	{
		FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
		const FMassLODSignificanceRange* StandardRange = ISMInfos[StandardHandle.ToIndex()].GetLODSignificanceRange(0.5f);
		const FMassLODSignificanceRange* CustomRange = ISMInfos[CustomHandle.ToIndex()].GetLODSignificanceRange(0.5f);
		const FMassLODSignificanceRange* LateRange = ISMInfos[LateHandle.ToIndex()].GetLODSignificanceRange(0.5f);
		UTEST_NOT_NULL(TEXT("Standard range"), StandardRange);
		UTEST_NOT_NULL(TEXT("Custom range"), CustomRange);
		UTEST_NOT_NULL(TEXT("Late range"), LateRange);

		UTEST_FALSE(TEXT("Standard range has static mesh refs"), StandardRange->StaticMeshRefs.IsEmpty());
		UTEST_TRUE(TEXT("Standard mesh uses MassEngine entity"), StandardRange->StaticMeshRefs[0].IsMassEntity());

		UTEST_FALSE(TEXT("Custom range has static mesh refs"), CustomRange->StaticMeshRefs.IsEmpty());
		UTEST_FALSE(TEXT("Custom HISM subclass falls back to legacy ISMC"), CustomRange->StaticMeshRefs[0].IsMassEntity());
		UInstancedStaticMeshComponent* CustomISMC = CustomRange->StaticMeshRefs[0].ResolveObjectPtrEvenIfGarbage();
		UTEST_TRUE(TEXT("Fallback component is HISM"), CustomISMC != nullptr && CustomISMC->IsA<UHierarchicalInstancedStaticMeshComponent>());

		UTEST_FALSE(TEXT("Late range has static mesh refs"), LateRange->StaticMeshRefs.IsEmpty());
		UTEST_TRUE(TEXT("Late null-class mesh still uses latched MassEngine backend"), LateRange->StaticMeshRefs[0].IsMassEntity());
	}

	RepSubsystem->RemoveVisualDesc(StandardHandle);
	RepSubsystem->RemoveVisualDesc(CustomHandle);
	RepSubsystem->RemoveVisualDesc(LateHandle);
	TestWorld.World->SendAllEndOfFrameUpdates();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassRepresentationPartiallyValidMultiMeshDescTest
	, "System.Mass.Representation.MassEngineISM.PartiallyValidMultiMeshDesc"
	, EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMassRepresentationPartiallyValidMultiMeshDescTest::RunTest(const FString& Parameters)
{
	using namespace MassRepresentationISMTests;

	FScopedUseMassEngineISMCVar ScopedCVar;
	if (!ScopedCVar.Initialize(*this))
	{
		return false;
	}
	ScopedCVar.Set(true);

	FScopedMassRepresentationTestWorld TestWorld;
	if (!TestWorld.Initialize(*this))
	{
		return false;
	}

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Engine cube mesh"), CubeMesh);

	UMassRepresentationSubsystem* RepSubsystem = TestWorld.RepSubsystem;
	UMassVisualizationComponent* VisComp = TestWorld.VisComp;
	FMassEntityManager& EntityManager = TestWorld.EntitySubsystem->GetMutableEntityManager();

	// Multi-mesh desc where entry 0 is valid and entry 1 has Mesh == nullptr (still valid via IsValidForBackend).
	FStaticMeshInstanceVisualizationDesc PartialDesc;
	FMassStaticMeshInstanceVisualizationMeshDesc& ValidMesh = PartialDesc.Meshes.AddDefaulted_GetRef();
	ValidMesh.Mesh = CubeMesh;
	ValidMesh.ISMComponentClass = nullptr;
	ValidMesh.MinLODSignificance = 0.0f;
	ValidMesh.MaxLODSignificance = 2.0f;

	FMassStaticMeshInstanceVisualizationMeshDesc& NullMesh = PartialDesc.Meshes.AddDefaulted_GetRef();
	NullMesh.Mesh = nullptr;
	NullMesh.ISMComponentClass = nullptr;
	NullMesh.MinLODSignificance = 2.0f;
	NullMesh.MaxLODSignificance = 4.0f;

	const FStaticMeshInstanceVisualizationDescHandle DescHandle = RepSubsystem->FindOrAddStaticMeshDesc(PartialDesc);
	UTEST_TRUE(TEXT("Partially valid multi-mesh desc registered"), DescHandle.IsValid());

	AddExpectedMessagePlain(TEXT("skipping mesh entry with null StaticMesh"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	VisComp->BeginVisualChanges();

	FMassEntityHandle GroupEntity;
	{
		FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
		FMassInstancedStaticMeshInfo& Info = ISMInfos[DescHandle.ToIndex()];
		UTEST_TRUE(TEXT("Info is valid for valid mesh entry"), Info.IsValid());
		UTEST_EQUAL(TEXT("Only valid mesh LOD range is built"), Info.GetLODSignificanceRangesNum(), 1);

		const FMassLODSignificanceRange* ValidRange = Info.GetLODSignificanceRange(0.5f);
		UTEST_NOT_NULL(TEXT("Valid mesh LOD range exists"), ValidRange);
		UTEST_FALSE(TEXT("Valid mesh LOD range has static mesh ref"), ValidRange->StaticMeshRefs.IsEmpty());
		UTEST_TRUE(TEXT("Valid mesh uses MassEngine entity"), ValidRange->StaticMeshRefs[0].IsMassEntity());
		GroupEntity = ValidRange->StaticMeshRefs[0].GetMassEntity();

		UTEST_NULL(TEXT("Null mesh LOD range is omitted"), Info.GetLODSignificanceRange(3.0f));

		Info.AddBatchedTransform(FMassEntityHandle(1, 1), FTransform(FVector(100.0, 0.0, 0.0)), FTransform(FVector(100.0, 0.0, 0.0)), 0.5f);
	}
	VisComp->EndVisualChanges();
	TestWorld.EndOfFrameSubsystem->SendEndOfFrameUpdates();
	FlushRenderingCommands();

	UE::MassEngine::Mesh::FMassISMGroupVisualInfo VisualInfo;
	UTEST_TRUE(TEXT("VisualInfo resolves valid group entity")
		, UE::MassEngine::Mesh::TryGetISMGroupVisualInfo(EntityManager, GroupEntity, VisualInfo));
	UTEST_EQUAL(TEXT("Valid group has 1 live instance"), VisualInfo.NumLiveInstances, 1);

	RepSubsystem->RemoveVisualDesc(DescHandle);
	TestWorld.EndOfFrameSubsystem->SendEndOfFrameUpdates();
	UTEST_FALSE(TEXT("Group entity destroyed on RemoveVisualDesc"), EntityManager.IsEntityValid(GroupEntity));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassRepresentationExternallyDestroyedGroupTest
	, "System.Mass.Representation.MassEngineISM.ExternallyDestroyedGroupWarnsOnceAndRebinds"
	, EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMassRepresentationExternallyDestroyedGroupTest::RunTest(const FString& Parameters)
{
	using namespace MassRepresentationISMTests;

	FScopedUseMassEngineISMCVar ScopedCVar;
	if (!ScopedCVar.Initialize(*this))
	{
		return false;
	}
	ScopedCVar.Set(true);

	FScopedMassRepresentationTestWorld TestWorld;
	if (!TestWorld.Initialize(*this))
	{
		return false;
	}

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Cube mesh"), CubeMesh);

	UMassRepresentationSubsystem* RepSubsystem = TestWorld.RepSubsystem;
	UMassVisualizationComponent* VisComp = TestWorld.VisComp;
	FMassEntityManager& EntityManager = TestWorld.EntitySubsystem->GetMutableEntityManager();

	auto MakeCubeDesc = [CubeMesh](const float MinLOD, const float MaxLOD)
	{
		FStaticMeshInstanceVisualizationDesc Desc;
		FMassStaticMeshInstanceVisualizationMeshDesc& MeshDesc = Desc.Meshes.AddDefaulted_GetRef();
		MeshDesc.Mesh = CubeMesh;
		MeshDesc.ISMComponentClass = nullptr;
		MeshDesc.MinLODSignificance = MinLOD;
		MeshDesc.MaxLODSignificance = MaxLOD;
		return Desc;
	};

	const FStaticMeshInstanceVisualizationDescHandle Handle1 = RepSubsystem->FindOrAddStaticMeshDesc(MakeCubeDesc(0.0f, 2.0f));
	UTEST_TRUE(TEXT("Handle1 valid"), Handle1.IsValid());

	VisComp->BeginVisualChanges();
	FMassEntityHandle GroupEntity1;
	{
		FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
		const FMassLODSignificanceRange* Range1 = ISMInfos[Handle1.ToIndex()].GetLODSignificanceRange(0.5f);
		UTEST_NOT_NULL(TEXT("Range1 valid"), Range1);
		UTEST_FALSE(TEXT("Range1 has mesh ref"), Range1->StaticMeshRefs.IsEmpty());
		UTEST_TRUE(TEXT("Range1 uses MassEngine entity"), Range1->StaticMeshRefs[0].IsMassEntity());
		GroupEntity1 = Range1->StaticMeshRefs[0].GetMassEntity();
		ISMInfos[Handle1.ToIndex()].AddBatchedTransform(FMassEntityHandle(1, 1)
			, FTransform(FVector(100.0, 0.0, 0.0)), FTransform(FVector(100.0, 0.0, 0.0)), 0.5f);
	}
	VisComp->EndVisualChanges();
	UTEST_TRUE(TEXT("GroupEntity1 valid"), EntityManager.IsEntityValid(GroupEntity1));

	// Externally destroy GroupEntity1 and submit two frames of updates; expect exactly one warning.
	UE::MassEngine::Mesh::DestroyISMGroupEntity(EntityManager, GroupEntity1);
	UTEST_FALSE(TEXT("GroupEntity1 externally destroyed"), EntityManager.IsEntityValid(GroupEntity1));

	AddExpectedMessagePlain(TEXT("dropping dense updates for mesh"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	for (int32 FrameIndex = 0; FrameIndex < 2; ++FrameIndex)
	{
		VisComp->BeginVisualChanges();
		{
			FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
			ISMInfos[Handle1.ToIndex()].AddBatchedTransform(FMassEntityHandle(1, 1)
				, FTransform(FVector(200.0, 0.0, 0.0)), FTransform(FVector(100.0, 0.0, 0.0)), 0.5f);
		}
		VisComp->EndVisualChanges();
	}

	// Register a later desc with identical backend key (different LOD range); must bind to a fresh live group instead of dead GroupEntity1.
	const FStaticMeshInstanceVisualizationDescHandle Handle2 = RepSubsystem->FindOrAddStaticMeshDesc(MakeCubeDesc(2.0f, 4.0f));
	UTEST_TRUE(TEXT("Handle2 valid"), Handle2.IsValid());

	VisComp->BeginVisualChanges();
	FMassEntityHandle GroupEntity2;
	{
		FMassInstancedStaticMeshInfoArrayView ISMInfos = RepSubsystem->GetMutableInstancedStaticMeshInfos();
		const FMassLODSignificanceRange* Range2 = ISMInfos[Handle2.ToIndex()].GetLODSignificanceRange(2.5f);
		UTEST_NOT_NULL(TEXT("Range2 valid"), Range2);
		UTEST_FALSE(TEXT("Range2 has mesh ref"), Range2->StaticMeshRefs.IsEmpty());
		UTEST_TRUE(TEXT("Range2 uses MassEngine entity"), Range2->StaticMeshRefs[0].IsMassEntity());
		GroupEntity2 = Range2->StaticMeshRefs[0].GetMassEntity();
		ISMInfos[Handle2.ToIndex()].AddBatchedTransform(FMassEntityHandle(2, 1)
			, FTransform(FVector(300.0, 0.0, 0.0)), FTransform(FVector(300.0, 0.0, 0.0)), 2.5f);
	}
	VisComp->EndVisualChanges();
	TestWorld.EndOfFrameSubsystem->SendEndOfFrameUpdates();
	FlushRenderingCommands();

	UTEST_TRUE(TEXT("GroupEntity2 valid"), EntityManager.IsEntityValid(GroupEntity2));
	UTEST_TRUE(TEXT("GroupEntity2 is a fresh entity distinct from dead GroupEntity1"), GroupEntity2 != GroupEntity1);

	UE::MassEngine::Mesh::FMassISMGroupVisualInfo VisualInfo;
	UTEST_TRUE(TEXT("VisualInfo resolves fresh GroupEntity2")
		, UE::MassEngine::Mesh::TryGetISMGroupVisualInfo(EntityManager, GroupEntity2, VisualInfo));
	UTEST_EQUAL(TEXT("Fresh GroupEntity2 has 1 live instance"), VisualInfo.NumLiveInstances, 1);

	// Removing old Handle1 must not disturb GroupEntity2; removing Handle2 destroys GroupEntity2.
	RepSubsystem->RemoveVisualDesc(Handle1);
	UTEST_TRUE(TEXT("GroupEntity2 stays alive after removing dead Handle1"), EntityManager.IsEntityValid(GroupEntity2));
	RepSubsystem->RemoveVisualDesc(Handle2);
	TestWorld.EndOfFrameSubsystem->SendEndOfFrameUpdates();
	UTEST_FALSE(TEXT("GroupEntity2 destroyed on RemoveVisualDesc(Handle2)"), EntityManager.IsEntityValid(GroupEntity2));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassRepresentationDefaultUseMassEngineISMTest
	, "System.Mass.Representation.MassEngineISM.DefaultEnabled"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
bool FMassRepresentationDefaultUseMassEngineISMTest::RunTest(const FString& Parameters)
{
	using namespace MassRepresentationISMTests;

	IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.representation.UseMassEngineISM"));
	UTEST_NOT_NULL(TEXT("mass.representation.UseMassEngineISM CVar exists"), CVar);

	bool bDefaultEnabled = false;
	LexFromString(bDefaultEnabled, *CVar->GetDefaultValue());
	UTEST_TRUE(TEXT("mass.representation.UseMassEngineISM constructor default is true"), bDefaultEnabled);

	if ((CVar->GetFlags() & ECVF_SetByMask) == ECVF_SetByConstructor)
	{
		UTEST_TRUE(TEXT("mass.representation.UseMassEngineISM defaults to true"), CVar->GetBool());
		UTEST_TRUE(TEXT("ShouldUseMassEngineISM() defaults to true"), UE::Mass::Representation::ShouldUseMassEngineISM());
	}

	FScopedMassRepresentationTestWorld TestWorld;
	if (!TestWorld.Initialize(*this))
	{
		return false;
	}

	UMassRepresentationSubsystem* RepSubsystem = TestWorld.RepSubsystem;
	UMassVisualizationComponent* VisComp = TestWorld.VisComp;
	UTEST_EQUAL(TEXT("UMassVisualizationComponent latches active UseMassEngineISM state")
		, VisComp->UsesMassEngineISM()
		, UE::Mass::Representation::ShouldUseMassEngineISM());

	if (VisComp->UsesMassEngineISM())
	{
		UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		UTEST_NOT_NULL(TEXT("Engine cube mesh"), CubeMesh);

		FStaticMeshInstanceVisualizationDesc Desc;
		FMassStaticMeshInstanceVisualizationMeshDesc& MeshDesc = Desc.Meshes.AddDefaulted_GetRef();
		MeshDesc.Mesh = CubeMesh;
		MeshDesc.ISMComponentClass = nullptr;
		MeshDesc.MinLODSignificance = 0.0f;
		MeshDesc.MaxLODSignificance = 4.0f;

		const FStaticMeshInstanceVisualizationDescHandle DescHandle = RepSubsystem->FindOrAddStaticMeshDesc(Desc);
		UTEST_TRUE(TEXT("Default MassEngine backend registers null-ISMComponentClass desc"), DescHandle.IsValid());

		VisComp->BeginVisualChanges();
		UTEST_EQUAL(TEXT("Default MassEngine backend creates zero ISMCs"), CountOwnedISMComponents(VisComp->GetOwner()), 0);
		VisComp->EndVisualChanges();

		RepSubsystem->RemoveVisualDesc(DescHandle);
		TestWorld.EndOfFrameSubsystem->SendEndOfFrameUpdates();
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
