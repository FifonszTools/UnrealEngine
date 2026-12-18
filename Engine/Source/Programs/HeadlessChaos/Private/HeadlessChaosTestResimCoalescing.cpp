// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * Adaptive coalescing of resimulated frames: which frames are solved alone and which as a group, the step length a group
 * is solved with, where hooks and targets apply, and the history the merged frames get.
 */

#include "HeadlessChaosTestResimScene.h"

namespace ChaosTest
{
	using namespace Chaos;

	namespace ResimCoalescingTest
	{
		using namespace ResimTest;

		constexpr int32 NumForwardSteps = 10;
		constexpr int32 RewindFrame = 2;

		struct FStepRecord
		{
			int32 Step = INDEX_NONE;
			bool bResim = false;
			FReal DeltaTime = 0;
			FReal SolverFixedDt = 0;
		};

		/** Records the step length every solved step reports to a sim callback. */
		struct FStepRecordingCallback : public TSimCallbackObject<>
		{
			FPBDRigidsSolver* RigidsSolver = nullptr;
			TArray<FStepRecord> Records;

			virtual void OnPreSimulate_Internal() override
			{
				FStepRecord& Record = Records.AddDefaulted_GetRef();
				Record.Step = RigidsSolver->GetCurrentFrame();
				Record.bResim = RigidsSolver->GetEvolution()->IsResimming();
				Record.DeltaTime = GetDeltaTime_Internal();
				Record.SolverFixedDt = RigidsSolver->GetAsyncDeltaTime();
			}

			/** The resimulated steps as "frame x multiplier", in the order they were solved. */
			FString DescribeResimSteps(FReal FixedDt) const
			{
				FString Text;
				for (const FStepRecord& Record : Records)
				{
					if (Record.bResim)
					{
						Text += FString::Printf(TEXT("%dx%d "), Record.Step, FMath::RoundToInt32(Record.DeltaTime / FixedDt));
					}
				}
				return Text.TrimEnd();
			}

			const FStepRecord* FindResimStep(int32 Step) const
			{
				for (const FStepRecord& Record : Records)
				{
					if (Record.bResim && Record.Step == Step)
					{
						return &Record;
					}
				}
				return nullptr;
			}
		};

		FVec3 TargetX(int32 Frame)
		{
			return FVec3(10 * Frame, -5 * Frame, 1000 + Frame * Frame);
		}

		FVec3 TargetV(int32 Frame)
		{
			return FVec3(Frame, 0, 2 * Frame * Frame);
		}

		/** A falling body simulated for NumForwardSteps steps, with coalescing set up so that every group after the accurate head has the largest size. */
		struct FCoalescingScenario
		{
			FScopedConsoleVariables CVars;
			FScene Scene;
			FStateRecordingRewindCallback* Callback = nullptr;
			FStepRecordingCallback* Recorder = nullptr;
			FSingleParticlePhysicsProxy* Body = nullptr;
			TArray<FBodyRecord> FirstPassAfterStep;

			FCoalescingScenario(const TCHAR* AccurateHeadFrames, const TCHAR* MaxMultiplier, const TCHAR* BudgetMultiplier = TEXT("0.000001"), bool bEnable = true)
			{
				CVars.Set(TEXT("p.Resim.EnableAdaptiveCoalescing"), bEnable ? TEXT("1") : TEXT("0"));
				CVars.Set(TEXT("p.Resim.CoalescingAccurateHeadFrames"), AccurateHeadFrames);
				CVars.Set(TEXT("p.Resim.MaxCoalesceMultiplier"), MaxMultiplier);
				/** The default budget of a microsecond is always exceeded. */
				CVars.Set(TEXT("p.Resim.CoalescingBudgetMultiplier"), BudgetMultiplier);

				Callback = Scene.SetRewindCallback<FStateRecordingRewindCallback>();
				Recorder = Scene.Solver->CreateAndRegisterSimCallbackObject_External<FStepRecordingCallback>();
				Recorder->RigidsSolver = Scene.Solver;
				Body = Scene.AddSphere(FVec3(0, 0, 100));
				Callback->Watched.Add(Body);
				for (int32 Step = 0; Step < NumForwardSteps; ++Step)
				{
					Scene.Step();
					FirstPassAfterStep.Add(FBodyRecord::Of(Body));
				}
			}

