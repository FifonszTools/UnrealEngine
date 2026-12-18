// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * Received target states in a resimulation: the body takes the target of the frame the resimulation starts from,
 * gaps between two targets are filled, and targets of later frames are applied while resimulating or not.
 */

#include "HeadlessChaosTestResimScene.h"

namespace ChaosTest
{
	using namespace Chaos;

	namespace ResimTargetsTest
	{
		using namespace ResimTest;

		constexpr int32 NumForwardSteps = 10;

		/** Not linear in the frame, so that a state interpolated between two targets differs from the target of a frame between them. */
		FVec3 TargetX(int32 Frame)
		{
			return FVec3(10 * Frame, -5 * Frame, 1000 + Frame * Frame);
		}

		FVec3 TargetV(int32 Frame)
		{
			return FVec3(Frame, 0, 2 * Frame * Frame);
		}

		/** The state of a free body NumSteps steps after it had position X and velocity V. */
		FBodyRecord SimulateFreeBody(const FVec3& X, const FVec3& V, int32 NumSteps)
		{
			FScene Scene;
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(X);
			Body->GetGameThreadAPI().SetV(V);
			Scene.Step(NumSteps);
			return FBodyRecord::Of(Body);
		}

		struct FTargetScenario
		{
			FScene Scene;
			FStateRecordingRewindCallback* Callback = nullptr;
			FSingleParticlePhysicsProxy* Body = nullptr;

			FTargetScenario()
			{
				Callback = Scene.SetRewindCallback<FStateRecordingRewindCallback>();
				Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
				Body = Scene.AddSphere(FVec3(0, 0, 100));
				Callback->Watched.Add(Body);
				Scene.Step(NumForwardSteps);
			}

			void SetTarget(int32 Frame)
			{
				Scene.SetTarget(Body, Frame, TargetX(Frame), TargetV(Frame));
			}

			/** The body asks for a resimulation from Frame, and the next step runs it up to the head. */
			void ResimulateFrom(int32 Frame)
			{
				Scene.RequestResimulation(Frame, Body);
				Scene.Step();
				EXPECT_TRUE(Callback->ResimulatedExactly(0, Frame, NumForwardSteps - 1)) << *Callback->DescribeResimSteps();
			}
		};

		/** S-10: at the frame the resimulation starts from, the body has the position and velocity of the target received for that frame, and the resimulation continues from there. */
		GTEST_TEST(AllTraits, RewindTest_ResimTargets_BodyAtRewindFrameEqualsTarget)
		{
			constexpr int32 RewindFrame = 6;
			FTargetScenario Scenario;
			Scenario.SetTarget(RewindFrame);
			Scenario.ResimulateFrom(RewindFrame);

			const FBodyRecord AtRewindFrame = Scenario.Callback->BeforeResimStep(RewindFrame);
			ExpectVectorNear(AtRewindFrame.X, TargetX(RewindFrame), "X at the rewind frame", 0);
			ExpectVectorNear(AtRewindFrame.V, TargetV(RewindFrame), "V at the rewind frame", 0);
			EXPECT_EQ(AtRewindFrame.ObjectState, EObjectStateType::Dynamic);

			/** The step that resimulated also simulated the frame after the head. */
			const FBodyRecord Expected = SimulateFreeBody(TargetX(RewindFrame), TargetV(RewindFrame), NumForwardSteps + 1 - RewindFrame);
			const FBodyRecord AtHead = FBodyRecord::Of(Scenario.Body);
			ExpectVectorNear(AtHead.X, Expected.X, "X at the head");
			ExpectVectorNear(AtHead.V, Expected.V, "V at the head");
		}

		/** S-10: a target that says the body sleeps puts it to sleep at the rewind frame. */
		GTEST_TEST(AllTraits, RewindTest_ResimTargets_SleepingTargetPutsBodyToSleep)
		{
			constexpr int32 RewindFrame = 6;
			FTargetScenario Scenario;
			Scenario.Scene.SetTarget(Scenario.Body, RewindFrame, TargetX(RewindFrame), FVec3(0), /*bSleeping=*/true);
			Scenario.ResimulateFrom(RewindFrame);

			const FBodyRecord AtRewindFrame = Scenario.Callback->BeforeResimStep(RewindFrame);
			ExpectVectorNear(AtRewindFrame.X, TargetX(RewindFrame), "X at the rewind frame", 0);
			EXPECT_EQ(AtRewindFrame.ObjectState, EObjectStateType::Sleeping);
		}

