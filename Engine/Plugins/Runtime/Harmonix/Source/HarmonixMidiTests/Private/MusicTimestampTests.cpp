// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "HarmonixMidi/BarMap.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace HarmonixMidiTests::MusicTimestampTests
{
	// Checks all six operators against the expected order of A and B: negative, zero or positive.
	void CheckOrder(FAutomationTestBase& Test, const FMusicTimestamp& A, const FMusicTimestamp& B, int32 Expected)
	{
		const FString What = FString::Printf(TEXT("(%d, %.3f) vs (%d, %.3f)"), A.Bar, A.Beat, B.Bar, B.Beat);
		Test.TestEqual(What + TEXT(" =="), A == B, Expected == 0);
		Test.TestEqual(What + TEXT(" !="), A != B, Expected != 0);
		Test.TestEqual(What + TEXT(" <"), A < B, Expected < 0);
		Test.TestEqual(What + TEXT(" <="), A <= B, Expected <= 0);
		Test.TestEqual(What + TEXT(" >"), A > B, Expected > 0);
		Test.TestEqual(What + TEXT(" >="), A >= B, Expected >= 0);
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FMusicTimestampOperatorsTest,
		"Harmonix.Midi.MusicTimestamp.Operators",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMusicTimestampOperatorsTest::RunTest(const FString&)
	{
		CheckOrder(*this, FMusicTimestamp(2, 1.5f), FMusicTimestamp(2, 1.5f), 0);
		CheckOrder(*this, FMusicTimestamp(2, 1.5f), FMusicTimestamp(2, 2.5f), -1);
		CheckOrder(*this, FMusicTimestamp(2, 2.5f), FMusicTimestamp(2, 1.5f), 1);

		// The bar decides before the beat does.
		CheckOrder(*this, FMusicTimestamp(1, 4.9f), FMusicTimestamp(2, 1.0f), -1);
		CheckOrder(*this, FMusicTimestamp(3, 1.0f), FMusicTimestamp(2, 4.9f), 1);
		CheckOrder(*this, FMusicTimestamp(0, 3.0f), FMusicTimestamp(1, 1.0f), -1);
		CheckOrder(*this, FMusicTimestamp(-1, 2.0f), FMusicTimestamp(0, 1.0f), -1);

		// Beats a hair apart are ordered, not equal.
		CheckOrder(*this, FMusicTimestamp(1, 1.0f), FMusicTimestamp(1, 1.005f), -1);
		CheckOrder(*this, FMusicTimestamp(1, 1.005f), FMusicTimestamp(1, 1.0f), 1);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FMusicTimestampHashTest,
		"Harmonix.Midi.MusicTimestamp.Hash",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMusicTimestampHashTest::RunTest(const FString&)
	{
		TestEqual(TEXT("equal timestamps hash alike"), GetTypeHash(FMusicTimestamp(3, 2.25f)), GetTypeHash(FMusicTimestamp(3, 2.25f)));

		TSet<FMusicTimestamp> Set;
		Set.Add(FMusicTimestamp(1, 1.0f));
		Set.Add(FMusicTimestamp(1, 1.0f));
		Set.Add(FMusicTimestamp(1, 1.005f));
		Set.Add(FMusicTimestamp(2, 1.0f));
		TestEqual(TEXT("a set keeps one entry per distinct timestamp"), Set.Num(), 3);
		return true;
	}
}

#endif
