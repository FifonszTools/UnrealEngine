// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "MediaSourceOptions.h"

/**
 * The sequencer media section compares the cache settings it reads back from the player with the
 * settings of the player proxy, and reopens the media when they differ. The comparison must see a
 * change of the override flag or of the look-ahead time, must ignore float noise below the engine's
 * small-number tolerance, and inequality must be the exact negation of equality.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSourceCacheSettingsComparisonTest, "Media.Assets.Contract.SourceCacheSettings.ComparisonUsesOverrideAndNearlyEqualLookAhead", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMediaSourceCacheSettingsComparisonTest::RunTest(const FString& Parameters)
{
	const FMediaSourceCacheSettings Defaults;

	FMediaSourceCacheSettings SameValues;
	SameValues.bOverride = Defaults.bOverride;
	SameValues.TimeToLookAhead = Defaults.TimeToLookAhead;
	TestTrue(TEXT("Settings with the same values are equal"), Defaults == SameValues);
	TestFalse(TEXT("Settings with the same values are not unequal"), Defaults != SameValues);

	FMediaSourceCacheSettings OverrideOn;
	OverrideOn.bOverride = !Defaults.bOverride;
	OverrideOn.TimeToLookAhead = Defaults.TimeToLookAhead;
	TestFalse(TEXT("A different override flag makes the settings unequal"), Defaults == OverrideOn);
	TestTrue(TEXT("A different override flag is reported by operator!="), Defaults != OverrideOn);
	TestFalse(TEXT("The comparison is symmetric for the override flag"), OverrideOn == Defaults);

	FMediaSourceCacheSettings LongerLookAhead;
	LongerLookAhead.bOverride = Defaults.bOverride;
	LongerLookAhead.TimeToLookAhead = Defaults.TimeToLookAhead + 0.05f;
	TestFalse(TEXT("A different look-ahead time makes the settings unequal"), Defaults == LongerLookAhead);
	TestTrue(TEXT("A different look-ahead time is reported by operator!="), Defaults != LongerLookAhead);

	// The difference is below the default tolerance of FMath::IsNearlyEqual (1e-8), but not zero.
	FMediaSourceCacheSettings ZeroLookAhead;
	ZeroLookAhead.bOverride = true;
	ZeroLookAhead.TimeToLookAhead = 0.0f;
	FMediaSourceCacheSettings TinyLookAhead;
	TinyLookAhead.bOverride = true;
	TinyLookAhead.TimeToLookAhead = 5.0e-9f;
	if (ZeroLookAhead.TimeToLookAhead == TinyLookAhead.TimeToLookAhead)
	{
		AddError(TEXT("The test setup failed: the two look-ahead times are the same"));
		return false;
	}
	TestTrue(TEXT("Look-ahead times that differ by less than the tolerance are equal"), ZeroLookAhead == TinyLookAhead);
	TestFalse(TEXT("Look-ahead times that differ by less than the tolerance are not unequal"), ZeroLookAhead != TinyLookAhead);

	FMediaSourceCacheSettings TinyLookAheadNoOverride = TinyLookAhead;
	TinyLookAheadNoOverride.bOverride = false;
	TestTrue(TEXT("The override flag still counts when the look-ahead times are nearly equal"), ZeroLookAhead != TinyLookAheadNoOverride);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
