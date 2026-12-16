// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/World.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "RenderGraphBuilder.h"
#include "RendererModuleExtensions.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "SceneInterface.h"
#include "ScenePrivate.h"
#include "StateStream/StateStreamGameInterface.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#define UE_RENDERER_MODULE_EXTENSION_TEST_ROOT "System.Renderer.RendererModuleExtensions"

namespace RendererModuleExtensionTests
{

constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI;

enum class ESceneUpdateHook : uint8
{
	PreSceneUpdate,
	PostSceneLightsUpdate,
	PostSceneUpdate,
	PostStaticMeshUpdate,
	PostGPUSceneUpdate,
	OnRenderBegin,
};

/** Counts its hook calls; render thread only, read by the tests after a flush. */
class FCountingExtension : public IRendererModuleExtension
{
	DECLARE_RENDERER_MODULE_EXTENSION(, FCountingExtension);

public:
	using IRendererModuleExtension::IRendererModuleExtension;

	virtual void InitExtension(FRendererModuleExtensions& Extensions) override
	{
		bInitialized = true;
	}

	virtual void RunPhase(FRendererModulePhaseContext& Context) override
	{
		++PhaseCount;
	}

	virtual void EndPhase(FRendererModulePhaseContext& Context) override
	{
		++EndPhaseCount;
		LastEndPhaseBuilder = &Context.GraphBuilder;
		if (bAddEndPhasePass)
		{
			// Recording a pass proves the builder has not executed yet; it runs only if recorded before Execute.
			Context.GraphBuilder.AddPass(RDG_EVENT_NAME("RendererModuleExtensionTests.EndPhase"), ERDGPassFlags::None, [this](FRHICommandList&)
			{
				bEndPhasePassRan = true;
			});
		}
	}

	virtual void PreSceneUpdate(FScene& Scene, FRDGBuilder& GraphBuilder) override
	{
		Record(Scene, ESceneUpdateHook::PreSceneUpdate);
	}

	virtual void PostSceneLightsUpdate(FScene& Scene, FRDGBuilder& GraphBuilder) override
	{
		Record(Scene, ESceneUpdateHook::PostSceneLightsUpdate);
	}

	virtual void PostSceneUpdate(FScene& Scene, FRDGBuilder& GraphBuilder) override
	{
		Record(Scene, ESceneUpdateHook::PostSceneUpdate);
	}

	virtual void PostStaticMeshUpdate(FScene& Scene, FRDGBuilder& GraphBuilder) override
	{
		Record(Scene, ESceneUpdateHook::PostStaticMeshUpdate);
	}

	virtual void PostGPUSceneUpdate(FScene& Scene, FRDGBuilder& GraphBuilder) override
	{
		Record(Scene, ESceneUpdateHook::PostGPUSceneUpdate);
	}

	virtual void OnRenderBegin(FScene& Scene, FRDGBuilder& GraphBuilder) override
	{
		Record(Scene, ESceneUpdateHook::OnRenderBegin);
	}

	FScene* WatchedScene = nullptr;
	TArray<ESceneUpdateHook> WatchedSceneHooks;
	int32 PhaseCount = 0;
	int32 EndPhaseCount = 0;
	const FRDGBuilder* LastEndPhaseBuilder = nullptr;
	bool bAddEndPhasePass = false;
	bool bEndPhasePassRan = false;
	bool bInitialized = false;

private:
	void Record(const FScene& Scene, ESceneUpdateHook Hook)
	{
		if (&Scene == WatchedScene)
		{
			WatchedSceneHooks.Add(Hook);
		}
	}
};

IMPLEMENT_RENDERER_MODULE_EXTENSION(FCountingExtension);

class FDeclinedExtension : public IRendererModuleExtension
{
	DECLARE_RENDERER_MODULE_EXTENSION(, FDeclinedExtension);

public:
	static bool ShouldCreateExtension()
	{
		return false;
	}

