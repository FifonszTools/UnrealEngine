// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "Scalability.h"

#include "TestHarness.h"

TEST_CASE("EngineCore::Scalability::A single quality level applies to every group and reads back", "[EngineCore][Scalability]")
{
	const Scalability::FQualityLevels Counts = Scalability::GetQualityLevelCounts();
	const int32 Groups[] = {
		Counts.ViewDistanceQuality, Counts.AntiAliasingQuality, Counts.ShadowQuality, Counts.GlobalIlluminationQuality,
		Counts.ReflectionQuality, Counts.PostProcessQuality, Counts.TextureQuality, Counts.EffectsQuality,
		Counts.FoliageQuality, Counts.ShadingQuality, Counts.LandscapeQuality,
	};
	int32 MinCount = MAX_int32;
	for (int32 Count : Groups)
	{
		REQUIRE(Count > 0);
		MinCount = FMath::Min(MinCount, Count);
	}

	SECTION("Every level that all groups have reads back as that level")
	{
		for (int32 Level = 0; Level < MinCount; ++Level)
		{
			Scalability::FQualityLevels Levels;
			Levels.SetFromSingleQualityLevel(Level);
			CHECK(Levels.GetSingleQualityLevel() == Level);
		}
	}

	SECTION("A level above every group clamps each group to its own top level")
	{
		Scalability::FQualityLevels Levels;
		Levels.SetFromSingleQualityLevel(100);
		CHECK(Levels.ViewDistanceQuality == Counts.ViewDistanceQuality - 1);
		CHECK(Levels.AntiAliasingQuality == Counts.AntiAliasingQuality - 1);
		CHECK(Levels.ShadowQuality == Counts.ShadowQuality - 1);
		CHECK(Levels.GlobalIlluminationQuality == Counts.GlobalIlluminationQuality - 1);
		CHECK(Levels.ReflectionQuality == Counts.ReflectionQuality - 1);
		CHECK(Levels.PostProcessQuality == Counts.PostProcessQuality - 1);
		CHECK(Levels.TextureQuality == Counts.TextureQuality - 1);
		CHECK(Levels.EffectsQuality == Counts.EffectsQuality - 1);
		CHECK(Levels.FoliageQuality == Counts.FoliageQuality - 1);
		CHECK(Levels.ShadingQuality == Counts.ShadingQuality - 1);
		CHECK(Levels.LandscapeQuality == Counts.LandscapeQuality - 1);
	}

	SECTION("One group set apart makes the levels custom")
	{
		Scalability::FQualityLevels Levels;
		Levels.SetFromSingleQualityLevel(0);
		REQUIRE(MinCount > 1);
		Levels.SetShadowQuality(1);
		CHECK(Levels.ShadowQuality == 1);
		CHECK(Levels.GetSingleQualityLevel() == -1);
	}
}

TEST_CASE("EngineCore::Scalability::Ini section names of quality levels", "[EngineCore][Scalability]")
{
	CHECK(Scalability::GetScalabilitySectionString(TEXT("ShadowQuality"), 0, 5) == TEXT("ShadowQuality@0"));
	CHECK(Scalability::GetScalabilitySectionString(TEXT("ShadowQuality"), 3, 5) == TEXT("ShadowQuality@3"));
	// The top level is Cine, whatever the count
	CHECK(Scalability::GetScalabilitySectionString(TEXT("ShadowQuality"), 4, 5) == TEXT("ShadowQuality@Cine"));
	CHECK(Scalability::GetScalabilitySectionString(TEXT("TextureQuality"), 2, 3) == TEXT("TextureQuality@Cine"));
	// Out-of-range levels clamp
	CHECK(Scalability::GetScalabilitySectionString(TEXT("ShadowQuality"), 9, 5) == TEXT("ShadowQuality@Cine"));
	CHECK(Scalability::GetScalabilitySectionString(TEXT("ShadowQuality"), -1, 5) == TEXT("ShadowQuality@0"));
}

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
