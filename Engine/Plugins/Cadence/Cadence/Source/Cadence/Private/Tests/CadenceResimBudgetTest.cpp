// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceResimBudget.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceFrameBudgetSecondsTest, "Cadence.Unit.ResimBudget.FrameBudgetSeconds", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceFrameBudgetSecondsTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("milliseconds as seconds"), UE::Cadence::ResimBudget::FrameBudgetSeconds(20.0f), 0.02);
	TestEqual(TEXT("0 is no budget"), UE::Cadence::ResimBudget::FrameBudgetSeconds(0.0f), 0.0);
	TestEqual(TEXT("a negative value is no budget"), UE::Cadence::ResimBudget::FrameBudgetSeconds(-1.0f), 0.0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceResimBudgetSecondsTest, "Cadence.Unit.ResimBudget.ResimBudgetSeconds", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceResimBudgetSecondsTest::RunTest(const FString& Parameters)
{
	/** 33.3 ms budget, 10 ms spent, 1 ms reserve: 22.3 ms left. */
	TestTrue(TEXT("what the frame has left less the reserve"), FMath::IsNearlyEqual(UE::Cadence::ResimBudget::ResimBudgetSeconds(1.0 / 30.0, 0.010, 1.0f, 2.0f), 1.0 / 30.0 - 0.011, 1e-9));
	TestEqual(TEXT("a frame past its budget still gets the floor"), UE::Cadence::ResimBudget::ResimBudgetSeconds(1.0 / 30.0, 0.050, 1.0f, 2.0f), 0.002);
	TestEqual(TEXT("a floor of 0 leaves nothing"), UE::Cadence::ResimBudget::ResimBudgetSeconds(1.0 / 30.0, 0.050, 1.0f, 0.0f), 0.0);
	TestEqual(TEXT("a negative spend counts as none"), UE::Cadence::ResimBudget::ResimBudgetSeconds(0.020, -1.0, 0.0f, 0.0f), 0.020);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceGroupFramesForTest, "Cadence.Unit.ResimBudget.GroupFramesFor", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceGroupFramesForTest::RunTest(const FString& Parameters)
{
	/** 10 frames left, a 1 ms step and 4 ms left: 4 steps for 10 frames fold 3 at a time. */
	TestEqual(TEXT("the even spread over the steps the budget pays for"), UE::Cadence::ResimBudget::GroupFramesFor(0.004, 0.001, 10), 3);
	TestEqual(TEXT("a step that grew dearer folds more"), UE::Cadence::ResimBudget::GroupFramesFor(0.004, 0.0015, 10), 5);
	TestEqual(TEXT("a step that got cheaper folds less"), UE::Cadence::ResimBudget::GroupFramesFor(0.004, 0.0005, 10), 2);
	TestEqual(TEXT("enough budget for every frame folds nothing"), UE::Cadence::ResimBudget::GroupFramesFor(0.010, 0.001, 10), 1);
	TestEqual(TEXT("a budget already spent folds the rest into one step"), UE::Cadence::ResimBudget::GroupFramesFor(0.0, 0.001, 10), 10);
	TestEqual(TEXT("one frame left is one step"), UE::Cadence::ResimBudget::GroupFramesFor(0.0, 0.001, 1), 1);
	TestEqual(TEXT("no cost sample folds nothing"), UE::Cadence::ResimBudget::GroupFramesFor(0.001, 0.0, 10), 1);
	/** The sequence the rule produces on 10 frames with 4 affordable steps, re-sized after every step at the same cost: 3, 3, 2, 2. */
	int32 Left = 10;
	double Budget = 0.004;
	TArray<int32> Groups;
	while (Left > 0)
	{
		const int32 Group = UE::Cadence::ResimBudget::GroupFramesFor(Budget, 0.001, static_cast<uint64>(Left));
		Groups.Add(Group);
		Left -= Group;
		Budget -= 0.001;
	}
	TestEqual(TEXT("four steps"), Groups.Num(), 4);
	if (Groups.Num() == 4)
	{
		TestEqual(TEXT("first group"), Groups[0], 3);
		TestEqual(TEXT("second group"), Groups[1], 3);
		TestEqual(TEXT("third group"), Groups[2], 2);
		TestEqual(TEXT("fourth group"), Groups[3], 2);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceLastFrameUnderTimeCapTest, "Cadence.Unit.ResimBudget.LastFrameUnderTimeCap", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceLastFrameUnderTimeCapTest::RunTest(const FString& Parameters)
{
	auto Dt33 = [](uint64) { return 1.0 / 30.0; };
	/** Three 33 ms frames fit a cap of three steps at 30 Hz; the fourth does not. */
	TestEqual(TEXT("three frames under a three-step cap"), UE::Cadence::ResimBudget::LastFrameUnderTimeCap(10, 20, Dt33, 3.0 / 30.0), static_cast<uint64>(12));
	TestEqual(TEXT("a group never passes the last frame asked for"), UE::Cadence::ResimBudget::LastFrameUnderTimeCap(10, 11, Dt33, 3.0 / 30.0), static_cast<uint64>(11));
	TestEqual(TEXT("a frame longer than the cap stands alone"), UE::Cadence::ResimBudget::LastFrameUnderTimeCap(10, 20, [](uint64) { return 0.4; }, 0.1), static_cast<uint64>(10));
	TestEqual(TEXT("no cap folds nothing"), UE::Cadence::ResimBudget::LastFrameUnderTimeCap(10, 20, Dt33, 0.0), static_cast<uint64>(10));
	/** Mixed frames: 10 ms, 50 ms, 30 ms, 30 ms under a 100 ms cap fold the first three. */
	auto Mixed = [](uint64 Frame) { return Frame == 10 ? 0.010 : (Frame == 11 ? 0.050 : 0.030); };
	TestEqual(TEXT("mixed frames fold while their sum fits"), UE::Cadence::ResimBudget::LastFrameUnderTimeCap(10, 13, Mixed, 0.100), static_cast<uint64>(12));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceFewestStepsTest, "Cadence.Unit.ResimBudget.FewestSteps", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceFewestStepsTest::RunTest(const FString& Parameters)
{
	/** Two accurate frames, 10 more frames of 33 ms (0.333 s) under a 100 ms cap: 2 + 4 steps. */
	TestEqual(TEXT("the accurate head plus the capped remainder"), UE::Cadence::ResimBudget::FewestSteps(2, 12, 10.0 / 30.0, 0.1), 6);
	TestEqual(TEXT("fewer frames than the head is the frames"), UE::Cadence::ResimBudget::FewestSteps(2, 1, 1.0 / 30.0, 0.1), 1);
	TestEqual(TEXT("no cap folds the remainder into one step"), UE::Cadence::ResimBudget::FewestSteps(2, 12, 10.0 / 30.0, 0.0), 3);
	TestEqual(TEXT("the remainder never takes more steps than it has frames"), UE::Cadence::ResimBudget::FewestSteps(0, 3, 10.0, 0.1), 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceFewestStepsPackedTest, "Cadence.Unit.ResimBudget.FewestStepsPacked", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceFewestStepsPackedTest::RunTest(const FString& Parameters)
{
	/** Five frames of 40 ms under a 100 ms cap pack in pairs: 2 + 2 + 1 frames, three steps, where the seconds alone (200 ms) would say two. */
	auto Forty = [](uint64) { return 0.04; };
	TestEqual(TEXT("whole frames pack under the cap"), UE::Cadence::ResimBudget::FewestStepsPacked(0, 10, 14, Forty, 0.1), 3);
	TestTrue(TEXT("the packed count never undercuts the seconds bound"), UE::Cadence::ResimBudget::FewestStepsPacked(0, 10, 14, Forty, 0.1) >= UE::Cadence::ResimBudget::FewestSteps(0, 5, 0.2, 0.1));
	TestEqual(TEXT("the accurate head goes frame by frame before the packing"), UE::Cadence::ResimBudget::FewestStepsPacked(2, 10, 14, Forty, 0.1), 4);
	/** Frames longer than the cap are groups of their own. */
	auto Long = [](uint64) { return 0.15; };
	TestEqual(TEXT("a frame past the cap is its own step"), UE::Cadence::ResimBudget::FewestStepsPacked(0, 1, 3, Long, 0.1), 3);
	TestEqual(TEXT("no cap folds the rest into one step"), UE::Cadence::ResimBudget::FewestStepsPacked(2, 10, 21, Forty, 0.0), 3);
	TestEqual(TEXT("fewer frames than the head is the frames"), UE::Cadence::ResimBudget::FewestStepsPacked(2, 7, 7, Forty, 0.1), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadencePressureTest, "Cadence.Unit.ResimBudget.Pressure", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadencePressureTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("an empty bucket"), UE::Cadence::ResimBudget::Pressure(0.0, 10.0), 0.0);
	TestEqual(TEXT("half full"), UE::Cadence::ResimBudget::Pressure(5.0, 10.0), 0.5);
	TestEqual(TEXT("full, and past full, is 1"), UE::Cadence::ResimBudget::Pressure(12.0, 10.0), 1.0);
	TestEqual(TEXT("no capacity is no pressure"), UE::Cadence::ResimBudget::Pressure(3.0, 0.0), 0.0);
	TestEqual(TEXT("a negative level is empty"), UE::Cadence::ResimBudget::Pressure(-1.0, 10.0), 0.0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceMaxStepSecondsFromTest, "Cadence.Unit.ResimBudget.MaxStepSecondsFrom", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceMaxStepSecondsFromTest::RunTest(const FString& Parameters)
{
	TestTrue(TEXT("75 ms"), FMath::IsNearlyEqual(UE::Cadence::ResimBudget::MaxStepSecondsFrom(75.0f), 0.075, 1e-9));
	TestEqual(TEXT("0 is no cap"), UE::Cadence::ResimBudget::MaxStepSecondsFrom(0.0f), TNumericLimits<double>::Max());
	TestEqual(TEXT("a negative cap is no cap"), UE::Cadence::ResimBudget::MaxStepSecondsFrom(-1.0f), TNumericLimits<double>::Max());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
