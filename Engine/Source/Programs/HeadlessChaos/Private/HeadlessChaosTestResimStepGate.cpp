// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * A dispatch of several physics steps: on which of them the solver decides about a resimulation,
 * and which frames that resimulation covers, with the rewind before and after the advance of the step.
 */

#include "HeadlessChaosTestResimScene.h"

namespace ChaosTest
{
	using namespace Chaos;

	namespace ResimStepGateTest
	{
		using namespace ResimTest;

		constexpr int32 NumForwardSteps = 10;
		constexpr int32 NumStepsInDispatch = 3;
		constexpr int32 RewindFrame = 6;

		struct FGateResult
		{
			/** The latest completed step of every decision the dispatch made, as "9 10 11". */
			FString Decisions;
			/** The first and last resimulated step as "6-9", empty when nothing was resimulated. */
			FString ResimRange;
			/** The steps for which the solver asked the rewind callback for requests, as "10 11 12". */
			FString RequestHooks;
			int32 FrameAfter = INDEX_NONE;
		};

		FString Join(const TArray<int32>& Values, int32 FromIdx)
		{
			FString Text;
			for (int32 Idx = FromIdx; Idx < Values.Num(); ++Idx)
			{
				Text += FString::Printf(TEXT("%d "), Values[Idx]);
			}
			return Text.TrimEnd();
		}

		/** Runs one dispatch of NumSteps steps with a rewind to RewindFrame waiting for the first decision. */
		FGateResult DispatchWithGate(const TCHAR* GateValue, const TCHAR* RewindBeforeAdvanceValue, int32 NumSteps = NumStepsInDispatch)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.ResimulateOnSpecifiedStep"), GateValue);
			CVars.Set(TEXT("p.Resim.RewindBeforeAdvance"), RewindBeforeAdvanceValue);

			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);
			const int32 NumDecisionsBefore = Callback->TriggerSteps.Num();
			const int32 NumRequestHooksBefore = Callback->RequestHookSteps.Num();

			Callback->Trigger = FRecordingRewindCallback::ETrigger::Scripted;
			Callback->ScriptedFrame = RewindFrame;
			Scene.Dispatch(NumSteps);

			FGateResult Result;
			Result.Decisions = Join(Callback->TriggerSteps, NumDecisionsBefore);
			Result.RequestHooks = Join(Callback->RequestHookSteps, NumRequestHooksBefore);
			Result.FrameAfter = Scene.Frame();
			if (Callback->NumResimSteps() > 0)
			{
				const int32 FirstStep = Callback->ResimStepAt(0);
				const int32 LastStep = Callback->ResimStepAt(Callback->NumResimSteps() - 1);
				EXPECT_TRUE(Callback->ResimulatedExactly(0, FirstStep, LastStep)) << *Callback->DescribeResimSteps();
				Result.ResimRange = FString::Printf(TEXT("%d-%d"), FirstStep, LastStep);
			}
			return Result;
		}

		void ExpectGate(const FGateResult& Result, const TCHAR* Decisions, const TCHAR* ResimRange, const TCHAR* RequestHooks)
		{
			EXPECT_TRUE(Result.Decisions == Decisions) << "decisions after steps: " << TCHAR_TO_ANSI(*Result.Decisions) << ", expected: " << TCHAR_TO_ANSI(Decisions);
			EXPECT_TRUE(Result.ResimRange == ResimRange) << "resimulated: " << TCHAR_TO_ANSI(*Result.ResimRange) << ", expected: " << TCHAR_TO_ANSI(ResimRange);
			EXPECT_TRUE(Result.RequestHooks == RequestHooks) << "request hooks on steps: " << TCHAR_TO_ANSI(*Result.RequestHooks) << ", expected: " << TCHAR_TO_ANSI(RequestHooks);
			EXPECT_EQ(Result.FrameAfter, NumForwardSteps + NumStepsInDispatch);
		}

		/** S-14: by default only the first step of a dispatch decides, so the resimulation runs before the first new frame; the request hook runs on every step. */
		GTEST_TEST(AllTraits, RewindTest_ResimStepGate_FirstStepOfDispatchByDefault)
		{
			ExpectGate(DispatchWithGate(TEXT("1"), TEXT("1")), TEXT("9"), TEXT("6-9"), TEXT("10 11 12"));
		}

		/** S-14: with gate 0 every step of the dispatch decides. */
		GTEST_TEST(AllTraits, RewindTest_ResimStepGate_EveryStep)
		{
			ExpectGate(DispatchWithGate(TEXT("0"), TEXT("1")), TEXT("9 10 11"), TEXT("6-9"), TEXT("10 11 12"));
		}

		/** S-14: with a negative gate only the last step of the dispatch decides, so the resimulation also covers the new frames before it. */
		GTEST_TEST(AllTraits, RewindTest_ResimStepGate_LastStepOnly)
		{
			ExpectGate(DispatchWithGate(TEXT("-1"), TEXT("1")), TEXT("11"), TEXT("6-11"), TEXT("10 11 12"));
		}

		/** S-14: with gate N the N-th step of the dispatch decides, or the last one when the dispatch has fewer steps. */
		GTEST_TEST(AllTraits, RewindTest_ResimStepGate_SpecifiedStepOrLast)
		{
			ExpectGate(DispatchWithGate(TEXT("2"), TEXT("1")), TEXT("10"), TEXT("6-10"), TEXT("10 11 12"));
			ExpectGate(DispatchWithGate(TEXT("5"), TEXT("1")), TEXT("11"), TEXT("6-11"), TEXT("10 11 12"));

			const FGateResult SingleStep = DispatchWithGate(TEXT("2"), TEXT("1"), /*NumSteps=*/1);
			EXPECT_TRUE(SingleStep.Decisions == TEXT("9")) << TCHAR_TO_ANSI(*SingleStep.Decisions);
			EXPECT_TRUE(SingleStep.ResimRange == TEXT("6-9")) << TCHAR_TO_ANSI(*SingleStep.ResimRange);
			EXPECT_EQ(SingleStep.FrameAfter, NumForwardSteps + 1);
		}

		/** S-14 (characterization): with p.Resim.RewindBeforeAdvance 0 the gated step decides after its own advance, the resimulation includes that step, and the request hook is never called. */
		GTEST_TEST(AllTraits, RewindTest_ResimStepGate_RewindAfterAdvance)
		{
			ExpectGate(DispatchWithGate(TEXT("1"), TEXT("0")), TEXT("10"), TEXT("6-10"), TEXT(""));
			ExpectGate(DispatchWithGate(TEXT("0"), TEXT("0")), TEXT("10 11 12"), TEXT("6-10"), TEXT(""));
			ExpectGate(DispatchWithGate(TEXT("-1"), TEXT("0")), TEXT("12"), TEXT("6-12"), TEXT(""));
			ExpectGate(DispatchWithGate(TEXT("2"), TEXT("0")), TEXT("11"), TEXT("6-11"), TEXT(""));
		}
	}
}
