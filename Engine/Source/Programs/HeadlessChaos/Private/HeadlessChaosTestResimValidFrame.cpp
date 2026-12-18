// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * The search for a frame a resimulation may start from: which particles are checked, what they need at a frame
 * (a received target, custom input and state history), how far back the search goes and where it is blocked.
 */

#include "HeadlessChaosTestResimScene.h"

namespace ChaosTest
{
	using namespace Chaos;

	namespace ResimValidFrameTest
	{
		using namespace ResimTest;

		constexpr int32 NumForwardSteps = 12;
		constexpr int32 RequestedFrame = 8;

		void SetTargets(FScene& Scene, FSingleParticlePhysicsProxy* Proxy, TConstArrayView<int32> Frames)
		{
			for (const int32 Frame : Frames)
			{
				Scene.SetTarget(Proxy, Frame, FVec3(0, 0, 100 - Frame), FVec3(0, 0, -1));
			}
		}

		/** The body requests a resimulation from Frame, as physics replication does for a body that left its target, and the search runs for that frame. */
		int32 RequestAndFindValidFrame(FScene& Scene, FSingleParticlePhysicsProxy* Body, int32 Frame = RequestedFrame)
		{
			Scene.RequestResimulation(Frame, Body);
			return Scene.FindValidResimFrame(Frame);
		}

		/** S-05: a body that received targets and has one at the requested frame makes that frame valid. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_TargetAtRequestedFrame)
		{
			FScene Scene;
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);
			SetTargets(Scene, Body, { 1, RequestedFrame });
			ASSERT_TRUE(Scene.RewindData->HasTargetStateAtFrame(*Scene.Handle(Body), RequestedFrame));
			ASSERT_FALSE(Scene.RewindData->HasTargetStateAtFrame(*Scene.Handle(Body), RequestedFrame - 1));

			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.IncompleteHistory"), TEXT("0"));
			EXPECT_EQ(RequestAndFindValidFrame(Scene, Body), RequestedFrame);
		}

		/** S-05: a body that never received a target does not need one. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_BodyWithoutTargetsNeedsNone)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.IncompleteHistory"), TEXT("0"));

			FScene Scene;
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);

			EXPECT_EQ(RequestAndFindValidFrame(Scene, Body), RequestedFrame);
		}

		/** S-05: without a target at the requested frame the search takes the frame behind it that has one. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_MissingTargetTakesFrameBehind)
		{
			FScene Scene;
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);
			SetTargets(Scene, Body, { 1, RequestedFrame - 1 });

			EXPECT_EQ(RequestAndFindValidFrame(Scene, Body), RequestedFrame - 1);
		}

		/** S-05: a request that names no body checks no body in the default validation, so the requested frame is taken as it is. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_RequestWithoutBodyChecksNothing)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.IncompleteHistory"), TEXT("0"));

			FScene Scene;
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);
			SetTargets(Scene, Body, { 1, RequestedFrame - 1 });

			Scene.RequestResimulation(RequestedFrame);
			EXPECT_EQ(Scene.FindValidResimFrame(RequestedFrame), RequestedFrame);
		}

		/** S-05: a body that is kinematic at the frame does not need a target there. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_KinematicBodyNeedsNoTarget)
		{
			FScene Scene;
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
			Body->GetGameThreadAPI().SetObjectState(EObjectStateType::Kinematic);
			Scene.Step(NumForwardSteps);
			SetTargets(Scene, Body, { 1, RequestedFrame - 1 });

			EXPECT_EQ(RequestAndFindValidFrame(Scene, Body), RequestedFrame);
		}

		int32 FindValidFrameWithTargetTwoFramesBehind()
		{
			FScene Scene;
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);
			SetTargets(Scene, Body, { 1, RequestedFrame - 2 });
			return RequestAndFindValidFrame(Scene, Body);
		}

		/** S-05: the search covers the requested frame and the larger of N frames and a share of the history capacity behind it. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_SearchDepth)
		{
			/** One frame behind by default: the frame two behind is not reached, and the requested frame is used with incomplete history. */
			EXPECT_EQ(FindValidFrameWithTargetTwoFramesBehind(), RequestedFrame);
			{
				FScopedConsoleVariables CVars;
				CVars.Set(TEXT("p.Resim.FindValidFrameNFramesBehind"), TEXT("2"));
				EXPECT_EQ(FindValidFrameWithTargetTwoFramesBehind(), RequestedFrame - 2);
			}
			{
				FScene ProbeScene;
				const float TwoFramesAsShareOfCapacity = 1.5f / static_cast<float>(ProbeScene.RewindData->Capacity());
				FScopedConsoleVariables CVars;
				CVars.Set(TEXT("p.Resim.FindValidFrameNPercentBehind"), *FString::SanitizeFloat(TwoFramesAsShareOfCapacity));
				EXPECT_EQ(FindValidFrameWithTargetTwoFramesBehind(), RequestedFrame - 2);
			}
			{
				FScopedConsoleVariables CVars;
				CVars.Set(TEXT("p.Resim.FindValidFrameNFramesBehind"), TEXT("0"));
				CVars.Set(TEXT("p.Resim.IncompleteHistory"), TEXT("0"));
				FScene Scene;
				FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
				Scene.Step(NumForwardSteps);
				SetTargets(Scene, Body, { 1, RequestedFrame - 1 });
				EXPECT_EQ(RequestAndFindValidFrame(Scene, Body), INDEX_NONE);
			}
		}

