// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"
#include "RendererInterface.h"

namespace UE::Renderer::RendererModuleRegistrationTests
{
	int32 CreateCount = 0;

	IRendererModule* CountingCreateRendererModule()
	{
		++CreateCount;
		return FModuleManager::GetModulePtr<IRendererModule>(TEXT("Renderer"));
	}
}

// The renderer sets itself as the renderer module as it starts up, so getting it never calls the create function.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRendererModuleRegisteredTest, "System.Renderer.RendererModule.Registered", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRendererModuleRegisteredTest::RunTest(const FString& Parameters)
{
	using namespace UE::Renderer::RendererModuleRegistrationTests;

	IRendererModule* const LoadedModule = FModuleManager::GetModulePtr<IRendererModule>(TEXT("Renderer"));
	if (TestNotNull(TEXT("The renderer module is loaded"), LoadedModule))
	{
		CreateCount = 0;
		const FCreateRendererFunc PreviousCreateRendererFunc = SetCreateRendererFunc(&CountingCreateRendererModule);
		IRendererModule* const RendererModule = &GetRendererModule();
		SetCreateRendererFunc(PreviousCreateRendererFunc);

		TestTrue(TEXT("Engine registered the renderer creation function"), PreviousCreateRendererFunc != nullptr);
		if (PreviousCreateRendererFunc != nullptr)
		{
			TestTrue(TEXT("Engine returns the loaded renderer module"), PreviousCreateRendererFunc() == LoadedModule);
		}
		TestTrue(TEXT("GetRendererModule returns the loaded renderer module"), RendererModule == LoadedModule);
		TestEqual(TEXT("The renderer set itself, so the create function was not called"), CreateCount, 0);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
