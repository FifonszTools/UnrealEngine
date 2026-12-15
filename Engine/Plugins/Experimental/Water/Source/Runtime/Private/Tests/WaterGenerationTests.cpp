// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "DataDrivenShaderPlatformInfo.h"
#include "GenerateMips.h"
#include "GerstnerWaterWaves.h"
#include "GlobalShader.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "SceneView.h"
#include "ShaderCompilerCore.h"
#include "RHIGPUReadback.h"
#include "WaterGeneration.h"
#include "WaterBodyCustomActor.h"
#include "WaterBodyCustomComponent.h"
#include "WaterBodyLakeActor.h"
#include "WaterBodyOceanActor.h"
#include "WaterBodyOceanComponent.h"
#include "WaterBodyRiverActor.h"
#include "WaterSplineComponent.h"
#include "WaterSplineMetadata.h"
#include "WaterInputsSubsystem.h"
#include "WaterMeshComponent.h"
#include "WaterRenderStageRegistry.h"
#include "WaterSceneExtension.h"
#include "WaterSubsystem.h"
#include "WaterViewDataManager.h"
#include "WaterZoneActor.h"
#include "Async/TaskGraphInterfaces.h"
#include "Components/BoxComponent.h"
#include "Components/SplineComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Containers/Array.h"
#include "DynamicData/WaterInputsProxy.h"
#include "DynamicData/WaterInputWavesProxy.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/UnrealMemory.h"
#include "Inputs/WaterInputBounds.h"
#include "Inputs/Components/WaterInputFlattenComponent.h"
#include "Inputs/WaterInputOccupancyTileCull.h"
#include "Inputs/WaterInputProxy.h"
#include "Inputs/WaterInputTileCull.h"
#include "Inputs/WaterOccupancyMask.h"
#include "Materials/Material.h"
#include "Math/Float16Color.h"
#include "Math/Rotator.h"
#include "Misc/AssertionMacros.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Sim/WaterFixedStepClock.h"
#include "Tests/EnsureScope.h"
#include "Tests/WaterGenerationTestTypes.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"
#include "Utils/WaterMipGeneration.h"

#include <limits>

#if WITH_EDITOR
#include "Editor.h"
#include "Engine/Texture2D.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "RenderCooker/TextureBuildData.h"
#include "Serialization/ObjectReader.h"
#include "Serialization/ObjectWriter.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"
#endif

namespace WaterGenerationTests
{
	template <int32 TypeIndex, int32 ExecutionOrder>
	class TStage final : public TWaterRenderStage<TStage<TypeIndex, ExecutionOrder>>
	{
	public:
		static constexpr int32 Order = ExecutionOrder;

		static const FWaterStageType& StaticType()
		{
			// Identical diagnostic names must not make distinct types collide.
			static const FWaterStageType Type(TEXT("TestStage"));
			return Type;
		}

		virtual void Render_RenderThread(FRDGBuilder&, const FWaterGenerationContext&, TConstArrayView<FWaterZoneViewVisibility>) override {}
	};

	using FFirstStage = TStage<0, 10>;
	using FSecondStage = TStage<1, 20>;
	using FTiedStage = TStage<2, 20>;

	class FInput final : public FWaterInputProxy
	{
	public:
		explicit FInput(bool bInBlendFirst) : bBlendFirst(bInBlendFirst) {}

		virtual TConstArrayView<FWaterStageTypeId> GetSupportedStages() const override
		{
			return GetWaterStageTypes<FFirstStage, FSecondStage>();
		}

		virtual bool UsesBlend(FWaterStageTypeId StageType) const override
		{
			return StageType == GetWaterStageTypeId<FFirstStage>() ? bBlendFirst : !bBlendFirst;
		}

		virtual void Generate_RenderThread(FRDGBuilder& GraphBuilder, const FWaterInputDispatchData& Dispatch) const override {}

	private:
		bool bBlendFirst;
	};

	// Keep proxy overrides outside RunTest's AUTORTFM_DISABLE scope so they match the base class's mode.
	class FTileCullInput : public FWaterInputProxy
	{
	public:
		virtual TConstArrayView<FWaterStageTypeId> GetSupportedStages() const override { return {}; }
		virtual bool UsesBlend(FWaterStageTypeId) const override { return false; }
		virtual void Generate_RenderThread(FRDGBuilder&, const FWaterInputDispatchData&) const override {}
	};

	class FComponentWavesProxy final : public FWaterInputWavesProxy
	{
	public:
		virtual void Generate_RenderThread(FRDGBuilder&, const FWaterInputDispatchData&) const override {}
		const FVector& GetTestCenter() const { return Center; }
		bool IsTestDirectionFlipped() const { return bFlipDirection; }
	};

	class FDisplacementInput final : public FTileCullInput
	{
	public:
		virtual TConstArrayView<FWaterStageTypeId> GetSupportedStages() const override { return GetWaterStageTypes<FWaterStageDisplacement>(); }
	};

	struct FDenseTileCullResults
	{
		bool bReadback = false;
		bool bOverrideCalled = false;
		bool bTranslationCorrect = false;
		uint32 Args[4] = {};
		TArray<uint32> Tiles;
	};

	class FDenseTileCullInput final : public FTileCullInput
	{
	public:
		FDenseTileCullInput(FDenseTileCullResults& InResults, const FVector4f& InInputBounds) : Results(InResults), InputBounds(InInputBounds) {}

		virtual void CullTiles_RenderThread(FRDGBuilder& GraphBuilder, const FWaterInputTileCullData& CullData) const override
		{
			Results.bOverrideCalled = true;
			Results.bTranslationCorrect = CullData.WorldOrigin == FVector2D(1000000000.0, -1000000000.0) && CullData.WorldUnitsPerCullUnit == 1.0;
			FWaterInputTileCullData Restricted = CullData;
			Restricted.Parameters.Get<FWaterInputRenderTargetTileCullParameters>().InputBounds = InputBounds;
			FWaterInputProxy::CullTiles_RenderThread(GraphBuilder, Restricted);
		}

	private:
		FDenseTileCullResults& Results;
		FVector4f InputBounds;
	};
	struct FExecutionResults
	{
		int32 GameThreadUpdates = 0;
		bool bFoundStage = false;
		bool bPreparedInput = false;
		bool bHeldDuringGeneration = false;
		bool bReleasedAfterGeneration = false;
		bool bTimeSnapshot = false;
		bool bDestroyedOnRenderThread = false;
	};

	class FExecutionStage final : public TWaterRenderStage<FExecutionStage>
	{
	public:
		static constexpr int32 Order = 10;
		static const FWaterStageType& StaticType() { static const FWaterStageType Type(TEXT("ExecutionTest")); return Type; }

		explicit FExecutionStage(TSharedRef<FExecutionResults, ESPMode::ThreadSafe> InResults) : Results(MoveTemp(InResults)) {}
		virtual ~FExecutionStage() override { Results->bDestroyedOnRenderThread = IsInRenderingThread(); }
		virtual void Update_GameThread(const FWaterStageUpdateContext&) override { ++Results->GameThreadUpdates; }
		virtual void Render_RenderThread(FRDGBuilder&, const FWaterGenerationContext&, TConstArrayView<FWaterZoneViewVisibility>) override {}