		/** S-10: a kinematic body is not moved to a target received for it. */
		GTEST_TEST(AllTraits, RewindTest_ResimTargets_KinematicBodyIgnoresTarget)
		{
			constexpr int32 RewindFrame = 6;
			const FVec3 KinematicX(500, 0, 50);
			FScene Scene;
			FStateRecordingRewindCallback* Callback = Scene.SetRewindCallback<FStateRecordingRewindCallback>();
			Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(KinematicX);
			Body->GetGameThreadAPI().SetObjectState(EObjectStateType::Kinematic);
			Callback->Watched.Add(Body);
			Scene.Step(NumForwardSteps);

			Scene.SetTarget(Body, RewindFrame, TargetX(RewindFrame), TargetV(RewindFrame));
			Scene.RequestResimulation(RewindFrame);
			Scene.Step();
			ASSERT_TRUE(Callback->ResimulatedExactly(0, RewindFrame, NumForwardSteps - 1)) << *Callback->DescribeResimSteps();
			ExpectVectorNear(Callback->BeforeResimStep(RewindFrame).X, KinematicX, "X at the rewind frame", 0);
			ExpectVectorNear(FBodyRecord::Of(Body).X, KinematicX, "X at the head", 0);
		}

		/** S-10: a gap of 2 to p.Resim.InterpolateTargetGaps frames between the newest target and a new one is filled with interpolated targets, and those are applied on their frames. */
		GTEST_TEST(AllTraits, RewindTest_ResimTargets_GapInterpolation)
		{
			constexpr int32 FirstFrame = 4;
			constexpr int32 SecondFrame = 8;
			FTargetScenario Scenario;
			Scenario.SetTarget(FirstFrame);
			Scenario.SetTarget(SecondFrame);
			for (int32 Frame = FirstFrame; Frame <= SecondFrame; ++Frame)
			{
				EXPECT_TRUE(Scenario.Scene.HasTarget(Scenario.Body, Frame)) << "frame " << Frame;
			}
			EXPECT_FALSE(Scenario.Scene.HasTarget(Scenario.Body, FirstFrame - 1));
			EXPECT_FALSE(Scenario.Scene.HasTarget(Scenario.Body, SecondFrame + 1));

			Scenario.ResimulateFrom(FirstFrame);
			for (int32 Frame = FirstFrame; Frame <= SecondFrame; ++Frame)
			{
				const FReal Alpha = static_cast<FReal>(Frame - FirstFrame) / static_cast<FReal>(SecondFrame - FirstFrame);
				const FBodyRecord AtFrame = Scenario.Callback->BeforeResimStep(Frame);
				ExpectVectorNear(AtFrame.X, FMath::Lerp(TargetX(FirstFrame), TargetX(SecondFrame), Alpha), "X", 1e-3);
				ExpectVectorNear(AtFrame.V, FMath::Lerp(TargetV(FirstFrame), TargetV(SecondFrame), Alpha), "V", 1e-3);
			}
		}

		int32 NumFilledFrames(int32 FirstFrame, int32 SecondFrame)
		{
			FTargetScenario Scenario;
			Scenario.SetTarget(FirstFrame);
			Scenario.SetTarget(SecondFrame);
			int32 NumFilled = 0;
			for (int32 Frame = FirstFrame + 1; Frame < SecondFrame; ++Frame)
			{
				NumFilled += Scenario.Scene.HasTarget(Scenario.Body, Frame) ? 1 : 0;
			}
			return NumFilled;
		}

		/** S-10: the gap fill covers gaps of up to p.Resim.InterpolateTargetGaps frames (5 by default) and no longer ones; 0 turns it off. */
		GTEST_TEST(AllTraits, RewindTest_ResimTargets_GapInterpolationLimit)
		{
			EXPECT_EQ(NumFilledFrames(3, 8), 4);
			EXPECT_EQ(NumFilledFrames(2, 8), 0);
			{
				FScopedConsoleVariables CVars;
				CVars.Set(TEXT("p.Resim.InterpolateTargetGaps"), TEXT("2"));
				EXPECT_EQ(NumFilledFrames(6, 8), 1);
				EXPECT_EQ(NumFilledFrames(5, 8), 0);
			}
			{
				FScopedConsoleVariables CVars;
				CVars.Set(TEXT("p.Resim.InterpolateTargetGaps"), TEXT("0"));
				EXPECT_EQ(NumFilledFrames(6, 8), 0);
			}
		}