			void Resimulate(int32 FromFrame = RewindFrame)
			{
				Callback->Trigger = FRecordingRewindCallback::ETrigger::Scripted;
				Callback->ScriptedFrame = FromFrame;
				Scene.Step();
			}

			FString ResimSteps() const
			{
				return Recorder->DescribeResimSteps(Scene.FixedDt);
			}

			FVec3 HistoryX(int32 Frame) const
			{
				return Scene.RewindData->GetPastStateAtFrame(*Body->GetHandle_LowLevel(), Frame).GetX();
			}
		};

		FString ResimStepsWith(const TCHAR* AccurateHeadFrames, const TCHAR* MaxMultiplier, const TCHAR* BudgetMultiplier = TEXT("0.000001"), bool bEnable = true)
		{
			FCoalescingScenario Scenario(AccurateHeadFrames, MaxMultiplier, BudgetMultiplier, bEnable);
			Scenario.Resimulate();
			EXPECT_EQ(Scenario.Scene.Frame(), NumForwardSteps + 1);
			EXPECT_EQ(Scenario.Callback->NumResimsEnded, 1);
			/** Whatever the grouping, the resimulation and the step after it end at the time of the frame count. */
			EXPECT_NEAR(Scenario.Scene.Solver->GetSolverTime(), (NumForwardSteps + 1) * Scenario.Scene.FixedDt, UE_KINDA_SMALL_NUMBER);
			return Scenario.ResimSteps();
		}

		void ExpectResimSteps(const FString& Actual, const TCHAR* Expected)
		{
			EXPECT_TRUE(Actual == Expected) << "resimulated steps: " << TCHAR_TO_ANSI(*Actual) << ", expected: " << TCHAR_TO_ANSI(Expected);
		}

		/** S-11: the first p.Resim.CoalescingAccurateHeadFrames frames of a resimulation, and at least one, are solved one by one; groups come after them. */
		GTEST_TEST(AllTraits, RewindTest_ResimCoalescing_AccurateHead)
		{
			ExpectResimSteps(ResimStepsWith(TEXT("3"), TEXT("3")), TEXT("2x1 3x1 4x1 7x3 9x2"));
			ExpectResimSteps(ResimStepsWith(TEXT("1"), TEXT("3")), TEXT("2x1 5x3 8x3 9x1"));
			ExpectResimSteps(ResimStepsWith(TEXT("0"), TEXT("3")), TEXT("2x1 5x3 8x3 9x1"));
			ExpectResimSteps(ResimStepsWith(TEXT("20"), TEXT("3")), TEXT("2x1 3x1 4x1 5x1 6x1 7x1 8x1 9x1"));
		}

		/** S-11: a group has at most p.Resim.MaxCoalesceMultiplier frames and never more than are left; a resimulation inside its time budget is not coalesced. */
		GTEST_TEST(AllTraits, RewindTest_ResimCoalescing_MultiplierBounds)
		{
			ExpectResimSteps(ResimStepsWith(TEXT("1"), TEXT("2")), TEXT("2x1 4x2 6x2 8x2 9x1"));
			ExpectResimSteps(ResimStepsWith(TEXT("1"), TEXT("5")), TEXT("2x1 7x5 9x2"));
			ExpectResimSteps(ResimStepsWith(TEXT("1"), TEXT("1")), TEXT("2x1 3x1 4x1 5x1 6x1 7x1 8x1 9x1"));
			ExpectResimSteps(ResimStepsWith(TEXT("1"), TEXT("0")), TEXT("2x1 3x1 4x1 5x1 6x1 7x1 8x1 9x1"));

			/** A budget of a million fixed steps of real time is never exceeded. */
			ExpectResimSteps(ResimStepsWith(TEXT("1"), TEXT("3"), TEXT("1000000")), TEXT("2x1 3x1 4x1 5x1 6x1 7x1 8x1 9x1"));

			/** Off, which is the default. */
			ExpectResimSteps(ResimStepsWith(TEXT("1"), TEXT("3"), TEXT("0.000001"), /*bEnable=*/false), TEXT("2x1 3x1 4x1 5x1 6x1 7x1 8x1 9x1"));
		}