	private:
		TSharedRef<FExecutionResults, ESPMode::ThreadSafe> Results;
	};

}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterViewStateTest, "Water.Generation.ViewState", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterViewStateTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);

	if (World == nullptr)
	{
		AddError(TEXT("Could not create test world"));
		return false;
	}

	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	if (UWaterSubsystem::GetWaterBodyManager(World) == nullptr)
	{
		AddError(TEXT("The test world needs a water body manager"));
		return false;
	}

	AWaterZone* FirstZone = World->SpawnActor<AWaterZone>(FVector(1000.0, 2000.0, 0.0), FRotator::ZeroRotator);
	AWaterZone* MiddleZone = World->SpawnActor<AWaterZone>();
	AWaterZone* LastZone = World->SpawnActor<AWaterZone>(FVector(5000.0, 6000.0, 0.0), FRotator::ZeroRotator);

	if (FirstZone == nullptr || MiddleZone == nullptr || LastZone == nullptr)
	{
		AddError(TEXT("Could not create test zones"));
		return false;
	}

	if (FirstZone->GetWaterZoneIndex() < 0 || MiddleZone->GetWaterZoneIndex() <= FirstZone->GetWaterZoneIndex() ||
		LastZone->GetWaterZoneIndex() <= MiddleZone->GetWaterZoneIndex())
	{
		AddError(TEXT("The test requires three registered zones with increasing indices"));
		return false;
	}

	FWaterViewDataManager ViewData;
	ViewData.AddWaterZone(FirstZone);
	ViewData.AddWaterZone(MiddleZone);

	FSceneViewFamily Family(FSceneViewFamily::ConstructionValues(nullptr, World->Scene, FEngineShowFlags(ESFIM_Game)).SetTime(World->GetTime()));
	FSceneViewInitOptions Options;
	Options.ViewFamily = &Family;
	Options.SetViewRectangle(FIntRect(0, 0, 64, 64));
	Options.ViewRotationMatrix = FMatrix::Identity;
	Options.ProjectionMatrix = FMatrix::Identity;

	Options.PlayerIndex = 0;
	FSceneView FirstView(Options);

	Options.PlayerIndex = 3;
	FSceneView SecondView(Options);

	Family.Views = { &FirstView, &SecondView };
	ViewData.UpdateViewLayout(World, Family);

	// Register a zone after the layout is established, then leave a hole before its GPU records.
	ViewData.AddWaterZone(LastZone);
	ViewData.RemoveWaterZone(MiddleZone);
	MiddleZone->UnregisterAllComponents();

	Options.bIsSceneCapture = true;
	Options.PlayerIndex = INDEX_NONE;
	FSceneView Capture(Options);

	Family.Views = { &Capture };
	TestFalse(TEXT("A capture preserves the split-screen layout"), ViewData.UpdateViewLayout(World, Family));

	const FWaterViewDataManager::FGPUUploadData Upload = ViewData.BuildGPUUploadData(World);
	const TArray<FVector4f>& Data = Upload.WaterAuxDataBuffer;
	TestEqual(TEXT("Controller zero maps to the first slot"), Upload.ViewLayout.PlayerIndices.Find(0), 0);
	TestEqual(TEXT("Controller three maps to the second slot"), Upload.ViewLayout.PlayerIndices.Find(3), 1);

	FWaterViewDataManager::FWaterZoneInfo LocalZone;
	LocalZone.bLocalOnlyTessellation = true;
	LocalZone.TextureSlices.AddDefaulted(2);

	const int32 Players[] = { 0, 3 };
	int32 SliceIndex;
	TestNull(TEXT("A new texture has no scheduled slices"), LocalZone.GetTextureSlice(0, SliceIndex));
	TestEqual(TEXT("The second player can update first on a new texture"), LocalZone.FindSliceForUpdate(Players, 1), 1);

	LocalZone.TextureSlices[1].PlayerIndex = 3;
	TestTrue(TEXT("An unprepared player uses a scheduled slice"), LocalZone.GetTextureSlice(0, SliceIndex) == &LocalZone.TextureSlices[1]);
	TestEqual(TEXT("The published index matches the fallback slice"), SliceIndex, 1);

	// Players 3 and 7 become 0 and 3. Player 0 renders first while player 3 still needs slice 0.
	LocalZone.TextureSlices[0].PlayerIndex = 3;
	LocalZone.TextureSlices[1].PlayerIndex = 7;
	TestEqual(TEXT("The new player reuses the departed player's slice"), LocalZone.FindSliceForUpdate(Players, 0), 1);
	LocalZone.TextureSlices[1].PlayerIndex = 0;
	TestEqual(TEXT("The surviving player keeps its slice after moving slots"), LocalZone.FindSliceForUpdate(Players, 1), 0);
	TestTrue(TEXT("The new player samples its own slice"), LocalZone.GetTextureSlice(0, SliceIndex) == &LocalZone.TextureSlices[1]);

	const int32 ZoneCount = LastZone->GetWaterZoneIndex() + 1;
	const int32 ViewDataOffset = 1 + ZoneCount * 2;
	const int32 WaveDataOffset = ViewDataOffset + ZoneCount * 2;

	if (Data.Num() < WaveDataOffset)
	{
		AddError(TEXT("The upload must include both views of the last registered zone despite the gap"));
		return false;
	}

	TestEqual(TEXT("The upload header preserves the sparse zone range and two-view stride"), Data[0], FVector4f(1, WaveDataOffset, ViewDataOffset, 2));

	for (const AWaterZone* Zone : { FirstZone, LastZone })
	{
		const int32 Offset = ViewDataOffset + Zone->GetWaterZoneIndex() * 2;
		const FVector Center = Zone->GetActorLocation();
		const FVector4f ExpectedView(static_cast<float>(Center.X), static_cast<float>(Center.Y), 0.0f, 0.0f);
		TestEqual(TEXT("The first view starts at its zone center before texture preparation"), Data[Offset], ExpectedView);
		TestEqual(TEXT("The second view also has initialized coordinates"), Data[Offset + 1], ExpectedView);
	}

	Family.Views = { &SecondView };
	ViewData.UpdateViewLayout(World, Family);
	const FWaterViewDataManager::FGPUUploadData SingleView = ViewData.BuildGPUUploadData(World);
	TestEqual(TEXT("The surviving player moves to the first slot"), SingleView.ViewLayout.PlayerIndices.Find(3), 0);
	TestEqual(TEXT("Removing a player reduces the upload by one record per zone slot"), SingleView.WaterAuxDataBuffer.Num(), Data.Num() - ZoneCount);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterInputBoundsMappingTest, "Water.Generation.CoreInputs.InputBoundsMapping", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterInputBoundsMappingTest::RunTest(const FString& Parameters)
{
	const FVector Center(1000000000.0, -2000000000.0, 50.0);
	UE::Geometry::FOrientedBox3d Bounds(UE::Geometry::FFrame3d(Center, FRotator(0.0, 90.0, 0.0).Quaternion()), FVector(100.0, 20.0, 5.0));
	TestTrue(TEXT("Texture center follows the input"), UE::Water::GetInputBoundsUV(Bounds, Center).Equals(FVector2D(0.5, 0.5)));
	TestTrue(TEXT("Texture U follows the rotated X axis"), UE::Water::GetInputBoundsUV(Bounds, Center + FVector(0.0, 100.0, 0.0)).Equals(FVector2D(1.0, 0.5)));
	TestTrue(TEXT("Texture V follows the rotated Y axis"), UE::Water::GetInputBoundsUV(Bounds, Center + FVector(-20.0, 0.0, 0.0)).Equals(FVector2D(0.5, 1.0)));

	WaterGenerationTests::FInput Proxy(false);
	Proxy.SetBounds(Bounds);
	TestTrue(TEXT("Cached AABB includes the rotated footprint"), Proxy.GetBoundsAABB().GetExtent().Equals(FVector(20.0, 100.0, 5.0)));
	Bounds.Frame.Origin.Z = 20.0;
	Bounds.Extents.Z = 50.0;
	Proxy.SetBounds(Bounds);
	TestEqual(TEXT("Setting bounds refreshes the culling minimum Z"), Proxy.GetBoundsAABB().Min.Z, -30.0);
	TestEqual(TEXT("Setting bounds refreshes the culling maximum Z"), Proxy.GetBoundsAABB().Max.Z, 70.0);

	const UE::Geometry::FOrientedBox3d Empty(FVector::ZeroVector, FVector(-1.0));
	Proxy.SetBounds(Empty);
	TestFalse(TEXT("Invalid bounds produce an invalid AABB"), Proxy.GetBoundsAABB().IsValid != 0);
	const UE::Geometry::FOrientedBox3d Degenerate(Center, FVector::ZeroVector);
	TestTrue(TEXT("Degenerate texture axes have finite center UVs"), UE::Water::GetInputBoundsUV(Degenerate, Center).Equals(FVector2D(0.5, 0.5)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterInputComponentBoundsTest, "Water.Generation.CoreInputs.ComponentBounds", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterInputComponentBoundsTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::EditorPreview, false);
	TestNotNull(TEXT("Test world exists"), World);
	if (World == nullptr)
	{
		return false;
	}

	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	AWaterZone* Zone = World->SpawnActor<AWaterZone>();
	TestNotNull(TEXT("Water zone exists"), Zone);
	if (Zone == nullptr)
	{
		return false;
	}

	UWaterMeshComponent* Mesh = Zone->GetWaterMeshComponent();
	TestNotNull(TEXT("Water mesh exists"), Mesh);
	if (Mesh == nullptr)
	{
		return false;
	}

	// Exercise actor aggregation with just the mesh, independent of editor icon placement and visualization components.
	Zone->ForEachComponent<UPrimitiveComponent>(false, [Mesh](UPrimitiveComponent* Component)
	{
		if (Component != Mesh)
		{
			Component->UnregisterComponent();
		}
	});

	Zone->SetZoneExtent(FVector2D(800.0, 400.0));
	Zone->SetActorScale3D(FVector(2.0, 3.0, 4.0));
	const UPrimitiveComponent& Primitive = *Mesh;
	const auto CheckRenderingBounds = [this, &Primitive](const FBox& ExpectedBox)
	{
		const FBoxSphereBounds Expected(ExpectedBox);
		const FBoxSphereBounds Actual = Primitive.CalcBounds(Primitive.GetComponentTransform());
		TestTrue(TEXT("Rendering bounds retain their exact center"), Actual.Origin.Equals(Expected.Origin, 0.0));
		TestTrue(TEXT("Rendering bounds retain their exact extents"), Actual.BoxExtent.Equals(Expected.BoxExtent, 0.0));
		TestEqual(TEXT("Rendering bounds retain their exact sphere radius"), Actual.SphereRadius, Expected.SphereRadius);
	};

	const FVector Location(1000000.0, -2000000.0, 500.0);
	for (double Yaw : {0.0, 45.0})
	{
		Zone->SetActorLocationAndRotation(Location, FRotator(0.0, Yaw, 0.0));
		CheckRenderingBounds(Zone->GetZoneBounds());
		UE::Geometry::FOrientedBox3d MeshBounds = UE::Water::MakeInputBoundsFromComponent(*Mesh, Yaw);
		UE::Geometry::FOrientedBox3d ActorBounds = UE::Water::MakeInputBoundsFromActor(*Zone);
		TestTrue(TEXT("Water mesh input bounds are translated once"), MeshBounds.Frame.Origin.Equals(Location));
		TestTrue(TEXT("Actor input bounds are translated once"), ActorBounds.Frame.Origin.Equals(Location));
		TestTrue(TEXT("Water mesh is included by the registered-component path"), Mesh->IsRegistered());

		// Allow rounding at the rotated box edges when checking enclosure.
		MeshBounds.Extents += FVector(0.001);
		ActorBounds.Extents += FVector(0.001);
		FVector Corners[8];
		Zone->GetZoneBounds().GetVertices(Corners);
		FBox ExpectedLocalBounds(ForceInit);
		for (const FVector& Corner : Corners)
		{
			TestTrue(TEXT("Water mesh input bounds enclose the zone"), MeshBounds.Contains(Corner));
			TestTrue(TEXT("Actor input bounds enclose the zone"), ActorBounds.Contains(Corner));
			ExpectedLocalBounds += Mesh->GetComponentTransform().InverseTransformPosition(Corner);
		}

		const FBoxSphereBounds LocalBounds = Mesh->GetLocalBounds();
		TestTrue(TEXT("Local bounds have the correct center"), LocalBounds.Origin.Equals(ExpectedLocalBounds.GetCenter()));
		TestTrue(TEXT("Local bounds have the correct extents"), LocalBounds.BoxExtent.Equals(ExpectedLocalBounds.GetExtent()));
	}

	Mesh->FarDistanceMaterial = NewObject<UMaterial>();
	Mesh->FarDistanceMeshExtent = 1234.0f;
	CheckRenderingBounds(Zone->GetZoneBounds().ExpandBy(FVector(1234.0, 1234.0, 0.0)));

	UBoxComponent* Box = NewObject<UBoxComponent>(Zone);
	Box->SetBoxExtent(FVector(100.0, 20.0, 10.0));
	Box->SetWorldTransform(FTransform(FRotator(0.0, 35.0, 0.0), Location, FVector(2.0, 3.0, 4.0)));
	const UE::Geometry::FOrientedBox3d BoxBounds = UE::Water::MakeInputBoundsFromComponent(*Box, 35.0);
	TestTrue(TEXT("Ordinary component bounds retain their center"), BoxBounds.Frame.Origin.Equals(Location));
	TestTrue(TEXT("Ordinary rotated component bounds retain tight scaled extents"), BoxBounds.Extents.Equals(FVector(200.0, 60.0, 40.0)));

	// A valid sibling must not turn rejected actor bounds into a partial footprint.
	Zone->AddInstanceComponent(Box);
	Box->SetAbsolute(true, true, true);
	Box->RegisterComponentWithWorld(World);
	TestTrue(TEXT("Valid sibling participates in actor bounds"), Box->IsRegistered());
	AddExpectedError(TEXT("Cannot derive water input bounds from"), EAutomationExpectedErrorFlags::Contains, 6);
	for (const FVector& Scale : {FVector(0.0, 3.0, 4.0), FVector(2.0, 0.0, 4.0), FVector(2.0, 3.0, 0.0)})
	{
		Zone->SetActorScale3D(Scale);
		CheckRenderingBounds(Zone->GetZoneBounds().ExpandBy(FVector(1234.0, 1234.0, 0.0)));
		const UE::Geometry::FOrientedBox3d InvalidMeshBounds = UE::Water::MakeInputBoundsFromComponent(*Mesh, 45.0);
		const UE::Geometry::FOrientedBox3d InvalidActorBounds = UE::Water::MakeInputBoundsFromActor(*Zone);
		TestFalse(TEXT("Zero scale disables component input bounds"), InvalidMeshBounds.IsValid());
		TestFalse(TEXT("Zero scale disables the entire actor input bounds"), InvalidActorBounds.IsValid());
	}

	Zone->SetActorScale3D(FVector(-2.0, 3.0, 4.0));
	TestTrue(TEXT("Nonzero mirrored scale restores component input bounds"), UE::Water::MakeInputBoundsFromComponent(*Mesh, 45.0).IsValid());
	TestTrue(TEXT("Nonzero scale restores actor input bounds"), UE::Water::MakeInputBoundsFromActor(*Zone).IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterStageInputRoutingTest, "Water.Generation.CoreInputs.TypedInputRouting", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterStageInputRoutingTest::RunTest(const FString& Parameters)
{
	using namespace WaterGenerationTests;
	FWaterInputsProxy Inputs;
	FInput* BlendFirst = new FInput(true);
	FInput* OpaqueFirst = new FInput(false);
	FInput* OpaqueFirstTie = new FInput(false);
	FInput* LowerPriority = new FInput(true);
	LowerPriority->SetPriority(-1);
	TArray<TUniquePtr<FWaterInputProxy>> Owners;
	Owners.Emplace(BlendFirst);
	Owners.Emplace(OpaqueFirst);
	Owners.Emplace(OpaqueFirstTie);
	Owners.Emplace(LowerPriority);
	const FWaterInputProxy* InputList[] = { BlendFirst, OpaqueFirst, OpaqueFirstTie, LowerPriority };
	Inputs.BuildInputLists(InputList);
	const TConstArrayView<const FWaterInputProxy*> First = Inputs.GetInputs(GetWaterStageTypeId<FFirstStage>());
	const TConstArrayView<const FWaterInputProxy*> Second = Inputs.GetInputs(GetWaterStageTypeId<FSecondStage>());
	TestEqual(TEXT("First stage receives all supported inputs"), First.Num(), 4);
	TestEqual(TEXT("Second stage receives the same inputs"), Second.Num(), 4);
	if (First.Num() != 4 || Second.Num() != 4)
	{
		return false;
	}

	TestTrue(TEXT("Input priority precedes blend grouping in both stages"), First[0] == LowerPriority && Second[0] == LowerPriority);
	TestTrue(TEXT("First stage sorts opaque inputs first, preserving ties"), First[1] == OpaqueFirst && First[2] == OpaqueFirstTie && First[3] == BlendFirst);
	TestTrue(TEXT("Second stage uses its own blend behavior"), Second[1] == BlendFirst && Second[2] == OpaqueFirst && Second[3] == OpaqueFirstTie);
	TestTrue(TEXT("Unsupported type has no inputs"), Inputs.GetInputs(GetWaterStageTypeId<FTiedStage>()).IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterInputRegistrationTest, "Water.Generation.CoreInputs.ScopedInputRegistration", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterInputRegistrationTest::RunTest(const FString& Parameters)
{
	struct FResults
	{
		bool bSurvivesAuthoredReplacement = false;
		bool bReplacesOnlyOwnedRegistrations = false;
		bool bSortedAfterAuthored = false;
		bool bRoutesByView = false;
		bool bUnregistersIndependently = false;
		bool bDefersRemovalDuringConsumption = false;
		bool bRetainsInputDuringConsumption = false;
		bool bSurvivesAuthoredClear = false;
		bool bKeptAliveByRegistration = false;
		bool bReleasedWithRegistration = false;
		bool bOffThreadOwnerReleased = false;
		FWaterInputHandle OffThreadRegistration;
		TWeakPtr<FWaterInputsProxy> OffThreadOwner;
	};

	TSharedRef<FResults, ESPMode::ThreadSafe> Results = MakeShared<FResults, ESPMode::ThreadSafe>();
	ENQUEUE_RENDER_COMMAND(TestWaterInputRegistration)([Results](FRHICommandListImmediate&)
	{
		using namespace WaterGenerationTests;
		TSharedPtr<FWaterInputsProxy> Inputs = MakeShared<FWaterInputsProxy>();
		TSharedPtr<FInput> First = MakeShared<FInput>(true);
		First->SetPriority(MAX_int32);
		First->SetOwnerViewKey(42);
		FWaterInputHandle FirstRegistration = Inputs->RegisterInput(First.ToSharedRef());
		TSharedPtr<FInput> Second = MakeShared<FInput>(true);
		Second->SetOwnerViewKey(84);
		FWaterInputHandle SecondRegistration = Inputs->RegisterInput(Second.ToSharedRef());

		FInput* AuthoredInput = new FInput(false);
		FWaterInputHandle AuthoredRegistration = Inputs->RegisterInput(MakeShareable(AuthoredInput), 1);
		Results->bSurvivesAuthoredReplacement = AuthoredRegistration.IsValid() && Inputs->GetAllInputs().Num() == 3;
		const TConstArrayView<const FWaterInputProxy*> Sorted = Inputs->GetInputs(GetWaterStageTypeId<FFirstStage>());
		Results->bSortedAfterAuthored = Sorted.Num() == 3 && Sorted[0] == AuthoredInput && Sorted[2] == First.Get();
		Results->bRoutesByView = First->AppliesToView(42) && !First->AppliesToView(84)
			&& Second->AppliesToView(84) && !Second->AppliesToView(42) && AuthoredInput->AppliesToView(42) && AuthoredInput->AppliesToView(84);

		Inputs->BeginInputConsumption();
		const TConstArrayView<const FWaterInputProxy*> Borrowed = Inputs->GetAllInputs();
		FirstRegistration.Reset();
		Results->bDefersRemovalDuringConsumption = Borrowed.Num() == 3 && Borrowed.Contains(First.Get())
			&& Inputs->GetAllInputs().GetData() == Borrowed.GetData();
		Inputs->EndInputConsumption();
		Results->bUnregistersIndependently = Inputs->GetAllInputs().Num() == 2 && !Inputs->GetAllInputs().Contains(First.Get());
		FInput* ReplacementInput = new FInput(false);
		AuthoredRegistration.Reset();
		AuthoredRegistration = Inputs->RegisterInput(MakeShareable(ReplacementInput), 1);
		Results->bReplacesOnlyOwnedRegistrations = AuthoredRegistration.IsValid() && Inputs->GetAllInputs().Num() == 2
			&& Inputs->GetAllInputs().Contains(ReplacementInput) && !Inputs->GetAllInputs().Contains(AuthoredInput)
			&& Inputs->GetAllInputs().Contains(Second.Get());
		AuthoredRegistration.Reset();
		Results->bSurvivesAuthoredClear = Inputs->GetAllInputs().Num() == 1 && Inputs->GetAllInputs()[0] == Second.Get();

		TWeakPtr<FWaterInputsProxy> WeakInputs = Inputs;
		TWeakPtr<FInput> WeakSecond = Second;
		Second.Reset();
		Inputs.Reset();
		Results->bKeptAliveByRegistration = WeakInputs.IsValid() && WeakSecond.IsValid();
		TSharedPtr<FWaterInputsProxy> ConsumingInputs = WeakInputs.Pin();
		if (ConsumingInputs == nullptr)
		{
			return;
		}

		ConsumingInputs->BeginInputConsumption();
		SecondRegistration.Reset();
		Results->bRetainsInputDuringConsumption = WeakSecond.IsValid();
		ConsumingInputs->EndInputConsumption();
		ConsumingInputs.Reset();
		Results->bReleasedWithRegistration = !WeakInputs.IsValid() && !WeakSecond.IsValid();

		TSharedRef<FWaterInputsProxy> OffThreadInputs = MakeShared<FWaterInputsProxy>();
		Results->OffThreadOwner = OffThreadInputs;
		Results->OffThreadRegistration = OffThreadInputs->RegisterInput(MakeShared<FInput>(false));
	});
	FlushRenderingCommands();

	Results->OffThreadRegistration.Reset();
	ENQUEUE_RENDER_COMMAND(CheckOffThreadWaterInputRelease)([Results](FRHICommandListImmediate&)
	{
		Results->bOffThreadOwnerReleased = !Results->OffThreadOwner.IsValid();
	});
	FlushRenderingCommands();

	TestTrue(TEXT("RT token destroyed on GT releases its manager on RT"), Results->bOffThreadOwnerReleased);
	TestTrue(TEXT("Authored replacement preserves simulation registrations"), Results->bSurvivesAuthoredReplacement);
	TestTrue(TEXT("Registered inputs use normal priority sorting"), Results->bSortedAfterAuthored);
	TestTrue(TEXT("View-owned inputs exclude other writers while authored inputs apply to both"), Results->bRoutesByView);
	TestTrue(TEXT("Token release preserves borrowed lists during generation"), Results->bDefersRemovalDuringConsumption);
	TestTrue(TEXT("Token release keeps the proxy alive until consumption ends"), Results->bRetainsInputDuringConsumption);
	TestTrue(TEXT("Removing one registration preserves other inputs"), Results->bUnregistersIndependently);
	TestTrue(TEXT("Replacing one authored input preserves simulation registrations"), Results->bReplacesOnlyOwnedRegistrations);
	TestTrue(TEXT("Clearing authored inputs preserves simulations"), Results->bSurvivesAuthoredClear);
	TestTrue(TEXT("Registration keeps its input and unregister destination alive"), Results->bKeptAliveByRegistration);
	TestTrue(TEXT("Last registration can safely release both input and owner"), Results->bReleasedWithRegistration);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterDenseInputTileBatchTest, "Water.Generation.CoreInputs.DenseInputTileBatches", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FWaterDenseInputTileBatchTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI)
	{
		AddError(TEXT("Input tile culling requires a real RHI."));
		return false;
	}

	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM5))
	{
		AddInfo(TEXT("Input tile culling test skipped: this shader platform does not support SM5."));
		return true;
	}

	struct FCase
	{
		FIntPoint CandidateCount;
		FIntRect KeptTiles;
		FIntVector Dispatch;
	};
	const FCase Cases[] = {
		{FIntPoint(65, 1), FIntRect(0, 0, 0, 0), FIntVector(0, 1, 1)},
		{FIntPoint(65, 1), FIntRect(64, 0, 65, 1), FIntVector(1, 1, 1)},
		{FIntPoint(63, 1), FIntRect(0, 0, 63, 1), FIntVector(63, 1, 1)},
		{FIntPoint(64, 1), FIntRect(0, 0, 64, 1), FIntVector(64, 1, 1)},
		{FIntPoint(65, 1), FIntRect(0, 0, 65, 1), FIntVector(65, 1, 1)},
		{FIntPoint(129, 1), FIntRect(0, 0, 129, 1), FIntVector(128, 2, 1)},
		{FIntPoint(129, 129), FIntRect(0, 0, 129, 129), FIntVector(128, 128, 2)},
		{FIntPoint(17, 13), FIntRect(1, 2, 15, 11), FIntVector(126, 1, 1)}};
	for (const FCase& Case : Cases)
	{
		using FResults = WaterGenerationTests::FDenseTileCullResults;
		TSharedRef<FResults, ESPMode::ThreadSafe> Results = MakeShared<FResults, ESPMode::ThreadSafe>();
		Results->Tiles.SetNumUninitialized(Case.CandidateCount.X * Case.CandidateCount.Y + 1);
		ENQUEUE_RENDER_COMMAND(TestWaterDenseTileBatch)([Case, Results](FRHICommandListImmediate& RHICmdList)
		{
			FRDGBuilder GraphBuilder(RHICmdList);
			FRDGBufferDesc ArgsDesc = FRDGBufferDesc::CreateIndirectDesc(sizeof(uint32), 4);
			ArgsDesc.Usage |= BUF_SourceCopy;
			FRDGBufferRef Args = GraphBuilder.CreateBuffer(ArgsDesc, TEXT("WaterTest.BatchArgs"));
			const uint32 InitialArgs[] = {0, 1, 1, 0};
			GraphBuilder.QueueBufferUpload(Args, InitialArgs, sizeof(InitialArgs));
			FRDGBufferDesc TilesDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), Results->Tiles.Num());
			TilesDesc.Usage |= BUF_SourceCopy;
			FRDGBufferRef Tiles = GraphBuilder.CreateBuffer(TilesDesc, TEXT("WaterTest.BatchTiles"));
			AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Tiles, PF_R32_UINT), MAX_uint32);

			FWaterInputTileCullData CullData;
			CullData.WorldOrigin = FVector2D(1000000000.0, -1000000000.0);
			FWaterInputRenderTargetTileCullParameters& Dense = CullData.Parameters.Get<FWaterInputRenderTargetTileCullParameters>();
			Dense.CandidateTileMin = FIntPoint::ZeroValue;
			Dense.CandidateTileCount = Case.CandidateCount;
			Dense.TilesPerSide = Case.CandidateCount.X;
			Dense.InputBounds = FVector4f(0, 0, Case.CandidateCount.X * 8, Case.CandidateCount.Y * 8);
			Dense.OutTileIndices = GraphBuilder.CreateUAV(Tiles, PF_R32_UINT);
			Dense.OutGenerateArgs = GraphBuilder.CreateUAV(Args, PF_R32_UINT);
			const FVector4f InputBounds(Case.KeptTiles.Min.X * 8, Case.KeptTiles.Min.Y * 8, Case.KeptTiles.Max.X * 8, Case.KeptTiles.Max.Y * 8);
			WaterGenerationTests::FDenseTileCullInput Input(Results.Get(), InputBounds);
			const FWaterInputProxy& Proxy = Input;
			Proxy.CullTiles_RenderThread(GraphBuilder, CullData);

			FRHIGPUBufferReadback ArgsReadback(TEXT("WaterTest.BatchArgs"));
			FRHIGPUBufferReadback TilesReadback(TEXT("WaterTest.BatchTiles"));
			const uint32 TileBytes = Results->Tiles.Num() * sizeof(uint32);
			AddEnqueueCopyPass(GraphBuilder, &ArgsReadback, Args, sizeof(Results->Args));
			AddEnqueueCopyPass(GraphBuilder, &TilesReadback, Tiles, TileBytes);
			GraphBuilder.Execute();
			RHICmdList.SubmitAndBlockUntilGPUIdle();
			RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			if (!ArgsReadback.IsReady() || !TilesReadback.IsReady())
			{
				return;
			}

			const void* ArgsData = ArgsReadback.Lock(sizeof(Results->Args));
			if (ArgsData == nullptr)
			{
				return;
			}

			FMemory::Memcpy(Results->Args, ArgsData, sizeof(Results->Args));
			ArgsReadback.Unlock();
			const void* TileData = TilesReadback.Lock(TileBytes);
			if (TileData == nullptr)
			{
				return;
			}

			FMemory::Memcpy(Results->Tiles.GetData(), TileData, TileBytes);
			TilesReadback.Unlock();
			Results->bReadback = true;
		});
		FlushRenderingCommands();
		TestTrue(TEXT("Dense input culling dispatches through the proxy override"), Results->bOverrideCalled);
		TestTrue(TEXT("Custom culling receives an accurate origin far from world zero"), Results->bTranslationCorrect);
		TestTrue(TEXT("Batch results are readable"), Results->bReadback);
		if (!Results->bReadback)
		{
			return false;
		}

		const uint32 ExpectedCount = Case.KeptTiles.Area();
		TestEqual(TEXT("Batch reservations retain the exact count"), Results->Args[3], ExpectedCount);
		TestEqual(TEXT("Batch dispatch X"), Results->Args[0], uint32(Case.Dispatch.X));
		TestEqual(TEXT("Batch dispatch Y"), Results->Args[1], uint32(Case.Dispatch.Y));
		TestEqual(TEXT("Batch dispatch Z"), Results->Args[2], uint32(Case.Dispatch.Z));
		TArray<uint32> SurvivingTiles(Results->Tiles.GetData(), ExpectedCount);
		SurvivingTiles.Sort();
		int32 OutputIndex = 0;
		for (int32 Y = Case.KeptTiles.Min.Y; Y < Case.KeptTiles.Max.Y; ++Y)
		{
			for (int32 X = Case.KeptTiles.Min.X; X < Case.KeptTiles.Max.X; ++X)
			{
				TestEqual(TEXT("Every surviving tile appears exactly once"), SurvivingTiles[OutputIndex++], uint32(Y * Case.CandidateCount.X + X));
			}
		}

		for (int32 Index = ExpectedCount; Index < Results->Tiles.Num(); ++Index)
		{
			TestEqual(TEXT("No writes beyond the compact list"), Results->Tiles[Index], MAX_uint32);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterAtlasInputTileCullTest, "Water.Generation.CoreInputs.AtlasInputTileCull", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FWaterAtlasInputTileCullTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI)
	{
		AddError(TEXT("Input tile culling requires a real RHI."));
		return false;
	}

	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM5))
	{
		AddInfo(TEXT("Input tile culling test skipped: this shader platform does not support SM5."));
		return true;
	}

	constexpr uint32 PageCapacity = 70; // Cross the 64-thread boundary and leave padding threads in the final group.
	struct FResults
	{
		bool bReadback = false;
		uint32 Args[28] = {};
		uint32 Tiles[7 * PageCapacity] = {};
	};
	TSharedRef<FResults, ESPMode::ThreadSafe> Results = MakeShared<FResults, ESPMode::ThreadSafe>();
	ENQUEUE_RENDER_COMMAND(TestWaterAtlasInputTileCull)([Results](FRHICommandListImmediate& RHICmdList)
	{
		FRDGBuilder GraphBuilder(RHICmdList);
		// Include another view, another zone, and a non-overlapping page among enough survivors to span groups.
		FUintVector4 Payload[PageCapacity] = {
			FUintVector4(0, 0, 1u << WATER_PAYLOAD_ZONE_SHIFT, 17),
			FUintVector4(0, 0, 1u << WATER_PAYLOAD_ZONE_SHIFT, 18),
			FUintVector4(0, 0, 2u << WATER_PAYLOAD_ZONE_SHIFT, 17),
			FUintVector4(10, 10, 1u << WATER_PAYLOAD_ZONE_SHIFT, 17),
			FUintVector4(0, 0, (1u << WATER_PAYLOAD_ZONE_SHIFT) | 1u, 17)};
		uint32 PageToSlot[PageCapacity] = {4, 2, 0, 3, 1};
		for (uint32 Index = 5; Index < PageCapacity; ++Index)
		{
			Payload[Index] = FUintVector4(0, 0, 1u << WATER_PAYLOAD_ZONE_SHIFT, 17);
			PageToSlot[Index] = Index;
		}

		const uint32 PageCounts[] = {0, PageCapacity + 4}; // The raw counter overflows capacity.
		uint32 PageList[2 * PageCapacity] = {};
		for (uint32 Index = 0; Index < PageCapacity; ++Index)
		{
			PageList[PageCapacity + Index] = Index;
		}

		const uint32 CandidateArgs[] = {(PageCapacity + 63) / 64, 1, 1};
		const uint32 InitialArgs[] = {0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0};
		FRDGBufferDesc ArgsDesc = FRDGBufferDesc::CreateIndirectDesc(sizeof(uint32), 28);
		ArgsDesc.Usage |= BUF_SourceCopy;
		FRDGBufferRef Args = GraphBuilder.CreateBuffer(ArgsDesc, TEXT("WaterTest.AtlasArgs"));
		GraphBuilder.QueueBufferUpload(Args, InitialArgs, sizeof(InitialArgs));
		FRDGBufferDesc TilesDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), UE_ARRAY_COUNT(Results->Tiles));
		TilesDesc.Usage |= BUF_SourceCopy;
		FRDGBufferRef Tiles = GraphBuilder.CreateBuffer(TilesDesc, TEXT("WaterTest.AtlasTiles"));
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Tiles, PF_R32_UINT), 0xffffffffu);

		FWaterInputTileCullData CullData;
		CullData.Parameters.Emplace<FWaterInputAtlasTileCullParameters>();
		FWaterInputAtlasTileCullParameters& Atlas = CullData.Parameters.Get<FWaterInputAtlasTileCullParameters>();
		Atlas.CandidateArgs = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateIndirectDesc(sizeof(uint32), 3), TEXT("WaterTest.CandidateArgs"));
		GraphBuilder.QueueBufferUpload(Atlas.CandidateArgs, CandidateArgs, sizeof(CandidateArgs));
		Atlas.InOwnerViewKey = 17;
		Atlas.InHashTablePayload = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("WaterTest.Payload"), TConstArrayView<FUintVector4>(Payload)));
		Atlas.InAtlasPageToSlot = GraphBuilder.CreateSRV(CreateVertexBuffer(GraphBuilder, TEXT("WaterTest.PageToSlot"), FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), PageCapacity), PageToSlot, sizeof(PageToSlot)), PF_R32_UINT);
		Atlas.InZonePageCount = GraphBuilder.CreateSRV(CreateVertexBuffer(GraphBuilder, TEXT("WaterTest.PageCounts"), FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), 2), PageCounts, sizeof(PageCounts)), PF_R32_UINT);
		Atlas.InZonePageList = GraphBuilder.CreateSRV(CreateVertexBuffer(GraphBuilder, TEXT("WaterTest.PageList"), FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), UE_ARRAY_COUNT(PageList)), PageList, sizeof(PageList)), PF_R32_UINT);
		Atlas.InZonePageListStride = PageCapacity;
		Atlas.InZoneIndex = 1;
		Atlas.InAtlasPageCapacity = PageCapacity;
		Atlas.InPageAnchorExtent = 8;
		Atlas.InPageResTotal = 16;
		for (FVector4f& Anchor : Atlas.InLadderGridAnchors)
		{
			Anchor = FVector4f(1000, -2000, 0, 0);
		}

		Atlas.InputBounds = FVector4f(1001, -1999, 1007, -1993);
		Atlas.OutputTileOffset = 2 * PageCapacity;
		Atlas.OutputArgsOffset = 8;
		// The culls below own separate tile lists and four-word argument ranges, so their writes can overlap in time.
		Atlas.OutTileIndices = GraphBuilder.CreateUAV(FRDGBufferUAVDesc(Tiles, PF_R32_UINT), ERDGUnorderedAccessViewFlags::SkipBarrier);
		Atlas.OutGenerateArgs = GraphBuilder.CreateUAV(FRDGBufferUAVDesc(Args, PF_R32_UINT), ERDGUnorderedAccessViewFlags::SkipBarrier);
		WaterGenerationTests::FTileCullInput Input;
		Input.CullTiles_RenderThread(GraphBuilder, CullData);

		// A second writer has no matching pages; it must leave its separate output slot empty.
		Atlas.InOwnerViewKey = 99;
		Atlas.OutputTileOffset = PageCapacity;
		Atlas.OutputArgsOffset = 4;
		Input.CullTiles_RenderThread(GraphBuilder, CullData);

		// Reuse the same UAVs for another nonempty list; overlapping culls must preserve each other's counters and tiles.
		Atlas.InOwnerViewKey = 18;
		Atlas.OutputTileOffset = 0;
		Atlas.OutputArgsOffset = 0;
		Input.CullTiles_RenderThread(GraphBuilder, CullData);

		// Owner 18 has only a LOD0 page. Its logical maximum is (1008, -1992), and its gutter extends 16/13 world units beyond it.
		const FVector4f GutterBounds[] = {
			FVector4f(1009, -1996, 1009.1f, -1995.9f),
			FVector4f(1004, -1991, 1004.1f, -1990.9f),
			FVector4f(1009, -1991, 1009.1f, -1990.9f),
			FVector4f(1010, -1996, 1010.1f, -1995.9f)};
		for (uint32 Index = 0; Index < UE_ARRAY_COUNT(GutterBounds); ++Index)
		{
			Atlas.InputBounds = GutterBounds[Index];
			Atlas.OutputTileOffset = (3 + Index) * PageCapacity;
			Atlas.OutputArgsOffset = (3 + Index) * 4;
			Input.CullTiles_RenderThread(GraphBuilder, CullData);
		}

		FRHIGPUBufferReadback ArgsReadback(TEXT("WaterTest.AtlasArgs"));
		FRHIGPUBufferReadback TilesReadback(TEXT("WaterTest.AtlasTiles"));
		AddEnqueueCopyPass(GraphBuilder, &ArgsReadback, Args, sizeof(Results->Args));
		AddEnqueueCopyPass(GraphBuilder, &TilesReadback, Tiles, sizeof(Results->Tiles));
		GraphBuilder.Execute();
		RHICmdList.SubmitAndBlockUntilGPUIdle();
		RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		if (!ArgsReadback.IsReady() || !TilesReadback.IsReady())
		{
			return;
		}

		const void* ArgsData = ArgsReadback.Lock(sizeof(Results->Args));
		if (ArgsData == nullptr)
		{
			return;
		}

		FMemory::Memcpy(Results->Args, ArgsData, sizeof(Results->Args));
		ArgsReadback.Unlock();
		const void* TileData = TilesReadback.Lock(sizeof(Results->Tiles));
		if (TileData == nullptr)
		{
			return;
		}

		FMemory::Memcpy(Results->Tiles, TileData, sizeof(Results->Tiles));
		TilesReadback.Unlock();
		Results->bReadback = true;
	});
	FlushRenderingCommands();

	TestTrue(TEXT("Atlas GPU culling results are readable"), Results->bReadback);
	if (!Results->bReadback)
	{
		return false;
	}

	TestEqual(TEXT("Another input retains its independent page count"), Results->Args[0], 1u);
	TestEqual(TEXT("Another input retains its independent hash slot"), Results->Tiles[0], 1u);
	const uint32 ExpectedCount = PageCapacity - 3;
	TestEqual(TEXT("Only overlapping pages for this view and zone survive, across groups and LODs"), Results->Args[8], ExpectedCount);
	TArray<uint32> SurvivingSlots(Results->Tiles + 2 * PageCapacity, ExpectedCount);
	SurvivingSlots.Sort();
	for (uint32 Index = 0; Index < ExpectedCount; ++Index)
	{
		TestEqual(TEXT("Every surviving hash slot appears exactly once"), SurvivingSlots[Index], Index == 0 ? 0u : Index + 3);
	}

	TestEqual(TEXT("Input touching only the shape X gutter survives"), Results->Args[12], 1u);
	TestEqual(TEXT("Input touching only the shape Y gutter survives"), Results->Args[16], 1u);
	TestEqual(TEXT("Input touching only the shape gutter corner survives"), Results->Args[20], 1u);
	TestEqual(TEXT("Input beyond the shape gutter is culled"), Results->Args[24], 0u);
	for (uint32 Index = 0; Index < UE_ARRAY_COUNT(Results->Tiles); ++Index)
	{
		if (Index == 3 * PageCapacity || Index == 4 * PageCapacity || Index == 5 * PageCapacity)
		{
			TestEqual(TEXT("Gutter-only inputs retain the matching shape page"), Results->Tiles[Index], 1u);
			continue;
		}

		if (Index != 0 && !(Index >= 2 * PageCapacity && Index < 2 * PageCapacity + ExpectedCount))
		{
			TestEqual(TEXT("Culling cannot write outside its compact output range"), Results->Tiles[Index], 0xffffffffu);
		}
	}

	for (uint32 Index = 0; Index < UE_ARRAY_COUNT(Results->Args); ++Index)
	{
		if (Index != 0 && Index != 8 && Index != 12 && Index != 16 && Index != 20)
		{
			TestEqual(TEXT("Other inputs' arguments and non-count words stay intact"), Results->Args[Index], Index % 4 == 1 || Index % 4 == 2 ? 1u : 0u);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterStageRegistrationTest, "Water.Generation.TypedRegistration", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterStageRegistrationTest::RunTest(const FString& Parameters)
{
	using namespace WaterGenerationTests;
	FWaterRenderStageRegistry Registry;
	const FWaterStageRegistrationHandle Original = Registry.Register(MakeUnique<FSecondStage>());
	Registry.Register(MakeUnique<FTiedStage>());
	Registry.Register(MakeUnique<FFirstStage>());
	const TConstArrayView<FWaterRenderStageRegistry::FStage> Stages = Registry.GetAllRegisteredStages();
	TestEqual(TEXT("All distinct types register despite identical names"), Stages.Num(), 3);
	if (Stages.Num() != 3)
	{
		return false;
	}

	TestTrue(TEXT("Order is independent of type and registration sequence"), Stages[0].TypeId == GetWaterStageTypeId<FFirstStage>());
	TestTrue(TEXT("Equal orders retain registration sequence"), Stages[1].TypeId == GetWaterStageTypeId<FSecondStage>());
	TestTrue(TEXT("Later equal-order registration remains later"), Stages[2].TypeId == GetWaterStageTypeId<FTiedStage>());
	FSecondStage* OriginalStage = Registry.Find<FSecondStage>();
	TestNotNull(TEXT("Typed lookup finds the original stage"), OriginalStage);
	if (OriginalStage == nullptr)
	{
		return false;
	}

	const FWaterStageRegistrationHandle Rejected = FWaterRenderStageRegistry::GenerateHandle();
	{
		// Re-arm the diagnostic when this test is repeated in the same process.
		ResetEnsureState();
		FEnsureScopeNoBreak ExpectedDuplicate("Water stage registration failed: stage type TestStage is already registered in this scene.");
		Registry.RegisterWithHandle(Rejected, MakeUnique<FSecondStage>());
		TestEqual(TEXT("Duplicate type is diagnosed"), ExpectedDuplicate.GetCount(), 1);
	}

	Registry.Unregister(Rejected);
	TestTrue(TEXT("Removing a rejected registration preserves the accepted stage"), Registry.Find<FSecondStage>() == OriginalStage);

	Registry.Unregister(Original);
	TestNull(TEXT("Removed type is absent"), Registry.Find<FSecondStage>());
	const FWaterStageRegistrationHandle Replacement = Registry.Register(MakeUnique<FSecondStage>());
	FSecondStage* ReplacementStage = Registry.Find<FSecondStage>();
	TestNotNull(TEXT("Replacement is registered"), ReplacementStage);
	if (ReplacementStage == nullptr)
	{
		return false;
	}

	Registry.Unregister(Original);
	Registry.Unregister(FWaterStageRegistrationHandle());
	TestTrue(TEXT("Stale and invalid handles cannot remove the replacement"), Registry.Find<FSecondStage>() == ReplacementStage);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterGameThreadInputRegistrationTest, "Water.Generation.GameThreadInputRegistration", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterGameThreadInputRegistrationTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::EditorPreview, false);
	TestNotNull(TEXT("Test world exists"), World);
	if (World == nullptr)
	{
		return false;
	}

	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	// Isolate membership and teardown from any world-owned subsystem.
	TStrongObjectPtr<UWaterInputsSubsystem> Subsystem(NewObject<UWaterInputsSubsystem>(World));
	TStrongObjectPtr<UWaterGenerationTestInput> Input(NewObject<UWaterGenerationTestInput>(World));
	if (Subsystem.Get() == nullptr || Input.Get() == nullptr)
	{
		AddError(TEXT("Could not create registration test objects."));
		return false;
	}

	Subsystem->bAcceptingRegistrations = true;
	Input->bReady = false;
	FWaterInputHandle Pending = Subsystem->RegisterWaterInput(Input.Get());
	TestTrue(TEXT("Unready inputs remain registered"), Pending.IsValid());
	TestEqual(TEXT("Unready inputs are excluded from the ready view"), Subsystem->GetInputs().Num(), 0);
	Input->bReady = true;
	Subsystem->Tick(0.0f);
	TestEqual(TEXT("Tick promotes ready inputs without re-registration"), Subsystem->GetInputs().Num(), 1);
	Pending.Reset();
	TestTrue(TEXT("Releasing a promoted input clears readiness membership"), Subsystem->GetInputs().IsEmpty());

	FWaterInputHandle Original = Subsystem->RegisterWaterInput(Input.Get());
	FWaterInputHandle Replacement = Subsystem->RegisterWaterInput(Input.Get());
	Original.Reset();
	TestEqual(TEXT("Releasing a stale token preserves the current registration"), Subsystem->RegistrationIds.Num(), 1);
	TestEqual(TEXT("Re-registering keeps one active input"), Subsystem->Inputs.Num() + Subsystem->NotReadyInputs.Num(), 1);

	ENQUEUE_RENDER_COMMAND(ReleaseGameThreadWaterInput)([Registration = MoveTemp(Replacement)](FRHICommandListImmediate&) mutable
	{
		Registration.Reset();
	});
	FlushRenderingCommands();
	FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
	TestEqual(TEXT("Off-thread token destruction removes membership on the game thread"), Subsystem->RegistrationIds.Num(), 0);
	TestTrue(TEXT("Releasing a token clears both readiness lists"), Subsystem->Inputs.IsEmpty() && Subsystem->NotReadyInputs.IsEmpty());

	// The subsystem, rather than an external strong reference, retains the registered object for GC.
	Original = Subsystem->RegisterWaterInput(Input.Get());
	TWeakObjectPtr<UWaterGenerationTestInput> WeakInput = Input.Get();
	Input.Reset();
	CollectGarbage(RF_NoFlags);
	TestTrue(TEXT("Registered objects remain alive without external ownership"), WeakInput.IsValid());
	if (!WeakInput.IsValid())
	{
		return false;
	}

	Input.Reset(WeakInput.Get());
	Subsystem->UnregisterAllWaterInputs();
	Replacement = Subsystem->RegisterWaterInput(Input.Get());
	Original.Reset();
	TestEqual(TEXT("A token from before clearing cannot remove a new registration"), Subsystem->RegistrationIds.Num(), 1);
	Subsystem->bAcceptingRegistrations = false;
	Subsystem->UnregisterAllWaterInputs();
	TestFalse(TEXT("Shutdown rejects new registrations"), Subsystem->RegisterWaterInput(Input.Get()).IsValid());
	Subsystem->MarkAsGarbage();
	Replacement.Reset();
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterOccupancyBakeTest, "Water.Generation.OccupancyBake", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterOccupancyBakeTest::RunTest(const FString& Parameters)
{
	UE::Geometry::FDynamicMesh3 Mesh;
	// A sliver narrower than a cell must survive even though no cell centre lies inside it.
	Mesh.AppendVertex(FVector3d(0, 0, 0));
	Mesh.AppendVertex(FVector3d(1500, 0, 0));
	Mesh.AppendVertex(FVector3d(1500, 1, 0));
	Mesh.AppendTriangle(0, 1, 2);
	FWaterOccupancyMaskData Data;
	if (!TestTrue(TEXT("Bake succeeds"), WaterOccupancyMask::Build(Mesh, 100.0, 10.0, Data)))
	{
		return false;
	}

	TestEqual(TEXT("Rectangular masks retain their short axis"), Data.Resolution, FIntPoint(16, 1));
	const int32 ExpectedMipOffsets[] = {0, 16, 24, 28, 30};
	TestEqual(TEXT("The thin footprint has five mip levels"), Data.MipOffsets.Num(), 5);
	TestEqual(TEXT("The mip chain contains 31 cells"), Data.Pixels.Num(), 31);
	if (Data.Resolution != FIntPoint(16, 1) || Data.MipOffsets.Num() != UE_ARRAY_COUNT(ExpectedMipOffsets) || Data.Pixels.Num() != 31)
	{
		return false;
	}

	for (int32 Mip = 0; Mip < UE_ARRAY_COUNT(ExpectedMipOffsets); ++Mip)
	{
		TestEqual(TEXT("Each rectangular mip starts at the expected cell"), Data.MipOffsets[Mip], ExpectedMipOffsets[Mip]);
	}

	for (uint8 Cell : Data.Pixels)
	{
		TestEqual(TEXT("The thin triangle remains occupied at every mip"), Cell, uint8(255));
	}

	UE::Geometry::FDynamicMesh3 EmptyMesh;
	TestFalse(TEXT("Empty geometry cannot produce a valid mask"), WaterOccupancyMask::Build(EmptyMesh, 100.0, 10.0, Data));
	TestTrue(TEXT("Failed bake clears the output"), Data.Pixels.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterOccupancyCullTest, "Water.Generation.OccupancyCull", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FWaterOccupancyCullTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI)
	{
		AddError(TEXT("This test requires a real RHI."));
		return false;
	}

	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM5))
	{
		AddInfo(TEXT("Test skipped: this shader platform does not support SM5."));
		return true;
	}

	// Exercise mask culling even when it is disabled in the editor, then restore the caller's setting.
	IConsoleVariable* OccupancyCulling = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Water.OccupancyCulling"));
	if (OccupancyCulling == nullptr)
	{
		AddError(TEXT("Occupancy culling console variable is unavailable."));
		return false;
	}

	const int32 PreviousOccupancyCulling = OccupancyCulling->GetInt();
	ON_SCOPE_EXIT { OccupancyCulling->ReplaceCurrentPriorityAndTag(PreviousOccupancyCulling); };
	OccupancyCulling->ReplaceCurrentPriorityAndTag(1);

	struct FResults
	{
		bool bReadback = false;
		uint32 Args[24] = {};
	};
	TSharedRef<FResults, ESPMode::ThreadSafe> Results = MakeShared<FResults, ESPMode::ThreadSafe>();
	ENQUEUE_RENDER_COMMAND(TestWaterOccupancyCull)([Results](FRHICommandListImmediate& RHICmdList)
	{
		using FTestInput = WaterGenerationTests::FTileCullInput;

		// One occupied cell, with the corresponding ancestor set at every mip.
		FTextureRHIRef Mask = RHICmdList.CreateTexture(FRHITextureCreateDesc::Create2D(TEXT("WaterTest.Occupancy"), 64, 64, PF_G8)
			.SetNumMips(7).SetFlags(ETextureCreateFlags::ShaderResource).SetInitialState(ERHIAccess::SRVMask));
		for (uint32 Mip = 0; Mip < 7; ++Mip)
		{
			uint32 Stride = 0;
			uint8* Pixels = static_cast<uint8*>(RHICmdList.LockTexture2D(Mask, Mip, RLM_WriteOnly, Stride, false));
			if (Pixels == nullptr)
			{
				return;
			}

			const uint32 Size = 64u >> Mip;
			for (uint32 Y = 0; Y < Size; ++Y)
			{
				FMemory::Memzero(Pixels + Y * Stride, Size);
			}

			Pixels[(4u >> Mip) * Stride + (4u >> Mip)] = 255;
			RHICmdList.UnlockTexture2D(Mask, Mip, false);
		}

		FTextureReferenceRHIRef Reference = RHICmdList.CreateTextureReference(Mask);
		const FVector Translation(1.e9, -1.e9, 0.0);
		FTestInput Input;
		Input.SetTileCuller(MakeUnique<FWaterInputOccupancyTileCuller>(Reference, FTransform(FRotator::ZeroRotator, Translation), FVector2D::ZeroVector, 1.0, FIntPoint(64, 64)));
		FTestInput Rotated;
		Rotated.SetTileCuller(MakeUnique<FWaterInputOccupancyTileCuller>(Reference, FTransform(FRotator(0, 90, 0), Translation), FVector2D::ZeroVector, 1.0, FIntPoint(64, 64)));
		FRDGBuilder GraphBuilder(RHICmdList);
		const uint32 InitialArgs[] = {0, 1, 1, 0};
		FRDGBufferRef Output[6];
		for (uint32 Case = 0; Case < 6; ++Case)
		{
			FRDGBufferDesc ArgsDesc = FRDGBufferDesc::CreateIndirectDesc(sizeof(uint32), 4);
			ArgsDesc.Usage |= BUF_SourceCopy;
			Output[Case] = GraphBuilder.CreateBuffer(ArgsDesc, TEXT("WaterTest.OccupancyArgs"));
			GraphBuilder.QueueBufferUpload(Output[Case], InitialArgs, sizeof(InitialArgs));
			FRDGBufferRef Tiles = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), 64), TEXT("WaterTest.OccupancyTiles"));
			FWaterInputTileCullData CullData;
			CullData.WorldOrigin = FVector2D(Translation);
			FWaterInputRenderTargetTileCullParameters& Dense = CullData.Parameters.Get<FWaterInputRenderTargetTileCullParameters>();
			Dense.CandidateTileMin = Case == 1 ? FIntPoint(4, 4) : FIntPoint::ZeroValue;
			Dense.CandidateTileCount = FIntPoint(1, 1);
			Dense.TilesPerSide = 8;
			Dense.InputBounds = FVector4f(-64, -64, 64, 64);
			Dense.OutTileIndices = GraphBuilder.CreateUAV(Tiles, PF_R32_UINT);
			Dense.OutGenerateArgs = GraphBuilder.CreateUAV(Output[Case], PF_R32_UINT);
			if (Case >= 4)
			{
				CullData.Parameters.Emplace<FWaterInputAtlasTileCullParameters>();
				FWaterInputAtlasTileCullParameters& Atlas = CullData.Parameters.Get<FWaterInputAtlasTileCullParameters>();
				const uint32 TileCoord = Case == 4 ? 0u : 4u;
				const FUintVector4 Payload[] = {FUintVector4(TileCoord, TileCoord, 0, 17)};
				const uint32 Zero[] = {0};
				const uint32 One[] = {1};
				const uint32 CandidateArgs[] = {1, 1, 1};
				Atlas.CandidateArgs = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateIndirectDesc(sizeof(uint32), 3), TEXT("WaterTest.OccupancyCandidateArgs"));
				GraphBuilder.QueueBufferUpload(Atlas.CandidateArgs, CandidateArgs, sizeof(CandidateArgs));
				Atlas.InOwnerViewKey = 17;
				Atlas.InHashTablePayload = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("WaterTest.OccupancyPayload"), MakeArrayView(Payload)));
				FRDGBufferRef ZeroBuffer = CreateVertexBuffer(GraphBuilder, TEXT("WaterTest.Zero"), FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), 1), Zero, sizeof(Zero));
				FRDGBufferRef OneBuffer = CreateVertexBuffer(GraphBuilder, TEXT("WaterTest.One"), FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), 1), One, sizeof(One));
				Atlas.InAtlasPageToSlot = GraphBuilder.CreateSRV(ZeroBuffer, PF_R32_UINT);
				Atlas.InZonePageCount = GraphBuilder.CreateSRV(OneBuffer, PF_R32_UINT);
				Atlas.InZonePageList = GraphBuilder.CreateSRV(ZeroBuffer, PF_R32_UINT);
				Atlas.InZonePageListStride = 1;
				Atlas.InZoneIndex = 0;
				Atlas.InAtlasPageCapacity = 1;
				Atlas.InPageAnchorExtent = 8;
				Atlas.InPageResTotal = 16;
				for (FVector4f& Anchor : Atlas.InLadderGridAnchors)
				{
					Anchor = FVector4f(0, 0, 0, 0);
				}

				Atlas.InputBounds = FVector4f(0, 0, 64, 64);
				Atlas.OutputTileOffset = 0;
				Atlas.OutputArgsOffset = 0;
				Atlas.OutTileIndices = GraphBuilder.CreateUAV(Tiles, PF_R32_UINT);
				Atlas.OutGenerateArgs = GraphBuilder.CreateUAV(Output[Case], PF_R32_UINT);
				Input.CullTiles_RenderThread(GraphBuilder, CullData);
			}
			else if (Case == 2)
			{
				// Local [0,8]^2 rotates into world [-8,0] x [0,8].
				CullData.WorldOrigin.X -= 8.0;
				Rotated.CullTiles_RenderThread(GraphBuilder, CullData);
			}
			else if (Case == 3)
			{
				FTestInput Unavailable;
				Unavailable.SetTileCuller(MakeUnique<FWaterInputOccupancyTileCuller>(FTextureReferenceRHIRef(), FTransform::Identity, FVector2D::ZeroVector, 1.0, FIntPoint(64, 64)));
				Unavailable.CullTiles_RenderThread(GraphBuilder, CullData);
			}
			else
			{
				Input.CullTiles_RenderThread(GraphBuilder, CullData);
			}
		}

		FRHIGPUBufferReadback Readbacks[] = {FRHIGPUBufferReadback(TEXT("WaterTest.Occupancy0")), FRHIGPUBufferReadback(TEXT("WaterTest.Occupancy1")),
			FRHIGPUBufferReadback(TEXT("WaterTest.Occupancy2")), FRHIGPUBufferReadback(TEXT("WaterTest.Occupancy3")),
			FRHIGPUBufferReadback(TEXT("WaterTest.Occupancy4")), FRHIGPUBufferReadback(TEXT("WaterTest.Occupancy5"))};
		for (uint32 Case = 0; Case < 6; ++Case)
		{
			AddEnqueueCopyPass(GraphBuilder, &Readbacks[Case], Output[Case], sizeof(InitialArgs));
		}

		GraphBuilder.Execute();
		RHICmdList.SubmitAndBlockUntilGPUIdle();
		RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		for (uint32 Case = 0; Case < 6; ++Case)
		{
			if (!Readbacks[Case].IsReady())
			{
				return;
			}

			const void* Data = Readbacks[Case].Lock(sizeof(InitialArgs));
			if (Data == nullptr)
			{
				return;
			}

			FMemory::Memcpy(Results->Args + Case * 4, Data, sizeof(InitialArgs));
			Readbacks[Case].Unlock();
		}

		Results->bReadback = true;
	});
	FlushRenderingCommands();
	TestTrue(TEXT("GPU results are readable"), Results->bReadback);
	if (!Results->bReadback)
	{
		return false;
	}

	TestEqual(TEXT("Occupied tile survives"), Results->Args[3], 1u);
	TestEqual(TEXT("Empty tile inside input bounds is rejected"), Results->Args[7], 0u);
	TestEqual(TEXT("Rotation and large world translation preserve occupied tiles"), Results->Args[11], 1u);
	TestEqual(TEXT("Missing mask falls back to AABB"), Results->Args[15], 1u);
	TestEqual(TEXT("Atlas occupied page survives"), Results->Args[16], 1u);
	TestEqual(TEXT("Atlas empty page is rejected"), Results->Args[20], 0u);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterBatchedMipsTest, "Water.Generation.BatchedMips", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FWaterBatchedMipsTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI)
	{
		AddError(TEXT("This test requires a real RHI."));
		return false;
	}

	if (!IsFeatureLevelSupported(GMaxRHIShaderPlatform, ERHIFeatureLevel::SM5))
	{
		AddInfo(TEXT("Test skipped: this shader platform does not support SM5."));
		return true;
	}

	struct FResults
	{
		FString Error;
		int32 ComparedMips = 0;
		float MaxNormalizedError = 0.0f;
	};
	TSharedRef<FResults, ESPMode::ThreadSafe> Results = MakeShared<FResults, ESPMode::ThreadSafe>();
	ENQUEUE_RENDER_COMMAND(TestWaterBatchedMips)([Results](FRHICommandListImmediate& RHICmdList)
	{
		// Cover all four mip-count permutations, subsequent passes and multiple threadgroups using small textures.
		const int32 MipTestSizes[] = {2, 4, 8, 16, 32, 64, 128};
		for (int32 CaseIndex = 0; CaseIndex < UE_ARRAY_COUNT(MipTestSizes); ++CaseIndex)
		{
			FRDGBuilder GraphBuilder(RHICmdList);
			const int32 Resolution = MipTestSizes[CaseIndex];
			const int32 NumMips = FMath::FloorLog2(Resolution) + 1;
			// One case crosses the eight-texture batch boundary; repeating it at every size adds only readback cost.
			const int32 NumTextures = Resolution == 32 ? 9 : 1;
			FTextureRHIRef Source = RHICmdList.CreateTexture(FRHITextureCreateDesc::Create2D(TEXT("WaterTest.MipSource"),
				Resolution, Resolution, PF_FloatRGBA).SetFlags(TexCreate_ShaderResource).SetInitialState(ERHIAccess::SRVMask));
			uint32 Stride = 0;
			uint8* Pixels = static_cast<uint8*>(RHICmdList.LockTexture2D(Source, 0, RLM_WriteOnly, Stride, false));
			if (Pixels == nullptr)
			{
				Results->Error = TEXT("Mip source texture lock failed");
				return;
			}

			for (int32 Y = 0; Y < Resolution; ++Y)
			{
				FFloat16Color* Row = reinterpret_cast<FFloat16Color*>(Pixels + Y * Stride);
				for (int32 X = 0; X < Resolution; ++X)
				{
					Row[X] = FFloat16Color(FLinearColor(((17 * X + 23 * Y) % 257 - 128) * 0.125f,
						((X ^ Y) & 1) ? 32.0f : -32.0f, X == Resolution - 1 && Y == Resolution - 1 ? 64.0f : 0.0f, 3.5f));
				}
			}

			RHICmdList.UnlockTexture2D(Source, 0, false);
			FRDGTextureRef Input = GraphBuilder.RegisterExternalTexture(CreateRenderTarget(Source, TEXT("WaterTest.MipSource")));
			TArray<FRDGTextureRef> Textures;
			// Single-level dummies must not affect batching, even when their dimensions differ.
			Textures.Add(GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(1), PF_FloatRGBA,
				FClearValueBinding::None, TexCreate_ShaderResource), TEXT("WaterTest.MipDummy")));
			WaterMipGeneration::Generate(GraphBuilder, Textures);
			for (int32 TextureIndex = 0; TextureIndex < NumTextures; ++TextureIndex)
			{
				FRDGTextureRef Output = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(Resolution), PF_FloatRGBA,
					FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV | TexCreate_RenderTargetable, NumMips), TEXT("WaterTest.MipOutput"));
				AddCopyTexturePass(GraphBuilder, Input, Output, FRHICopyTextureInfo());
				Textures.Add(Output);
			}

			WaterMipGeneration::Generate(GraphBuilder, Textures);

			struct FReadbackPair
			{
				int32 Size;
				TUniquePtr<FRHIGPUTextureReadback> Actual;
				TUniquePtr<FRHIGPUTextureReadback> Reference;
			};
			TArray<FReadbackPair> Readbacks;
			int32 ActiveTextures = 0;
			for (FRDGTextureRef Texture : Textures)
			{
				if (Texture->Desc.NumMips <= 1)
				{
					continue;
				}

				++ActiveTextures;
				FRDGTextureRef Reference = GraphBuilder.CreateTexture(Texture->Desc, TEXT("WaterTest.ReferenceMips"));
				AddCopyTexturePass(GraphBuilder, Texture, Reference, FRHICopyTextureInfo());
				FGenerateMips::Execute(GraphBuilder, GMaxRHIShaderPlatform, Reference);
				for (int32 MipLevel = 1; MipLevel < NumMips; ++MipLevel)
				{
					FReadbackPair& Pair = Readbacks.AddDefaulted_GetRef();
					Pair.Size = FMath::Max(Resolution >> MipLevel, 1);
					Pair.Actual = MakeUnique<FRHIGPUTextureReadback>(TEXT("WaterTest.BatchedMip"));
					Pair.Reference = MakeUnique<FRHIGPUTextureReadback>(TEXT("WaterTest.SerialMip"));
					// Texture readbacks read mip zero, so copy each mip into a matching single-level texture.
					auto EnqueueMip = [&GraphBuilder, MipLevel, Size = Pair.Size](FRDGTextureRef Source, FRHIGPUTextureReadback* Readback)
					{
						FRDGTextureRef Copy = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(Size, Size), PF_FloatRGBA,
							FClearValueBinding::None, TexCreate_ShaderResource), TEXT("WaterTest.MipReadback"));
						FRHICopyTextureInfo CopyInfo;
						CopyInfo.SourceMipIndex = MipLevel;
						CopyInfo.Size = FIntVector(Size, Size, 1);
						AddCopyTexturePass(GraphBuilder, Source, Copy, CopyInfo);
						AddEnqueueCopyPass(GraphBuilder, Readback, Copy);
					};
					EnqueueMip(Texture, Pair.Actual.Get());
					EnqueueMip(Reference, Pair.Reference.Get());
				}
			}

			GraphBuilder.Execute();
			RHICmdList.SubmitAndBlockUntilGPUIdle();
			RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			if (ActiveTextures != NumTextures)
			{
				Results->Error = FString::Printf(TEXT("Unexpected active texture count in mip test case %d: %d"), CaseIndex, ActiveTextures);
				return;
			}

			FVector4f ErrorBound(0, 0, 0, 0);
			FVector4f FirstMipPeak(0, 0, 0, 0);
			int32 PreviousSize = 0;
			for (const FReadbackPair& Pair : Readbacks)
			{
				if (!Pair.Actual->IsReady() || !Pair.Reference->IsReady())
				{
					Results->Error = TEXT("Batched mip readback was not ready");
					return;
				}

				int32 ActualPitch = 0;
				int32 ReferencePitch = 0;
				const uint8* Actual = static_cast<const uint8*>(Pair.Actual->Lock(ActualPitch));
				if (Actual == nullptr)
				{
					Results->Error = TEXT("Batched mip readback lock failed");
					return;
				}

				const uint8* Reference = static_cast<const uint8*>(Pair.Reference->Lock(ReferencePitch));
				if (Reference == nullptr)
				{
					Pair.Actual->Unlock();
					Results->Error = TEXT("Reference mip readback lock failed");
					return;
				}

				FVector4f ReferencePeak(0, 0, 0, 0);
				FVector4f MaxDifference(0, 0, 0, 0);
				for (int32 Row = 0; Row < Pair.Size; ++Row)
				{
					const FFloat16* ActualRow = reinterpret_cast<const FFloat16*>(Actual + Row * ActualPitch * sizeof(FFloat16Color));
					const FFloat16* ReferenceRow = reinterpret_cast<const FFloat16*>(Reference + Row * ReferencePitch * sizeof(FFloat16Color));
					for (int32 ValueIndex = 0; ValueIndex < Pair.Size * 4; ++ValueIndex)
					{
						const int32 Channel = ValueIndex % 4;
						const float ActualValue = ActualRow[ValueIndex].GetFloat();
						const float ReferenceValue = ReferenceRow[ValueIndex].GetFloat();
						if (!FMath::IsFinite(ActualValue) || !FMath::IsFinite(ReferenceValue))
						{
							Results->Error = TEXT("Mip output contains non-finite values");
						}

						ReferencePeak[Channel] = FMath::Max(ReferencePeak[Channel], FMath::Abs(ReferenceValue));
						MaxDifference[Channel] = FMath::Max(MaxDifference[Channel], FMath::Abs(ActualValue - ReferenceValue));
						if (Channel != 0)
						{
							// Independent exact references: alternating signs cancel, an edge impulse spreads by area, and constants stay constant.
							const float Scale = float(Pair.Size) / Resolution;
							const float Impulse = Row == Pair.Size - 1 && ValueIndex / 4 == Pair.Size - 1 ? 64.0f * Scale * Scale : 0.0f;
							const float Expected = Channel == 1 ? 0.0f : (Channel == 2 ? Impulse : 3.5f);
							if (ActualValue != Expected)
							{
								Results->Error = FString::Printf(TEXT("Analytical mip reference failed in case %d at size %d, channel %d"), CaseIndex, Pair.Size, Channel);
							}
						}
					}
				}

				if (Pair.Size >= PreviousSize)
				{
					ErrorBound = FVector4f(0, 0, 0, 0);
					FirstMipPeak = ReferencePeak;
				}

				PreviousSize = Pair.Size;
				for (int32 Channel = 0; Channel < 4; ++Channel)
				{
					// Shared FP32 reductions omit intermediate texture rounding. Averaging cannot amplify prior error;
					// allow an additional half-float ULP per level (including the subnormal spacing).
					ErrorBound[Channel] += ReferencePeak[Channel] / 1024.0f + 1.0f / 16777216.0f;
					if (MaxDifference[Channel] > ErrorBound[Channel])
					{
						Results->Error = FString::Printf(TEXT("Mip error exceeds rounding bound in case %d at size %d, channel %d: %g > %g"),
							CaseIndex, Pair.Size, Channel, MaxDifference[Channel], ErrorBound[Channel]);
					}

					if (FirstMipPeak[Channel] > 0.0f)
					{
						Results->MaxNormalizedError = FMath::Max(Results->MaxNormalizedError, MaxDifference[Channel] / FirstMipPeak[Channel]);
					}
				}

				Pair.Reference->Unlock();
				Pair.Actual->Unlock();
				if (!Results->Error.IsEmpty())
				{
					return;
				}

				++Results->ComparedMips;
			}
		}
	});
	FlushRenderingCommands();
	if (!Results->Error.IsEmpty())
	{
		AddError(Results->Error);
		return false;
	}

	TestEqual(TEXT("All synthetic texture mips were validated"), Results->ComparedMips, 68);
	AddInfo(FString::Printf(TEXT("Maximum mip difference relative to the first mip peak: %.6f%%"), Results->MaxNormalizedError * 100.0f));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterInputPublicationTest, "Water.Generation.InputPublication", EAutomationTestFlags::EditorContext | EAutomationTestFlags::NonNullRHI | EAutomationTestFlags::EngineFilter)

