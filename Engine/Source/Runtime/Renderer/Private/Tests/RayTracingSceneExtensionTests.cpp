// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopedCVar.h"
#include "RHI.h"
#include "RayTracing/RayTracing.h"
#include "RayTracing/RayTracingSceneExtension.h"
#include "RenderingThread.h"
#include "ScenePrivate.h"
#include "SceneRendering.h"
#include "StateStream/StateStreamGameInterface.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING && RHI_RAYTRACING

namespace
{
	struct FEndFrameLifecycleResults
	{
		bool bHasExtension = false;
		bool bDefaultsValid = false;

		bool bDeferredUnusedReleased = false;
		bool bDeferredUsedKept = false;
		bool bDeferredInlineKept = false;
		bool bDeferredFlagsCleared = false;
		bool bDeferredTransientCleared = false;

		bool bDeferredViewlessFrameReleasedAll = false;

		bool bImmediateEndFramePreservedIDs = false;
		bool bImmediateEndFrameClearedFlags = false;
		bool bImmediateEndFrameClearedTransient = false;
	};
}

static FEndFrameLifecycleResults RunEndFrameLifecycle(FScene* Scene)
{
	FEndFrameLifecycleResults Results;
	const bool bTestInline = GRHISupportsInlineRayTracing && GRHIGlobals.RayTracing.RequiresInlineRayTracingSBT;
	const bool bEnsureEnqueueSceneUpdate = true;
	FScopedCVar<bool> ScopedEnsureSceneUpdate(TEXT("r.StateStream.EnsureEnqueueSceneUpdate"), bEnsureEnqueueSceneUpdate, TEXT("RayTracingSceneExtensionEnsureUpdateTest"));
	UE::RenderCommandPipe::FSyncScope SyncScope;

	{
		FScopedCVar<int32> ScopedDeferredRelease(TEXT("r.RayTracing.SBT.ImmediateRelease"), 0, TEXT("RayTracingSceneExtensionDeferredTest"));

		FRayTracingPersistentShaderBindingTableID MaterialID = INDEX_NONE;
		FRayTracingPersistentShaderBindingTableID InlineID = INDEX_NONE;

		ENQUEUE_SCENE_UPDATE(FRayTracingSceneExtensionEndFrameDeferred, Scene)(
			[Scene, bTestInline, &MaterialID, &InlineID, &Results](FRHICommandListImmediate& RHICmdList)
			{
				FRayTracingSceneExtension* Extension = Scene->GetExtensionPtr<FRayTracingSceneExtension>();
				Results.bHasExtension = (Extension != nullptr);
				if (!Extension)
				{
					return;
				}

				auto& State = Extension->RayTracingPersistentSBTState;
				Results.bDefaultsValid =
					(Extension->CachedRayTracingMeshCommandsType == ERayTracingType::RayTracing)
					&& (Extension->bCachedRayTracingExcludeDecals == RayTracing::ShouldExcludeDecals())
					&& (State.MaterialSBT.ID == INDEX_NONE)
					&& (State.PathTracingSBT.ID == INDEX_NONE)
					&& (State.InlineSBT.ID == INDEX_NONE)
					&& !State.MaterialSBT.bUsedThisFrame
					&& !State.PathTracingSBT.bUsedThisFrame
					&& !State.InlineSBT.bUsedThisFrame;

				Extension->RayTracingSBT.ResetDynamicAllocationData();
				Extension->RayTracingSBT.CheckPersistentRHI(RHICmdList, 0);

				MaterialID = Extension->RayTracingSBT.AllocatePersistentSBTID(RHICmdList, ERayTracingShaderBindingMode::RTPSO);
				const FRayTracingPersistentShaderBindingTableID PathTracingID = Extension->RayTracingSBT.AllocatePersistentSBTID(RHICmdList, ERayTracingShaderBindingMode::RTPSO);

				State.MaterialSBT.ID = MaterialID;
				State.MaterialSBT.bUsedThisFrame = true;

				State.PathTracingSBT.ID = PathTracingID;
				State.PathTracingSBT.bUsedThisFrame = false;

				if (bTestInline)
				{
					InlineID = Extension->RayTracingSBT.AllocatePersistentSBTID(RHICmdList, ERayTracingShaderBindingMode::Inline);
					State.InlineSBT.ID = InlineID;
					State.InlineSBT.bUsedThisFrame = true;
				}

				Extension->RayTracingSBT.NumCallableShaderSlots = 3;
				Extension->RayTracingSBT.NumMissShaderSlots = 4;
				Extension->RayTracingSBT.CallableCommands.AddDefaulted();

				Scene->EndFrame(RHICmdList, FGameTime::GetTimeSinceAppStart());

				Results.bDeferredUnusedReleased = (State.PathTracingSBT.ID == INDEX_NONE) && (Extension->RayTracingSBT.GetPersistentSBT(PathTracingID) == nullptr);
				Results.bDeferredUsedKept = (State.MaterialSBT.ID == MaterialID) && (Extension->RayTracingSBT.GetPersistentSBT(MaterialID) != nullptr);
				Results.bDeferredInlineKept = !bTestInline || ((State.InlineSBT.ID == InlineID) && (Extension->RayTracingSBT.GetPersistentSBT(InlineID) != nullptr));
				Results.bDeferredFlagsCleared = !State.MaterialSBT.bUsedThisFrame && !State.PathTracingSBT.bUsedThisFrame && !State.InlineSBT.bUsedThisFrame;
				Results.bDeferredTransientCleared = (Extension->RayTracingSBT.NumCallableShaderSlots == 0) && (Extension->RayTracingSBT.NumMissShaderSlots == 1) && Extension->RayTracingSBT.CallableCommands.IsEmpty();
			});
		FlushRenderingCommands();

		if (!Results.bHasExtension)
		{
			return Results;
		}

		ENQUEUE_SCENE_UPDATE(FRayTracingSceneExtensionEndFrameDeferredViewless, Scene)(
			[Scene, bTestInline, MaterialID, InlineID, &Results](FRHICommandListImmediate& RHICmdList)
			{
				FRayTracingSceneExtension& Extension = Scene->GetExtension<FRayTracingSceneExtension>();
				auto& State = Extension.RayTracingPersistentSBTState;

				Scene->EndFrame(RHICmdList, FGameTime::GetTimeSinceAppStart());

				Results.bDeferredViewlessFrameReleasedAll =
					(State.MaterialSBT.ID == INDEX_NONE)
					&& (Extension.RayTracingSBT.GetPersistentSBT(MaterialID) == nullptr)
					&& (!bTestInline || ((State.InlineSBT.ID == INDEX_NONE) && (Extension.RayTracingSBT.GetPersistentSBT(InlineID) == nullptr)));

				Extension.RayTracingSBT.ResetStaticAllocationLock();
			});
		FlushRenderingCommands();
	}

	{
		FScopedCVar<int32> ScopedImmediateRelease(TEXT("r.RayTracing.SBT.ImmediateRelease"), 1, TEXT("RayTracingSceneExtensionImmediateTest"));

		ENQUEUE_SCENE_UPDATE(FRayTracingSceneExtensionEndFrameImmediate, Scene)(
			[Scene, &Results](FRHICommandListImmediate& RHICmdList)
			{
				FRayTracingSceneExtension& Extension = Scene->GetExtension<FRayTracingSceneExtension>();
				auto& State = Extension.RayTracingPersistentSBTState;

				Extension.RayTracingSBT.ResetDynamicAllocationData();
				Extension.RayTracingSBT.CheckPersistentRHI(RHICmdList, 0);

				const FRayTracingPersistentShaderBindingTableID MaterialID = Extension.RayTracingSBT.AllocatePersistentSBTID(RHICmdList, ERayTracingShaderBindingMode::RTPSO);
				const FRayTracingPersistentShaderBindingTableID PathTracingID = Extension.RayTracingSBT.AllocatePersistentSBTID(RHICmdList, ERayTracingShaderBindingMode::RTPSO);

				State.MaterialSBT.ID = MaterialID;
				State.MaterialSBT.bUsedThisFrame = true;

				State.PathTracingSBT.ID = PathTracingID;
				State.PathTracingSBT.bUsedThisFrame = false;

				Extension.RayTracingSBT.NumCallableShaderSlots = 2;
				Extension.RayTracingSBT.NumMissShaderSlots = 3;
				Extension.RayTracingSBT.CallableCommands.AddDefaulted();

				Scene->EndFrame(RHICmdList, FGameTime::GetTimeSinceAppStart());

				Results.bImmediateEndFramePreservedIDs =
					(State.MaterialSBT.ID == MaterialID)
					&& (State.PathTracingSBT.ID == PathTracingID)
					&& (Extension.RayTracingSBT.GetPersistentSBT(MaterialID) != nullptr)
					&& (Extension.RayTracingSBT.GetPersistentSBT(PathTracingID) != nullptr);
				Results.bImmediateEndFrameClearedFlags = !State.MaterialSBT.bUsedThisFrame && !State.PathTracingSBT.bUsedThisFrame && !State.InlineSBT.bUsedThisFrame;
				Results.bImmediateEndFrameClearedTransient = (Extension.RayTracingSBT.NumCallableShaderSlots == 0) && (Extension.RayTracingSBT.NumMissShaderSlots == 1) && Extension.RayTracingSBT.CallableCommands.IsEmpty();

				Extension.RayTracingSBT.ReleasePersistentSBT(MaterialID);
				State.MaterialSBT.Reset();

				Extension.RayTracingSBT.ReleasePersistentSBT(PathTracingID);
				State.PathTracingSBT.Reset();

				Extension.RayTracingSBT.ResetStaticAllocationLock();
			});
		FlushRenderingCommands();
	}

	return Results;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRayTracingSceneExtensionEndFrameLifecycleTest, "System.Renderer.RayTracing.SceneExtension.EndFrameLifecycle", EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::NonNullRHI)
