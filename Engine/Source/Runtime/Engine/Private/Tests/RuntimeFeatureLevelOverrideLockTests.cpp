// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/Engine.h"
#include "RHIFeatureLevel.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRuntimeFeatureLevelOverrideLockedByEngineTest,
	"System.Engine.RuntimeFeatureLevelOverride.LockedOnceEngineExists",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FRuntimeFeatureLevelOverrideLockedByEngineTest::RunTest(const FString& Parameters)
{
	// Catches an engine that no longer locks the boot feature-level override, which would let material shader map lookups
	// drop the override the running engine draws with.
	UTEST_NOT_NULL(TEXT("GEngine"), GEngine);
	UTEST_TRUE(TEXT("Boot feature-level override is locked"), FRuntimeFeatureLevelOverrideState::IsLocked());
	return true;
}

#endif
