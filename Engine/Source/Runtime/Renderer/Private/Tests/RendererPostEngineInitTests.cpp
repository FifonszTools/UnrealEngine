// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Misc/CoreDelegates.h"
#include "RayTracing/RayTracingGeometryManager.h"
#include "RendererModule.h"

namespace RendererPostEngineInitTests
{

constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

// Remove finds a handle only while it is still in the delegate; it also takes it out, so a failing check leaves nothing behind.
bool IsStillRegistered(FDelegateHandle Handle)
{
	return Handle.IsValid() && FCoreDelegates::GetOnPostEngineInit().Remove(Handle);
}

} // namespace RendererPostEngineInitTests

// The engine has already broadcast PostEngineInit when automation runs, so the callbacks these tests register never run.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRendererPostEngineInitHooksRemovedTest, "System.Renderer.Module.PostEngineInit.HooksRemoved", RendererPostEngineInitTests::TestFlags)

bool FRendererPostEngineInitHooksRemovedTest::RunTest(const FString& Parameters)
{
	using namespace RendererPostEngineInitTests;

	// Covers what Unregister removes; ShutdownModule calls it.
	FRendererPostEngineInitHooks Hooks;
	Hooks.Register(/*bPreparePathTracing*/ true, /*bInitDebugViewExtensions*/ true);
	const FDelegateHandle PreparePathTracingHandle = Hooks.PreparePathTracingHandle;
	const FDelegateHandle InitDebugViewExtensionsHandle = Hooks.InitDebugViewExtensionsHandle;
#if RHI_RAYTRACING && WITH_EDITOR
	TestTrue(TEXT("PreparePathTracingRTPSO is registered"), PreparePathTracingHandle.IsValid());
#endif
	TestTrue(TEXT("InitDebugViewExtensions is registered"), InitDebugViewExtensionsHandle.IsValid());

	Hooks.Unregister();
	TestFalse(TEXT("PreparePathTracingRTPSO is removed"), IsStillRegistered(PreparePathTracingHandle));
	TestFalse(TEXT("InitDebugViewExtensions is removed"), IsStillRegistered(InitDebugViewExtensionsHandle));
	return true;
}

#if RHI_RAYTRACING && CSV_PROFILER_STATS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRayTracingGeometryManagerPostEngineInitRemovedTest, "System.Renderer.Module.PostEngineInit.RayTracingGeometryManagerRemoved", RendererPostEngineInitTests::TestFlags)

bool FRayTracingGeometryManagerPostEngineInitRemovedTest::RunTest(const FString& Parameters)
{
	using namespace RendererPostEngineInitTests;

	FDelegateHandle Handle;
	{
		FRayTracingGeometryManager Manager;
		Handle = Manager.GetPostEngineInitHandleForTest();
		TestTrue(TEXT("The manager registers its PostEngineInit work"), Handle.IsValid());
	}

	TestFalse(TEXT("The manager's PostEngineInit work is removed with it"), IsStillRegistered(Handle));
	return true;
}

#endif // RHI_RAYTRACING && CSV_PROFILER_STATS

#endif // WITH_DEV_AUTOMATION_TESTS
