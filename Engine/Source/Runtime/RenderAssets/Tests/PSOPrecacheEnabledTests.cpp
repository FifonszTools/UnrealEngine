// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The PSO precache switches. Ini files and console commands set r.PSOPrecache.Mode by name, and change handlers bind to
// the exported variable, so both must reach the same console variable.

#if WITH_LOW_LEVEL_TESTS

#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "PSOPrecacheEnabled.h"
#include "TestHarness.h"

namespace UE::RenderAssets::Tests
{

TEST_CASE("RenderAssets::PSOPrecache::ModeVariable", "[RenderAssets][PSOPrecache]")
{
	IConsoleVariable* ModeByName = IConsoleManager::Get().FindConsoleVariable(TEXT("r.PSOPrecache.Mode"));
	REQUIRE(ModeByName != nullptr);
	CHECK(ModeByName == &*CVarPSOPrecacheMode);
}

TEST_CASE("RenderAssets::PSOPrecache::PrecacheSwitches", "[RenderAssets][PSOPrecache]")
{
	// Ini files set these by name, so they must be registered from this module.
	for (const TCHAR* Name : { TEXT("r.PSOPrecache.Components"), TEXT("r.PSOPrecache.Resources") })
	{
		IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
		REQUIRE(Variable != nullptr);
		CHECK((Variable->GetFlags() & ECVF_ReadOnly) != 0);
	}

	// Editors never precache.
	const bool bOldIsEditor = GIsEditor;
	ON_SCOPE_EXIT { GIsEditor = bOldIsEditor; };
	GIsEditor = true;
	CHECK_FALSE(IsComponentPSOPrecachingEnabled());
	CHECK_FALSE(IsResourcePSOPrecachingEnabled());
}

TEST_CASE("RenderAssets::PSOPrecache::Mode", "[RenderAssets][PSOPrecache]")
{
	// Set at the priority the variable already has: a lower one would be ignored, and a higher one would outlast the test
	const int32 OldValue = CVarPSOPrecacheMode->GetInt();
	const EConsoleVariableFlags OldSetBy = EConsoleVariableFlags(CVarPSOPrecacheMode->GetFlags() & ECVF_SetByMask);
	ON_SCOPE_EXIT { CVarPSOPrecacheMode->Set(OldValue, OldSetBy); };

	CVarPSOPrecacheMode->Set(0, OldSetBy);
	REQUIRE(CVarPSOPrecacheMode->GetInt() == 0);
	CHECK(GetPSOPrecacheMode() == EPSOPrecacheMode::PSO);
	CHECK_FALSE(IsPSOShaderPreloadingEnabled());

	CVarPSOPrecacheMode->Set(1, OldSetBy);
	REQUIRE(CVarPSOPrecacheMode->GetInt() == 1);
	CHECK(GetPSOPrecacheMode() == EPSOPrecacheMode::PreloadShader);

	// Values other than 1 mean full PSOs.
	CVarPSOPrecacheMode->Set(2, OldSetBy);
	REQUIRE(CVarPSOPrecacheMode->GetInt() == 2);
	CHECK(GetPSOPrecacheMode() == EPSOPrecacheMode::PSO);

	CHECK((CVarPSOPrecacheMode->GetFlags() & ECVF_SetByMask) == OldSetBy);
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