		/** S-10: a target older than the newest one is stored for its frame without a gap fill, and a resimulation from its frame starts at it. */
		GTEST_TEST(AllTraits, RewindTest_ResimTargets_OlderThanHeadTarget)
		{
			constexpr int32 NewerFrame = 8;
			constexpr int32 OlderFrame = 5;
			FTargetScenario Scenario;
			Scenario.SetTarget(NewerFrame);
			Scenario.SetTarget(OlderFrame);
			EXPECT_TRUE(Scenario.Scene.HasTarget(Scenario.Body, OlderFrame));
			EXPECT_FALSE(Scenario.Scene.HasTarget(Scenario.Body, OlderFrame + 1));
			EXPECT_FALSE(Scenario.Scene.HasTarget(Scenario.Body, NewerFrame - 1));
			EXPECT_TRUE(Scenario.Scene.HasTarget(Scenario.Body, NewerFrame));

			Scenario.ResimulateFrom(OlderFrame);
			const FBodyRecord AtRewindFrame = Scenario.Callback->BeforeResimStep(OlderFrame);
			ExpectVectorNear(AtRewindFrame.X, TargetX(OlderFrame), "X at the rewind frame", 0);
			ExpectVectorNear(AtRewindFrame.V, TargetV(OlderFrame), "V at the rewind frame", 0);

			/** The frame after it has no target and holds what the simulation made of the target. */
			const FBodyRecord ExpectedNext = SimulateFreeBody(TargetX(OlderFrame), TargetV(OlderFrame), 1);
			ExpectVectorNear(Scenario.Callback->BeforeResimStep(OlderFrame + 1).X, ExpectedNext.X, "X one frame later");
		}

		/** S-10: by default the target of a later frame is applied when the resimulation reaches that frame. */
		GTEST_TEST(AllTraits, RewindTest_ResimTargets_AppliedOnEveryResimStep)
		{
			constexpr int32 RewindFrame = 6;
			constexpr int32 LaterFrame = 8;
			FTargetScenario Scenario;
			Scenario.SetTarget(LaterFrame);
			Scenario.SetTarget(RewindFrame);
			ASSERT_FALSE(Scenario.Scene.HasTarget(Scenario.Body, RewindFrame + 1));

			Scenario.ResimulateFrom(RewindFrame);
			ExpectVectorNear(Scenario.Callback->BeforeResimStep(RewindFrame).X, TargetX(RewindFrame), "X at the rewind frame", 0);
			ExpectVectorNear(Scenario.Callback->BeforeResimStep(LaterFrame).X, TargetX(LaterFrame), "X at the later frame", 0);
			ExpectVectorNear(Scenario.Callback->BeforeResimStep(LaterFrame).V, TargetV(LaterFrame), "V at the later frame", 0);
		}

		/** S-10: with np2.Resim.ApplyTargetsWhileResimulating off only the target of the rewind frame is applied. */
		GTEST_TEST(AllTraits, RewindTest_ResimTargets_AppliedOnFirstResimStepOnly)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("np2.Resim.ApplyTargetsWhileResimulating"), TEXT("0"));

			constexpr int32 RewindFrame = 6;
			constexpr int32 LaterFrame = 8;
			FTargetScenario Scenario;
			Scenario.SetTarget(LaterFrame);
			Scenario.SetTarget(RewindFrame);

			Scenario.ResimulateFrom(RewindFrame);
			ExpectVectorNear(Scenario.Callback->BeforeResimStep(RewindFrame).X, TargetX(RewindFrame), "X at the rewind frame", 0);

