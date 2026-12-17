// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The static mesh min-LOD settings. Ini files, scalability and console commands set the variables by name, and the code reads
// GetMinLodQualityLevel and GUseMobileLODBiasOnDesktopES31, so both must reach the same console variable without Engine.

#if WITH_LOW_LEVEL_TESTS

#include "Engine/StaticMeshMinLODSettings.h"
#include "Engine/StreamableRenderAsset.h"
#include "HAL/IConsoleManager.h"
#include "TestHarness.h"

namespace UE::RenderAssets::Tests
{

// Sets a variable at console priority for the test and removes exactly that entry at the end, which brings back the value and
// priority history below it. A variable that already holds a console value gets that value back directly.
struct FScopedTestConsoleValue
{
	explicit FScopedTestConsoleValue(IConsoleVariable* InVariable)
		: Variable(InVariable)
		, OldValue(InVariable->GetInt())
		, bHadConsoleValue(EConsoleVariableFlags(InVariable->GetFlags() & ECVF_SetByMask) == ECVF_SetByConsole)
	{
	}

	~FScopedTestConsoleValue()
	{
		if (bHadConsoleValue)
		{
			Variable->Set(OldValue, ECVF_SetByConsole);
		}
		else
		{
			Variable->Unset(ECVF_SetByConsole);
		}
	}

	void Set(int32 Value)
	{
		Variable->Set(Value, ECVF_SetByConsole);
	}

	IConsoleVariable* Variable;
	int32 OldValue;
	bool bHadConsoleValue;
};

TEST_CASE("RenderAssets::StaticMeshMinLODSettings::MinLodQualityLevel", "[RenderAssets][StaticMeshMinLODSettings]")
{
	using UE::StaticMesh::FStaticMeshMinLODSettings;

	IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(FStaticMeshMinLODSettings::MinLodQualityLevelCVarName);
	REQUIRE(Variable != nullptr);
	// Catches: the variable losing its scalability flag, so the ViewDistanceQuality section stops setting it
	CHECK((Variable->GetFlags() & ECVF_Scalability) != 0);
	CHECK(FCString::Strcmp(FStaticMeshMinLODSettings::MinLodQualityLevelScalabilitySection, TEXT("ViewDistanceQuality")) == 0);

	const int32 OldValue = Variable->GetInt();
	const EConsoleVariableFlags OldSetBy = EConsoleVariableFlags(Variable->GetFlags() & ECVF_SetByMask);
	{
		FScopedTestConsoleValue TestValue(Variable);

		// Catches: GetMinLodQualityLevel reading a different value than the console variable
		for (const int32 Value : { 2, -1 })
		{
			TestValue.Set(Value);
			REQUIRE(Variable->GetInt() == Value);
			CHECK(FStaticMeshMinLODSettings::GetMinLodQualityLevel() == Value);
		}
	}

	// Catches: the test leaving its own value or priority behind for the tests that run after it
	CHECK(Variable->GetInt() == OldValue);
	CHECK(EConsoleVariableFlags(Variable->GetFlags() & ECVF_SetByMask) == OldSetBy);
}

#if PLATFORM_DESKTOP
TEST_CASE("RenderAssets::StaticMeshMinLODSettings::UseMobileLODBiasOnDesktopES31", "[RenderAssets][StaticMeshMinLODSettings]")
{
	IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Streaming.UseMobileLODBiasOnDesktopES31"));
	REQUIRE(Variable != nullptr);

	FScopedTestConsoleValue TestValue(Variable);

	// Catches: the exported global and the console variable being two different values
	for (const int32 Value : { 0, 1 })
	{
		TestValue.Set(Value);
		REQUIRE(Variable->GetInt() == Value);
		CHECK(GUseMobileLODBiasOnDesktopES31 == Value);
	}
}
#endif

TEST_CASE("RenderAssets::StaticMeshMinLODSettings::FlushAsyncStreamingWorkWithoutHost", "[RenderAssets][StaticMeshMinLODSettings]")
{
	// Catches: a flush that dereferences the streaming host in a process where nothing above RenderAssets registered one
	UStreamableRenderAsset::FlushAsyncStreamingWork();
	SUCCEED();
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
