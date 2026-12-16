// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "IMediaTimeSource.h"
#include "Math/NumericLimits.h"
#include "Misc/Timespan.h"

namespace UE::Media::TimeStampTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaTimeStampMakeIndexValueNonNegativeLoopTest, "Media.Core.Contract.TimeStamp.MakeIndexValuePacksNonNegativeLoopIndices", UE::Media::TimeStampTests::TestFlags)
bool FMediaTimeStampMakeIndexValueNonNegativeLoopTest::RunTest(const FString& Parameters)
{
	// MakeIndexValue builds the packed value that the packed constructor and SetTimeAndIndexValue take: the sequence index in the
	// high 32 bits and the loop index in the low 32 bits. Players count loops up from zero in forward play, so this covers every
	// sequence index with a non-negative loop index.
	TestEqual(TEXT("The sequence index is the high word and the loop index the low word"), FMediaTimeStamp::MakeIndexValue(3, 2), (int64(3) << 32) | int64(2));

	const int32 SequenceValues[] = { 0, 1, 3, MAX_int32, -1, MIN_int32 };
	const int32 LoopValues[] = { 0, 1, 7, MAX_int32 };
	for (int32 Sequence : SequenceValues)
	{
		for (int32 Loop : LoopValues)
		{
			const int64 Made = FMediaTimeStamp::MakeIndexValue(Sequence, Loop);
			const FString What = FString::Printf(TEXT("sequence %d, loop %d"), Sequence, Loop);
			TestEqual(What + TEXT(": MakeIndexValue equals the stamp's GetIndexValue"), Made, FMediaTimeStamp(FTimespan::Zero(), Sequence, Loop).GetIndexValue());

			const FMediaTimeStamp Rebuilt(FTimespan::FromSeconds(1.0), Made);
			TestEqual(What + TEXT(": the packed constructor gets the sequence index back"), Rebuilt.GetSequenceIndex(), Sequence);
			TestEqual(What + TEXT(": the packed constructor gets the loop index back"), Rebuilt.GetLoopIndex(), Loop);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaTimeStampDifferenceUnambiguousOrderTest, "Media.Core.Contract.TimeStamp.DifferenceSaturatesWhenBothIndicesAgreeOnOrder", UE::Media::TimeStampTests::TestFlags)
bool FMediaTimeStampDifferenceUnambiguousOrderTest::RunTest(const FString& Parameters)
{
	// IMediaTimeSource.h: time values from different sequences or loops are not comparable and the comparison operators order by
	// playback. The difference of two such stamps saturates: MaxValue when the left stamp is later in playback, MinValue when it is
	// earlier. These cases have the sequence index and the loop index agreeing on the order (the cases where they disagree are a
	// known bug covered by another test).
	struct FCase
	{
		const TCHAR* What;
		FMediaTimeStamp Left;
		FMediaTimeStamp Right;
		FTimespan Expected;
	};
	const FCase Cases[] =
	{
		{ TEXT("A later sequence with a later loop minus an earlier stamp"), FMediaTimeStamp(FTimespan::FromSeconds(0.5), 2, 4), FMediaTimeStamp(FTimespan::FromSeconds(9.0), 1, 3), FTimespan::MaxValue() },
		{ TEXT("A later sequence with the same loop minus an earlier stamp"), FMediaTimeStamp(FTimespan::FromSeconds(0.5), 6, 0), FMediaTimeStamp(FTimespan::FromSeconds(9.0), 5, 0), FTimespan::MaxValue() },
		{ TEXT("A later loop in the same sequence minus an earlier loop"), FMediaTimeStamp(FTimespan::FromSeconds(0.1), 4, 3), FMediaTimeStamp(FTimespan::FromSeconds(3.0), 4, 2), FTimespan::MaxValue() },
		{ TEXT("An earlier sequence with an earlier loop minus a later stamp"), FMediaTimeStamp(FTimespan::FromSeconds(9.0), 1, 0), FMediaTimeStamp(FTimespan::FromSeconds(0.5), 2, 1), FTimespan::MinValue() },
		{ TEXT("An earlier stamp minus one far later in both indices"), FMediaTimeStamp(FTimespan::FromSeconds(9.0), 0, 0), FMediaTimeStamp(FTimespan::FromSeconds(0.5), MAX_int32 - 1, 100), FTimespan::MinValue() },
	};
	for (const FCase& Case : Cases)
	{
		const FTimespan Difference = (Case.Left - Case.Right).Time;
		TestEqual(FString(Case.What) + TEXT(": saturated difference"), Difference, Case.Expected);
		// The sign of the saturated difference must agree with the playback order the comparison operators report.
		TestEqual(FString(Case.What) + TEXT(": saturation direction matches operator>"), Difference == FTimespan::MaxValue(), Case.Left > Case.Right);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
