// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "NiagaraRuntimeTestWorld.h"
#include "NiagaraSceneExtension.h"
#include "Engine/World.h"
#include "HAL/PlatformProcess.h"
#include "HAL/Thread.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraSceneExtensionWorkerLookupTest, "Niagara.Runtime.SceneExtension.WorkerLookup",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FNiagaraSceneExtensionWorkerLookupTest::RunTest(const FString& Parameters)
{
	// Renderers look the dispatcher up from game side worker tasks (parallel end of frame updates). Such a thread has no rendering
	// task tag, where IsInParallelRenderingThread ensures; a thread of its own is used because a task waited on here can run inline
	// on the game thread. The ensure fires once per process, so this only catches it when nothing tripped it earlier in the run.
	if (!FPlatformProcess::SupportsMultithreading())
	{
		AddInfo(TEXT("Skipped: without multithreading the thread's function never runs."));
		return true;
	}
	// Scenes take the setting when they are created.
	UE::Niagara::RuntimeTest::FNiagaraScopedConsoleVariable EnableSceneExtension(TEXT("fx.SceneExtension.Enable"), TEXT("1"));
	UE::Niagara::RuntimeTest::FNiagaraRuntimeTestWorld TestWorld(EWorldType::Game, false);
	UWorld* World = TestWorld.GetWorld();
	if (!TestNotNull(TEXT("The test world is created"), World) || !TestNotNull(TEXT("The test world has a scene"), World->Scene))
	{
		return false;
	}
	FSceneInterface* Scene = World->Scene;
	FNiagaraGpuComputeDispatch* GameThreadDispatcher = FNiagaraSceneExtension::FindDispatcher(*Scene);
	if (!TestTrue(TEXT("The scene extension owns the world's dispatcher"), GameThreadDispatcher != nullptr))
	{
		return false;
	}

	FNiagaraGpuComputeDispatch* WorkerDispatcher = nullptr;
	FThread Worker(TEXT("NiagaraSceneExtensionLookupTest"), [Scene, &WorkerDispatcher]()
	{
		WorkerDispatcher = FNiagaraSceneExtension::FindDispatcher(*Scene);
	});
	Worker.Join();
	TestTrue(TEXT("A thread that is neither the game thread nor a rendering thread finds the same dispatcher"), WorkerDispatcher == GameThreadDispatcher);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