		int32 FindValidFrameWithoutTargetInReach()
		{
			FScene Scene;
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);
			SetTargets(Scene, Body, { 1 });
			return RequestAndFindValidFrame(Scene, Body);
		}

		/** S-05: when no searched frame has the target, the requested frame is used with p.Resim.IncompleteHistory on and no frame with it off. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_IncompleteHistoryOnAndOff)
		{
			EXPECT_EQ(FindValidFrameWithoutTargetInReach(), RequestedFrame);

			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.IncompleteHistory"), TEXT("0"));
			EXPECT_EQ(FindValidFrameWithoutTargetInReach(), INDEX_NONE);
		}

		/** Two awake boxes on a floor; A has a target at the requested frame and the one behind it, B only at the one behind it; A requests the resimulation. */
		int32 FindValidFrameWithSecondBody(bool bStacked)
		{
			FScene Scene;
			Scene.AddFloor();
			FSingleParticlePhysicsProxy* BodyA = Scene.AddBox(FVec3(0, 0, 10));
			FSingleParticlePhysicsProxy* BodyB = Scene.AddBox(bStacked ? FVec3(0, 0, 30) : FVec3(1000, 0, 10));
			for (FSingleParticlePhysicsProxy* Body : { BodyA, BodyB })
			{
				Body->GetGameThreadAPI().SetSleepType(ESleepType::NeverSleep);
				Scene.EnableCollision(Body);
			}
			Scene.Step(NumForwardSteps);

			EXPECT_EQ(Scene.Rigid(BodyA)->ObjectState(), EObjectStateType::Dynamic);
			EXPECT_EQ(Scene.Rigid(BodyB)->ObjectState(), EObjectStateType::Dynamic);
			EXPECT_NEAR(Scene.Rigid(BodyB)->GetX().Z, bStacked ? 30 : 10, 1.0);
			EXPECT_NE(Scene.Handle(BodyA)->GetConstraintGraphNode(), nullptr);
			EXPECT_NE(Scene.Handle(BodyB)->GetConstraintGraphNode(), nullptr);

			SetTargets(Scene, BodyA, { 1, RequestedFrame - 1, RequestedFrame });
			SetTargets(Scene, BodyB, { 1, RequestedFrame - 1 });
			Scene.RequestResimulation(RequestedFrame, BodyA);
			return Scene.FindValidResimFrame(RequestedFrame);
		}

		/** S-05: validation 1 (the default) checks the bodies in the island of the requesting body, and no body outside it. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_IslandValidation)
		{
			EXPECT_EQ(FindValidFrameWithSecondBody(/*bStacked=*/false), RequestedFrame);
			EXPECT_EQ(FindValidFrameWithSecondBody(/*bStacked=*/true), RequestedFrame - 1);
		}

		/** S-05: validation 0 checks every tracked body. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_FullValidation)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.ResimFrameValidation"), TEXT("0"));
			EXPECT_EQ(FindValidFrameWithSecondBody(/*bStacked=*/false), RequestedFrame - 1);
			EXPECT_EQ(FindValidFrameWithSecondBody(/*bStacked=*/true), RequestedFrame - 1);
		}

		/** S-05: validation 2 checks only the body that requested the resimulation. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_TriggerParticleValidation)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.ResimFrameValidation"), TEXT("2"));
			EXPECT_EQ(FindValidFrameWithSecondBody(/*bStacked=*/false), RequestedFrame);
			EXPECT_EQ(FindValidFrameWithSecondBody(/*bStacked=*/true), RequestedFrame);
		}

		/** A custom history that has data for the frames it is told to have. */
		struct FTestRewindHistory : public FBaseRewindHistory
		{
			TSet<int32> ValidFrames;

			virtual TUniquePtr<FBaseRewindHistory> CreateNew() const override
			{
				return MakeUnique<FTestRewindHistory>();
			}

			virtual TUniquePtr<FBaseRewindHistory> Clone() const override
			{
				TUniquePtr<FTestRewindHistory> Copy = MakeUnique<FTestRewindHistory>();
				Copy->ValidFrames = ValidFrames;
				return TUniquePtr<FBaseRewindHistory>(MoveTemp(Copy));
			}

			virtual TUniquePtr<FBaseRewindHistory> CopyFramesWithOffset(const uint32 StartFrame, const uint32 EndFrame, const int32 FrameOffset) override
			{
				return Clone();
			}

			virtual bool HasValidData(const int32 ValidFrame) const override
			{
				return ValidFrames.Contains(ValidFrame);
			}
		};

		struct FCustomHistoryScenario
		{
			FScene Scene;
			FSingleParticlePhysicsProxy* Body = nullptr;
			TSharedPtr<FBaseRewindHistory> History;
			FTestRewindHistory* TestHistory = nullptr;

			FCustomHistoryScenario(bool bStateHistory, TConstArrayView<int32> ValidFrames)
			{
				Body = Scene.AddSphere(FVec3(0, 0, 100));
				Scene.Step(NumForwardSteps);

				TSharedPtr<FTestRewindHistory> NewHistory = MakeShared<FTestRewindHistory>();
				NewHistory->ValidFrames.Append(ValidFrames);
				TestHistory = NewHistory.Get();
				History = NewHistory;
				if (bStateHistory)
				{
					Scene.RewindData->AddStateHistory(History, Scene.Handle(Body));
				}
				else
				{
					Scene.RewindData->AddInputHistory(History, Scene.Handle(Body));
				}
			}

			~FCustomHistoryScenario()
			{
				Scene.RewindData->RemoveStateHistory(History, Scene.Handle(Body));
				Scene.RewindData->RemoveInputHistory(History, Scene.Handle(Body));
			}
		};

		void ExpectCustomHistoryDecidesTheFrame(bool bStateHistory, const TCHAR* CVarName)
		{
			/** The body that requests the resimulation has custom history for the frame behind the requested one only. */
			{
				FCustomHistoryScenario Scenario(bStateHistory, { RequestedFrame - 1 });
				Scenario.Scene.RequestResimulation(RequestedFrame, Scenario.Body);
				EXPECT_EQ(Scenario.Scene.FindValidResimFrame(RequestedFrame), RequestedFrame - 1);
			}
			/** A request that does not name the body does not look at its custom history. */
			{
				FCustomHistoryScenario Scenario(bStateHistory, { RequestedFrame - 1 });
				Scenario.Scene.RequestResimulation(RequestedFrame);
				EXPECT_EQ(Scenario.Scene.FindValidResimFrame(RequestedFrame), RequestedFrame);
			}
			/** Nor does the search with the check turned off. */
			{
				FScopedConsoleVariables CVars;
				CVars.Set(CVarName, TEXT("0"));
				FCustomHistoryScenario Scenario(bStateHistory, { RequestedFrame - 1 });
				Scenario.Scene.RequestResimulation(RequestedFrame, Scenario.Body);
				EXPECT_EQ(Scenario.Scene.FindValidResimFrame(RequestedFrame), RequestedFrame);
			}
		}

		/** S-05: a frame without custom input history for the requesting body is not valid. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_MissingInputHistory)
		{
			ExpectCustomHistoryDecidesTheFrame(/*bStateHistory=*/false, TEXT("p.Resim.FindValidInputHistory"));
		}

		/** S-05: a frame without custom state history for the requesting body is not valid. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_MissingStateHistory)
		{
			ExpectCustomHistoryDecidesTheFrame(/*bStateHistory=*/true, TEXT("p.Resim.FindValidStateHistory"));
		}

		/** S-05: when no searched frame has the custom history, the newest frame that passes the target check is used, also with incomplete history off. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_NoCustomHistoryFallsBackToTargetFrame)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.IncompleteHistory"), TEXT("0"));

			FCustomHistoryScenario Scenario(/*bStateHistory=*/false, { 1 });
			Scenario.Scene.RequestResimulation(RequestedFrame, Scenario.Body);
			EXPECT_EQ(Scenario.Scene.FindValidResimFrame(RequestedFrame), RequestedFrame);

			/** The body is still marked as the one that needs the resimulation: its custom history decides a second search. */
			Scenario.TestHistory->ValidFrames.Add(RequestedFrame - 1);
			EXPECT_EQ(Scenario.Scene.FindValidResimFrame(RequestedFrame), RequestedFrame - 1);
		}

		/** S-05: a search that finds no frame with the target takes the mark off the requesting body, so its custom history no longer counts. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_FailedSearchClearsRequestingBodies)
		{
			FCustomHistoryScenario Scenario(/*bStateHistory=*/false, { RequestedFrame - 1 });
			SetTargets(Scenario.Scene, Scenario.Body, { 1 });
			Scenario.Scene.RequestResimulation(RequestedFrame, Scenario.Body);
			EXPECT_EQ(Scenario.Scene.FindValidResimFrame(RequestedFrame), RequestedFrame);

			SetTargets(Scenario.Scene, Scenario.Body, { RequestedFrame - 1, RequestedFrame });
			EXPECT_EQ(Scenario.Scene.FindValidResimFrame(RequestedFrame), RequestedFrame);
		}

		struct FBlockedScenario
		{
			static constexpr int32 FirstRewindFrame = 6;
			static constexpr int32 FirstDecisionFrame = 10;

			FScene Scene;
			FRecordingRewindCallback* Callback = nullptr;
			FSingleParticlePhysicsProxy* Body = nullptr;

			FBlockedScenario()
			{
				Callback = Scene.SetRewindCallback();
				Body = Scene.AddSphere(FVec3(0, 0, 100));
				Scene.Step(FirstDecisionFrame);
				EXPECT_EQ(Scene.RewindData->GetBlockedResimFrame(), INDEX_NONE);

				Callback->Trigger = FRecordingRewindCallback::ETrigger::Scripted;
				Callback->ScriptedFrame = FirstRewindFrame;
				Scene.Step();
				EXPECT_TRUE(Callback->ResimulatedExactly(0, FirstRewindFrame, FirstDecisionFrame - 1)) << *Callback->DescribeResimSteps();
			}
		};

		/** S-05: after a resimulation no frame up to the one it started from is valid; the frames after it are. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_BlockedUpToRewindFrame)
		{
			FBlockedScenario Scenario;
			EXPECT_EQ(Scenario.Scene.RewindData->GetBlockedResimFrame(), FBlockedScenario::FirstRewindFrame);
			EXPECT_EQ(Scenario.Scene.FindValidResimFrame(FBlockedScenario::FirstRewindFrame - 1), INDEX_NONE);
			EXPECT_EQ(Scenario.Scene.FindValidResimFrame(FBlockedScenario::FirstRewindFrame), INDEX_NONE);
			EXPECT_EQ(Scenario.Scene.FindValidResimFrame(FBlockedScenario::FirstRewindFrame + 1), FBlockedScenario::FirstRewindFrame + 1);
		}

		/** S-05: with an overlap of 50 percent the second half of the resimulated frames stays open. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_BlockedFrameWithOverlapPercent)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.AllowRewindToResimulatedFrames.OverlapPercent"), TEXT("0.5"));

			FBlockedScenario Scenario;
			EXPECT_EQ(Scenario.Scene.RewindData->GetBlockedResimFrame(), 8);
			EXPECT_EQ(Scenario.Scene.FindValidResimFrame(8), INDEX_NONE);
			EXPECT_EQ(Scenario.Scene.FindValidResimFrame(9), 9);
		}

		/** S-05: with p.Resim.AllowRewindToResimulatedFrames off no resimulated frame is valid again. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_BlockedFrameWithoutOverlap)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.AllowRewindToResimulatedFrames"), TEXT("0"));

			FBlockedScenario Scenario;
			EXPECT_EQ(Scenario.Scene.RewindData->GetBlockedResimFrame(), FBlockedScenario::FirstDecisionFrame);
			EXPECT_EQ(Scenario.Scene.FindValidResimFrame(FBlockedScenario::FirstDecisionFrame - 1), INDEX_NONE);
			EXPECT_EQ(Scenario.Scene.FindValidResimFrame(FBlockedScenario::FirstDecisionFrame), INDEX_NONE);

			Scenario.Scene.Step();
			EXPECT_EQ(Scenario.Scene.FindValidResimFrame(FBlockedScenario::FirstDecisionFrame + 1), FBlockedScenario::FirstDecisionFrame + 1);
		}

		/** S-05: the search behind the requested frame stops above the blocked frame. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_SearchStopsAboveBlockedFrame)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.FindValidFrameNFramesBehind"), TEXT("5"));
			CVars.Set(TEXT("p.Resim.IncompleteHistory"), TEXT("0"));

			FBlockedScenario Scenario;
			SetTargets(Scenario.Scene, Scenario.Body, { 1, FBlockedScenario::FirstRewindFrame });
			EXPECT_EQ(RequestAndFindValidFrame(Scenario.Scene, Scenario.Body, FBlockedScenario::FirstRewindFrame + 2), INDEX_NONE);

			SetTargets(Scenario.Scene, Scenario.Body, { FBlockedScenario::FirstRewindFrame + 1 });
			EXPECT_EQ(RequestAndFindValidFrame(Scenario.Scene, Scenario.Body, FBlockedScenario::FirstRewindFrame + 2), FBlockedScenario::FirstRewindFrame + 1);
		}

		/** S-05: the solver's own loop starts the resimulation at the frame the search chose, not at the requested one. */
		GTEST_TEST(AllTraits, RewindTest_ResimValidFrame_SolverLoopStartsAtChosenFrame)
		{
			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);
			SetTargets(Scene, Body, { 1, RequestedFrame - 1 });

			Scene.RequestResimulation(RequestedFrame, Body);
			Scene.Step();
			ASSERT_EQ(Callback->ValidFramesFound.Num(), 1);
			EXPECT_EQ(Callback->PendingFramesSeen[0], RequestedFrame);
			EXPECT_EQ(Callback->ValidFramesFound[0], RequestedFrame - 1);
			EXPECT_TRUE(Callback->ResimulatedExactly(0, RequestedFrame - 1, NumForwardSteps - 1)) << *Callback->DescribeResimSteps();
		}
	}
}
