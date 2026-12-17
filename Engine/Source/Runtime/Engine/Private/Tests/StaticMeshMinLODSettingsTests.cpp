// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/StaticMeshMinLODSettings.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

// Defined in StaticMeshComponent.cpp.
extern FDelegateHandle GStaticMeshMinLodQualityLevelBinding;
extern FDelegateHandle GStaticMeshUseMobileLODBiasBinding;
void InitStaticMeshQualityLevelCVarBindings();
void ShutdownStaticMeshQualityLevelCVarBindings();

// The min-LOD console variables live in RenderAssets with no callback; the engine binds the one that recreates the components' render state.
// Other listeners can bind these variables too, so the test looks for the engine's own handles in each delegate rather than calling IsBound().
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshMinLODCVarCallbacksTest, "System.Engine.StaticMesh.MinLODCVarCallbacks",
	EAutomationTestFlags::EngineFilter | EAutomationTestFlags_ApplicationContextMask)

bool FStaticMeshMinLODCVarCallbacksTest::RunTest(const FString& Parameters)
{
	IConsoleVariable* MinLodQualityLevel = IConsoleManager::Get().FindConsoleVariable(UE::StaticMesh::FStaticMeshMinLODSettings::MinLodQualityLevelCVarName);
	TestNotNull(TEXT("r.StaticMesh.MinLodQualityLevel is registered"), MinLodQualityLevel);
#if PLATFORM_DESKTOP
	IConsoleVariable* UseMobileLODBias = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Streaming.UseMobileLODBiasOnDesktopES31"));
	TestNotNull(TEXT("r.Streaming.UseMobileLODBiasOnDesktopES31 is registered"), UseMobileLODBias);
#endif

	// Remove reports whether the handle was in the delegate; the bindings are restored right after.
	const bool bMinLodQualityLevelBound = MinLodQualityLevel && GStaticMeshMinLodQualityLevelBinding.IsValid() && MinLodQualityLevel->OnChangedDelegate().Remove(GStaticMeshMinLodQualityLevelBinding);
#if PLATFORM_DESKTOP
	const bool bUseMobileLODBiasBound = UseMobileLODBias && GStaticMeshUseMobileLODBiasBinding.IsValid() && UseMobileLODBias->OnChangedDelegate().Remove(GStaticMeshUseMobileLODBiasBinding);
#endif
	ShutdownStaticMeshQualityLevelCVarBindings();
	InitStaticMeshQualityLevelCVarBindings();

	// Catches: a scalability change of the min-LOD quality level that leaves the components on their old LOD
	TestTrue(TEXT("r.StaticMesh.MinLodQualityLevel has the engine's change callback"), bMinLodQualityLevelBound);
#if PLATFORM_DESKTOP
	// Catches: switching the mobile LOD bias in ES3.1 preview without recreating the components it changes
	TestTrue(TEXT("r.Streaming.UseMobileLODBiasOnDesktopES31 has the engine's change callback"), bUseMobileLODBiasBound);
#endif

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