		/** S-11: a group is solved as one step of the summed length; sim callbacks and the solver's fixed step report that length during it, and the fixed step is back after it. */
		GTEST_TEST(AllTraits, RewindTest_ResimCoalescing_ScaledDtSeenByCallbacks)
		{
			FCoalescingScenario Scenario(TEXT("1"), TEXT("3"));
			Scenario.Resimulate();
			ASSERT_TRUE(Scenario.ResimSteps() == TEXT("2x1 5x3 8x3 9x1")) << TCHAR_TO_ANSI(*Scenario.ResimSteps());

			const FReal FixedDt = Scenario.Scene.FixedDt;
			const FStepRecord* GroupStep = Scenario.Recorder->FindResimStep(5);
			ASSERT_NE(GroupStep, nullptr);
			EXPECT_NEAR(GroupStep->DeltaTime, 3 * FixedDt, UE_KINDA_SMALL_NUMBER);
			EXPECT_NEAR(GroupStep->SolverFixedDt, 3 * FixedDt, UE_KINDA_SMALL_NUMBER);
			const FStepRecord* SingleStep = Scenario.Recorder->FindResimStep(9);
			ASSERT_NE(SingleStep, nullptr);
			EXPECT_NEAR(SingleStep->DeltaTime, FixedDt, UE_KINDA_SMALL_NUMBER);
			EXPECT_NEAR(SingleStep->SolverFixedDt, FixedDt, UE_KINDA_SMALL_NUMBER);

			/** The forward step that followed the resimulation in the same dispatch. */
			const FStepRecord& ForwardStep = Scenario.Recorder->Records.Last();
			EXPECT_EQ(ForwardStep.Step, NumForwardSteps);
			EXPECT_FALSE(ForwardStep.bResim);
			EXPECT_NEAR(ForwardStep.DeltaTime, FixedDt, UE_KINDA_SMALL_NUMBER);
			EXPECT_NEAR(Scenario.Scene.Solver->GetAsyncDeltaTime(), FixedDt, UE_KINDA_SMALL_NUMBER);

			/** The body moved through the group as in one step of three times the fixed step from where the group started. */
			const FBodyRecord GroupStart = Scenario.Callback->AfterResimStep(2);
			const FBodyRecord GroupEnd = Scenario.Callback->AfterResimStep(5);
			FSceneSettings LongStepSettings;
			LongStepSettings.FixedDt = 3 * FixedDt;
			FScene LongStepScene(LongStepSettings);
			FSingleParticlePhysicsProxy* LongStepBody = LongStepScene.AddSphere(GroupStart.X);
			LongStepBody->GetGameThreadAPI().SetV(GroupStart.V);
			LongStepScene.Step();
			ExpectVectorNear(GroupEnd.X, FBodyRecord::Of(LongStepBody).X, "X after the group");
			ExpectVectorNear(GroupEnd.V, FBodyRecord::Of(LongStepBody).V, "V after the group");
			EXPECT_GT((GroupEnd.X - Scenario.FirstPassAfterStep[5].X).Size(), 0.5);
		}