			const FBodyRecord ExpectedLater = SimulateFreeBody(TargetX(RewindFrame), TargetV(RewindFrame), LaterFrame - RewindFrame);
			ExpectVectorNear(Scenario.Callback->BeforeResimStep(LaterFrame).X, ExpectedLater.X, "X at the later frame");
			ExpectVectorNear(Scenario.Callback->BeforeResimStep(LaterFrame).V, ExpectedLater.V, "V at the later frame");
			EXPECT_GT((ExpectedLater.X - TargetX(LaterFrame)).Size(), 1.0);
		}

		/** S-10, disabled: a target within the desync leniency of the history must still replace the history of its frame, so a later comparison with that frame sees the target; measured: the history keeps its own X (0 where the target says 0.1) in the rewind frame and the next. */
		GTEST_TEST(AllTraits, DISABLED_RewindTest_ResimTargets_SmallCorrectionIsWrittenToHistory)
		{
			constexpr int32 RewindFrame = 6;
			FTargetScenario Scenario;
			const FGeometryParticleHandle& Handle = *Scenario.Body->GetHandle_LowLevel();
			const FVec3 HistoryX = Scenario.Scene.RewindData->GetPastStateAtFrame(Handle, RewindFrame).GetX();
			const FVec3 HistoryV = Scenario.Scene.RewindData->GetPastStateAtFrame(Handle, RewindFrame).GetV();

			/** 0.1 is under p.Resim.DesyncLeniencyValue, as a rotation or an angular velocity just over its resimulation threshold is. */
			const FVec3 CorrectedX = HistoryX + FVec3(0.1, 0, 0);
			Scenario.Scene.SetTarget(Scenario.Body, RewindFrame, CorrectedX, HistoryV);
			Scenario.ResimulateFrom(RewindFrame);
			ExpectVectorNear(Scenario.Callback->BeforeResimStep(RewindFrame).X, CorrectedX, "X at the rewind frame", 0);

			ExpectVectorNear(Scenario.Scene.RewindData->GetPastStateAtFrame(Handle, RewindFrame).GetX(), CorrectedX, "X of the rewind frame in the history", 0);
			ExpectVectorNear(Scenario.Scene.RewindData->GetPastStateAtFrame(Handle, RewindFrame + 1).GetX(), Scenario.Callback->AfterResimStep(RewindFrame).X, "X of the next frame in the history", 0);
			EXPECT_EQ(static_cast<int32>(FBodyRecord::Of(Scenario.Body).SyncState), static_cast<int32>(ESyncState::InSync));
		}

		/** Where two spheres are after the last resimulated step when a target sends the first one towards the second, which it was far from at the head. */
		struct FContactInReplay
		{
			FVec3 MovedX = FVec3(0);
			FVec3 NeighbourX = FVec3(0);
			FVec3 NeighbourXWithoutContact = FVec3(0);
			bool bResimulated = false;
		};

		FContactInReplay RunContactNewInReplay()
		{
			constexpr int32 RewindFrame = 6;
			constexpr FReal Radius = 10;
			const FVec3 Drift(0, 2, 0);
			const FVec3 Approach(8, 0, 0);
			const FVec3 NeighbourStart(200, 0, 0);
			FScene Scene;
			FStateRecordingRewindCallback* Callback = Scene.SetRewindCallback<FStateRecordingRewindCallback>();
			Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
			FSingleParticlePhysicsProxy* Moved = Scene.AddSphere(FVec3(0, 0, 0), Radius, /*bGravity=*/false);
			FSingleParticlePhysicsProxy* Neighbour = Scene.AddSphere(NeighbourStart, Radius, /*bGravity=*/false);
			Moved->GetGameThreadAPI().SetV(Drift);
			Neighbour->GetGameThreadAPI().SetV(Drift);
			Scene.EnableCollision(Moved);
			Scene.EnableCollision(Neighbour);
			Callback->Watched.Add(Moved);
			Callback->Watched.Add(Neighbour);
			Scene.Step(NumForwardSteps);
			ExpectVectorNear(FBodyRecord::Of(Neighbour).X, NeighbourStart + Drift * static_cast<FReal>(NumForwardSteps), "the neighbour at the head", 1e-3);
			ExpectVectorNear(FBodyRecord::Of(Moved).X, Drift * static_cast<FReal>(NumForwardSteps), "the moved body at the head", 1e-3);

			/** The target leaves a gap of one radius and closes it within two of the four resimulated steps. */
			const FVec3 NeighbourAtRewindFrame = NeighbourStart + Drift * static_cast<FReal>(RewindFrame);
			const FVec3 MovedTarget = NeighbourAtRewindFrame - FVec3(3 * Radius, 0, 0);
			Scene.SetTarget(Moved, RewindFrame, MovedTarget, Drift + Approach);
			Scene.RequestResimulation(RewindFrame, Moved);
			Scene.Step();

			FContactInReplay Replay;
			Replay.bResimulated = Callback->ResimulatedExactly(0, RewindFrame, NumForwardSteps - 1);
			EXPECT_TRUE(Replay.bResimulated) << *Callback->DescribeResimSteps();
			ExpectVectorNear(Callback->BeforeResimStep(RewindFrame, 0).X, MovedTarget, "the moved body at the rewind frame", 0);
			ExpectVectorNear(Callback->BeforeResimStep(RewindFrame, 1).X, NeighbourAtRewindFrame, "the neighbour at the rewind frame", 1e-3);
			Replay.MovedX = Callback->AfterResimStep(NumForwardSteps - 1, 0).X;
			Replay.NeighbourX = Callback->AfterResimStep(NumForwardSteps - 1, 1).X;
			Replay.NeighbourXWithoutContact = NeighbourStart + Drift * static_cast<FReal>(NumForwardSteps);
			return Replay;
		}

		/** Disabled: a target that sends a body into another one, far from it at the head, must give a contact the replay resolves, so the other body is pushed and the first does not pass through it; measured: the neighbour stays at X 200 and the moved body ends at 202, past it. */
		GTEST_TEST(AllTraits, DISABLED_RewindTest_ResimTargets_ContactNewInResimulationIsResolved)
		{
			const FContactInReplay Replay = RunContactNewInReplay();
			ASSERT_TRUE(Replay.bResimulated);
			EXPECT_GT(Replay.NeighbourX.X, Replay.NeighbourXWithoutContact.X + 1) << "the neighbour was not pushed in the replay";
			EXPECT_LT(Replay.MovedX.X, Replay.NeighbourX.X - 19.5) << "the moved body is inside or past the neighbour after the replay: " << Replay.MovedX.X << " against " << Replay.NeighbourX.X;
		}
	}
}
