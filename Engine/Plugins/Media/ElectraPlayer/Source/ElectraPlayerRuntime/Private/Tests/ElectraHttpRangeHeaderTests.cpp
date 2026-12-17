// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Utilities/HttpRangeHeader.h"

/*********************************************************************************************************************/
// FHttpRange::Set() with a range string that has no start value ("-end").
// The header marks this form as "-end": the range runs from the first byte of the resource up to and including "end".
// Segment readers pass manifest range strings straight into Set(), so this form can come from stream data.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHttpRangeSetWithoutStartTest, "Media.Electra.Contract.HTTPStream.RangeWithoutStartBeginsAtZero", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHttpRangeSetWithoutStartTest::RunTest(const FString& Parameters)
{
	ElectraHTTPStream::FHttpRange Range;

	// Start from a closed range so that a stale start value would show.
	Range.Set(TEXT("100-199"));
	Range.Set(TEXT("-499"));
	TestEqual(TEXT("A range without a start begins at byte 0"), Range.GetStart(), (int64)0);
	TestEqual(TEXT("The value after the dash is the inclusive end"), Range.GetEndIncluding(), (int64)499);
	TestEqual(TEXT("Byte count includes byte 0 and the end byte"), Range.GetNumberOfBytes(), (int64)500);
	TestTrue(TEXT("The range is set"), Range.IsSet());
	TestFalse(TEXT("The range has an end, so it is not open ended"), Range.IsOpenEnded());
	TestFalse(TEXT("A range with an end is not the whole document"), Range.IsEverything());
	TestEqual(TEXT("Request header value"), Range.GetString(true), FString(TEXT("bytes=0-499")));

	// 64-bit end values must not be truncated.
	Range.Set(TEXT("-5000000000"));
	TestEqual(TEXT("64-bit end value"), Range.GetEndIncluding(), (int64)5000000000LL);
	TestEqual(TEXT("64-bit request header value"), Range.GetString(), FString(TEXT("0-5000000000")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