		/** S-11: the hooks around a resimulated step and the sim callbacks run for the last frame of a group only. */
		GTEST_TEST(AllTraits, RewindTest_ResimCoalescing_HooksOnGroupLastFrameOnly)
		{
			FCoalescingScenario Scenario(TEXT("1"), TEXT("3"));
			Scenario.Resimulate();
			ASSERT_TRUE(Scenario.ResimSteps() == TEXT("2x1 5x3 8x3 9x1")) << TCHAR_TO_ANSI(*Scenario.ResimSteps());

			const int32 ExpectedSteps[] = { 2, 5, 8, 9 };
			ASSERT_EQ(Scenario.Callback->PreResimHooks.Num(), 4);
			ASSERT_EQ(Scenario.Callback->PostResimHooks.Num(), 4);
			for (int32 Idx = 0; Idx < 4; ++Idx)
			{
				EXPECT_EQ(Scenario.Callback->PreResimHooks[Idx].Step, ExpectedSteps[Idx]);
				EXPECT_EQ(Scenario.Callback->PreResimHooks[Idx].bFirst, Idx == 0);
				EXPECT_EQ(Scenario.Callback->PreResimHooks[Idx].SolverFrame, ExpectedSteps[Idx]);
				EXPECT_EQ(Scenario.Callback->PostResimHooks[Idx].Step, ExpectedSteps[Idx]);
				EXPECT_EQ(Scenario.Callback->PostResimHooks[Idx].SolverFrame, ExpectedSteps[Idx] + 1);
			}
		}

		/** S-11: the target of the last frame of a group is applied, and the target of a frame the group skips is not. */
		GTEST_TEST(AllTraits, RewindTest_ResimCoalescing_TargetsOnGroupLastFrameOnly)
		{
			{
				FCoalescingScenario Scenario(TEXT("1"), TEXT("3"));
				Scenario.Scene.SetTarget(Scenario.Body, 4, TargetX(4), TargetV(4));
				Scenario.Scene.SetTarget(Scenario.Body, 5, TargetX(5), TargetV(5));
				Scenario.Resimulate();
				ASSERT_TRUE(Scenario.ResimSteps() == TEXT("2x1 5x3 8x3 9x1")) << TCHAR_TO_ANSI(*Scenario.ResimSteps());
				ExpectVectorNear(Scenario.Callback->BeforeResimStep(5).X, TargetX(5), "X before the group is solved", 0);
				ExpectVectorNear(Scenario.Callback->BeforeResimStep(5).V, TargetV(5), "V before the group is solved", 0);
			}
			{
				FCoalescingScenario Scenario(TEXT("1"), TEXT("3"));
				Scenario.Scene.SetTarget(Scenario.Body, 4, TargetX(4), TargetV(4));
				Scenario.Resimulate();
				ASSERT_TRUE(Scenario.ResimSteps() == TEXT("2x1 5x3 8x3 9x1")) << TCHAR_TO_ANSI(*Scenario.ResimSteps());
				ExpectVectorNear(Scenario.Callback->BeforeResimStep(5).X, Scenario.Callback->AfterResimStep(2).X, "X before the group is solved", 0);
			}
		}

		/** S-11: with p.Resim.WriteCoalescedFrameHistory the frames merged into a group get history interpolated between the start and the end of the group. */
		GTEST_TEST(AllTraits, RewindTest_ResimCoalescing_CoalescedFrameHistoryWritten)
		{
			FCoalescingScenario Scenario(TEXT("1"), TEXT("3"));
			Scenario.CVars.Set(TEXT("p.Resim.WriteCoalescedFrameHistory"), TEXT("1"));
			ASSERT_TRUE(Scenario.Scene.RewindData->GetRewindDataOptimization());
			Scenario.Resimulate();
			ASSERT_TRUE(Scenario.ResimSteps() == TEXT("2x1 5x3 8x3 9x1")) << TCHAR_TO_ANSI(*Scenario.ResimSteps());

			/** Frames 3 to 5 were one step: the body was at GroupStart at the start of frame 3 and at GroupEnd at the start of frame 6. */
			const FVec3 GroupStart = Scenario.Callback->AfterResimStep(2).X;
			const FVec3 GroupEnd = Scenario.Callback->AfterResimStep(5).X;
			ASSERT_GT((GroupEnd - Scenario.FirstPassAfterStep[5].X).Size(), 0.5);
			ExpectVectorNear(Scenario.HistoryX(3), GroupStart, "history at the first frame of the group");
			ExpectVectorNear(Scenario.HistoryX(4), FMath::Lerp(GroupStart, GroupEnd, 1.0 / 3.0), "history at the second frame of the group");
			ExpectVectorNear(Scenario.HistoryX(5), FMath::Lerp(GroupStart, GroupEnd, 2.0 / 3.0), "history at the third frame of the group");
			ExpectVectorNear(Scenario.HistoryX(6), GroupEnd, "history at the frame after the group");
		}

