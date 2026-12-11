// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Components/DecalComponent.h"
#include "Decals/DecalSceneExtension.h"
#include "Engine/World.h"
#include "InstanceDataSceneProxy.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "RenderingThread.h"
#include "ScenePrivate.h"
#include "RenderGraphBuilder.h"
#include "SceneData.h"
#include "StateStream/StateStreamGameInterface.h"
#include "SceneProxies/DecalSceneProxy.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING

namespace UE::DecalSceneExtensionTests
{
	/** The decal primitive's scene proxy, or null when the decal has no render state. */
	FDecalSceneProxy* GetDecalProxy(UDecalComponent const* InDecal)
	{
		return static_cast<FDecalSceneProxy*>(InDecal->GetSceneData().SceneProxy);
	}

	/** The values of a CPU-built instance, read back from the proxy's instance scene data (render thread). */
	FDecalInstance ReadDecalInstance(FDecalSceneProxy const* InProxy, const int32 InInstanceIndex)
	{
		FDecalInstance Instance;
		const FInstanceSceneDataBuffers* InstanceData = InProxy->GetInstanceSceneDataBuffers();
		if (!InstanceData)
		{
			return Instance;
		}
		const int32 NumFloat4s = UE::Decal::Payload::NumFloat4s;
		const FInstanceSceneDataBuffers::FReadView View = InstanceData->GetReadView();
		if (InInstanceIndex >= 0 && (InInstanceIndex + 1) * NumFloat4s <= View.InstancePayloadExtension.Num())
		{
			Instance.ReadPayload(TConstArrayView<FVector4f>(View.InstancePayloadExtension.GetData() + InInstanceIndex * NumFloat4s, NumFloat4s));
		}
		return Instance;
	}

	FDecalBlendDesc MakeBlendDesc(const bool bWriteNormal, const uint32 BlendMode = 0)
	{
		FDecalBlendDesc BlendDesc;
		BlendDesc.BlendMode = BlendMode;
		BlendDesc.bWriteBaseColor = 1;
		BlendDesc.bWriteNormal = bWriteNormal ? 1 : 0;
		return BlendDesc;
	}
}

