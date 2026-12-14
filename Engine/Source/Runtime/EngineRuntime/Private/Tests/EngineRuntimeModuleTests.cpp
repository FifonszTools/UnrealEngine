// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "EngineRuntimeModule.h"
#include "RHIShaderPlatform.h"
#include "Scalability.h"

/**
 * The editor's scalability preview caches are keyed by the RHI's shader platform once the RHI started, as when
 * Scalability read it itself, and a default handed over later doesn't replace a preview platform the editor set.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEngineRuntimeScalabilityShaderPlatformTest, "System.Engine.EngineRuntime.ScalabilityShaderPlatform",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FEngineRuntimeScalabilityShaderPlatformTest::RunTest(const FString& Parameters)
{
	const bool bPreviewActive = Scalability::IsPreviewPlatformActive && Scalability::IsPreviewPlatformActive();
	if (!bPreviewActive)
	{
		// Catches: EngineRuntime's step after Steps::DynamicRHI not running, which leaves the preview caches unkeyed
		TestEqual(TEXT("Without a preview, the scalability shader platform is the RHI's"), Scalability::GetScalabilityShaderPlatform(), GMaxRHIShaderPlatform);
	}

	const EShaderPlatform Before = Scalability::GetScalabilityShaderPlatform();
	const EShaderPlatform Other = GMaxRHIShaderPlatform == SP_VULKAN_SM5 ? SP_PCD3D_SM5 : SP_VULKAN_SM5;
	Scalability::SetDefaultShaderPlatform(Other);
	const EShaderPlatform After = Scalability::GetScalabilityShaderPlatform();
	FEngineRuntimeModule::Get().OnRHIInitialized();

	// The editor sets a preview platform through ChangeScalabilityPreviewPlatform, also when it switches back to none
	if (Before == GMaxRHIShaderPlatform && !bPreviewActive && After == Other)
	{
		TestEqual(TEXT("OnRHIInitialized hands the RHI's platform over again"), Scalability::GetScalabilityShaderPlatform(), GMaxRHIShaderPlatform);
	}
	else
	{
		// Catches: a default that replaces the platform of a preview the editor set
		TestEqual(TEXT("A preview platform set by the editor stays the key"), After, Before);
		TestEqual(TEXT("and stays so after OnRHIInitialized"), Scalability::GetScalabilityShaderPlatform(), Before);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