		void ExpectLaterResimIntoCoalescedFrames(bool bWriteCoalescedFrameHistory)
		{
			constexpr int32 SecondRewindFrame = 4;
			FCoalescingScenario Scenario(TEXT("1"), TEXT("3"));
			if (bWriteCoalescedFrameHistory)
			{
				Scenario.CVars.Set(TEXT("p.Resim.WriteCoalescedFrameHistory"), TEXT("1"));
			}
			Scenario.Resimulate();
			ASSERT_TRUE(Scenario.ResimSteps() == TEXT("2x1 5x3 8x3 9x1")) << TCHAR_TO_ANSI(*Scenario.ResimSteps());
			const int32 NumFirstResimSteps = Scenario.Callback->NumResimSteps();
			const FVec3 HistoryAtSecondRewindFrame = Scenario.HistoryX(SecondRewindFrame);

			/** Frame 4 was merged into the group of frames 3 to 5 by the first resimulation. */
			Scenario.Resimulate(SecondRewindFrame);
			EXPECT_EQ(Scenario.Callback->NumResimsEnded, 2);
			EXPECT_EQ(Scenario.Scene.Frame(), NumForwardSteps + 2);
			ASSERT_GT(Scenario.Callback->NumResimSteps(), NumFirstResimSteps);
			EXPECT_EQ(Scenario.Callback->ResimStepAt(NumFirstResimSteps), SecondRewindFrame);

			/** The rewind puts the body where the history has it for that frame, and the body is in sync when the resimulation ends. */
			ExpectVectorNear(Scenario.Callback->BeforeResimStep(SecondRewindFrame).X, HistoryAtSecondRewindFrame, "X at the second rewind frame");
			EXPECT_EQ(static_cast<int32>(FBodyRecord::Of(Scenario.Body).SyncState), static_cast<int32>(ESyncState::InSync));

			/** With the history written, that is a point on the path the first resimulation took through the group. */
			if (bWriteCoalescedFrameHistory)
			{
				const FVec3 GroupStart = Scenario.Callback->PostRecords[0].X;
				const FVec3 GroupEnd = Scenario.Callback->PostRecords[1].X;
				ExpectVectorNear(HistoryAtSecondRewindFrame, FMath::Lerp(GroupStart, GroupEnd, 1.0 / 3.0), "history at the second rewind frame");
			}
		}

		/** S-11: a later resimulation that starts at a frame an earlier one merged into a group starts from the interpolated history of that frame. */
		GTEST_TEST(AllTraits, RewindTest_ResimCoalescing_LaterResimIntoCoalescedFrames)
		{
			ExpectLaterResimIntoCoalescedFrames(/*bWriteCoalescedFrameHistory=*/true);
		}

		/** S-11: the same without p.Resim.WriteCoalescedFrameHistory, where the merged frame keeps the history it had. */
		GTEST_TEST(AllTraits, RewindTest_ResimCoalescing_LaterResimIntoCoalescedFramesWithoutHistory)
		{
			ExpectLaterResimIntoCoalescedFrames(/*bWriteCoalescedFrameHistory=*/false);
		}
	}
}