bool FWaterInputPublicationTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (World == nullptr)
	{
		AddError(TEXT("Could not create a test world."));
		return false;
	}

	ON_SCOPE_EXIT
	{
		if (World)
		{
			World->DestroyWorld(false);
			FlushRenderingCommands();
		}
	};

	UWaterInputsSubsystem* Subsystem = World->GetSubsystem<UWaterInputsSubsystem>();
	FSceneInterface* Scene = World->Scene;
	if (Subsystem == nullptr || Scene == nullptr || FWaterSceneExtension::Get(Scene) == nullptr)
	{
		AddError(TEXT("Requires a world with the Water subsystem and scene extension."));
		return false;
	}

	TStrongObjectPtr<UWaterGenerationTestInput> First(NewObject<UWaterGenerationTestInput>(World));
	TStrongObjectPtr<UWaterGenerationTestInput> Second(NewObject<UWaterGenerationTestInput>(World));
	if (First.Get() == nullptr || Second.Get() == nullptr)
	{
		AddError(TEXT("Could not create test inputs."));
		return false;
	}

	First->ProxyFactory = []() { return new WaterGenerationTests::FInput(false); };
	Second->ProxyFactory = []() { return new WaterGenerationTests::FInput(false); };

	struct FResults
	{
		TWeakPtr<FWaterInputProxy> FirstProxy;
		TWeakPtr<FWaterInputProxy> SecondProxy;
		TWeakPtr<FWaterInputsProxy> Manager;
		bool bAddedIndependently = false;
		bool bReplacedIndependently = false;
		bool bRemovedIndependently = false;
		bool bQueuedRemoval = false;
		bool bDisabled = false;
		bool bEnabled = false;
		bool bUnready = false;
		bool bReadyAgain = false;
		bool bRejectedReentrantPublication = false;
		bool bTeardown = false;
	};
	TSharedRef<FResults, ESPMode::ThreadSafe> Results = MakeShared<FResults, ESPMode::ThreadSafe>();

	FWaterInputHandle FirstHandle = Subsystem->RegisterWaterInput(First.Get());
	Subsystem->UpdateRenderState(true);
	ENQUEUE_RENDER_COMMAND(CaptureFirstWaterInput)([Scene, Results](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
		{
			Results->Manager = Extension->WaterInputsProxy;
			if (Extension->WaterInputsProxy->RegisteredInputs.Num() == 1)
			{
				Results->FirstProxy = Extension->WaterInputsProxy->RegisteredInputs[0].Input;
			}
		}
	});
	FWaterInputHandle SecondHandle = Subsystem->RegisterWaterInput(Second.Get());
	Subsystem->UpdateRenderState(true);
	ENQUEUE_RENDER_COMMAND(CheckAddedWaterInput)([Scene, Results](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
		{
			Results->bAddedIndependently = Results->FirstProxy.IsValid() && Extension->WaterInputsProxy->RegisteredInputs.Num() == 2;
			if (Results->bAddedIndependently)
			{
				Results->SecondProxy = Extension->WaterInputsProxy->RegisteredInputs[1].Input;
			}
		}
	});
	Subsystem->DirtyRenderState(First.Get());
	Subsystem->UpdateRenderState(true);
	ENQUEUE_RENDER_COMMAND(CheckChangedWaterInput)([Scene, Results](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
		{
			Results->bReplacedIndependently = !Results->FirstProxy.IsValid() && Results->SecondProxy.IsValid()
				&& Extension->WaterInputsProxy->GetAllInputs().Num() == 2;
		}
	});
	FirstHandle.Reset();
	ENQUEUE_RENDER_COMMAND(CheckRemovedWaterInput)([Scene, Results](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
		{
			Results->bRemovedIndependently = Results->SecondProxy.IsValid() && Extension->WaterInputsProxy->GetAllInputs().Num() == 1;
		}
	});

	// Publish and remove again without flushing: queued creation must not outlive its input registration.
	FirstHandle = Subsystem->RegisterWaterInput(First.Get());
	Subsystem->UpdateRenderState(true);
	FirstHandle.Reset();
	ENQUEUE_RENDER_COMMAND(CheckQueuedWaterInputRemoval)([Scene, Results](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
		{
			Results->bQueuedRemoval = Results->SecondProxy.IsValid() && Extension->WaterInputsProxy->GetAllInputs().Num() == 1;
		}
	});

	Subsystem->UpdateRenderState(false);
	ENQUEUE_RENDER_COMMAND(CheckDisabledWaterInputs)([Scene, Results](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
		{
			Results->bDisabled = !Results->SecondProxy.IsValid() && Extension->WaterInputsProxy->GetAllInputs().IsEmpty();
		}
	});
	Subsystem->UpdateRenderState(true);
	ENQUEUE_RENDER_COMMAND(CheckEnabledWaterInputs)([Scene, Results](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
		{
			Results->bEnabled = Extension->WaterInputsProxy->GetAllInputs().Num() == 1;
		}
	});
	Second->bReady = false;
	Subsystem->DirtyRenderState(Second.Get());
	Subsystem->UpdateRenderState(true);
	ENQUEUE_RENDER_COMMAND(CheckUnreadyWaterInput)([Scene, Results](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
		{
			Results->bUnready = Extension->WaterInputsProxy->GetAllInputs().IsEmpty();
		}
	});
	Second->bReady = true;
	Subsystem->Tick(0.0f);
	Subsystem->UpdateRenderState(true);
	ENQUEUE_RENDER_COMMAND(CheckReadyWaterInput)([Scene, Results](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
		{
			Results->bReadyAgain = Extension->WaterInputsProxy->GetAllInputs().Num() == 1;
		}
	});

	// A callback releasing its registration must not publish a proxy after the removal command.
	FirstHandle = Subsystem->RegisterWaterInput(First.Get());
	First->ProxyFactory = [&FirstHandle]()
	{
		FirstHandle.Reset();
		return new WaterGenerationTests::FInput(false);
	};
	Subsystem->UpdateRenderState(true);
	First->ProxyFactory = nullptr;
	ENQUEUE_RENDER_COMMAND(CheckReentrantWaterInput)([Scene, Results](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
		{
			Results->bRejectedReentrantPublication = Extension->WaterInputsProxy->GetAllInputs().Num() == 1;
		}
	});

	World->DestroyWorld(false);
	World = nullptr;
	First.Reset();
	Second.Reset();
	CollectGarbage(RF_NoFlags);
	ENQUEUE_RENDER_COMMAND(CheckWaterInputWorldTeardown)([Results](FRHICommandListImmediate&)
	{
		Results->bTeardown = !Results->Manager.IsValid();
		Results->FirstProxy.Reset();
		Results->SecondProxy.Reset();
		Results->Manager.Reset();
	});
	FlushRenderingCommands();

	TestTrue(TEXT("Registering an input preserves existing proxies"), Results->bAddedIndependently);
	TestTrue(TEXT("Dirtying an input replaces only its proxy"), Results->bReplacedIndependently);
	TestTrue(TEXT("Unregistering an input preserves other proxies"), Results->bRemovedIndependently);
	TestTrue(TEXT("Removal follows an unflushed proxy creation"), Results->bQueuedRemoval);
	TestTrue(TEXT("Disabling publication releases authored proxies"), Results->bDisabled);
	TestTrue(TEXT("Enabling publication recreates registered inputs"), Results->bEnabled);
	TestTrue(TEXT("An unready input releases its published proxy"), Results->bUnready);
	TestTrue(TEXT("Readiness promotion republishes the input"), Results->bReadyAgain);
	TestTrue(TEXT("Unregistering during proxy creation rejects the stale publication"), Results->bRejectedReentrantPublication);
	TestTrue(TEXT("World teardown releases the manager after queued updates"), Results->bTeardown);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterGenerationContextTest, "Water.Generation.GenerationContext", EAutomationTestFlags::EditorContext | EAutomationTestFlags::NonNullRHI | EAutomationTestFlags::EngineFilter)