	using IRendererModuleExtension::IRendererModuleExtension;
};

IMPLEMENT_RENDERER_MODULE_EXTENSION(FDeclinedExtension);

static bool CanRun(FAutomationTestBase& Test)
{
	if (!GIsRHIInitialized || GUsingNullRHI || !FApp::CanEverRender())
	{
		Test.AddInfo(TEXT("Skipped: renderer module extensions need rendering and a non-null RHI."));
		return false;
	}
	// Creation is a render command; make sure it has run before reading the instance.
	FlushRenderingCommands();
	if (!FRendererModuleExtensions::GetPtr())
	{
		Test.AddError(TEXT("Rendering is up but the renderer module extensions were not created."));
		return false;
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRendererModuleExtensionsCreatedTest, UE_RENDERER_MODULE_EXTENSION_TEST_ROOT ".Created", TestFlags)
bool FRendererModuleExtensionsCreatedTest::RunTest(const FString& Parameters)
{
	if (!CanRun(*this))
	{
		return true;
	}

	bool bFound = false;
	bool bInitialized = false;
	bool bDeclinedAbsent = false;
	ENQUEUE_RENDER_COMMAND(RendererModuleExtensionsCreatedTest)([&bFound, &bInitialized, &bDeclinedAbsent](FRHICommandListImmediate&)
	{
		FRendererModuleExtensions& Extensions = FRendererModuleExtensions::Get();
		FCountingExtension* Counting = Extensions.GetExtensionPtr<FCountingExtension>();
		bFound = Counting != nullptr;
		bInitialized = Counting && Counting->bInitialized;
		bDeclinedAbsent = Extensions.GetExtensionPtr<FDeclinedExtension>() == nullptr;
	});
	FlushRenderingCommands();

	TestTrue(TEXT("A registered extension is created"), bFound);
	TestTrue(TEXT("InitExtension ran"), bInitialized);
	TestTrue(TEXT("An extension whose ShouldCreateExtension declines is not created"), bDeclinedAbsent);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRendererModuleExtensionsOutermostPhaseTest, UE_RENDERER_MODULE_EXTENSION_TEST_ROOT ".PhaseRunsAtOutermostScopeOnly", TestFlags)
bool FRendererModuleExtensionsOutermostPhaseTest::RunTest(const FString& Parameters)
{
	if (!CanRun(*this))
	{
		return true;
	}

	bool bFound = false;
	int32 OuterDelta = INDEX_NONE;
	int32 NestedDelta = INDEX_NONE;
	ENQUEUE_RENDER_COMMAND(RendererModuleExtensionsOutermostPhaseTest)([&bFound, &OuterDelta, &NestedDelta](FRHICommandListImmediate& RHICmdList)
	{
		FCountingExtension* Counting = FRendererModuleExtensions::Get().GetExtensionPtr<FCountingExtension>();
		if (!Counting)
		{
			return;
		}
		bFound = true;

		FRDGBuilder GraphBuilder(RHICmdList);
		{
			const int32 Before = Counting->PhaseCount;
			FRendererSceneDataScope OuterScope(GraphBuilder, GMaxRHIShaderPlatform);
			OuterDelta = Counting->PhaseCount - Before;
			{
				const int32 BeforeNested = Counting->PhaseCount;
				FRendererSceneDataScope NestedScope(GraphBuilder, GMaxRHIShaderPlatform);
				NestedDelta = Counting->PhaseCount - BeforeNested;
				NestedScope.End();
			}
			OuterScope.End();
		}
		GraphBuilder.Execute();
	});
	FlushRenderingCommands();

	if (!TestTrue(TEXT("The counting extension exists"), bFound))
	{
		return true;
	}
	TestEqual(TEXT("The outermost scope runs the phase once"), OuterDelta, 1);
	TestEqual(TEXT("A nested scope runs no phase"), NestedDelta, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRendererModuleExtensionsEndPhaseTest, UE_RENDERER_MODULE_EXTENSION_TEST_ROOT ".EndPhaseRunsOnceAtOutermostScopeEnd", TestFlags)
bool FRendererModuleExtensionsEndPhaseTest::RunTest(const FString& Parameters)
{
	if (!CanRun(*this))
	{
		return true;
	}

	bool bFound = false;
	int32 OpenDelta = INDEX_NONE;
	int32 NestedEndDelta = INDEX_NONE;
	int32 EndDelta = INDEX_NONE;
	int32 RepeatedEndDelta = INDEX_NONE;
	bool bScopeBuilder = false;
	bool bPassRan = false;
	ENQUEUE_RENDER_COMMAND(RendererModuleExtensionsEndPhaseTest)([&bFound, &OpenDelta, &NestedEndDelta, &EndDelta, &RepeatedEndDelta, &bScopeBuilder, &bPassRan](FRHICommandListImmediate& RHICmdList)
	{
		FCountingExtension* Counting = FRendererModuleExtensions::Get().GetExtensionPtr<FCountingExtension>();
		if (!Counting)
		{
			return;
		}
		bFound = true;
		Counting->LastEndPhaseBuilder = nullptr;
		Counting->bEndPhasePassRan = false;

		FRDGBuilder GraphBuilder(RHICmdList);
		const int32 Before = Counting->EndPhaseCount;
		{
			FRendererSceneDataScope OuterScope(GraphBuilder, GMaxRHIShaderPlatform);
			OpenDelta = Counting->EndPhaseCount - Before;
			{
				FRendererSceneDataScope NestedScope(GraphBuilder, GMaxRHIShaderPlatform);
				NestedScope.End();
				NestedEndDelta = Counting->EndPhaseCount - Before;
			}
			Counting->bAddEndPhasePass = true;
			OuterScope.End();
			Counting->bAddEndPhasePass = false;
			EndDelta = Counting->EndPhaseCount - Before;
			OuterScope.End();
			RepeatedEndDelta = Counting->EndPhaseCount - Before;
		}
		bScopeBuilder = Counting->LastEndPhaseBuilder == &GraphBuilder;
		GraphBuilder.Execute();
		FRDGBuilder::WaitForAsyncExecuteTask();
		bPassRan = Counting->bEndPhasePassRan;
		Counting->LastEndPhaseBuilder = nullptr;
	});
	FlushRenderingCommands();

	if (!TestTrue(TEXT("The counting extension exists"), bFound))
	{
		return true;
	}
	TestEqual(TEXT("Opening a scope runs no end phase"), OpenDelta, 0);
	TestEqual(TEXT("Ending a nested scope runs no end phase"), NestedEndDelta, 0);
	TestEqual(TEXT("Ending the outermost scope runs the end phase once"), EndDelta, 1);
	TestEqual(TEXT("Ending the outermost scope again runs no end phase"), RepeatedEndDelta, 1);
	TestTrue(TEXT("The end phase gets the scope's builder"), bScopeBuilder);
	TestTrue(TEXT("A pass recorded in the end phase runs, so the builder had not executed yet"), bPassRan);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRendererModuleExtensionsSceneUpdateHooksTest, UE_RENDERER_MODULE_EXTENSION_TEST_ROOT ".SceneUpdateHooksRunOnceInOrder", TestFlags)
bool FRendererModuleExtensionsSceneUpdateHooksTest::RunTest(const FString& Parameters)
{
	if (!CanRun(*this))
	{
		return true;
	}

	TStrongObjectPtr<UWorld> World(NewObject<UWorld>(GetTransientPackage(), NAME_None, RF_Transient));
	World->WorldType = EWorldType::EditorPreview;
	World->InitializeNewWorld(UWorld::InitializationValues()
		.AllowAudioPlayback(false)
		.CreatePhysicsScene(false)
		.CreateNavigation(false)
		.CreateAISystem(false)
		.ShouldSimulatePhysics(false)
		.CreateFXSystem(false)
		.SetTransactional(false));

	ON_SCOPE_EXIT
	{
		World->CleanupWorld();
		if (World->Scene)
		{
			World->Scene->Release();
			World->Scene = nullptr;
		}
		FlushRenderingCommands();
	};

	FScene* Scene = World->Scene ? World->Scene->GetRenderScene() : nullptr;
	if (!Scene)
	{
		AddError(TEXT("The test world has no renderer scene"));
		return false;
	}

	bool bFound = false;
	int32 PhaseDelta = INDEX_NONE;
	int32 CommandListPhaseDelta = INDEX_NONE;
	int32 EndPhaseDelta = INDEX_NONE;
	int32 CommandListEndPhaseDelta = INDEX_NONE;
	TArray<ESceneUpdateHook> Hooks;
	{
		UE::RenderCommandPipe::FSyncScope SyncScope;
		ENQUEUE_SCENE_UPDATE(RendererModuleExtensionsSceneUpdateHooksTest, World->Scene)([Scene, &bFound, &PhaseDelta, &CommandListPhaseDelta, &EndPhaseDelta, &CommandListEndPhaseDelta, &Hooks](FRHICommandListImmediate& RHICmdList)
		{
			FCountingExtension* Counting = FRendererModuleExtensions::Get().GetExtensionPtr<FCountingExtension>();
			if (!Counting)
			{
				return;
			}
			bFound = true;

			Counting->WatchedScene = Scene;
			Counting->WatchedSceneHooks.Reset();
			const int32 PhaseBefore = Counting->PhaseCount;
			const int32 EndPhaseBefore = Counting->EndPhaseCount;
			Scene->StartFrame();
			{
				FRDGBuilder GraphBuilder(RHICmdList);
				FRendererSceneDataScope SceneDataScope(GraphBuilder, Scene->GetShaderPlatform());
				Scene->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
				SceneDataScope.End();
				GraphBuilder.Execute();
			}
			PhaseDelta = Counting->PhaseCount - PhaseBefore;
			EndPhaseDelta = Counting->EndPhaseCount - EndPhaseBefore;
			Hooks = MoveTemp(Counting->WatchedSceneHooks);

			// The command list overload, used by FScene::EndFrame and world offsetting, must run the phase too.
			const int32 CommandListPhaseBefore = Counting->PhaseCount;
			const int32 CommandListEndPhaseBefore = Counting->EndPhaseCount;
			Scene->UpdateAllPrimitiveSceneInfos(RHICmdList);
			CommandListPhaseDelta = Counting->PhaseCount - CommandListPhaseBefore;
			CommandListEndPhaseDelta = Counting->EndPhaseCount - CommandListEndPhaseBefore;

			Counting->WatchedScene = nullptr;
		});
		FlushRenderingCommands();
	}

	if (!TestTrue(TEXT("The counting extension exists"), bFound))
	{
		return true;
	}

	const TArray<ESceneUpdateHook> ExpectedHooks =
	{
		ESceneUpdateHook::PreSceneUpdate,
		ESceneUpdateHook::PostSceneLightsUpdate,
		ESceneUpdateHook::PostSceneUpdate,
		ESceneUpdateHook::PostStaticMeshUpdate,
		ESceneUpdateHook::PostGPUSceneUpdate,
	};

	TestEqual(TEXT("The scene update's scope runs the phase once"), PhaseDelta, 1);
	TestTrue(TEXT("The scene update runs each scene update hook for its scene once, in order"), Hooks == ExpectedHooks);
	TestFalse(TEXT("The render begin hook is not part of a scene update"), Hooks.Contains(ESceneUpdateHook::OnRenderBegin));
	TestEqual(TEXT("The command list scene update runs the phase once"), CommandListPhaseDelta, 1);
	TestEqual(TEXT("The scene update's scope runs the end phase once"), EndPhaseDelta, 1);
	TestEqual(TEXT("The command list scene update runs the end phase once"), CommandListEndPhaseDelta, 1);
	return true;
}

} // namespace RendererModuleExtensionTests

#endif // WITH_DEV_AUTOMATION_TESTS