bool FRayTracingSceneExtensionEndFrameLifecycleTest::RunTest(const FString& Parameters)
{
	if (!IsRayTracingEnabled() || !GRHISupportsRayTracingShaders)
	{
		AddInfo(TEXT("Ray tracing shaders are not enabled on this RHI, skipping."));
		return true;
	}

	IConsoleVariable* ImmediateReleaseCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.RayTracing.SBT.ImmediateRelease"));
	if (!TestNotNull(TEXT("r.RayTracing.SBT.ImmediateRelease exists"), ImmediateReleaseCVar))
	{
		return false;
	}

	const int32 OriginalImmediateRelease = ImmediateReleaseCVar->GetInt();
	const EConsoleVariableFlags OriginalImmediateReleasePriority = EConsoleVariableFlags(ImmediateReleaseCVar->GetFlags() & ECVF_SetByMask);

	const bool bInformEngineOfWorld = false;
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, bInformEngineOfWorld, TEXT("RayTracingSceneExtensionTestWorld"));
	FScene* Scene = (World && World->Scene) ? World->Scene->GetRenderScene() : nullptr;

	if (!TestNotNull(TEXT("Render scene"), Scene))
	{
		if (World)
		{
			World->DestroyWorld(bInformEngineOfWorld);
		}

		return false;
	}

	const FEndFrameLifecycleResults Results = RunEndFrameLifecycle(Scene);

	World->DestroyWorld(bInformEngineOfWorld);

	TestEqual(TEXT("r.RayTracing.SBT.ImmediateRelease value restored"), ImmediateReleaseCVar->GetInt(), OriginalImmediateRelease);
	TestEqual(TEXT("r.RayTracing.SBT.ImmediateRelease priority restored"), EConsoleVariableFlags(ImmediateReleaseCVar->GetFlags() & ECVF_SetByMask), OriginalImmediateReleasePriority);
	TestTrue(TEXT("FRayTracingSceneExtension registered when ray tracing is allowed"), Results.bHasExtension);
	TestTrue(TEXT("FRayTracingSceneExtension default state initialized"), Results.bDefaultsValid);
	TestTrue(TEXT("Deferred EndFrame releases unused persistent SBT"), Results.bDeferredUnusedReleased);
	TestTrue(TEXT("Deferred EndFrame retains used Material SBT"), Results.bDeferredUsedKept);
	TestTrue(TEXT("Deferred EndFrame retains used Inline SBT"), Results.bDeferredInlineKept);
	TestTrue(TEXT("Deferred EndFrame clears bUsedThisFrame flags"), Results.bDeferredFlagsCleared);
	TestTrue(TEXT("Deferred EndFrame clears SBT transient slots and commands"), Results.bDeferredTransientCleared);
	TestTrue(TEXT("Deferred viewless EndFrame releases previously used persistent SBTs"), Results.bDeferredViewlessFrameReleasedAll);
	TestTrue(TEXT("Immediate EndFrame preserves persistent SBT IDs"), Results.bImmediateEndFramePreservedIDs);
	TestTrue(TEXT("Immediate EndFrame clears bUsedThisFrame flags"), Results.bImmediateEndFrameClearedFlags);
	TestTrue(TEXT("Immediate EndFrame clears SBT transient slots and commands"), Results.bImmediateEndFrameClearedTransient);

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRayTracingSceneExtensionOnRenderBeginTest, "System.Renderer.RayTracing.SceneExtension.OnRenderBegin", EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::NonNullRHI)
bool FRayTracingSceneExtensionOnRenderBeginTest::RunTest(const FString& Parameters)
{
	const bool bInformEngineOfWorld = false;
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, bInformEngineOfWorld, TEXT("RayTracingOnRenderBeginTestWorld"));
	FScene* Scene = (World && World->Scene) ? World->Scene->GetRenderScene() : nullptr;

	if (!TestNotNull(TEXT("Render scene"), Scene))
	{
		if (World)
		{
			World->DestroyWorld(bInformEngineOfWorld);
		}

		return false;
	}

	bool bHasExtension = false;
	bool bExtensionPresenceMatched = false;

	ENQUEUE_RENDER_COMMAND(FRayTracingSceneExtensionOnRenderBegin)(
		[Scene, &bHasExtension, &bExtensionPresenceMatched](FRHICommandListImmediate& RHICmdList)
		{
			bHasExtension = (Scene->GetExtensionPtr<FRayTracingSceneExtension>() != nullptr);
			bExtensionPresenceMatched = (bHasExtension == IsRayTracingAllowed());

			const FSceneRenderUpdateInputs UpdateInputs(Scene, {}, {}, {}, ESceneRenderCommonShowFlags::None);
			RayTracing::OnRenderBegin(UpdateInputs);
		});
	FlushRenderingCommands();

	World->DestroyWorld(bInformEngineOfWorld);

	AddInfo(bHasExtension
		? TEXT("Exercised RayTracing::OnRenderBegin with FRayTracingSceneExtension present.")
		: TEXT("Exercised RayTracing::OnRenderBegin with FRayTracingSceneExtension absent."));
	TestTrue(TEXT("FRayTracingSceneExtension presence matches IsRayTracingAllowed"), bExtensionPresenceMatched);

	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING && RHI_RAYTRACING