bool FWaterGenerationContextTest::RunTest(const FString& Parameters)
{
	using namespace WaterGenerationTests;
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (World == nullptr)
	{
		AddError(TEXT("Could not create a test world."));
		return false;
	}

	ON_SCOPE_EXIT { World->DestroyWorld(false); FlushRenderingCommands(); };
	FSceneInterface* Scene = World->Scene;
	FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene);
	if (Scene == nullptr || Extension == nullptr)
	{
		AddError(TEXT("Requires a scene with the Water extension."));
		return false;
	}

	TSharedRef<FExecutionResults, ESPMode::ThreadSafe> Results = MakeShared<FExecutionResults, ESPMode::ThreadSafe>();
	const FWaterStageRegistrationHandle Handle = WaterGeneration::RegisterStage<FExecutionStage>(*Scene, Results);
	FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(nullptr, Scene, FEngineShowFlags(ESFIM_Game)));
	const FWaterStageUpdateContext Update{ World, Scene, ViewFamily, {} };
	Extension->UpdateStages_GameThread(Update);
	TestEqual(TEXT("GT updates begin before queued RT registration runs"), Results->GameThreadUpdates, 1);

	ENQUEUE_RENDER_COMMAND(TestWaterGenerationContext)([Scene, Results](FRHICommandListImmediate& RHICmdList)
	{
		FWaterSceneExtension* RenderExtension = FWaterSceneExtension::Get(Scene);
		if (RenderExtension == nullptr)
		{
			return;
		}

		FWaterStaticInfoData StaticInfo;
		StaticInfo.Global.Time = 12.5f;
		FWaterInputHandle InputHandle;
		TWeakPtr<FInput> WeakInput;
		{
			FWaterGenerationContext Prepare({}, StaticInfo, {}, RenderExtension->WaterInputsProxy, *RenderExtension, FWaterGenerationContext::EPhase::Prepare);
			Results->bFoundStage = Prepare.FindStage<FExecutionStage>() != nullptr;
			TSharedRef<FInput> Input = MakeShared<FInput>(false);
			WeakInput = Input;
			InputHandle = Prepare.RegisterInput(Input);
			Results->bPreparedInput = Prepare.GetInputs<FFirstStage>().Num() == 1;
		}

		{
			FWaterGenerationContext Generate({}, StaticInfo, {}, RenderExtension->WaterInputsProxy, *RenderExtension, FWaterGenerationContext::EPhase::Generate);
			FWaterStageDisplacement UnconfiguredStage;
			FRDGBuilder GraphBuilder(RHICmdList);
			UnconfiguredStage.Prepare_RenderThread(GraphBuilder, Generate);
			UnconfiguredStage.Render_RenderThread(GraphBuilder, Generate, {});
			GraphBuilder.Execute();
			const TConstArrayView<const FWaterInputProxy*> Borrowed = Generate.GetInputs<FFirstStage>();
			InputHandle.Reset();
			Results->bTimeSnapshot = Generate.GetTime() == 12.5f;
			Results->bHeldDuringGeneration = WeakInput.IsValid() && Borrowed.Num() == 1
				&& Generate.GetInputs<FFirstStage>().GetData() == Borrowed.GetData();
		}

		Results->bReleasedAfterGeneration = !WeakInput.IsValid() && RenderExtension->WaterInputsProxy->GetAllInputs().IsEmpty();
	});
	WaterGeneration::UnregisterStage(*Scene, Handle);
	Extension->UpdateStages_GameThread(Update);
	TestEqual(TEXT("GT updates stop before queued RT destruction runs"), Results->GameThreadUpdates, 1);
	FlushRenderingCommands();

	TestTrue(TEXT("RT registration precedes generation context lookup"), Results->bFoundStage);
	TestTrue(TEXT("Preparation publishes an input to its supported stage"), Results->bPreparedInput);
	TestTrue(TEXT("Generation uses the supplied time snapshot"), Results->bTimeSnapshot);
	TestTrue(TEXT("Generation keeps borrowed inputs alive after token release"), Results->bHeldDuringGeneration);
	TestTrue(TEXT("Ending generation applies deferred input removal"), Results->bReleasedAfterGeneration);
	TestTrue(TEXT("Scene-stage removal destroys the stage on RT"), Results->bDestroyedOnRenderThread);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterFixedStepClockTest, "Water.Generation.FixedStepClock", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterFixedStepClockTest::RunTest(const FString& Parameters)
{
	FWaterFixedStepClock Clock;
	constexpr double StepTime = 1.0 / 60.0;
	TestEqual(TEXT("Half a step retains history"), Clock.Accumulate(1, StepTime * 0.5, StepTime, 3), 0);
	TestEqual(TEXT("Second half advances once"), Clock.Accumulate(2, StepTime * 0.5, StepTime, 3), 1);
	TestEqual(TEXT("Another family cannot advance the same frame"), Clock.Accumulate(2, StepTime, StepTime, 3), 0);
	TestEqual(TEXT("Hitches are limited to three steps"), Clock.Accumulate(3, StepTime * 10.25, StepTime, 3), 3);
	TestEqual(TEXT("Excess whole steps are dropped"), Clock.Accumulate(4, 0.0, StepTime, 3), 0);
	Clock.Reset();
	TestEqual(TEXT("Reset discards the fractional remainder"), Clock.Accumulate(5, StepTime * 0.8, StepTime, 3), 0);
	Clock.Reset();
	TestEqual(TEXT("Reset cannot allow a second advance in the same frame"), Clock.Accumulate(5, StepTime, StepTime, 3), 0);

	Clock.Reset();
	// This delta rounds up to three steps during division but can leave a negative remainder after subtraction.
	TestEqual(TEXT("A rounded step boundary advances three times"), Clock.Accumulate(6, 0.049999999999999996, StepTime, 3), 3);
	TestEqual(TEXT("Subtraction round-off cannot produce negative steps"), Clock.Accumulate(7, 0.0, StepTime, 3), 0);
	TestEqual(TEXT("Subtraction round-off cannot create an extra step"), Clock.Accumulate(8, 1e-17, StepTime, 3), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterWavesComponentTest, "Water.Generation.WavesComponent", EAutomationTestFlags::EditorContext | EAutomationTestFlags::NonNullRHI | EAutomationTestFlags::EngineFilter)

bool FWaterWavesComponentTest::RunTest(const FString& Parameters)
{
	using namespace WaterGenerationTests;
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (World == nullptr)
	{
		AddError(TEXT("Could not create test world."));
		return false;
	}

	ON_SCOPE_EXIT { World->DestroyWorld(false); FlushRenderingCommands(); };
	UWaterInputsSubsystem* Subsystem = World->GetSubsystem<UWaterInputsSubsystem>();
	if (Subsystem == nullptr)
	{
		AddError(TEXT("Water input subsystem is required."));
		return false;
	}

	AWaterZone* Zone = World->SpawnActor<AWaterZone>();
	if (Zone == nullptr)
	{
		AddError(TEXT("Could not spawn the input's water zone."));
		return false;
	}

	Zone->SetZoneExtent(FVector2D(100000.0));
	AActor* Actor = World->SpawnActor<AActor>();
	if (Actor == nullptr)
	{
		AddError(TEXT("Could not spawn input actor."));
		return false;
	}

	UWaterGenerationTestWavesComponent* Component = NewObject<UWaterGenerationTestWavesComponent>(Actor);
	Actor->SetRootComponent(Component);
	Component->SetWorldLocation(FVector(100, 200, 5000));
	Component->SetWorldScale3D(FVector(2, -3, 1));
	IWaterInput* Input = Cast<IWaterInput>(Component);
	if (Input == nullptr)
	{
		AddError(TEXT("Waves component must implement IWaterInput."));
		return false;
	}

	TUniquePtr<FWaterInputProxy> MissingSource(Input->CreateWaterInputProxy());
	TestFalse(TEXT("No wave source produces no proxy"), MissingSource.IsValid());
	UWaterGenerationTestWaves* Waves = NewObject<UWaterGenerationTestWaves>(Component);
	TSharedRef<int32> FactoryCalls = MakeShared<int32>(0);
	TSharedRef<FComponentWavesProxy*> LastCreatedProxy = MakeShared<FComponentWavesProxy*>(nullptr);
	Waves->ProxyFactory = [FactoryCalls, LastCreatedProxy]()
	{
		++FactoryCalls.Get();
		FComponentWavesProxy* Proxy = new FComponentWavesProxy();
		Proxy->SetWeight(0.5f);
		LastCreatedProxy.Get() = Proxy;
		return Proxy;
	};
	Component->SetTestWaves(Waves);
	Component->SetTestWeight(0.4f);
	Component->GetTestDirection().DirectionHeadingAngle = 90.0f;

	TUniquePtr<FWaterInputProxy> Proxy(Input->CreateWaterInputProxy());
	if (Proxy == nullptr)
	{
		AddError(TEXT("Supported wave source did not create a proxy."));
		return false;
	}

	const FComponentWavesProxy& WaveProxy = static_cast<const FComponentWavesProxy&>(*Proxy);
	TestEqual(TEXT("Component weight multiplies source weight"), Proxy->GetWeight(), 0.2f);
	TestTrue(TEXT("Direction heading becomes a unit XY vector"), WaveProxy.Direction.Equals(FVector2f(0, 1), 1.e-6f));
	TestEqual(TEXT("Radial center follows the component"), WaveProxy.GetTestCenter(), FVector(100, 200, 5000));
	TestEqual(TEXT("Nonuniform radius scale stays conservative"), Proxy->GetBounds().Extents.X, 3000.0);
	TestEqual(TEXT("Wave height bounds are independent of actor height"), Proxy->GetBoundsAABB().Min.Z, -50.0);
	TestEqual(TEXT("Wave height upper bound"), Proxy->GetBoundsAABB().Max.Z, 50.0);
	const TConstArrayView<FWaterStageTypeId> Stages = Proxy->GetSupportedStages();
	TestTrue(TEXT("Wave proxies route only to displacement"), Stages.Num() == 1 && Stages[0] == GetWaterStageTypeId<FWaterStageDisplacement>());

	Component->GetTestDirection().DirectionMode = EWaterWaveDirectionMode::Radial;
	Component->GetTestDirection().bFlipDirection = true;
	TUniquePtr<FWaterInputProxy> Radial(Input->CreateWaterInputProxy());
	if (Radial == nullptr)
	{
		AddError(TEXT("Radial input did not create a proxy."));
		return false;
	}

	TestTrue(TEXT("Radial direction flip reaches the proxy"), static_cast<FComponentWavesProxy&>(*Radial).IsTestDirectionFlipped());
	Component->SetTestActive(false);
	TUniquePtr<FWaterInputProxy> Inactive(Input->CreateWaterInputProxy());
	TestFalse(TEXT("Inactive input produces no proxy"), Inactive.IsValid());
	Component->SetTestActive(true);
	Component->SetTestWeight(0.0f);
	TUniquePtr<FWaterInputProxy> ZeroWeight(Input->CreateWaterInputProxy());
	TestFalse(TEXT("Zero-weight input produces no proxy"), ZeroWeight.IsValid());
	Component->SetTestWeight(1.0f);

	UWaterWavesAsset* Asset = NewObject<UWaterWavesAsset>(Component);
	Asset->SetWaterWaves(Waves);
	UWaterWavesAssetReference* Reference = NewObject<UWaterWavesAssetReference>(Component);
	Reference->SetWaterWavesAsset(Asset);
	TUniquePtr<FWaterInputWavesProxy> Forwarded(Reference->CreateRenderProxy());
	TestTrue(TEXT("Asset reference delegates proxy creation to its source"), Forwarded.IsValid());
	Asset->SetWaterWaves(nullptr);
	TUniquePtr<FWaterInputWavesProxy> EmptyAsset(Reference->CreateRenderProxy());
	TestFalse(TEXT("Empty asset produces no proxy"), EmptyAsset.IsValid());

	AWaterBodyCustom* CustomBody = World->SpawnActor<AWaterBodyCustom>();
	if (CustomBody == nullptr)
	{
		AddError(TEXT("Could not spawn a custom water body."));
		return false;
	}

	UWaterSplineComponent* WaterSpline = CustomBody->GetWaterSpline();
	if (WaterSpline == nullptr)
	{
		AddError(TEXT("Custom water body must have a spline."));
		return false;
	}

	WaterSpline->SetLocationAtSplinePoint(0, FVector(0, 0, 100), ESplineCoordinateSpace::World);
	WaterSpline->SetLocationAtSplinePoint(1, FVector(1000, 0, 1000), ESplineCoordinateSpace::World);
	const FBox CustomFallbackBounds(Component->GetWaterInputBounds());
	TestEqual(TEXT("A custom body without a mesh uses its fallback surface minimum plus waves"), CustomFallbackBounds.Min.Z, 50.0);
	TestEqual(TEXT("A custom body without a mesh uses its fallback surface maximum plus waves"), CustomFallbackBounds.Max.Z, 150.0);

	const int32 BeforeRegistration = FactoryCalls.Get();
	Component->RegisterComponent();
	TestEqual(TEXT("Component registration adds exactly one input"), Subsystem->GetInputs().Num(), 1);
	TestEqual(TEXT("Registration alone does not publish or render"), FactoryCalls.Get(), BeforeRegistration);
	Subsystem->Tick(0.0f);
	TestEqual(TEXT("Deferred assignment selects the test zone before publication"), Component->GetWaterZone(), Zone);
	if (Component->GetWaterZone() != Zone)
	{
		return false;
	}

	Subsystem->UpdateRenderState(true);
	TestEqual(TEXT("Explicit publication creates a proxy"), FactoryCalls.Get(), BeforeRegistration + 1);
	Subsystem->UpdateRenderState(true);
	TestEqual(TEXT("Clean input is not recreated"), FactoryCalls.Get(), BeforeRegistration + 1);
	Component->SetWorldLocation(FVector(400, 500, 6000));
	Subsystem->UpdateRenderState(true);
	TestEqual(TEXT("Moving the component republishes its proxy"), FactoryCalls.Get(), BeforeRegistration + 2);
#if WITH_EDITOR
	Waves->OnUpdateWavesData.Broadcast(Waves, EPropertyChangeType::ValueSet);
	Subsystem->UpdateRenderState(true);
	TestEqual(TEXT("Wave source edits republish its component"), FactoryCalls.Get(), BeforeRegistration + 3);
#endif
	const int32 BeforeSetters = FactoryCalls.Get();
	Component->SetWeight(0.25f);
	Subsystem->UpdateRenderState(true);
	TestEqual(TEXT("Runtime weight setter republishes the input"), FactoryCalls.Get(), BeforeSetters + 1);
	Component->SetWaterWaves(nullptr);
	Subsystem->UpdateRenderState(true);
	Component->SetWaterWaves(Waves);
	Subsystem->UpdateRenderState(true);
	TestEqual(TEXT("Runtime source setter republishes the input"), FactoryCalls.Get(), BeforeSetters + 2);

	UWaterSubsystem* WaterSubsystem = World->GetSubsystem<UWaterSubsystem>();
	if (WaterSubsystem == nullptr)
	{
		AddError(TEXT("Water subsystem is required for surface-height updates."));
		return false;
	}

	const int32 BeforeWaterBodyChanges = FactoryCalls.Get();
	AWaterBodyOcean* Ocean = World->SpawnActor<AWaterBodyOcean>();
	if (Ocean == nullptr)
	{
		AddError(TEXT("Could not spawn an ocean water body."));
		return false;
	}

	UWaterBodyOceanComponent* OceanComponent = Cast<UWaterBodyOceanComponent>(Ocean->GetWaterBodyComponent());
	if (OceanComponent == nullptr)
	{
		AddError(TEXT("Ocean must have an ocean water component."));
		return false;
	}

	Subsystem->UpdateRenderState(true);
	TestEqual(TEXT("Adding a water body republishes existing inputs"), FactoryCalls.Get(), BeforeWaterBodyChanges + 1);
	WaterSubsystem->SetOceanBodyComponent(OceanComponent);
	WaterSubsystem->SetOceanFloodHeight(2000.0f);
	WaterSubsystem->SetOceanFloodHeight(3000.0f);
	Subsystem->UpdateRenderState(true);
	TestEqual(TEXT("Multiple surface-height changes coalesce into one input refresh"), FactoryCalls.Get(), BeforeWaterBodyChanges + 2);

	TSharedRef<FBox, ESPMode::ThreadSafe> PublishedBounds = MakeShared<FBox, ESPMode::ThreadSafe>(ForceInit);
	// Publication owns this proxy; read after its queued initialization and before any subsequent replacement.
	ENQUEUE_RENDER_COMMAND(CheckFloodedWaterInputBounds)([PublishedInput = LastCreatedProxy.Get(), PublishedBounds](FRHICommandListImmediate&)
	{
		if (PublishedInput == nullptr)
		{
			return;
		}

		PublishedBounds.Get() = PublishedInput->GetBoundsAABB();
	});
	FlushRenderingCommands();
	TestTrue(TEXT("Published bounds include the raised ocean and wave displacement"), PublishedBounds->IsValid
		&& PublishedBounds->Max.Z >= OceanComponent->GetConstantSurfaceZ() + Waves->GetMaxWaveHeight());
	Subsystem->UpdateRenderState(true);
	TestEqual(TEXT("Unchanged water heights do not repeatedly refresh inputs"), FactoryCalls.Get(), BeforeWaterBodyChanges + 2);
	Ocean->Destroy();
	Subsystem->UpdateRenderState(true);
	TestEqual(TEXT("Removing a water body republishes existing inputs"), FactoryCalls.Get(), BeforeWaterBodyChanges + 3);

	Component->UnregisterComponent();
	TestTrue(TEXT("Unregistering releases input membership"), Subsystem->GetInputs().IsEmpty());
#if WITH_EDITOR
	Component->PostEditUndo();
	TestTrue(TEXT("Undo on an unregistered component does not register an input"), Subsystem->GetInputs().IsEmpty());
#endif
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterDisplacementInputsTest, "Water.Generation.DisplacementInputs", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterDisplacementInputsTest::RunTest(const FString& Parameters)
{
	using namespace WaterGenerationTests;
	struct FResults
	{
		bool bZoneBounds = false;
		bool bBatches = false;
		bool bRefreshed = false;
		bool bRemoved = false;
	};
	TSharedRef<FResults, ESPMode::ThreadSafe> Results = MakeShared<FResults, ESPMode::ThreadSafe>();
	ENQUEUE_RENDER_COMMAND(TestWaterDisplacementInputs)([Results](FRHICommandListImmediate&)
	{
		TSharedRef<FWaterInputsProxy> Manager = MakeShared<FWaterInputsProxy>();
		TArray<TSharedRef<FDisplacementInput>> Inputs;
		TArray<FWaterInputHandle> Handles;
		// Same-zone disjoint inputs share a batch; overlapping inputs of another zone also remain independent.
		const int32 Zones[] = {0, 0, 1, 0, INDEX_NONE, WATER_MAX_ZONES};
		const double Centers[] = {0, 30, 0, 5, 1000, 2000};
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Zones); ++Index)
		{
			TSharedRef<FDisplacementInput> Input = MakeShared<FDisplacementInput>();
			Input->SetBounds(UE::Geometry::FOrientedBox3d(FVector(Centers[Index], 0, 0), FVector(10, 10, 10)));
			Input->SetZoneIndex(Zones[Index]);
			Handles.Add(Manager->RegisterInput(Input));
			Inputs.Add(Input);
		}

		const FWaterStageDisplacement::FInputList& List = Manager->GetDisplacementInputs();
		const TConstArrayView<FWaterZoneCullBounds> Bounds = List.GetZoneBounds();
		Results->bZoneBounds = Bounds.Num() == 2 && Bounds[0].ZoneIndex == 0 && Bounds[1].ZoneIndex == 1
			&& Bounds[0].Bounds.Min.X == -10 && Bounds[0].Bounds.Max.X == 40 && List.GetBounds().Max.X == 40;

		const FWaterInputProxy* OrderedInputs[] = {&Inputs[0].Get(), &Inputs[1].Get(), &Inputs[2].Get(), &Inputs[3].Get()};
		TArray<int32, TInlineAllocator<FWaterStageDisplacement::InlineInputCapacity>> Batches;
		FWaterStageDisplacement::AssignOverlapBatches(OrderedInputs, Batches);
		Results->bBatches = Batches.Num() == 4 && Batches[0] == 0 && Batches[1] == 0 && Batches[2] == 0 && Batches[3] == 1;

		Inputs[1]->SetBounds(UE::Geometry::FOrientedBox3d(FVector(100, 0, 0), FVector(10, 10, 10)));
		Inputs[1]->SetZoneIndex(2);
		Manager->RefreshInputBounds();
		const TConstArrayView<FWaterZoneCullBounds> Refreshed = Manager->GetDisplacementInputs().GetZoneBounds();
		Results->bRefreshed = Refreshed.Num() == 3 && Refreshed[0].Bounds.Max.X == 15
			&& Refreshed[2].ZoneIndex == 2 && Refreshed[2].Bounds.Max.X == 110;

		Handles.Reset();
		Results->bRemoved = Manager->GetDisplacementInputs().GetZoneBounds().IsEmpty();
	});
	FlushRenderingCommands();
	TestTrue(TEXT("Bounds exclude invalid zones and remain partitioned by zone"), Results->bZoneBounds);
	TestTrue(TEXT("Overlap batches preserve order and separate conflicting writes"), Results->bBatches);
	TestTrue(TEXT("Moving an input and changing its zone refreshes cached bounds"), Results->bRefreshed);
	TestTrue(TEXT("Removing inputs clears cached bounds"), Results->bRemoved);
	return true;
}