/**
 * Decal sort keys: user SortOrder maps into the key in order (negative values included, extremes saturate), mesh and
 * projected decals interleave by priority with mesh decals first on ties, and the projected decal tie breaks inside one
 * SortOrder are normal writers first, then blend description, material and primitive.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDecalSortKeyTest, "System.Renderer.Decals.SortKey", EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext)
bool FDecalSortKeyTest::RunTest(const FString& Parameters)
{
	using namespace UE::DecalSceneExtensionTests;
	const FDecalBlendDesc BlendDesc = MakeBlendDesc(false);
	const FDecalBlendDesc NormalBlendDesc = MakeBlendDesc(true);

	// Strictly increasing priorities give strictly increasing keys, whatever the other fields.
	const int32 Priorities[] = { MIN_int32, DecalSortKey::MinPriority, -100000, -32769, -32768, -2, -1, 0, 1, 2, 32767, 32768, 100000, DecalSortKey::MaxPriority };
	for (int32 Index = 1; Index < UE_ARRAY_COUNT(Priorities); ++Index)
	{
		const uint64 Lower = DecalSortKey::MakeProjectedDecalKey(Priorities[Index - 1], BlendDesc, 0x3FFF, 0xFFFF);
		const uint64 Higher = DecalSortKey::MakeProjectedDecalKey(Priorities[Index], BlendDesc, 0, 0);
		if (Priorities[Index - 1] == MIN_int32 && Priorities[Index] == DecalSortKey::MinPriority)
		{
			// MIN_int32 saturates to the smallest priority.
			TestEqual(TEXT("Priority saturates at the minimum"), DecalSortKey::EncodePriority(Priorities[Index - 1]), DecalSortKey::EncodePriority(Priorities[Index]));
			continue;
		}
		TestTrue(FString::Printf(TEXT("SortOrder %d draws before %d"), Priorities[Index - 1], Priorities[Index]), Lower < Higher);
	}

	// Extremes saturate and keep order against everything inside the range.
	TestEqual(TEXT("MAX_int32 saturates"), DecalSortKey::EncodePriority(MAX_int32), DecalSortKey::EncodePriority(DecalSortKey::MaxPriority));
	TestEqual(TEXT("MIN_int32 saturates"), DecalSortKey::EncodePriority(MIN_int32), uint64(0));
	TestTrue(TEXT("Negative before zero"), DecalSortKey::EncodePriority(-1) < DecalSortKey::EncodePriority(0));
	TestTrue(TEXT("Zero before positive"), DecalSortKey::EncodePriority(0) < DecalSortKey::EncodePriority(1));

	// Equal SortOrder and equal inputs give equal keys (deterministic).
	TestEqual(TEXT("Equal inputs, equal keys"), DecalSortKey::MakeProjectedDecalKey(5, BlendDesc, 123, 456), DecalSortKey::MakeProjectedDecalKey(5, BlendDesc, 123, 456));

	// Priority dominates every lower field.
	TestTrue(TEXT("Priority dominates the tie breaks"), DecalSortKey::MakeProjectedDecalKey(0, MakeBlendDesc(false, 3), 0x3FFF, 0xFFFF) < DecalSortKey::MakeProjectedDecalKey(1, MakeBlendDesc(true, 0), 0, 0));

	// Mesh and projected decals, defaults match the former "mesh decals first".
	const uint64 MeshDefault = DecalSortKey::MakeMeshDecalKey(0, 0xFFFFFFFF, 0xFFFFFFFF);
	const uint64 ProjectedDefault = DecalSortKey::MakeProjectedDecalKey(0, NormalBlendDesc, 0, 0);
	TestTrue(TEXT("Defaults: mesh decals before projected decals"), MeshDefault < ProjectedDefault);

	TestTrue(TEXT("Projected SortOrder -1 before mesh priority 0"), DecalSortKey::MakeProjectedDecalKey(-1, NormalBlendDesc, 0x3FFF, 0xFFFF) < MeshDefault);
	TestTrue(TEXT("Mesh priority 1 after projected SortOrder 0"), ProjectedDefault < DecalSortKey::MakeMeshDecalKey(1, 0, 0));
	TestTrue(TEXT("Mesh priority -5 before projected SortOrder -4"), DecalSortKey::MakeMeshDecalKey(-5, 0xFFFF, 0xFFFFFF) < DecalSortKey::MakeProjectedDecalKey(-4, NormalBlendDesc, 0, 0));

	// Negative mesh priorities used to wrap in the 15 bit field and draw last, they now draw first.
	TestTrue(TEXT("Mesh priority -1 before mesh priority 0"), DecalSortKey::MakeMeshDecalKey(-1, 0xFFFF, 0xFFFFFF) < DecalSortKey::MakeMeshDecalKey(0, 0, 0));

	// Projected decal tie breaks.
	TestTrue(TEXT("Normal writers first"), DecalSortKey::MakeProjectedDecalKey(0, MakeBlendDesc(true), 0x3FFF, 0xFFFF) < DecalSortKey::MakeProjectedDecalKey(0, MakeBlendDesc(false), 0, 0));
	TestTrue(TEXT("Material groups decals"), DecalSortKey::MakeProjectedDecalKey(0, MakeBlendDesc(false), 1, 0xFFFF) < DecalSortKey::MakeProjectedDecalKey(0, MakeBlendDesc(false), 2, 0));
	TestTrue(TEXT("Primitive tie break orders equal materials"), DecalSortKey::MakeProjectedDecalKey(0, MakeBlendDesc(false), 7, 1) < DecalSortKey::MakeProjectedDecalKey(0, MakeBlendDesc(false), 7, 2));
	// Former order: larger FDecalBlendDesc::Packed first, render stage mask included.
	FDecalBlendDesc StageA = MakeBlendDesc(false, 2);
	StageA.RenderStageMask = 1 << 1;
	FDecalBlendDesc StageB = StageA;
	StageB.RenderStageMask = (1 << 1) | (1 << 5);
	TestTrue(TEXT("Larger blend description first (stage mask)"), DecalSortKey::MakeProjectedDecalKey(0, StageB, 0x7FF, 0x3FFF) < DecalSortKey::MakeProjectedDecalKey(0, StageA, 0, 0));
	FDecalBlendDesc ModeHigh = MakeBlendDesc(false, 9);
	TestTrue(TEXT("Larger blend description first (blend mode)"), DecalSortKey::MakeProjectedDecalKey(0, ModeHigh, 0x7FF, 0x3FFF) < DecalSortKey::MakeProjectedDecalKey(0, MakeBlendDesc(false, 2), 0, 0));
	TestNotEqual(TEXT("Different primitives never tie"), DecalSortKey::MakeProjectedDecalKey(0, MakeBlendDesc(false), 7, 1), DecalSortKey::MakeProjectedDecalKey(0, MakeBlendDesc(false), 7, 2));
	return true;
}

/** A registered UDecalComponent becomes one decal primitive the extension tracks, in place updates keep it, unregistering removes it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDecalExtensionSceneTrackingTest, "System.Renderer.Decals.Extension.SceneTracking", EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::NonNullRHI)
bool FDecalExtensionSceneTrackingTest::RunTest(const FString& Parameters)
{
	using namespace UE::DecalSceneExtensionTests;

	// A null RHI world has no render scene.
	if (GUsingNullRHI || !FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: needs rendering and a non-null RHI."));
		return true;
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, TEXT("DecalExtensionTestWorld"));
	if (!TestNotNull(TEXT("World"), World) || !World->Scene)
	{
		return false;
	}

	FScene* Scene = World->Scene->GetRenderScene();
	if (!TestNotNull(TEXT("Render scene"), Scene))
	{
		World->DestroyWorld(false);
		return false;
	}

	// Render thread state after a scene update: the tracked decal count, and the colour and origin of the decal's proxy.
	struct FTrackedState
	{
		int32 NumDecals = 0;
		FLinearColor Color = FLinearColor::Transparent;
		FVector Origin = FVector::ZeroVector;
	};
	const auto ReadTracking = [Scene, World](UDecalComponent const* InDecal) -> FTrackedState
	{
		// Deferred render state and transform updates, then the scene update that feeds the extension.
		World->SendAllEndOfFrameUpdates();
		FDecalSceneProxy const* Proxy = InDecal ? GetDecalProxy(InDecal) : nullptr;
		FTrackedState State;
		// The scene update must not run inside a render command pipe replay.
		UE::RenderCommandPipe::FSyncScope SyncScope;
		ENQUEUE_SCENE_UPDATE(FDecalExtensionTestUpdate, Scene)(
			[Scene, Proxy, &State](FRHICommandListImmediate& RHICmdList)
			{
				// The reads below are unsynchronized root accesses, so the update's tasks must be waited (scope closed) first.
				{
					FRDGBuilder GraphBuilder(RHICmdList);
					SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
					Scene->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
					GraphBuilder.Execute();
				}
				State.NumDecals = Scene->GetExtension<FDecalSceneExtension>().GetNumDecals();
				if (Proxy)
				{
					State.Color = ReadDecalInstance(Proxy, 0).Color;
					State.Origin = Proxy->GetLocalToWorld().GetOrigin();
				}
			});
		FlushRenderingCommands();
		return State;
	};

	const int32 NumDecalsBefore = ReadTracking(nullptr).NumDecals;

	UDecalComponent* Decal = NewObject<UDecalComponent>(World);
	Decal->DecalSize = FVector(64.0f, 128.0f, 128.0f);
	Decal->RegisterComponentWithWorld(World);
	FTrackedState State = ReadTracking(Decal);
	TestTrue(TEXT("The decal has a primitive"), GetDecalProxy(Decal) != nullptr);
	TestEqual(TEXT("The extension tracks the decal primitive"), State.NumDecals, NumDecalsBefore + 1);

	// Colour updates in place: same primitive, the proxy has the new colour.
	const FDecalSceneProxy* ProxyBefore = GetDecalProxy(Decal);
	Decal->SetDecalColor(FLinearColor::Red);
	State = ReadTracking(Decal);
	TestTrue(TEXT("Colour change keeps the primitive"), GetDecalProxy(Decal) == ProxyBefore);
	TestEqual(TEXT("Still one decal primitive"), State.NumDecals, NumDecalsBefore + 1);
	TestEqual(TEXT("Colour change reaches the proxy"), State.Color, FLinearColor::Red);

	// Move updates the transform in place.
	const FVector NewLocation(100.0f, 0.0f, 0.0f);
	Decal->SetWorldLocation(NewLocation);
	State = ReadTracking(Decal);
	TestTrue(TEXT("Move keeps the primitive"), GetDecalProxy(Decal) == ProxyBefore);
	TestTrue(TEXT("Move reaches the proxy"), State.Origin.Equals(NewLocation));

	Decal->UnregisterComponent();
	State = ReadTracking(nullptr);
	TestTrue(TEXT("No primitive after unregister"), GetDecalProxy(Decal) == nullptr);
	TestEqual(TEXT("The extension dropped the decal primitive"), State.NumDecals, NumDecalsBefore);

	Decal->DestroyComponent();
	World->DestroyWorld(false);
	return true;
}

/**
 * A decal whose scale becomes mirrored, or unmirrored, at runtime. The cull mode of the cached draw commands follows the
 * determinant sign, so the flip re-creates the decal primitive. The flip arrives through the end-of-frame transform
 * update, where no new end-of-frame update may be requested (check(!bPostTickComponentUpdate) in
 * UWorld::MarkActorComponentForNeededEndOfFrameUpdate).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDecalRuntimeMirrorFlipTest, "System.Renderer.Decals.Extension.RuntimeMirrorFlip", EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::NonNullRHI)
bool FDecalRuntimeMirrorFlipTest::RunTest(const FString& Parameters)
{
	using namespace UE::DecalSceneExtensionTests;

	// A null RHI world has no render scene.
	if (GUsingNullRHI || !FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: needs rendering and a non-null RHI."));
		return true;
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, TEXT("DecalMirrorFlipTestWorld"));
	if (!TestNotNull(TEXT("World"), World) || !World->Scene)
	{
		return false;
	}

	FScene* Scene = World->Scene->GetRenderScene();
	if (!TestNotNull(TEXT("Render scene"), Scene))
	{
		World->DestroyWorld(false);
		return false;
	}

	// Determinant of the decal primitive's transform after the pending updates, 0 without a primitive.
	const auto ReadDeterminant = [Scene, World](UDecalComponent const* InDecal) -> double
	{
		World->SendAllEndOfFrameUpdates();
		// A flip that deferred the re-created render state to the next end-of-frame update.
		World->SendAllEndOfFrameUpdates();
		FDecalSceneProxy const* Proxy = GetDecalProxy(InDecal);
		double Determinant = 0.0;
		// The scene update must not run inside a render command pipe replay.
		UE::RenderCommandPipe::FSyncScope SyncScope;
		ENQUEUE_SCENE_UPDATE(FDecalMirrorFlipTestUpdate, Scene)(
			[Scene, Proxy, &Determinant](FRHICommandListImmediate& RHICmdList)
			{
				{
					FRDGBuilder GraphBuilder(RHICmdList);
					SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
					Scene->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
					GraphBuilder.Execute();
				}
				if (Proxy)
				{
					Determinant = Proxy->GetLocalToWorld().Determinant();
				}
			});
		FlushRenderingCommands();
		return Determinant;
	};

	UDecalComponent* Decal = NewObject<UDecalComponent>(World);
	Decal->DecalSize = FVector(64.0f, 128.0f, 128.0f);
	Decal->SetWorldLocation(FVector(0.0f, 0.0f, 50.0f));
	Decal->RegisterComponentWithWorld(World);
	TestTrue(TEXT("The decal starts unmirrored"), ReadDeterminant(Decal) > 0.0);

	// Mirror, then unmirror. Each flip goes through the end-of-frame update and re-creates the primitive.
	const FVector Scales[2] = { FVector(1.0, -1.0, 1.0), FVector(1.0, 1.0, 1.0) };
	for (const FVector& Scale : Scales)
	{
		Decal->SetWorldScale3D(Scale);
		const double Determinant = ReadDeterminant(Decal);
		const bool bMirrored = Scale.X * Scale.Y * Scale.Z < 0.0;
		TestTrue(*FString::Printf(TEXT("After the flip to %s the decal has a primitive"), *Scale.ToString()), Determinant != 0.0);
		TestTrue(*FString::Printf(TEXT("After the flip to %s the primitive has the decal's handedness"), *Scale.ToString()), (Determinant < 0.0) == bMirrored);
	}

	Decal->UnregisterComponent();
	Decal->DestroyComponent();
	World->DestroyWorld(false);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING
