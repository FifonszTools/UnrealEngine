// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Cadence.Unit.ResimSpread: the pure functions that plan a ResimSpread (the slice allowance, the slices allowed, the whole steps a budget pays,
// the group a step folds and where a slice ends), and the slice shapes they give for a set of frame rates, step costs and limits.

#include "Cadence/CadenceResimBudget.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::Cadence::Tests::Private::ResimSpreadPlan
{
	/** One resim to plan: the frame's own time, what a step and a slice cost on the wall clock, and the limits. */
	struct FPlanCase
	{
		double BaseFrameMs = 33.3;
		double StepMs = 3.0;
		double OverheadMs = 1.0;
		float MaxMs = 100.0f;
		int32 MaxFrames = 0;
		float Fraction = 0.5f;
		double FrameBudgetMs = 33.0;
		double MaxStepMs = 300.0;
		int32 AccurateHeadFrames = 1;
	};

	/** Plans a resim of Depth frames step by step, as the driver does from the same functions, every frame as long as the base frame; the groups of each slice as "1+3+3 | 3+3+3". */
	FString Plan(int32 Depth, const FPlanCase& Case)
	{
		using namespace UE::Cadence::ResimBudget;
		const double BaseFrameSeconds = Case.BaseFrameMs * 0.001;
		const double StepSeconds = Case.StepMs * 0.001;
		const double SliceWallSeconds = SliceAllowanceSeconds(BaseFrameSeconds, Case.Fraction, Case.FrameBudgetMs * 0.001, 2.0f);
		const int32 WallStepsLater = FMath::Max(StepsAffordable(SliceWallSeconds - Case.OverheadMs * 0.001, StepSeconds), 1);
		/** A budget that pays for no step takes no slice away. */
		const int32 Allowed = SlicesAllowed(Case.MaxMs, Case.MaxFrames, BaseFrameSeconds, 0.0);
		/** No group stands for more recorded time than the cap. */
		const uint64 CapFrames = (Case.MaxStepMs > 0.0) ? static_cast<uint64>(FMath::Max(FMath::FloorToDouble(Case.MaxStepMs / Case.BaseFrameMs + 1e-9), 1.0)) : MAX_uint64;

		FString Shape;
		uint64 FramesLeft = static_cast<uint64>(Depth);
		int32 StepsDoneInResim = 0;
		for (int32 Slice = 0; FramesLeft > 0 && Slice < 400; ++Slice)
		{
			FCadenceSliceSteps Steps;
			Steps.SlicesLeft = FMath::Max(Allowed - Slice, 1);
			Steps.StepsPerLaterSlice = WallStepsLater;
			double WallSpent = Case.OverheadMs * 0.001;
			int32 StepsThisSlice = 0;
			uint64 FramesThisSlice = 0;
			/** What the slice's first step and the steps it paid for planned to cover: the time cap can leave it short of that. */
			uint64 FramesPlanned = 0;
			bool bSuspended = false;
			while (FramesLeft > 0)
			{
				Steps.StepsNow = StepsAffordable(SliceWallSeconds - WallSpent, StepSeconds);
				/** A slice ends once it covered what its first step and its paid steps planned, by the driver's own rule. */
				if (ShouldEndSlice(Steps, StepsThisSlice, FramesThisSlice, FramesBeforeSliceEnd(FramesPlanned), /*bNextFrameResumable*/ true))
				{
					bSuspended = true;
					break;
				}
				const bool bStepRunsUnpaid = StepsThisSlice == 0 || FramesThisSlice < FramesPlanned;
				const uint64 Planned = FMath::Min(HonoursAccurateHead(StepsDoneInResim, Case.AccurateHeadFrames, Steps.StepsNow) ? 1 : static_cast<uint64>(ResimSpreadGroupFrames(Steps, FramesLeft, bStepRunsUnpaid)), FramesLeft);
				/** A paid step's share is taken of the frames past those the slice already owes, by the driver's own rule. */
				const uint64 FramesOwed = (FramesPlanned > FramesThisSlice) ? FramesPlanned - FramesThisSlice : 0;
				const bool bSharedOut = !HonoursAccurateHead(StepsDoneInResim, Case.AccurateHeadFrames, Steps.StepsNow);
				FramesPlanned += (Steps.StepsNow >= 1 || StepsThisSlice == 0) ? FramesPlannedByStep(Steps, FramesLeft, FramesOwed, bSharedOut, Planned) : 0;
				const uint64 Group = FMath::Min(Planned, CapFrames);
				Shape += FString::Printf(TEXT("%s%llu"), (StepsThisSlice == 0) ? ((Slice == 0) ? TEXT("") : TEXT(" | ")) : TEXT("+"), static_cast<unsigned long long>(Group));
				WallSpent += StepSeconds;
				FramesLeft -= Group;
				FramesThisSlice += Group;
				++StepsThisSlice;
				++StepsDoneInResim;
			}
			/** The head moved a frame while the forward frame ran. */
			FramesLeft += bSuspended ? 1 : 0;
		}
		return Shape;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceResimSpreadAllowanceTest, "Cadence.Unit.ResimSpread.SliceAllowance", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceResimSpreadAllowanceTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::ResimBudget;
	TestTrue(TEXT("half of a 33.3 ms frame"), FMath::IsNearlyEqual(SliceAllowanceSeconds(0.0333, 0.5f, 0.033, 2.0f), 0.01665, 1e-9));
	TestTrue(TEXT("the whole frame at fraction 1, under the cap"), FMath::IsNearlyEqual(SliceAllowanceSeconds(0.0167, 1.0f, 0.033, 2.0f), 0.0167, 1e-9));
	TestEqual(TEXT("a slow frame's half is capped by the frame budget"), SliceAllowanceSeconds(0.100, 0.5f, 0.033, 2.0f), 0.033);
	TestEqual(TEXT("no cap leaves the fraction"), SliceAllowanceSeconds(0.100, 0.5f, 0.0, 2.0f), 0.050);
	TestEqual(TEXT("a fast frame's half is held to the floor"), SliceAllowanceSeconds(0.002, 0.5f, 0.033, 2.0f), 0.002);
	TestEqual(TEXT("no base frame gives the floor"), SliceAllowanceSeconds(0.0, 0.5f, 0.033, 2.0f), 0.002);
	TestEqual(TEXT("a negative fraction gives the floor"), SliceAllowanceSeconds(0.0333, -1.0f, 0.033, 2.0f), 0.002);
	TestEqual(TEXT("a frame budget under the floor wins over it"), SliceAllowanceSeconds(0.0333, 0.5f, 0.001, 2.0f), 0.001);
	TestEqual(TEXT("and over a fast frame's floor too"), SliceAllowanceSeconds(0.002, 0.5f, 0.0015, 2.0f), 0.0015);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceResimSpreadSlicesAllowedTest, "Cadence.Unit.ResimSpread.SlicesAllowed", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceResimSpreadSlicesAllowedTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::ResimBudget;
	TestEqual(TEXT("100 ms at 30 fps"), SlicesAllowed(100.0f, 0, 0.0333, 0.0), 3);
	TestEqual(TEXT("100 ms at 60 fps"), SlicesAllowed(100.0f, 0, 0.0167, 0.0), 6);
	TestEqual(TEXT("100 ms at 45 fps"), SlicesAllowed(100.0f, 0, 0.0222, 0.0), 4);
	TestEqual(TEXT("100 ms at 17 ms frames is five slices: a sixth would start past the limit"), SlicesAllowed(100.0f, 0, 0.0170, 0.0), 5);
	TestEqual(TEXT("100 ms at 20 fps"), SlicesAllowed(100.0f, 0, 0.050, 0.0), 2);
	TestEqual(TEXT("100 ms at 10 fps is one slice"), SlicesAllowed(100.0f, 0, 0.100, 0.0), 1);
	TestEqual(TEXT("the frame clamp wins on a fast client"), SlicesAllowed(100.0f, 3, 0.010, 0.0), 3);
	TestEqual(TEXT("the frame clamp wins at 60 fps"), SlicesAllowed(100.0f, 3, 0.0167, 0.0), 3);
	TestEqual(TEXT("the time limit wins on a slow client"), SlicesAllowed(100.0f, 3, 0.050, 0.0), 2);
	TestEqual(TEXT("the frame clamp alone at 10 fps"), SlicesAllowed(0.0f, 3, 0.100, 0.0), 3);
	TestEqual(TEXT("the frame clamp alone at 100 fps"), SlicesAllowed(0.0f, 3, 0.010, 0.0), 3);
	TestEqual(TEXT("half the history is the cap with no other limit"), SlicesAllowed(0.0f, 0, 0.0333, 0.5), 15);
	TestEqual(TEXT("half the history wins when it is lower"), SlicesAllowed(100.0f, 0, 0.010, 0.05), 5);
	TestEqual(TEXT("never under one slice"), SlicesAllowed(1.0f, 0, 0.0333, 0.0), 1);
	TestEqual(TEXT("no base frame is one slice"), SlicesAllowed(100.0f, 3, 0.0, 0.0), 1);
	TestEqual(TEXT("a minimum of three frames at 20 fps, where 100 ms gives two"), SlicesAllowed(100.0f, 0, 0.050, 0.0, 3), 3);
	TestEqual(TEXT("a minimum of three frames at 10 fps, where 100 ms gives one"), SlicesAllowed(100.0f, 0, 0.100, 0.0, 3), 3);
	TestEqual(TEXT("the minimum changes nothing at 30 fps"), SlicesAllowed(100.0f, 0, 0.0333, 0.0, 3), 3);
	TestEqual(TEXT("nor at 60 fps, where the time limit gives more"), SlicesAllowed(100.0f, 0, 0.0167, 0.0, 3), 6);
	TestEqual(TEXT("a minimum of two frames at 10 fps"), SlicesAllowed(100.0f, 0, 0.100, 0.0, 2), 2);
	TestEqual(TEXT("a minimum of one is no minimum"), SlicesAllowed(100.0f, 0, 0.100, 0.0, 1), 1);
	TestEqual(TEXT("the frame clamp wins over the minimum"), SlicesAllowed(100.0f, 2, 0.100, 0.0, 3), 2);
	TestEqual(TEXT("half the history wins over the minimum"), SlicesAllowed(100.0f, 0, 0.100, 0.2, 3), 2);
	TestEqual(TEXT("with no time limit the minimum adds nothing to the frame clamp"), SlicesAllowed(0.0f, 2, 0.100, 0.0, 3), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceResimSpreadDeadlineTest, "Cadence.Unit.ResimSpread.Deadline", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceResimSpreadDeadlineTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::ResimBudget;
	/** The time limit counts from the first slice's start; at an even frame time it gives the slices SlicesAllowed gives, one fewer with every frame. */
	for (const double BaseFrameSeconds : { 0.0333, 0.0222, 0.0170, 0.0167, 0.010, 0.0034 })
	{
		const int32 Allowed = SlicesAllowed(100.0f, 0, BaseFrameSeconds, 0.0);
		for (int32 Slice = 0; Slice < Allowed; ++Slice)
		{
			TestEqual(FString::Printf(TEXT("%.1f ms frames: slice %d of %d leaves %d by time as by count"), BaseFrameSeconds * 1000.0, Slice + 1, Allowed, Allowed - Slice), SlicesLeftBeforeDeadline(BaseFrameSeconds * Slice, 100.0f, BaseFrameSeconds), Allowed - Slice);
		}
	}
	TestEqual(TEXT("a first slice of 70 ms under a 100 ms limit leaves the next one as the last, at 60 fps"), SlicesLeftBeforeDeadline(0.070 + 0.0167, 100.0f, 0.0167), 1);
	TestEqual(TEXT("after a first slice of 40 ms three slices are left"), SlicesLeftBeforeDeadline(0.040, 100.0f, 0.0167), 3);
	TestEqual(TEXT("past the limit one slice is left, the last"), SlicesLeftBeforeDeadline(0.500, 100.0f, 0.0167), 1);
	TestEqual(TEXT("a slice that starts a frame before the limit is the last"), SlicesLeftBeforeDeadline(0.0834, 100.0f, 0.0167), 1);
	TestEqual(TEXT("one that starts two frames before it has one more"), SlicesLeftBeforeDeadline(0.066, 100.0f, 0.0167), 2);
	TestEqual(TEXT("a frame rate that fell to 20 fps in flight leaves fewer slices than the six planned at 60 fps"), SlicesLeftBeforeDeadline(0.050, 100.0f, 0.050), 1);
	TestEqual(TEXT("no time limit leaves the count alone"), SlicesLeftBeforeDeadline(10.0, 0.0f, 0.0167), MAX_int32);
	TestEqual(TEXT("no base frame leaves the count alone"), SlicesLeftBeforeDeadline(10.0, 100.0f, 0.0), MAX_int32);
	TestEqual(TEXT("a negative elapsed time is the start"), SlicesLeftBeforeDeadline(-1.0, 100.0f, 0.0167), 6);
	/** The minimum frames: a flight past its time limit still has the frames up to MinFrames, and none past them. */
	TestEqual(TEXT("past the limit in its second frame, a minimum of three leaves this slice and one more"), SlicesLeftBeforeDeadline(0.120, 100.0f, 0.0167, 3, 2), 2);
	TestEqual(TEXT("in its third frame this slice is the last"), SlicesLeftBeforeDeadline(0.240, 100.0f, 0.0167, 3, 3), 1);
	TestEqual(TEXT("past its minimum frames the time limit alone counts"), SlicesLeftBeforeDeadline(0.500, 100.0f, 0.0167, 3, 5), 1);
	TestEqual(TEXT("inside the time limit the minimum takes nothing away"), SlicesLeftBeforeDeadline(0.0167, 100.0f, 0.0167, 3, 2), 5);
	TestEqual(TEXT("a minimum of two leaves a second frame past the limit its only slice"), SlicesLeftBeforeDeadline(0.120, 100.0f, 0.0167, 2, 2), 1);
	TestEqual(TEXT("no time limit leaves the count alone whatever the minimum"), SlicesLeftBeforeDeadline(10.0, 0.0f, 0.0167, 3, 2), MAX_int32);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceResimSpreadSliceOwesTest, "Cadence.Unit.ResimSpread.SliceOwes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceResimSpreadSliceOwesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::ResimBudget;
	TestEqual(TEXT("a slice covers what its paid steps planned"), FramesBeforeSliceEnd(9), static_cast<uint64>(9));
	TestEqual(TEXT("and two frames at least"), FramesBeforeSliceEnd(1), static_cast<uint64>(2));

	FCadenceSliceSteps Steps;
	Steps.StepsNow = 3;
	Steps.StepsPerLaterSlice = 3;
	Steps.SlicesLeft = 2;
	TestEqual(TEXT("a group that is not a share adds the frames it was sized at"), FramesPlannedByStep(Steps, 30, 4, /*bSharedOut*/ false, 5), static_cast<uint64>(5));
	TestEqual(TEXT("a share with nothing owed adds the frames it was sized at"), FramesPlannedByStep(Steps, 30, 0, /*bSharedOut*/ true, 5), static_cast<uint64>(5));
	TestEqual(TEXT("a share with frames owed is taken of the frames past those"), FramesPlannedByStep(Steps, 30, 6, /*bSharedOut*/ true, 5), static_cast<uint64>(ResimSpreadGroupFrames(Steps, 24, /*bStepRunsUnpaid*/ true)));
	TestEqual(TEXT("with every frame left already owed a share adds none"), FramesPlannedByStep(Steps, 6, 6, /*bSharedOut*/ true, 5), static_cast<uint64>(0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceResimSpreadStepsAffordableTest, "Cadence.Unit.ResimSpread.StepsAffordable", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceResimSpreadStepsAffordableTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::ResimBudget;
	TestEqual(TEXT("whole steps only"), StepsAffordable(0.0156, 0.003), 5);
	TestEqual(TEXT("a budget of exactly N steps pays N"), StepsAffordable(0.009, 0.003), 3);
	TestEqual(TEXT("less than a step pays none"), StepsAffordable(0.002, 0.003), 0);
	TestEqual(TEXT("a negative budget pays none"), StepsAffordable(-0.010, 0.003), 0);
	TestEqual(TEXT("no cost sample pays every step asked for"), StepsAffordable(0.001, 0.0, 77), 77);
	TestEqual(TEXT("but none without a budget"), StepsAffordable(0.0, 0.0, 77), 0);
	TestEqual(TEXT("nor with a spent one"), StepsAffordable(-0.002, 0.0, 77), 0);
	TestEqual(TEXT("the count is held to the most asked for"), StepsAffordable(10.0, 0.001, 50), 50);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceResimSpreadEndOfSliceTest, "Cadence.Unit.ResimSpread.EndOfSlice", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceResimSpreadEndOfSliceTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::ResimBudget;
	FCadenceSliceSteps Steps;
	Steps.SlicesLeft = 3;
	Steps.StepsPerLaterSlice = 5;
	Steps.StepsNow = 0;
	TestTrue(TEXT("a slice that ran, gained on the head and can pay no more ends"), ShouldEndSlice(Steps, 5, 5, 2, true));
	TestFalse(TEXT("one that has run no step does not"), ShouldEndSlice(Steps, 0, 0, 2, true));
	TestFalse(TEXT("one that covered a single frame has not gained on the head"), ShouldEndSlice(Steps, 1, 1, 2, true));
	TestTrue(TEXT("one folded step over two frames has"), ShouldEndSlice(Steps, 1, 2, 2, true));
	TestFalse(TEXT("a frame with no fresh capture cannot be resumed from"), ShouldEndSlice(Steps, 5, 5, 2, false));
	Steps.StepsNow = 1;
	TestFalse(TEXT("a step still paid for runs"), ShouldEndSlice(Steps, 5, 5, 2, true));
	Steps.StepsNow = 0;
	Steps.SlicesLeft = 1;
	TestFalse(TEXT("the last slice never ends early"), ShouldEndSlice(Steps, 5, 5, 2, true));
	Steps.SlicesLeft = 2;
	TestFalse(TEXT("a slice short of what its paid steps planned to cover runs on"), ShouldEndSlice(Steps, 3, 3, 4, true));
	TestTrue(TEXT("and ends once it has covered it"), ShouldEndSlice(Steps, 4, 5, 4, true));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceResimSpreadAccurateHeadTest, "Cadence.Unit.ResimSpread.AccurateHead", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceResimSpreadAccurateHeadTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::ResimBudget;
	TestTrue(TEXT("honoured while the slice pays for it and a step more"), HonoursAccurateHead(0, 1, 2));
	TestFalse(TEXT("folded away when the slice pays for one step"), HonoursAccurateHead(0, 1, 1));
	TestFalse(TEXT("over once its frames ran"), HonoursAccurateHead(1, 1, 5));
	TestFalse(TEXT("no accurate head asked for"), HonoursAccurateHead(0, 0, 5));
	TestTrue(TEXT("two head frames need three steps"), HonoursAccurateHead(0, 2, 3));
	TestFalse(TEXT("two head frames with two steps fold"), HonoursAccurateHead(0, 2, 2));
	TestTrue(TEXT("the second head frame needs two"), HonoursAccurateHead(1, 2, 2));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceResimSpreadBaseFrameTest, "Cadence.Unit.ResimSpread.BaseFrame", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceResimSpreadBaseFrameTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::ResimBudget;
	TestEqual(TEXT("the first sample stands as it is"), UpdateBaseFrameSeconds(0.0, 0.0333, 0.0, 0.0, 0.2), 0.0333);
	TestTrue(TEXT("the frame's resim is taken out"), FMath::IsNearlyEqual(UpdateBaseFrameSeconds(0.0, 0.0493, 0.016, 0.0, 0.2), 0.0333, 1e-9));
	TestTrue(TEXT("a later sample moves the average by its weight"), FMath::IsNearlyEqual(UpdateBaseFrameSeconds(0.030, 0.040, 0.0, 0.0, 0.2), 0.032, 1e-9));
	TestTrue(TEXT("a sliced frame counts as the frame it would have been"), FMath::IsNearlyEqual(UpdateBaseFrameSeconds(0.0333, 0.0493, 0.016, 0.0, 0.2), 0.0333, 1e-9));
	TestEqual(TEXT("a hitch is held to 250 ms"), UpdateBaseFrameSeconds(0.0, 2.0, 0.0, 0.0, 0.2), 0.25);
	TestEqual(TEXT("a frame its resim outlasted is held to 1 ms"), UpdateBaseFrameSeconds(0.0, 0.010, 0.020, 0.0, 0.2), 0.001);
	TestEqual(TEXT("a frame that still waited for its frame rate cap was no longer for its resim: 16.7 ms with 8 ms of resim in it is a 16.7 ms frame"), UpdateBaseFrameSeconds(0.0, 0.0167, 0.008, 0.002, 0.2), 0.0167);
	TestTrue(TEXT("one that waited for nothing is shorter without it"), FMath::IsNearlyEqual(UpdateBaseFrameSeconds(0.0, 0.0247, 0.008, 0.0, 0.2), 0.0167, 1e-9));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceResimSpreadFrameCapTest, "Cadence.Unit.ResimSpread.FrameCap", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceResimSpreadFrameCapTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::ResimBudget;
	const auto Dt16 = [](uint64) { return 1.0 / 60.0; };
	const double NoTimeCap = MaxStepSecondsFrom(0.0f);
	TestEqual(TEXT("three frames under a cap of three, whatever their length"), LastFrameUnderTimeCap(10, 20, Dt16, NoTimeCap, 3), static_cast<uint64>(12));
	TestEqual(TEXT("a group never passes the last frame asked for"), LastFrameUnderTimeCap(10, 11, Dt16, NoTimeCap, 3), static_cast<uint64>(11));
	TestEqual(TEXT("no frame cap leaves the time cap alone"), LastFrameUnderTimeCap(10, 20, Dt16, NoTimeCap, 0), static_cast<uint64>(20));
	TestEqual(TEXT("the lower of the two caps wins: two 16 ms frames under 40 ms"), LastFrameUnderTimeCap(10, 20, Dt16, 0.040, 3), static_cast<uint64>(11));
	TestEqual(TEXT("twelve frames pack into four steps of three"), FewestStepsPacked(0, 10, 21, Dt16, NoTimeCap, 3), 4);
	TestEqual(TEXT("the accurate head goes frame by frame before the packing"), FewestStepsPacked(2, 10, 21, Dt16, NoTimeCap, 3), 6);
	TestEqual(TEXT("without a frame cap the rest is one step"), FewestStepsPacked(2, 10, 21, Dt16, NoTimeCap, 0), 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceResimSpreadWorthItTest, "Cadence.Unit.ResimSpread.WorthIt", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceResimSpreadWorthItTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::ResimBudget;
	/** Costs exact in binary, so a tie is a tie. */
	FCadenceResimSpreadCosts Costs;
	Costs.RewindSeconds = 0.25;
	Costs.HeadRestoreSeconds = 0.25;
	Costs.StepSeconds = 1.0;
	TestTrue(TEXT("a slice of 2 steps costs its frame less than 8 steps in one frame"), ResimSpreadIsWorthIt(Costs, 8, 2, 6, 0.0f));
	TestFalse(TEXT("a slice of 1 step and its head restore costs more than 1 step in one frame"), ResimSpreadIsWorthIt(Costs, 1, 1, 3, 0.0f));
	TestFalse(TEXT("a slice that runs as many steps as the one frame costs the head restore more"), ResimSpreadIsWorthIt(Costs, 2, 2, 6, 0.0f));
	TestTrue(TEXT("within the tolerance that is the same cost, and the slices fold less"), ResimSpreadIsWorthIt(Costs, 2, 2, 6, 0.125f));
	TestFalse(TEXT("at the same cost slices that fold as much are not taken"), ResimSpreadIsWorthIt(Costs, 2, 2, 2, 0.125f));
	TestFalse(TEXT("past the tolerance the slices cost more, however little they fold"), ResimSpreadIsWorthIt(Costs, 1, 1, 8, 0.125f));
	Costs.HeadRestoreSeconds = 0.0;
	TestTrue(TEXT("with a free head restore the same steps cost the same, and the slices fold less"), ResimSpreadIsWorthIt(Costs, 2, 2, 6, 0.0f));
	TestFalse(TEXT("a tie with nothing gained in steps stays in one frame"), ResimSpreadIsWorthIt(Costs, 2, 2, 2, 0.0f));
	Costs.HeadRestoreSeconds = 2.0;
	TestFalse(TEXT("a head restore that costs two steps loses to a resim folded to 2 steps"), ResimSpreadIsWorthIt(Costs, 2, 1, 4, 0.0f));
	TestTrue(TEXT("and wins once the one frame cannot fold under 4"), ResimSpreadIsWorthIt(Costs, 4, 1, 4, 0.0f));
	Costs.StepSeconds = 0.0;
	TestTrue(TEXT("without a step cost nothing speaks against the slices"), ResimSpreadIsWorthIt(Costs, 1, 1, 1, 0.0f));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceResimSpreadShapesTest, "Cadence.Unit.ResimSpread.Shapes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCadenceResimSpreadShapesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::Tests::Private::ResimSpreadPlan;
	FPlanCase ThirtyFps;
	TestEqual(TEXT("30 fps, a 3 ms step, 11 frames: exact over three slices, the last the cheapest"), Plan(11, ThirtyFps), FString(TEXT("1+1+1+1+1 | 1+1+1+1+1 | 1+1+1")));
	TestEqual(TEXT("30 fps, a 2 ms step, 6 frames: one slice, nothing folded"), Plan(6, FPlanCase{ .StepMs = 2.0 }), FString(TEXT("1+1+1+1+1+1")));
	TestEqual(TEXT("30 fps, a 5 ms step, 20 frames: past the limit it folds, heaviest on the oldest frames"), Plan(20, FPlanCase{ .StepMs = 5.0 }), FString(TEXT("1+3+3 | 3+3+3 | 2+2+2")));
	TestEqual(TEXT("30 fps, an 8 ms step, 20 frames: one step a slice folds from the first step"), Plan(20, FPlanCase{ .StepMs = 8.0 }), FString(TEXT("8 | 7 | 7")));
	TestEqual(TEXT("30 fps, a 20 ms step over the allowance, 11 frames: still a step a slice"), Plan(11, FPlanCase{ .StepMs = 20.0 }), FString(TEXT("5 | 4 | 4")));
	TestEqual(TEXT("60 fps, a 2 ms step, 20 frames: six slices"), Plan(20, FPlanCase{ .BaseFrameMs = 16.7, .StepMs = 2.0 }), FString(TEXT("1+2+2 | 2+2+2 | 2+2+1 | 1+1+1 | 1+1+1 | 1+1+1")));
	TestEqual(TEXT("60 fps with the frame clamp at 3"), Plan(20, FPlanCase{ .BaseFrameMs = 16.7, .StepMs = 2.0, .MaxFrames = 3 }), FString(TEXT("1+3+3 | 3+3+3 | 2+2+2")));
	TestEqual(TEXT("100 fps, a 1 ms step, 15 frames: exact over five slices"), Plan(15, FPlanCase{ .BaseFrameMs = 10.0, .StepMs = 1.0 }), FString(TEXT("1+1+1+1 | 1+1+1+1 | 1+1+1+1 | 1+1+1+1 | 1+1+1")));
	TestEqual(TEXT("100 fps with the frame clamp at 3: folds early, exact near the head"), Plan(15, FPlanCase{ .BaseFrameMs = 10.0, .StepMs = 1.0, .MaxFrames = 3 }), FString(TEXT("1+2+2+2 | 2+2+1+1 | 1+1+1+1")));
	TestEqual(TEXT("100 fps, 31 frames, the frame clamp at 3"), Plan(31, FPlanCase{ .BaseFrameMs = 10.0, .StepMs = 1.0, .MaxFrames = 3 }), FString(TEXT("1+3+3+3 | 3+3+3+3 | 3+3+3+2")));
	TestEqual(TEXT("a small resim with one step a slice: two folded pairs"), Plan(3, FPlanCase{ .StepMs = 10.0 }), FString(TEXT("2 | 2")));
	TestEqual(TEXT("10 fps: one slice allowed, exact while it fits"), Plan(6, FPlanCase{ .BaseFrameMs = 100.0, .StepMs = 5.0 }), FString(TEXT("1+1+1+1+1+1")));
	TestEqual(TEXT("60 fps and the allowance pays no step: one folded step in each of the six slices"), Plan(20, FPlanCase{ .BaseFrameMs = 16.7, .StepMs = 20.0 }), FString(TEXT("5 | 4 | 4 | 4 | 4 | 4")));
	TestEqual(TEXT("a group the time cap cuts short is made up for in its slice, so the last slice is not left with the rest"), Plan(20, FPlanCase{ .StepMs = 20.0, .MaxStepMs = 100.0 }), FString(TEXT("3+3+3 | 3+3+3 | 3+1")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