// Exercise the production argument builder without allocating a large atlas.
class FWaterAtlasDispatchArgsTestCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterAtlasDispatchArgsTestCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterAtlasDispatchArgsTestCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, InAtlasPageCounter)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, OutDispatchArgs)
		SHADER_PARAMETER(FUintVector2, InDispatchDimensionLimit)
		SHADER_PARAMETER(uint32, InPageResTotal)
		SHADER_PARAMETER(uint32, InAtlasPageCapacity)
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FWaterAtlasDispatchArgsTestCS, "/Plugin/Water/Private/DynamicData/WaterAtlasClear.usf", "BuildArgsCS", SF_Compute);

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterAtlasDispatchArgsTest, "Water.Generation.AtlasDispatchArgs", EAutomationTestFlags::EditorContext | EAutomationTestFlags::NonNullRHI | EAutomationTestFlags::EngineFilter)

bool FWaterAtlasDispatchArgsTest::RunTest(const FString& Parameters)
{
	struct FCase
	{
		uint32 Demand;
		uint32 Capacity;
		uint32 PageRes;
		FUintVector3 Expected;
	};
	const TArray<FCase> Cases = {
		{ 0, 70000, 8, FUintVector3(0, 1, 1) },
		{ 65535, 70000, 8, FUintVector3(65535, 1, 1) },
		{ 65536, 70000, 8, FUintVector3(128, 512, 1) },
		{ 65537, 70000, 8, FUintVector3(128, 513, 1) }, // Padding must not become resident pages.
		{ 100000, 17, 40, FUintVector3(425, 1, 1) }, // Overflow demand is clamped before wrapping.
		{ 100000, 70000, 8, FUintVector3(128, 547, 1) }, // Capacity itself may exceed 65535.
		{ 400000, 400000, 40, FUintVector3(128, 128, 611) } // Wrap into Z as well.
	};
	TSharedRef<TArray<uint32>, ESPMode::ThreadSafe> Results = MakeShared<TArray<uint32>, ESPMode::ThreadSafe>();
	ENQUEUE_RENDER_COMMAND(TestWaterAtlasDispatchArgs)([Results, Cases](FRHICommandListImmediate& RHICmdList)
	{
		FRDGBuilder GraphBuilder(RHICmdList);
		FRDGBufferDesc OutputDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), Cases.Num() * 4);
		OutputDesc.Usage |= BUF_SourceCopy;
		FRDGBufferRef Output = GraphBuilder.CreateBuffer(OutputDesc, TEXT("WaterTest.AtlasDispatchResults"));
		for (int32 Index = 0; Index < Cases.Num(); ++Index)
		{
			const FCase& TestCase = Cases[Index];
			FRDGBufferDesc CounterDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), 1);
			CounterDesc.Usage |= BUF_SourceCopy;
			FRDGBufferRef Counter = GraphBuilder.CreateBuffer(CounterDesc, TEXT("WaterTest.AtlasCounter"));
			GraphBuilder.QueueBufferUpload(Counter, &TestCase.Demand, sizeof(uint32));
			FRDGBufferDesc ArgsDesc = FRDGBufferDesc::CreateIndirectDesc(3);
			ArgsDesc.Usage |= BUF_SourceCopy;
			FRDGBufferRef Args = GraphBuilder.CreateBuffer(ArgsDesc, TEXT("WaterTest.AtlasDispatchArgs"));
			FWaterAtlasDispatchArgsTestCS::FParameters* ShaderParameters = GraphBuilder.AllocParameters<FWaterAtlasDispatchArgsTestCS::FParameters>();
			ShaderParameters->InAtlasPageCounter = GraphBuilder.CreateSRV(Counter, PF_R32_UINT);
			ShaderParameters->OutDispatchArgs = GraphBuilder.CreateUAV(Args, PF_R32_UINT);
			ShaderParameters->InDispatchDimensionLimit = FUintVector2(65535, 65535);
			ShaderParameters->InPageResTotal = TestCase.PageRes;
			ShaderParameters->InAtlasPageCapacity = TestCase.Capacity;
			TShaderMapRef<FWaterAtlasDispatchArgsTestCS> Shader(GetGlobalShaderMap(GMaxRHIShaderPlatform));
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("WaterTest.AtlasDispatchArgs"), Shader, ShaderParameters, FIntVector(1, 1, 1));
			AddCopyBufferPass(GraphBuilder, Output, Index * 4 * sizeof(uint32), Args, 0, 3 * sizeof(uint32));
			AddCopyBufferPass(GraphBuilder, Output, (Index * 4 + 3) * sizeof(uint32), Counter, 0, sizeof(uint32));
		}

		const uint32 ReadbackBytes = Cases.Num() * 4 * sizeof(uint32);
		FRHIGPUBufferReadback Readback(TEXT("WaterTest.AtlasDispatchArgs"));
		AddEnqueueCopyPass(GraphBuilder, &Readback, Output, ReadbackBytes);
		GraphBuilder.Execute();
		RHICmdList.SubmitAndBlockUntilGPUIdle();
		RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		if (!Readback.IsReady())
		{
			return;
		}

		const uint32* Data = static_cast<const uint32*>(Readback.Lock(ReadbackBytes));
		if (Data == nullptr)
		{
			return;
		}

		Results->Append(Data, Cases.Num() * 4);
		Readback.Unlock();
	});
	FlushRenderingCommands();
	if (Results->Num() != Cases.Num() * 4)
	{
		AddError(TEXT("Atlas dispatch arguments GPU readback failed"));
		return false;
	}

	for (int32 Index = 0; Index < Cases.Num(); ++Index)
	{
		const uint32* Actual = Results->GetData() + Index * 4;
		TestEqual(FString::Printf(TEXT("Wrapped dimensions for case %d"), Index), FUintVector3(Actual[0], Actual[1], Actual[2]), Cases[Index].Expected);
		TestEqual(FString::Printf(TEXT("Raw demand preserved for case %d"), Index), Actual[3], Cases[Index].Demand);
	}

	return true;
}

class FWaterDisplacementStorageTestCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterDisplacementStorageTestCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterDisplacementStorageTestCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<uint2>, OutDisplacements)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, InOperations)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, OutDecoded)
		SHADER_PARAMETER(uint32, InValueCount)
		SHADER_PARAMETER(uint32, InOutputOffset)
	END_SHADER_PARAMETER_STRUCT()

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("WATER_PACKED_DISPLACEMENT"), 1);
		OutEnvironment.CompilerFlags.Add(CFLAG_AllowTypedUAVLoads);
	}
};

IMPLEMENT_GLOBAL_SHADER(FWaterDisplacementStorageTestCS, "/Plugin/Water/Private/Tests/WaterDisplacementStorageTests.usf", "MainCS", SF_Compute);

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterDisplacementStorageTest, "Water.Generation.PackedDisplacement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::NonNullRHI | EAutomationTestFlags::EngineFilter)

bool FWaterDisplacementStorageTest::RunTest(const FString& Parameters)
{
	if (!WaterAtlasLayout::IsAtlasFormatSupported(PF_R32G32_UINT))
	{
		AddInfo(TEXT("Skipping packed displacement test: PF_R32G32_UINT typed UAV loads and stores are unavailable."));
		return true;
	}

	// Boundary cases include ties on either side of an even mantissa, subnormals, sign bits, and the largest finite value.
	const FVector3f Values[] = {
		FVector3f(0, 0, 0), FVector3f(1, -1, 1.0000152587890625f),
		FVector3f(1.0000457763671875f, 1000.015625f, -1000.015625f),
		FVector3f(1.0f / 16384.0f, 1.0f / 536870912.0f, -1.0f / 536870912.0f),
		FVector3f(0.25f / 536870912.0f, 0.5f / 536870912.0f, 1.5f / 536870912.0f),
		FVector3f(65535, -65535, 32768), FVector3f(10000.125f, -10000.375f, -0.125f),
		FVector3f(0.125f, 0.25f, -0.125f)};
	constexpr uint32 ValueCount = UE_ARRAY_COUNT(Values);
	constexpr uint32 PassCount = 4;
	TArray<FVector4f> Operations;
	Operations.Reserve(ValueCount * PassCount);
	for (uint32 Pass = 0; Pass < PassCount; ++Pass)
	{
		for (uint32 Index = 0; Index < ValueCount; ++Index)
		{
			const FVector3f Addition = Index == ValueCount - 1 ? FVector3f(1000, -1000, 1000) : FVector3f(0.125f, -0.25f, 0.5f);
			const FVector3f Contribution = Pass == 0 ? Values[Index] : (Pass == 1 ? Addition : (Pass == 2 ? FVector3f(6, -12, 3) : FVector3f::ZeroVector));
			const float Scale = Pass < 2 ? 1.0f : (Pass == 2 ? 0.25f : 0.0f);
			Operations.Emplace(Contribution, Scale);
		}
	}

	struct FResults
	{
		bool bReadback = false;
		TArray<FVector4f> Values;
	};
	TSharedRef<FResults, ESPMode::ThreadSafe> Results = MakeShared<FResults, ESPMode::ThreadSafe>();
	ENQUEUE_RENDER_COMMAND(TestWaterDisplacementStorage)([Results, Operations](FRHICommandListImmediate& RHICmdList)
	{
		FRDGBuilder GraphBuilder(RHICmdList);
		FRDGTextureRef Scratch = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(ValueCount, 1), PF_R32G32_UINT,
			FClearValueBinding::None, TexCreate_UAV | TexCreate_ShaderResource), TEXT("WaterTest.PackedScratch"));
		FRDGTextureUAVRef ScratchUAV = GraphBuilder.CreateUAV(Scratch);
		AddClearUAVPass(GraphBuilder, ScratchUAV, FUintVector4(0, 0, 0, 0));
		FRDGBufferDesc DecodedDesc = FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), Operations.Num());
		DecodedDesc.Usage |= BUF_SourceCopy;
		FRDGBufferRef Decoded = GraphBuilder.CreateBuffer(DecodedDesc, TEXT("WaterTest.PackedDecoded"));
		for (uint32 Pass = 0; Pass < PassCount; ++Pass)
		{
			FWaterDisplacementStorageTestCS::FParameters* ShaderParameters = GraphBuilder.AllocParameters<FWaterDisplacementStorageTestCS::FParameters>();
			ShaderParameters->OutDisplacements = ScratchUAV;
			ShaderParameters->InOperations = GraphBuilder.CreateSRV(CreateStructuredBuffer(GraphBuilder, TEXT("WaterTest.PackedOperations"),
				MakeArrayView(Operations.GetData() + Pass * ValueCount, ValueCount)));
			ShaderParameters->OutDecoded = GraphBuilder.CreateUAV(Decoded);
			ShaderParameters->InValueCount = ValueCount;
			ShaderParameters->InOutputOffset = Pass * ValueCount;
			TShaderMapRef<FWaterDisplacementStorageTestCS> Shader(GetGlobalShaderMap(GMaxRHIShaderPlatform));
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("WaterTest.PackedDisplacement"), Shader, ShaderParameters, FIntVector(1, 1, 1));
		}

		FRHIGPUBufferReadback Readback(TEXT("WaterTest.PackedDisplacement"));
		AddEnqueueCopyPass(GraphBuilder, &Readback, Decoded, Operations.Num() * sizeof(FVector4f));
		GraphBuilder.Execute();
		RHICmdList.SubmitAndBlockUntilGPUIdle();
		RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		if (!Readback.IsReady())
		{
			return;
		}

		const FVector4f* Data = static_cast<const FVector4f*>(Readback.Lock(Operations.Num() * sizeof(FVector4f)));
		if (Data == nullptr)
		{
			return;
		}

		Results->Values.Append(Data, Operations.Num());
		Readback.Unlock();
		Results->bReadback = true;
	});
	FlushRenderingCommands();
	if (!Results->bReadback)
	{
		AddError(TEXT("Packed displacement GPU readback failed"));
		return false;
	}

	// Independent numerical reference: quantize by the represented value's spacing, without bit packing.
	auto Quantize = [](float Value)
	{
		if (Value == 0.0f)
		{
			return Value;
		}

		const double Magnitude = FMath::Abs(double(Value));
		const double Exponent = FMath::Max(-14.0, FMath::FloorToDouble(FMath::Log2(Magnitude)));
		const double Step = FMath::Pow(2.0, Exponent - 15.0);
		const double Scaled = Magnitude / Step;
		const double Lower = FMath::FloorToDouble(Scaled);
		const double Fraction = Scaled - Lower;
		const double Rounded = Lower + ((Fraction > 0.5 || (Fraction == 0.5 && (uint32(Lower) & 1u))) ? 1.0 : 0.0);
		return float((Value < 0.0f ? -1.0 : 1.0) * Rounded * Step);
	};
	FVector3f Previous[ValueCount] = {};
	for (uint32 Pass = 0; Pass < PassCount; ++Pass)
	{
		for (uint32 Index = 0; Index < ValueCount; ++Index)
		{
			const FVector4f Operation = Operations[Pass * ValueCount + Index];
			const FVector3f Composed = Previous[Index] * Operation.W + FVector3f(Operation);
			const FVector3f Expected(Quantize(Composed.X), Quantize(Composed.Y), Quantize(Composed.Z));
			const FVector4f Actual = Results->Values[Pass * ValueCount + Index];
			if (FVector3f(Actual) != Expected || Actual.W != 0.0f)
			{
				AddError(FString::Printf(TEXT("Packed displacement differs from reference at pass %u, value %u: got (%g,%g,%g), expected (%g,%g,%g)"),
					Pass, Index, Actual.X, Actual.Y, Actual.Z, Expected.X, Expected.Y, Expected.Z));
				return false;
			}

			Previous[Index] = Expected;
		}
	}

	return true;
}



IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterGerstnerWavelengthValidationTest, "Water.Generation.GerstnerWavelengthValidation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterGerstnerWavelengthValidationTest::RunTest(const FString& Parameters)
{
	UGerstnerWaterWaves* Waves = NewObject<UGerstnerWaterWaves>();
	if (Waves == nullptr)
	{
		AddError(TEXT("Could not create Gerstner waves"));
		return false;
	}

	UGerstnerWaterWaveGeneratorSimple* Generator = Cast<UGerstnerWaterWaveGeneratorSimple>(Waves->GerstnerWaveGenerator);
	if (Generator == nullptr)
	{
		AddError(TEXT("Gerstner waves require the default simple generator"));
		return false;
	}

	TArray<FGerstnerWave> ExpectedWaves;
	Generator->GenerateGerstnerWaves_Implementation(ExpectedWaves);
	TestEqual(TEXT("The built-in generator retains all valid default waves"), ExpectedWaves.Num(), Generator->NumWaves);
	Waves->RecomputeWaves(false);
	TestEqual(TEXT("Valid default waves retain their count"), Waves->GetGerstnerWaves().Num(), ExpectedWaves.Num());
	if (Waves->GetGerstnerWaves().Num() != ExpectedWaves.Num())
	{
		return false;
	}

	for (int32 Index = 0; Index < ExpectedWaves.Num(); ++Index)
	{
		FGerstnerWave& Expected = ExpectedWaves[Index];
		Expected.Recompute();
		const FGerstnerWave& Actual = Waves->GetGerstnerWaves()[Index];
		TestEqual(TEXT("Valid wavelengths retain their values and order"), Actual.WaveLength, Expected.WaveLength);
		TestEqual(TEXT("Valid amplitudes are unchanged"), Actual.Amplitude, Expected.Amplitude);
		TestEqual(TEXT("Valid directions are unchanged"), Actual.Direction, Expected.Direction);
		TestEqual(TEXT("Valid steepness is unchanged"), Actual.Steepness, Expected.Steepness);
		TestEqual(TEXT("Valid wave vectors are unchanged"), Actual.WaveVector, Expected.WaveVector);
		TestEqual(TEXT("Valid wave speeds are unchanged"), Actual.WaveSpeed, Expected.WaveSpeed);
		TestEqual(TEXT("Valid wave steepness terms are unchanged"), Actual.WKA, Expected.WKA);
		TestEqual(TEXT("Valid horizontal offsets are unchanged"), Actual.Q, Expected.Q);
	}

	Generator->NumWaves = 4;
	Generator->Randomness = 0.0f;
	Generator->WavelengthFalloff = 1.0f;
	Generator->MinWavelength = -100.0f;
	Generator->MaxWavelength = 100.0f;
	Generator->MinAmplitude = 2.0f;
	Generator->MaxAmplitude = 8.0f;
	Generator->AmplitudeFalloff = 1.0f;
	// The configured spectrum spans 100, 50, 0 and -50; the built-in generator emits only the first two.
	TArray<FGerstnerWave> NativeMixedWaves;
	Generator->GenerateGerstnerWaves_Implementation(NativeMixedWaves);
	TestEqual(TEXT("The built-in generator itself omits invalid wavelengths"), NativeMixedWaves.Num(), 2);
	if (NativeMixedWaves.Num() != 2)
	{
		return false;
	}

	UWaterGenerationTestGerstnerGenerator* CustomGenerator = NewObject<UWaterGenerationTestGerstnerGenerator>(Waves);
	if (CustomGenerator == nullptr)
	{
		AddError(TEXT("Could not create custom Gerstner generator"));
		return false;
	}

	CustomGenerator->Waves = NativeMixedWaves;
	CustomGenerator->Waves.AddDefaulted_GetRef().WaveLength = 0.0f;
	CustomGenerator->Waves.AddDefaulted_GetRef().WaveLength = -50.0f;
	Waves->GerstnerWaveGenerator = CustomGenerator;
	Waves->RecomputeWaves(true);
	TestEqual(TEXT("Mixed data retains only valid waves"), Waves->GetGerstnerWaves().Num(), 2);
	if (Waves->GetGerstnerWaves().Num() != 2)
	{
		return false;
	}

	TestEqual(TEXT("First valid wavelength is unchanged"), Waves->GetGerstnerWaves()[0].WaveLength, 100.0f);
	TestEqual(TEXT("Second valid wavelength is unchanged"), Waves->GetGerstnerWaves()[1].WaveLength, 50.0f);
	TestEqual(TEXT("Rejected waves do not inflate displacement bounds"), Waves->GetMaxWaveHeight(), 14.5f);
	TestEqual(TEXT("Legacy height queries use only retained waves"), Waves->GetSimpleWaveHeightAtPosition(FVector::ZeroVector, 1000.0f, 0.0f), 14.5f);
	TUniquePtr<FWaterInputWavesProxy> MixedProxy(Waves->CreateRenderProxy());
	TestNotNull(TEXT("A mixed source still creates an atlas input"), MixedProxy.Get());

	const float InvalidWavelengths[] = { 0.0f, -100.0f, std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() };
	for (float InvalidWavelength : InvalidWavelengths)
	{
		Generator->MinWavelength = 0.0f;
		Generator->MaxWavelength = InvalidWavelength;
		TArray<FGerstnerWave> NativeInvalidWaves;
		Generator->GenerateGerstnerWaves_Implementation(NativeInvalidWaves);
		TestTrue(TEXT("Invalid built-in settings emit no waves"), NativeInvalidWaves.IsEmpty());
		CustomGenerator->Waves.Reset();
		CustomGenerator->Waves.AddDefaulted_GetRef().WaveLength = InvalidWavelength;
		Waves->RecomputeWaves(false);
		TestTrue(TEXT("An all-invalid source retains no waves"), Waves->GetGerstnerWaves().IsEmpty());
		TestEqual(TEXT("An all-invalid source resets displacement bounds"), Waves->GetMaxWaveHeight(), 0.0f);
		TestEqual(TEXT("An all-invalid source has zero legacy height"), Waves->GetSimpleWaveHeightAtPosition(FVector(123.0, 456.0, 0.0), 1000.0f, 1.0f), 0.0f);
		TUniquePtr<FWaterInputWavesProxy> InvalidProxy(Waves->CreateRenderProxy());
		TestNull(TEXT("An all-invalid source creates no atlas input"), InvalidProxy.Get());
	}

	const float SmallPositiveWavelength = 0.5f * UE_SMALL_NUMBER;
	Generator->MinWavelength = SmallPositiveWavelength;
	Generator->MaxWavelength = SmallPositiveWavelength;
	TArray<FGerstnerWave> NativeSmallWaves;
	Generator->GenerateGerstnerWaves_Implementation(NativeSmallWaves);
	TestEqual(TEXT("The built-in generator preserves smaller positive native values"), NativeSmallWaves.Num(), Generator->NumWaves);
	CustomGenerator->Waves = NativeSmallWaves;
	Waves->RecomputeWaves(false);
	TestEqual(TEXT("Small positive wavelengths have no arbitrary epsilon cutoff"), Waves->GetGerstnerWaves().Num(), Generator->NumWaves);
	for (const FGerstnerWave& Wave : Waves->GetGerstnerWaves())
	{
		TestEqual(TEXT("Small positive wavelengths are not clamped"), Wave.WaveLength, SmallPositiveWavelength);
		TestTrue(TEXT("Retained small waves have finite derived data"),
			!Wave.WaveVector.ContainsNaN() && FMath::IsFinite(Wave.WaveSpeed) && FMath::IsFinite(Wave.WKA) && FMath::IsFinite(Wave.Q));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterConcreteInputsTest, "Water.Generation.ConcreteInputs", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterConcreteInputsTest::RunTest(const FString& Parameters)
{
	UGerstnerWaterWaves* Waves = NewObject<UGerstnerWaterWaves>();
	Waves->RecomputeWaves(false);
	Waves->SetWeight(0.25f);
	TUniquePtr<FWaterInputWavesProxy> WaveProxy(Waves->CreateRenderProxy());
	TestNotNull(TEXT("Gerstner waves create a concrete atlas input"), WaveProxy.Get());
	if (WaveProxy == nullptr)
	{
		return false;
	}

	TestEqual(TEXT("Source weight reaches the generator"), WaveProxy->GetWeight(), 0.25f);
	TestFalse(TEXT("Waves use additive compositing"), WaveProxy->UsesBlend(GetWaterStageTypeId<FWaterStageDisplacement>()));
	const TConstArrayView<FWaterStageTypeId> Stages = WaveProxy->GetSupportedStages();
	TestTrue(TEXT("Gerstner routes only to displacement"), Stages.Num() == 1 && Stages[0] == GetWaterStageTypeId<FWaterStageDisplacement>());
	Waves->SetWeight(0.0f);
	TUniquePtr<FWaterInputWavesProxy> DisabledWave(Waves->CreateRenderProxy());
	TestFalse(TEXT("Zero source weight suppresses generation"), DisabledWave.IsValid());

	UWaterInputFlattenComponent* Flatten = NewObject<UWaterInputFlattenComponent>();
	Flatten->SetWeight(0.5f);
	TUniquePtr<FWaterInputProxy> FlattenProxy(Flatten->CreateWaterInputProxy());
	TestNotNull(TEXT("Flatten creates a concrete atlas input"), FlattenProxy.Get());
	if (FlattenProxy == nullptr)
	{
		return false;
	}

	TestEqual(TEXT("Flatten preserves authored strength"), FlattenProxy->GetWeight(), 0.5f);
	TestTrue(TEXT("Flatten blends with previously generated waves"), FlattenProxy->UsesBlend(GetWaterStageTypeId<FWaterStageDisplacement>()));
	Flatten->SetWeight(0.0f);
	TUniquePtr<FWaterInputProxy> DisabledFlatten(Flatten->CreateWaterInputProxy());
	TestFalse(TEXT("Zero flatten weight suppresses generation"), DisabledFlatten.IsValid());
	return true;
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterDirectionModeRestrictionsTest, "Water.Generation.DirectionModeRestrictions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterDirectionModeRestrictionsTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (World == nullptr)
	{
		AddError(TEXT("Could not create direction restriction test world"));
		return false;
	}

	ON_SCOPE_EXIT { World->DestroyWorld(false); FlushRenderingCommands(); };
	AWaterBodyLake* Body = World->SpawnActor<AWaterBodyLake>();
	if (Body == nullptr)
	{
		AddError(TEXT("Could not spawn a water body"));
		return false;
	}

	UWaterInputWavesComponent* Component = NewObject<UWaterInputWavesComponent>(Body);
	UGerstnerWaterWaves* Gerstner = NewObject<UGerstnerWaterWaves>(Body);
	UWaterGenerationTestWaves* OtherWaves = NewObject<UWaterGenerationTestWaves>(Body);
	OtherWaves->RestrictedDirectionModes.Add(EWaterWaveDirectionMode::Radial);
	UWaterWavesAsset* Asset = NewObject<UWaterWavesAsset>(Body);
	Asset->SetWaterWaves(Gerstner);
	UWaterWavesAssetReference* Reference = NewObject<UWaterWavesAssetReference>(Body);
	Reference->SetWaterWavesAsset(Asset);

	const auto CheckRestrictions = [this, Body, Component](const TArray<EWaterWaveDirectionMode>& ExpectedRestrictedModes)
	{
		for (UObject* Owner : { static_cast<UObject*>(Body), static_cast<UObject*>(Component) })
		{
			const FStructProperty* SettingsProperty = FindFProperty<FStructProperty>(Owner->GetClass(), TEXT("WaveDirection"));
			if (SettingsProperty == nullptr)
			{
				AddError(TEXT("Owner direction settings property is unavailable"));
				return false;
			}

			const FEnumProperty* ModeProperty = FindFProperty<FEnumProperty>(SettingsProperty->Struct, TEXT("DirectionMode"));
			if (ModeProperty == nullptr)
			{
				AddError(TEXT("Nested direction mode enum is unavailable"));
				return false;
			}

			const FName FunctionName(*ModeProperty->GetOwnerProperty()->GetMetaData(TEXT("GetRestrictedEnumValues")));
			if (FunctionName.IsNone() || Owner->FindFunction(FunctionName) == nullptr)
			{
				AddError(TEXT("Nested enum metadata must resolve to a restriction UFUNCTION on its owning object"));
				return false;
			}

			FWaterInputDirectionSettings* Settings = SettingsProperty->ContainerPtrToValuePtr<FWaterInputDirectionSettings>(Owner);
			Settings->DirectionMode = EWaterWaveDirectionMode::DirectionTexture;
			// Match the Details panel's reflected dispatch instead of calling the helper directly.
			DECLARE_DELEGATE_RetVal(TArray<FString>, FGetRestrictedModes);
			const TArray<FString> RestrictedModes = FGetRestrictedModes::CreateUFunction(Owner, FunctionName).Execute();
			TestEqual(TEXT("Source capability determines the number of disabled modes"), RestrictedModes.Num(), ExpectedRestrictedModes.Num());
			const UEnum* ModeEnum = ModeProperty->GetEnum();
			if (ModeEnum == nullptr)
			{
				AddError(TEXT("Direction mode property has no enum definition"));
				return false;
			}

			for (int32 Index = 0; Index < ModeEnum->NumEnums() - 1; ++Index)
			{
				const EWaterWaveDirectionMode Mode = static_cast<EWaterWaveDirectionMode>(ModeEnum->GetValueByIndex(Index));
				const bool bExpectedRestricted = ExpectedRestrictedModes.Contains(Mode);
				TestEqual(TEXT("Dropdown restrictions match the selected source's modes"), RestrictedModes.Contains(ModeEnum->GetNameStringByIndex(Index)), bExpectedRestricted);
			}

			TestEqual(TEXT("Querying restrictions preserves the authored mode"), Settings->DirectionMode, EWaterWaveDirectionMode::DirectionTexture);
		}

		return true;
	};

	const TArray<EWaterWaveDirectionMode> GerstnerRestrictions = { EWaterWaveDirectionMode::DirectionTexture, EWaterWaveDirectionMode::Spline, EWaterWaveDirectionMode::FlowAligned };
	const TArray<EWaterWaveDirectionMode> OtherRestrictions = { EWaterWaveDirectionMode::Radial };
	const TArray<EWaterWaveDirectionMode> NoRestrictions;
	UWaterWavesBase* Sources[] = { Gerstner, Reference, OtherWaves, nullptr };
	for (UWaterWavesBase* Source : Sources)
	{
		Body->SetWaterWaves(Source);
		Component->SetWaterWaves(Source);
		const TArray<EWaterWaveDirectionMode>& ExpectedRestrictions = Source == OtherWaves ? OtherRestrictions : Source ? GerstnerRestrictions : NoRestrictions;
		if (!CheckRestrictions(ExpectedRestrictions))
		{
			return false;
		}
	}

	Body->SetWaterWaves(Reference);
	Component->SetWaterWaves(Reference);
	Asset->SetWaterWaves(OtherWaves);
	if (!CheckRestrictions(OtherRestrictions))
	{
		return false;
	}

	Asset->SetWaterWaves(nullptr);
	return CheckRestrictions(NoRestrictions);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterOccupancyBodyTest, "Water.Generation.OccupancyBody", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterOccupancyBodyTest::RunTest(const FString& Parameters)
{
	IConsoleVariable* AtlasEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Water.Atlas.Enable"));
	if (AtlasEnabled == nullptr)
	{
		AddError(TEXT("Water atlas console variable is unavailable"));
		return false;
	}

	const bool bPreviousAtlasEnabled = AtlasEnabled->GetBool();
	ON_SCOPE_EXIT { AtlasEnabled->ReplaceCurrentPriorityAndTag(bPreviousAtlasEnabled); };
	AtlasEnabled->ReplaceCurrentPriorityAndTag(false);

	UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	if (World == nullptr)
	{
		AddError(TEXT("Editor world is unavailable"));
		return false;
	}

	FActorSpawnParameters SpawnParameters;
	SpawnParameters.ObjectFlags |= RF_Transient;
	AWaterBodyLake* Body = World->SpawnActor<AWaterBodyLake>(SpawnParameters);
	TestNotNull(TEXT("Lake exists"), Body);
	if (Body == nullptr)
	{
		return false;
	}

	ON_SCOPE_EXIT
	{
		World->DestroyActor(Body);
	};

	const FStructProperty* OccupancyProperty = FindFProperty<FStructProperty>(AWaterBody::StaticClass(), "OccupancyData");
	FFloatProperty* CellSizeProperty = FindFProperty<FFloatProperty>(AWaterBody::StaticClass(), "OccupancyWorldCellSize");
	if (OccupancyProperty == nullptr || CellSizeProperty == nullptr)
	{
		AddError(TEXT("Occupancy properties are unavailable"));
		return false;
	}

	FWaterInputOccupancy* OccupancyData = OccupancyProperty->ContainerPtrToValuePtr<FWaterInputOccupancy>(Body);
	TestNull(TEXT("Disabled atlas does not bake on registration"), OccupancyData->Texture.Get());
	FObjectSaveContextData EditorSaveData;
	Body->PreSave(FObjectPreSaveContext(EditorSaveData));
	TestNull(TEXT("Disabled atlas does not bake on save"), OccupancyData->Texture.Get());
	FPropertyChangedEvent Event(CellSizeProperty, EPropertyChangeType::ValueSet);
	Body->PostEditChangeProperty(Event);
	TestNull(TEXT("Disabled atlas does not bake on edits"), OccupancyData->Texture.Get());

	AtlasEnabled->ReplaceCurrentPriorityAndTag(true);
	Body->PreSave(FObjectPreSaveContext(EditorSaveData));
	UTexture2D* InitialTexture = OccupancyData->Texture.Get();
	TestNotNull(TEXT("Enabled atlas bakes missing occupancy on save, including with NullRHI"), InitialTexture);
	if (InitialTexture == nullptr)
	{
		return false;
	}

	TestTrue(TEXT("Baked source has a mip pyramid"), InitialTexture->GetPartial<FTextureBuildData>().Source.GetNumMips() > 1);
	TestTrue(TEXT("Baked texture belongs to the body"), InitialTexture->GetOuter() == Body);
	TestFalse(TEXT("Mask is persistent for saving and cooking"), InitialTexture->HasAnyFlags(RF_Transient));
	TestFalse(TEXT("Lake starts without actor ticking"), Body->IsActorTickEnabled());
	TStrongObjectPtr<UTexture2D> RetainedTexture(InitialTexture);
	TArray64<uint8> InitialPixels;
	TestTrue(TEXT("Initial pixels are accessible"), InitialTexture->GetPartial<FTextureBuildData>().Source.GetMipData(InitialPixels, 0));
	Body->PreEditChange(CellSizeProperty);
	CellSizeProperty->SetPropertyValue_InContainer(Body, 200.0f);
	Body->PostEditChangeProperty(Event);
	UTexture2D* UpdatedTexture = OccupancyData->Texture.Get();
	TestNotNull(TEXT("Editing cell size regenerates the bake"), UpdatedTexture);
	if (UpdatedTexture == nullptr)
	{
		return false;
	}

	TestTrue(TEXT("New bake does not mutate the texture retained by old proxies"), UpdatedTexture != InitialTexture);
	TArray64<uint8> RetainedPixels;
	TestTrue(TEXT("Old pixels remain accessible"), InitialTexture->GetPartial<FTextureBuildData>().Source.GetMipData(RetainedPixels, 0));
	TestTrue(TEXT("Old pixels remain unchanged"), InitialPixels == RetainedPixels);
	TestTrue(TEXT("Smaller cells increase mask resolution"), UpdatedTexture->GetPartial<FTextureBuildData>().Source.GetSizeX() > InitialTexture->GetPartial<FTextureBuildData>().Source.GetSizeX());

	const ITargetPlatform* TargetPlatform = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
	if (TargetPlatform == nullptr)
	{
		AddError(TEXT("Running target platform is unavailable"));
		return false;
	}

	const TSharedPtr<IConsoleVariable> PlatformAtlasEnabled = AtlasEnabled->GetPlatformValueVariable(*TargetPlatform->IniPlatformName());
	if (PlatformAtlasEnabled == nullptr)
	{
		AddError(TEXT("Target platform water atlas console variable is unavailable"));
		return false;
	}

	const bool bPreviousPlatformAtlasEnabled = PlatformAtlasEnabled->GetBool();
	ON_SCOPE_EXIT { PlatformAtlasEnabled->ReplaceCurrentPriorityAndTag(bPreviousPlatformAtlasEnabled); };
	PlatformAtlasEnabled->ReplaceCurrentPriorityAndTag(false);
	FObjectSaveContextData CookSaveData;
	CookSaveData.TargetPlatform = TargetPlatform;
	Body->CollectSaveOverrides(FObjectCollectSaveOverridesContext(CookSaveData));
	const FObjectSaveOverride* TextureOverride = CookSaveData.SaveOverrides.Find(UpdatedTexture);
	TestTrue(TEXT("Disabled target excludes the texture export even when editor atlas is enabled"), TextureOverride && TextureOverride->bForceTransient);
	const FObjectSaveOverride* BodyOverride = CookSaveData.SaveOverrides.Find(Body);
	TestTrue(TEXT("Disabled target excludes the bake data and texture reference"), BodyOverride && BodyOverride->PropOverrides.ContainsByPredicate(
		[OccupancyProperty](const FPropertySaveOverride& Override) { return Override.bMarkTransient && Override.PropertyPath.GetTyped(FProperty::StaticClass()) == OccupancyProperty; }));
	TestTrue(TEXT("Cook stripping preserves the editor bake"), OccupancyData->Texture.Get() == UpdatedTexture);
	TestFalse(TEXT("Cook stripping does not mutate texture flags"), UpdatedTexture->HasAnyFlags(RF_Transient));

	AtlasEnabled->ReplaceCurrentPriorityAndTag(false);
	Body->CollectSaveOverrides(FObjectCollectSaveOverridesContext(EditorSaveData));
	TestFalse(TEXT("Editor saves retain the bake even with atlas disabled"), EditorSaveData.SaveOverrides.Contains(Body));
	TestFalse(TEXT("Editor saves retain the texture export"), EditorSaveData.SaveOverrides.Contains(UpdatedTexture));

	CellSizeProperty->SetPropertyValue_InContainer(Body, 100.0f);
	Body->PostEditChangeProperty(Event);
	Body->PreSave(FObjectPreSaveContext(CookSaveData));
	TestTrue(TEXT("Disabled cook does not regenerate a dirty bake"), OccupancyData->Texture.Get() == UpdatedTexture);
	TestTrue(TEXT("The retained bake is invalid after editing with the atlas disabled"), OccupancyData->bNeedsRebuild);

	TArray<uint8> SerializedBody;
	FObjectWriter Writer(SerializedBody);
	Writer.SetIsPersistent(true);
	Body->Serialize(Writer);
	TestFalse(TEXT("Saving the body succeeds"), Writer.IsError());

	OccupancyData->bNeedsRebuild = false;
	FObjectReader Reader(SerializedBody);
	Reader.SetIsPersistent(true);
	Body->Serialize(Reader);
	TestFalse(TEXT("Loading the body succeeds"), Reader.IsError());
	TestTrue(TEXT("Loading restores the invalid state of the saved bake"), OccupancyData->bNeedsRebuild);
	TestTrue(TEXT("Loading retains the stale texture alongside its invalid state"), OccupancyData->Texture.Get() == UpdatedTexture);

	// Ordinary editor duplication invalidates geometry again, which would hide a missing copied dirty flag.
	AWaterBodyLake* DuplicateBody = Cast<AWaterBodyLake>(StaticDuplicateObject(Body, Body->GetOuter(), NAME_None, RF_AllFlags, nullptr, EDuplicateMode::PIE));
	TestNotNull(TEXT("Duplicated lake exists"), DuplicateBody);
	if (DuplicateBody == nullptr)
	{
		return false;
	}

	ON_SCOPE_EXIT { DuplicateBody->MarkAsGarbage(); };
	const FWaterInputOccupancy* DuplicateOccupancyData = OccupancyProperty->ContainerPtrToValuePtr<FWaterInputOccupancy>(DuplicateBody);
	TestNotNull(TEXT("Duplication retains the baked texture"), DuplicateOccupancyData->Texture.Get());
	TestTrue(TEXT("Duplication retains the invalid state of the bake"), DuplicateOccupancyData->bNeedsRebuild);

	PlatformAtlasEnabled->ReplaceCurrentPriorityAndTag(true);
	CookSaveData.SaveOverrides.Reset();
	Body->PreSave(FObjectPreSaveContext(CookSaveData));
	Body->CollectSaveOverrides(FObjectCollectSaveOverridesContext(CookSaveData));
	TestTrue(TEXT("Enabled target regenerates a dirty bake even when editor atlas is disabled"), OccupancyData->Texture.Get() != UpdatedTexture);
	TestFalse(TEXT("Enabled target keeps the texture reference"), CookSaveData.SaveOverrides.Contains(Body));
	TestFalse(TEXT("Enabled target keeps the texture export"), CookSaveData.SaveOverrides.Contains(OccupancyData->Texture.Get()));

	UWaterInputsSubsystem* Inputs = World->GetSubsystem<UWaterInputsSubsystem>();
	TestNotNull(TEXT("Water inputs subsystem exists"), Inputs);
	if (Inputs == nullptr)
	{
		return false;
	}

	UGerstnerWaterWaves* Waves = NewObject<UGerstnerWaterWaves>(Body);
	Waves->RecomputeWaves(false);
	Body->SetWaterWaves(Waves);
	TestTrue(TEXT("Assigning waves registers the body as an input"), Inputs->GetInputs().Contains(Body));
	TUniquePtr<FWaterInputProxy> WaveProxy(Body->CreateWaterInputProxy());
	TestNotNull(TEXT("Body creates a wave proxy"), WaveProxy.Get());
	if (WaveProxy == nullptr)
	{
		return false;
	}

	Body->SetWaterWaves(nullptr);
	TestFalse(TEXT("Removing waves unregisters the body input"), Inputs->GetInputs().Contains(Body));
	TUniquePtr<FWaterInputProxy> EmptyProxy(Body->CreateWaterInputProxy());
	TestFalse(TEXT("An empty wave source produces no proxy"), EmptyProxy.IsValid());

	// Simulate a subclass that uses actor ticking, with occupancy debugging disabled.
	Body->PrimaryActorTick.bCanEverTick = true;
	Body->SetActorTickEnabled(true);
	Body->ReregisterAllComponents();
	TestTrue(TEXT("Registration preserves actor ticking with the atlas disabled"), Body->IsActorTickEnabled());
	Body->PostEditChangeProperty(Event);
	TestTrue(TEXT("Occupancy edits preserve actor ticking with the atlas disabled"), Body->IsActorTickEnabled());

	FIntProperty* DebugMipProperty = FindFProperty<FIntProperty>(AWaterBody::StaticClass(), "OccupancyDebugMip");
	if (DebugMipProperty == nullptr)
	{
		AddError(TEXT("Occupancy debug mip property is unavailable"));
		return false;
	}

	AtlasEnabled->ReplaceCurrentPriorityAndTag(true);
	Body->SetActorTickEnabled(false);
	DebugMipProperty->SetPropertyValue_InContainer(Body, 0);
	FPropertyChangedEvent DebugEvent(DebugMipProperty, EPropertyChangeType::ValueSet);
	Body->PostEditChangeProperty(DebugEvent);
	TestFalse(TEXT("Occupancy visualization does not enable actor ticking"), Body->IsActorTickEnabled());
	TestFalse(TEXT("Occupancy visualization does not enable viewport actor ticking"), Body->ShouldTickIfViewportsOnly());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterOceanOccupancyTest, "Water.Generation.OceanOccupancy", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterOceanOccupancyTest::RunTest(const FString& Parameters)
{
	IConsoleVariable* AtlasEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Water.Atlas.Enable"));
	if (AtlasEnabled == nullptr || GEngine == nullptr)
	{
		AddError(TEXT("Ocean occupancy requires the atlas cvar and engine"));
		return false;
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (World == nullptr)
	{
		AddError(TEXT("Could not create an isolated ocean occupancy test world"));
		return false;
	}

	GEngine->CreateNewWorldContext(EWorldType::Editor).SetCurrentWorld(World);
	ON_SCOPE_EXIT { GEngine->DestroyWorldContext(World); World->DestroyWorld(false); FlushRenderingCommands(); };

	const bool bPreviousAtlasEnabled = AtlasEnabled->GetBool();
	ON_SCOPE_EXIT { AtlasEnabled->ReplaceCurrentPriorityAndTag(bPreviousAtlasEnabled); };
	AtlasEnabled->ReplaceCurrentPriorityAndTag(true);

	FActorSpawnParameters SpawnParameters;
	SpawnParameters.ObjectFlags |= RF_Transient;
	AWaterZone* Zone = World->SpawnActor<AWaterZone>(SpawnParameters);
	if (Zone == nullptr)
	{
		AddError(TEXT("Could not spawn an ocean zone"));
		return false;
	}

	ON_SCOPE_EXIT { World->DestroyActor(Zone); };
	Zone->SetZoneExtent(FVector2D(120000.0));
	AWaterBodyOcean* Ocean = World->SpawnActor<AWaterBodyOcean>(SpawnParameters);
	if (Ocean == nullptr)
	{
		AddError(TEXT("Could not spawn an ocean"));
		return false;
	}

	ON_SCOPE_EXIT { World->DestroyActor(Ocean); };
	UWaterBodyComponent* BodyComponent = Ocean->GetWaterBodyComponent();
	UWaterBodyOceanComponent* OceanComponent = Cast<UWaterBodyOceanComponent>(BodyComponent);
	const FStructProperty* OccupancyProperty = FindFProperty<FStructProperty>(AWaterBody::StaticClass(), "OccupancyData");
	FBoolProperty* CenterProperty = FindFProperty<FBoolProperty>(UWaterBodyOceanComponent::StaticClass(), "bCenterOnWaterZone");
	const FStructProperty* SavedLocationProperty = FindFProperty<FStructProperty>(UWaterBodyOceanComponent::StaticClass(), "SavedZoneLocation");
	if (BodyComponent == nullptr || OceanComponent == nullptr || OccupancyProperty == nullptr
		|| CenterProperty == nullptr || SavedLocationProperty == nullptr)
	{
		AddError(TEXT("Ocean component or occupancy properties are unavailable"));
		return false;
	}

	TestEqual(TEXT("The new ocean belongs to the test zone"), OceanComponent->GetWaterZone(), Zone);
	TestEqual(TEXT("Creation fills the zone before the final occupancy bake"), BodyComponent->CalcBounds(FTransform::Identity).BoxExtent.X, 60000.0);

	const FWaterInputOccupancy* OccupancyData = OccupancyProperty->ContainerPtrToValuePtr<FWaterInputOccupancy>(Ocean);
	const auto CheckOuterCorners = [this, BodyComponent, OccupancyData](const TCHAR* Context)
	{
		UTexture2D* Texture = OccupancyData->Texture.Get();
		if (Texture == nullptr)
		{
			AddError(FString::Printf(TEXT("%s: occupancy texture is missing"), Context));
			return;
		}

		FTextureSource& Source = Texture->GetPartial<FTextureBuildData>().Source;
		TArray64<uint8> Pixels;
		if (!Source.GetMipData(Pixels, 0))
		{
			AddError(FString::Printf(TEXT("%s: occupancy pixels are unavailable"), Context));
			return;
		}

		const FVector2D Origin = OccupancyData->Origin;
		const double CellSize = OccupancyData->LocalCellSize;
		const FBox Bounds = BodyComponent->CalcBounds(FTransform::Identity).GetBox();
		const FVector2D Corners[] = { FVector2D(Bounds.Min) + FVector2D(2000.0), FVector2D(Bounds.Max) - FVector2D(2000.0) };
		for (const FVector2D& Corner : Corners)
		{
			const FVector2D Cell = (Corner - Origin) / CellSize;
			const int32 X = FMath::FloorToInt(Cell.X);
			const int32 Y = FMath::FloorToInt(Cell.Y);
			const int64 Index = int64(Y) * Source.GetSizeX() + X;
			const bool bOccupied = X >= 0 && X < Source.GetSizeX() && Y >= 0 && Y < Source.GetSizeY()
				&& Pixels.IsValidIndex(Index) && Pixels[Index] != 0;
			TestTrue(FString::Printf(TEXT("%s: the final ocean footprint remains occupied at (%g, %g)"), Context, Corner.X, Corner.Y), bOccupied);
		}
	};

	CheckOuterCorners(TEXT("Creation"));
	OceanComponent->SetOceanExtent(FVector2D(200000.0));
	CheckOuterCorners(TEXT("Extent setter"));
	Zone->SetZoneExtent(FVector2D(280000.0));
	OceanComponent->FillWaterZoneWithOcean(false);
	CheckOuterCorners(TEXT("Fill zone"));

	// Exercise the saved zone offset even in a headless editor, where render-data callbacks are skipped.
	Zone->SetActorLocation(FVector(20000.0, 20000.0, 0.0));
	*SavedLocationProperty->ContainerPtrToValuePtr<FVector2D>(OceanComponent) = FVector2D(20000.0);
	OceanComponent->SetOceanExtent(FVector2D(80000.0));
	CheckOuterCorners(TEXT("Offset zone"));
	CenterProperty->SetPropertyValue_InContainer(OceanComponent, false);
	FPropertyChangedEvent CenterEvent(CenterProperty, EPropertyChangeType::ValueSet);
	OceanComponent->PostEditChangeProperty(CenterEvent);
	CheckOuterCorners(TEXT("Actor centring"));
	CenterProperty->SetPropertyValue_InContainer(OceanComponent, true);
	OceanComponent->PostEditChangeProperty(CenterEvent);
	CheckOuterCorners(TEXT("Zone centring"));
	return true;
}
#endif // WITH_EDITOR

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterInputZoneSelectionTest, "Water.Generation.InputZoneSelection", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterInputZoneSelectionTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (World == nullptr)
	{
		AddError(TEXT("Could not create test world"));
		return false;
	}

	ON_SCOPE_EXIT { World->DestroyWorld(false); FlushRenderingCommands(); };
	UWaterInputsSubsystem* Inputs = World->GetSubsystem<UWaterInputsSubsystem>();
	AWaterZone* First = World->SpawnActor<AWaterZone>();
	AWaterZone* Second = World->SpawnActor<AWaterZone>();
	AActor* Actor = World->SpawnActor<AActor>();
	FIntProperty* PriorityProperty = FindFProperty<FIntProperty>(AWaterZone::StaticClass(), "OverlapPriority");
	if (Inputs == nullptr || First == nullptr || Second == nullptr || Actor == nullptr || PriorityProperty == nullptr)
	{
		AddError(TEXT("Test requires the input subsystem, two zones, an actor and zone priority property"));
		return false;
	}

	First->SetZoneExtent(FVector2D(2000.0));
	Second->SetZoneExtent(FVector2D(2000.0));
	Second->SetActorLocation(FVector(1500.0, 0.0, 0.0));
	PriorityProperty->SetPropertyValue_InContainer(Second, 10);
	UWaterInputFlattenComponent* Input = NewObject<UWaterInputFlattenComponent>(Actor);
	Actor->SetRootComponent(Input);
	Input->RegisterComponent();
	Inputs->Tick(0.0f);
	TestEqual(TEXT("The whole footprint overlaps the priority zone even though the input centre does not"), Input->GetWaterZone(), Second);
	TestEqual(TEXT("Publication uses the assigned zone"), Inputs->ResolveInputZoneIndex(Input), Second->GetWaterZoneIndex());
	Inputs->UpdateRenderState(true);
	TestEqual(TEXT("The assigned input is published"), Inputs->PublishedInputIds.Num(), 1);

	Second->SetActorLocation(FVector(10000.0, 0.0, 0.0));
	Inputs->Tick(0.0f);
	TestEqual(TEXT("Moving a zone explicitly refreshes ownership"), Input->GetWaterZone(), First);
	Input->SetWorldLocation(FVector(10000.0, 0.0, 0.0));
	TestEqual(TEXT("Moving an input explicitly refreshes ownership"), Input->GetWaterZone(), Second);
	Inputs->UpdateRenderState(true);

	const int32 OldZoneIndex = Second->GetWaterZoneIndex();
	Second->SetActorLocation(FVector(10001.0, 0.0, 0.0));
	Second->UnregisterAllComponents();
	Inputs->Tick(0.0f);
	Inputs->UpdateRenderState(true);
	TestEqual(TEXT("A temporarily unregistered zone remains assigned"), Input->GetWaterZone(), Second);
	TestEqual(TEXT("An unavailable zone withdraws its input"), Inputs->PublishedInputIds.Num(), 0);
	AWaterZone* Replacement = World->SpawnActor<AWaterZone>();
	if (Replacement == nullptr)
	{
		AddError(TEXT("Could not spawn replacement zone"));
		return false;
	}

	Replacement->SetActorLocation(FVector(10000.0, 0.0, 0.0));
	Replacement->SetZoneExtent(FVector2D(2000.0));
	Inputs->Tick(0.0f);
	Inputs->UpdateRenderState(true);
	TestEqual(TEXT("Another actor can reuse the freed zone index"), Replacement->GetWaterZoneIndex(), OldZoneIndex);
	TestEqual(TEXT("Index reuse cannot steal an unavailable assignment"), Inputs->ResolveInputZoneIndex(Input), INDEX_NONE);
	TestEqual(TEXT("The replacement does not republish the input"), Inputs->PublishedInputIds.Num(), 0);
	Second->RegisterAllComponents();
	Inputs->Tick(0.0f);
	Inputs->UpdateRenderState(true);
	TestEqual(TEXT("Returning ownership uses the zone's current index"), Inputs->ResolveInputZoneIndex(Input), Second->GetWaterZoneIndex());
	TestEqual(TEXT("The returning zone republishes the input"), Inputs->PublishedInputIds.Num(), 1);

	Second->SetActorLocation(FVector(1500.0, 0.0, 0.0));
	Input->SetWorldLocation(FVector::ZeroVector);
	PriorityProperty->SetPropertyValue_InContainer(First, 20);
	FPropertyChangedEvent PriorityEvent(PriorityProperty, EPropertyChangeType::ValueSet);
	static_cast<UObject*>(First)->PostEditChangeProperty(PriorityEvent);
	Inputs->Tick(0.0f);
	TestEqual(TEXT("Editing zone overlap priority refreshes ownership"), Input->GetWaterZone(), First);
	PriorityProperty->SetPropertyValue_InContainer(First, 0);
	static_cast<UObject*>(First)->PostEditUndo();
	Inputs->Tick(0.0f);
	TestEqual(TEXT("Undo refreshes zone ownership"), Input->GetWaterZone(), Second);

	AWaterBodyLake* Body = World->SpawnActor<AWaterBodyLake>();
	if (Body == nullptr || Body->GetWaterBodyComponent() == nullptr)
	{
		AddError(TEXT("Could not create water body for ownership test"));
		return false;
	}

	Body->GetWaterBodyComponent()->SetWaterZoneOverride(First);
	UWaterGenerationTestWavesComponent* BodyInput = NewObject<UWaterGenerationTestWavesComponent>(Body);
	BodyInput->SetTestActive(false);
	BodyInput->SetupAttachment(Body->GetRootComponent());
	BodyInput->RegisterComponent();
	Inputs->Tick(0.0f);
	TestEqual(TEXT("An inactive component has its own geometric assignment even on a water body"), BodyInput->GetWaterZone(), Second);
	TestEqual(TEXT("The body input forwards existing body ownership"), Body->GetWaterZone(), First);
	BodyInput->SetTestWeight(0.0f);
	BodyInput->SetWorldLocation(FVector(-1500.0, 0.0, 0.0));
	TestEqual(TEXT("Inactive zero-weight input movement still updates ownership"), BodyInput->GetWaterZone(), First);
	Input->SetWorldLocation(FVector(100000.0, 0.0, 0.0));
	TestNull(TEXT("Inputs outside all zones do not select the nearest"), Input->GetWaterZone());

	AActor* BoundsActor = World->SpawnActor<AActor>();
	if (BoundsActor == nullptr)
	{
		AddError(TEXT("Could not spawn actor-bounds input owner"));
		return false;
	}

	UWaterInputFlattenComponent* BoundsInput = NewObject<UWaterInputFlattenComponent>(BoundsActor);
	BoundsActor->SetRootComponent(BoundsInput);
	BoundsInput->SetBoundsMode(EWaterInputBoundsMode::FromActorBounds);
	BoundsInput->RegisterComponent();
	UBoxComponent* Box = NewObject<UBoxComponent>(BoundsActor);
	Box->SetupAttachment(BoundsInput);
	Box->SetBoxExtent(FVector(100.0));
	Box->SetRelativeLocation(FVector(1500.0, 0.0, 0.0));
	Box->RegisterComponent();
	Inputs->Tick(0.0f);
	TestEqual(TEXT("Initial actor-bounds assignment waits for later primitive registration"), BoundsInput->GetWaterZone(), Second);
	Box->SetRelativeLocation(FVector(-500.0, 0.0, 0.0));
	TestEqual(TEXT("Moving sibling bounds refreshes ownership"), BoundsInput->GetWaterZone(), First);
	Box->SetBoxExtent(FVector(2000.0));
	BoundsInput->UpdateWaterZone();
	TestEqual(TEXT("Runtime sibling geometry setters can explicitly refresh ownership"), BoundsInput->GetWaterZone(), Second);

	USplineComponent* BoundsSpline = NewObject<USplineComponent>(BoundsActor);
	BoundsSpline->SetupAttachment(BoundsInput);
	BoundsSpline->RegisterComponent();
	BoundsSpline->SetLocationAtSplinePoint(0, FVector(1200.0, 0.0, 0.0), ESplineCoordinateSpace::Local, false);
	BoundsSpline->SetLocationAtSplinePoint(1, FVector(1600.0, 0.0, 0.0), ESplineCoordinateSpace::Local, true);
	BoundsInput->UnregisterComponent();
	BoundsInput->SetBoundsMode(EWaterInputBoundsMode::RibbonFromSplineComponent);
	BoundsInput->RegisterComponent();
	BoundsInput->UpdateWaterZone();
	TestEqual(TEXT("Changing bounds mode uses the spline footprint"), BoundsInput->GetWaterZone(), Second);
	BoundsSpline->SetLocationAtSplinePoint(0, FVector(-900.0, 0.0, 0.0), ESplineCoordinateSpace::Local, false);
	BoundsSpline->SetLocationAtSplinePoint(1, FVector(-600.0, 0.0, 0.0), ESplineCoordinateSpace::Local, true);
	TestEqual(TEXT("Runtime spline edits refresh ownership"), BoundsInput->GetWaterZone(), First);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterInputZoneDeletionTest, "Water.Generation.InputZoneDeletion", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterInputZoneDeletionTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (World == nullptr || GEngine == nullptr)
	{
		AddError(TEXT("Could not create editor test world"));
		return false;
	}

	GEngine->CreateNewWorldContext(EWorldType::Editor).SetCurrentWorld(World);
	ON_SCOPE_EXIT { GEngine->DestroyWorldContext(World); World->DestroyWorld(false); FlushRenderingCommands(); };
	UWaterInputsSubsystem* Inputs = World->GetSubsystem<UWaterInputsSubsystem>();
	AActor* Actor = World->SpawnActor<AActor>();
	AWaterZone* First = World->SpawnActor<AWaterZone>();
	AWaterZone* Second = World->SpawnActor<AWaterZone>();
	FIntProperty* PriorityProperty = FindFProperty<FIntProperty>(AWaterZone::StaticClass(), "OverlapPriority");
	FSoftObjectProperty* ZoneProperty = FindFProperty<FSoftObjectProperty>(UWaterInputComponent::StaticClass(), "OwningWaterZone");
	if (Inputs == nullptr || Actor == nullptr || First == nullptr || Second == nullptr || PriorityProperty == nullptr || ZoneProperty == nullptr)
	{
		AddError(TEXT("Could not create deletion test fixtures"));
		return false;
	}

	First->SetZoneExtent(FVector2D(2000.0));
	Second->SetZoneExtent(FVector2D(2000.0));
	PriorityProperty->SetPropertyValue_InContainer(First, 10);
	UWaterInputFlattenComponent* Input = NewObject<UWaterInputFlattenComponent>(Actor);
	Actor->SetRootComponent(Input);
	Input->RegisterComponent();
	Inputs->Tick(0.0f);
	TestEqual(TEXT("Input starts assigned to the highest priority zone"), Input->GetWaterZone(), First);
	UWaterInputFlattenComponent* UnavailableInput = NewObject<UWaterInputFlattenComponent>(Actor);
	const FSoftObjectPtr SavedZone(FSoftObjectPath(TEXT("/Game/Unavailable.Unavailable:PersistentLevel.WaterZone")));
	ZoneProperty->SetPropertyValue_InContainer(UnavailableInput, SavedZone);
	UnavailableInput->RegisterComponent();
	First->Destroy();
	FObjectSaveContextData EditorSaveData;
	Input->PreSave(FObjectPreSaveContext(EditorSaveData));
	TestEqual(TEXT("Authored deletion reassigns the affected input even if saved before the next tick"), Input->GetWaterZone(), Second);
	Inputs->Tick(0.0f);
	TestEqual(TEXT("Deleting another zone preserves unrelated unavailable ownership"),
		ZoneProperty->GetPropertyValue_InContainer(UnavailableInput).ToSoftObjectPath().ToString(), SavedZone.ToSoftObjectPath().ToString());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterInputZonePersistenceTest, "Water.Generation.InputZonePersistence", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterInputZonePersistenceTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (World == nullptr)
	{
		AddError(TEXT("Could not create test world"));
		return false;
	}

	ON_SCOPE_EXIT { World->DestroyWorld(false); FlushRenderingCommands(); };
	AActor* Actor = World->SpawnActor<AActor>();
	AWaterZone* Zone = World->SpawnActor<AWaterZone>();
	UWaterInputsSubsystem* Inputs = World->GetSubsystem<UWaterInputsSubsystem>();
	FSoftObjectProperty* ZoneProperty = FindFProperty<FSoftObjectProperty>(UWaterInputComponent::StaticClass(), "OwningWaterZone");
	if (Actor == nullptr || Zone == nullptr || Inputs == nullptr || ZoneProperty == nullptr)
	{
		AddError(TEXT("Persistence test requires an actor, zone, subsystem and serialized ownership property"));
		return false;
	}

	Zone->SetZoneExtent(FVector2D(10000.0));
	TestTrue(TEXT("Copy/paste does not export cross-world zone ownership"), ZoneProperty->HasAnyPropertyFlags(CPF_TextExportTransient));
	UWaterInputFlattenComponent* Input = NewObject<UWaterInputFlattenComponent>(Actor);
	Actor->SetRootComponent(Input);
	const FSoftObjectPtr SavedZone(FSoftObjectPath(TEXT("/Game/UnloadedWaterZone.UnloadedWaterZone:PersistentLevel.WaterZone")));
	ZoneProperty->SetPropertyValue_InContainer(Input, SavedZone);
	Input->SetFlags(RF_WasLoaded);
	Input->RegisterComponent();
	Input->UnregisterComponent();
	Input->RegisterComponent();
	Inputs->Tick(0.0f);
	TestEqual(TEXT("An unresolved saved assignment survives registration and transform setup"), ZoneProperty->GetPropertyValue_InContainer(Input).ToSoftObjectPath().ToString(), SavedZone.ToSoftObjectPath().ToString());
	TestNull(TEXT("Unavailable saved ownership does not fall back to the overlapping zone"), Input->GetWaterZone());
	FFloatProperty* WeightProperty = FindFProperty<FFloatProperty>(UWaterInputComponent::StaticClass(), "Weight");
	if (WeightProperty == nullptr)
	{
		AddError(TEXT("Input weight property is unavailable"));
		return false;
	}

	WeightProperty->SetPropertyValue_InContainer(Input, 0.5f);
	FPropertyChangedEvent WeightEvent(WeightProperty, EPropertyChangeType::ValueSet);
	Input->PostEditChangeProperty(WeightEvent);
	Inputs->Tick(0.0f);
	TestEqual(TEXT("A weight edit preserves unavailable saved ownership"),
		ZoneProperty->GetPropertyValue_InContainer(Input).ToSoftObjectPath().ToString(), SavedZone.ToSoftObjectPath().ToString());

	TArray<uint8> SavedData;
	FObjectWriter Writer(SavedData);
	Writer.SetIsPersistent(true);
	Input->Serialize(Writer);
	UWaterInputFlattenComponent* Restored = NewObject<UWaterInputFlattenComponent>(Actor);
	FObjectReader Reader(SavedData);
	Reader.SetIsPersistent(true);
	Restored->Serialize(Reader);
	TestEqual(TEXT("Persistent serialization retains unresolved ownership"), ZoneProperty->GetPropertyValue_InContainer(Restored).ToSoftObjectPath().ToString(), SavedZone.ToSoftObjectPath().ToString());
	UWaterInputFlattenComponent* Duplicate = DuplicateObject<UWaterInputFlattenComponent>(Input, Actor);
	if (Duplicate == nullptr)
	{
		AddError(TEXT("Could not duplicate input"));
		return false;
	}

	TestEqual(TEXT("Duplication retains unresolved ownership"), ZoneProperty->GetPropertyValue_InContainer(Duplicate).ToSoftObjectPath().ToString(), SavedZone.ToSoftObjectPath().ToString());
	Input->SetWorldLocation(FVector(50.0, 0.0, 0.0));
	TestEqual(TEXT("A deliberate move can replace saved ownership"), Input->GetWaterZone(), Zone);
	UWaterInputFlattenComponent* FreshInput = NewObject<UWaterInputFlattenComponent>(Actor);
	FreshInput->RegisterComponent();
	FObjectSaveContextData EditorSaveData;
	FreshInput->PreSave(FObjectPreSaveContext(EditorSaveData));
	TestEqual(TEXT("Saving a new input before its first tick still assigns ownership"), FreshInput->GetWaterZone(), Zone);
	const int32 ZoneIndex = Zone->GetWaterZoneIndex();
	Input->ApplyWorldOffset(FVector(100000.0, 0.0, 0.0), true);
	TestEqual(TEXT("Rebasing the input before its zone preserves ownership"), Input->GetWaterZone(), Zone);
	Zone->ApplyWorldOffset(FVector(100000.0, 0.0, 0.0), true);
	Inputs->Tick(0.0f);
	TestEqual(TEXT("A world shift preserves the published zone identity"), Inputs->ResolveInputZoneIndex(Input), ZoneIndex);
	return true;
}
#endif // WITH_EDITOR

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterBodyWaveBoundsTest, "Water.Generation.BodyWaveBounds", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterBodyWaveBoundsTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (World == nullptr)
	{
		AddError(TEXT("Could not create test world"));
		return false;
	}

	ON_SCOPE_EXIT { World->DestroyWorld(false); FlushRenderingCommands(); };
	AWaterBodyRiver* River = World->SpawnActor<AWaterBodyRiver>();
	if (River == nullptr)
	{
		AddError(TEXT("Could not spawn river"));
		return false;
	}

	UWaterSplineComponent* Spline = River->GetWaterSpline();
	UWaterBodyComponent* Component = River->GetWaterBodyComponent();
	if (Spline == nullptr || Component == nullptr)
	{
		AddError(TEXT("River requires a spline and body component"));
		return false;
	}

	UWaterSplineMetadata* Metadata = Component->GetWaterSplineMetadata();
	if (Metadata == nullptr)
	{
		AddError(TEXT("River requires depth metadata"));
		return false;
	}

	Spline->SetSplinePoints({ FVector(0.0, 0.0, 1000.0), FVector(5000.0, 0.0, 1000.0) }, ESplineCoordinateSpace::Local, true);
	UGerstnerWaterWaves* Waves = NewObject<UGerstnerWaterWaves>(River);
	Waves->RecomputeWaves(false);
	River->SetWaterWaves(Waves);
	// Atlas bounds use the actual wave source even when the legacy component reports only its authored offset.
	Component->MaxWaveHeightOffset = 75.0f;
	const double WaveMargin = double(Waves->GetMaxWaveHeight()) + Component->MaxWaveHeightOffset;
	const double BoundedWaveMargin = Waves->GetMaxWaveHeight();
	TestTrue(TEXT("Both bounds paths exercise nonzero displacement margins"), WaveMargin > 0.0 && BoundedWaveMargin > 0.0);
	UWaterGenerationTestWavesComponent* BoundedInput = NewObject<UWaterGenerationTestWavesComponent>(River);
	BoundedInput->SetTestWaves(Waves);
	for (float Depth : { 100.0f, 10000.0f })
	{
		Metadata->Depth.Reset();
		Metadata->Depth.AddPoint(0.0f, Depth);
		Metadata->Depth.AddPoint(1.0f, Depth);
		const FFloatInterval FlatSurfaceZ = Component->GetSurfaceZRange();
		TestEqual(TEXT("Channel depth does not lower the flat river surface"), FlatSurfaceZ.Min, 1000.0f);
		TestEqual(TEXT("Channel depth does not raise the flat river surface"), FlatSurfaceZ.Max, 1000.0f);
		TestTrue(TEXT("General water spline bounds still include channel depth"), Spline->CalcBounds(Spline->GetComponentTransform()).GetBox().Min.Z <= -Depth);
		TUniquePtr<FWaterInputProxy> FlatProxy(River->CreateWaterInputProxy());
		if (FlatProxy == nullptr)
		{
			AddError(TEXT("Flat river did not create a wave input"));
			return false;
		}

		TestEqual(TEXT("Flat river input minimum includes source waves and the authored offset"), FlatProxy->GetBoundsAABB().Min.Z, 1000.0 - WaveMargin);
		TestEqual(TEXT("Flat river input maximum includes source waves and the authored offset"), FlatProxy->GetBoundsAABB().Max.Z, 1000.0 + WaveMargin);
		const FBox BoundedBounds(BoundedInput->GetWaterInputBounds());
		TestTrue(TEXT("Bounded inputs use the same depth-free surface minimum"), FMath::IsNearlyEqual(BoundedBounds.Min.Z, 1000.0 - BoundedWaveMargin, 0.01));
		TestTrue(TEXT("Bounded inputs use the same depth-free surface maximum"), FMath::IsNearlyEqual(BoundedBounds.Max.Z, 1000.0 + BoundedWaveMargin, 0.01));
	}

	Spline->SetLocationAtSplinePoint(0, FVector(0.0, 0.0, 1000.0), ESplineCoordinateSpace::Local, false);
	Spline->SetLocationAtSplinePoint(1, FVector(5000.0, 0.0, 2000.0), ESplineCoordinateSpace::Local, false);
	Spline->SetTangentsAtSplinePoint(0, FVector(5000.0, 0.0, 12000.0), FVector(5000.0, 0.0, 12000.0), ESplineCoordinateSpace::Local, false);
	Spline->SetTangentsAtSplinePoint(1, FVector(5000.0, 0.0, -12000.0), FVector(5000.0, 0.0, -12000.0), ESplineCoordinateSpace::Local, true);
	TUniquePtr<FWaterInputProxy> Proxy(River->CreateWaterInputProxy());
	if (Proxy == nullptr)
	{
		AddError(TEXT("River did not create a wave input"));
		return false;
	}

	const FFloatInterval SurfaceZ = Component->GetSurfaceZRange();
	TestTrue(TEXT("The curved river rises above both spline endpoints"), Spline->GetLocationAtSplineInputKey(0.5f, ESplineCoordinateSpace::World).Z > 2000.0);
	for (int32 Sample = 0; Sample <= 32; ++Sample)
	{
		const double SampleZ = Spline->GetLocationAtSplineInputKey(Sample / 32.0f, ESplineCoordinateSpace::World).Z;
		TestTrue(TEXT("Surface bounds enclose the sloping curve including its interior extrema"), SampleZ >= SurfaceZ.Min - 0.01 && SampleZ <= SurfaceZ.Max + 0.01);
	}

	const FBox CurvedBoundedBounds(BoundedInput->GetWaterInputBounds());
	TestTrue(TEXT("Bounded inputs enclose the curve's surface minimum and waves"), FMath::IsNearlyEqual(CurvedBoundedBounds.Min.Z, SurfaceZ.Min - BoundedWaveMargin, 0.01));
	TestTrue(TEXT("Bounded inputs enclose the curve's surface maximum and waves"), FMath::IsNearlyEqual(CurvedBoundedBounds.Max.Z, SurfaceZ.Max + BoundedWaveMargin, 0.01));
	TestTrue(TEXT("The input encloses the lowest river surface and waves"), Proxy->GetBoundsAABB().Min.Z <= SurfaceZ.Min - WaveMargin);
	TestTrue(TEXT("The input encloses the highest river surface and waves"), Proxy->GetBoundsAABB().Max.Z >= SurfaceZ.Max + WaveMargin);

	AWaterBodyCustom* CustomBody = World->SpawnActor<AWaterBodyCustom>();
	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (CustomBody == nullptr || Mesh == nullptr)
	{
		AddError(TEXT("Custom surface bounds require a water body and the engine cube mesh"));
		return false;
	}

	UWaterBodyCustomComponent* CustomComponent = Cast<UWaterBodyCustomComponent>(CustomBody->GetWaterBodyComponent());
	UWaterSplineComponent* CustomSpline = CustomBody->GetWaterSpline();
	if (CustomComponent == nullptr || CustomSpline == nullptr)
	{
		AddError(TEXT("Custom water body requires a custom component and spline"));
		return false;
	}

	CustomBody->SetActorTransform(FTransform(FRotator(15.0, 40.0, 10.0), FVector(1000.0, 2000.0, 3000.0), FVector(2.0, 3.0, 4.0)));
	CustomSpline->SetLocationAtSplinePoint(0, FVector(0.0, 0.0, -5000.0), ESplineCoordinateSpace::Local, true);
	CustomComponent->SetWaterMeshOverride(Mesh);
	UGerstnerWaterWaves* CustomWaves = NewObject<UGerstnerWaterWaves>(CustomBody);
	CustomWaves->RecomputeWaves(false);
	CustomBody->SetWaterWaves(CustomWaves);
	const TArray<UPrimitiveComponent*> RenderableComponents = CustomComponent->GetStandardRenderableComponents();
	UStaticMeshComponent* MeshComponent = RenderableComponents.Num() == 1 ? Cast<UStaticMeshComponent>(RenderableComponents[0]) : nullptr;
	if (MeshComponent == nullptr)
	{
		AddError(TEXT("Custom water body did not create its mesh component"));
		return false;
	}

	MeshComponent->SetRelativeTransform(FTransform(FRotator(25.0, 0.0, 35.0), FVector(100.0, 200.0, 800.0), FVector(1.0, 2.0, 3.0)));
	const FBox ExpectedMeshBounds = Mesh->GetBoundingBox().TransformBy(MeshComponent->GetComponentTransform());
	const FFloatInterval CustomSurfaceZ = CustomComponent->GetSurfaceZRange();
	TestTrue(TEXT("Custom surface minimum follows the transformed mesh"), FMath::IsNearlyEqual(double(CustomSurfaceZ.Min), ExpectedMeshBounds.Min.Z, 0.01));
	TestTrue(TEXT("Custom surface maximum follows the transformed mesh"), FMath::IsNearlyEqual(double(CustomSurfaceZ.Max), ExpectedMeshBounds.Max.Z, 0.01));
	TUniquePtr<FWaterInputProxy> CustomProxy(CustomBody->CreateWaterInputProxy());
	if (CustomProxy == nullptr)
	{
		AddError(TEXT("Custom water body did not create a wave input"));
		return false;
	}

	const double CustomWaveMargin = double(CustomWaves->GetMaxWaveHeight()) + CustomComponent->MaxWaveHeightOffset;
	TestTrue(TEXT("Custom wave margin is nonzero"), CustomWaveMargin > 0.0);
	TestTrue(TEXT("Custom input minimum includes exactly one wave margin"),
		FMath::IsNearlyEqual(CustomProxy->GetBoundsAABB().Min.Z, ExpectedMeshBounds.Min.Z - CustomWaveMargin, 0.01));
	TestTrue(TEXT("Custom input maximum includes exactly one wave margin"),
		FMath::IsNearlyEqual(CustomProxy->GetBoundsAABB().Max.Z, ExpectedMeshBounds.Max.Z + CustomWaveMargin, 0.01));

	const FFloatProperty* BodyWeightProperty = FindFProperty<FFloatProperty>(AWaterBody::StaticClass(), "Weight");
	if (BodyWeightProperty == nullptr)
	{
		AddError(TEXT("Water body wave weight is unavailable"));
		return false;
	}

	for (AWaterBody* WeightedBody : { static_cast<AWaterBody*>(River), static_cast<AWaterBody*>(CustomBody) })
	{
		UGerstnerWaterWaves* WeightedWaves = WeightedBody == River ? Waves : CustomWaves;
		UWaterBodyComponent* WeightedComponent = WeightedBody == River ? Component : CustomComponent;
		WeightedComponent->MaxWaveHeightOffset = 75.0f;
		const FFloatInterval WeightedSurfaceZ = WeightedComponent->GetSurfaceZRange();
		for (float SourceWeight : { 0.5f, 2.0f })
		{
			WeightedWaves->SetWeight(SourceWeight);
			for (float BodyWeight : { 0.25f, 3.0f })
			{
				BodyWeightProperty->SetPropertyValue_InContainer(WeightedBody, BodyWeight);
				TUniquePtr<FWaterInputProxy> WeightedProxy(WeightedBody->CreateWaterInputProxy());
				if (WeightedProxy == nullptr)
				{
					AddError(TEXT("Weighted water body did not create a wave input"));
					return false;
				}

				const double ExpectedMargin = double(WeightedWaves->GetMaxWaveHeight()) * SourceWeight * BodyWeight + 75.0;
				TestEqual(TEXT("Body proxy combines source and body weights"), WeightedProxy->GetWeight(), SourceWeight * BodyWeight);
				TestTrue(TEXT("Weighted bounds include lower waves and the unscaled authored offset"),
					FMath::IsNearlyEqual(WeightedProxy->GetBoundsAABB().Min.Z, WeightedSurfaceZ.Min - ExpectedMargin, 0.01));
				TestTrue(TEXT("Weighted bounds include upper waves and the unscaled authored offset"),
					FMath::IsNearlyEqual(WeightedProxy->GetBoundsAABB().Max.Z, WeightedSurfaceZ.Max + ExpectedMargin, 0.01));
			}
		}
	}

	CustomComponent->SetWaterMeshOverride(nullptr);
	const FFloatInterval FallbackSurfaceZ = CustomComponent->GetSurfaceZRange();
	TestEqual(TEXT("A missing custom mesh falls back to the body's surface minimum"), FallbackSurfaceZ.Min, CustomComponent->GetConstantSurfaceZ());
	TestEqual(TEXT("A missing custom mesh falls back to the body's surface maximum"), FallbackSurfaceZ.Max, CustomComponent->GetConstantSurfaceZ());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
