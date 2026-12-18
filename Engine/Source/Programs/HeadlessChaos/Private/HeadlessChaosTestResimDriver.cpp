// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * The external resimulation driver and the solver's own resimulation loop on one solver: what the loop does
 * while a driver holds the claim and after the claim is released, and what a driven resimulation does to bodies it does not own.
 */

#include "HeadlessChaosTestResimScene.h"

namespace ChaosTest
{
	using namespace Chaos;

	namespace ResimDriverClaimTest
	{
		using namespace ResimTest;

		constexpr int32 NumForwardSteps = 10;

		/** S-13: while a driver holds the claim the solver's loop neither decides nor clears, so requests keep merging; the first step after the release resimulates from the pending frame. */
		GTEST_TEST(AllTraits, RewindTest_ResimDriver_RequestsAccumulateWhileClaimed)
		{
			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
			Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);
			const int32 NumDecisionsBefore = Callback->TriggerSteps.Num();
			ASSERT_EQ(NumDecisionsBefore, NumForwardSteps);

			FPhysicsResimulationManager& Manager = Scene.Solver->GetResimulationManager();
			int32 Owner = 0;
			ASSERT_TRUE(Manager.AcquireDriver(&Owner));

			Scene.RequestResimulation(6);
			Scene.Step();
			EXPECT_EQ(Callback->TriggerSteps.Num(), NumDecisionsBefore);
			EXPECT_EQ(Callback->NumResimSteps(), 0);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 6);

			/** The first request of the new frame takes the newer frame, the next one the older. */
			Scene.RequestResimulation(8);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 8);
			Scene.RequestResimulation(5);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 5);
			Scene.Step();
			EXPECT_EQ(Callback->TriggerSteps.Num(), NumDecisionsBefore);
			EXPECT_EQ(Callback->NumResimSteps(), 0);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 5);
			EXPECT_EQ(Scene.Frame(), NumForwardSteps + 2);

			Manager.ReleaseDriver(&Owner);
			Scene.Step();
			EXPECT_EQ(Callback->TriggerSteps.Num(), NumDecisionsBefore + 1);
			EXPECT_TRUE(Callback->ResimulatedExactly(0, 5, NumForwardSteps + 1)) << *Callback->DescribeResimSteps();
		}

		/** Requests a resimulation from inside one step, as physics thread code does when it sees a body off its target. */
		struct FRequestOnStepCallback : public TSimCallbackObject<>
		{
			FPBDRigidsSolver* RigidsSolver = nullptr;
			int32 RequestOnStep = INDEX_NONE;
			int32 RequestedFrame = INDEX_NONE;

			virtual void OnPreSimulate_Internal() override
			{
				if (RigidsSolver->GetCurrentFrame() == RequestOnStep)
				{
					RigidsSolver->GetRewindData()->RequestResimulation(RequestedFrame);
				}
			}
		};

		/** S-13: a frame the driver requests after the last step counts as a request of that step, so it takes the older of itself and a request made inside that step. */
		GTEST_TEST(AllTraits, RewindTest_ResimDriver_FrameRequestCountsForLastSimulatedStep)
		{
			FScene Scene;
			Scene.AddSphere(FVec3(0, 0, 100));
			FRequestOnStepCallback* SimCallback = Scene.Solver->CreateAndRegisterSimCallbackObject_External<FRequestOnStepCallback>();
			SimCallback->RigidsSolver = Scene.Solver;
			SimCallback->RequestOnStep = NumForwardSteps - 1;
			SimCallback->RequestedFrame = 7;
			Scene.Step(NumForwardSteps);
			ASSERT_EQ(Scene.RewindData->GetResimFrame(), 7);

			FPhysicsResimulationManager& Manager = Scene.Solver->GetResimulationManager();
			int32 Owner = 0;
			ASSERT_TRUE(Manager.AcquireDriver(&Owner));
			Manager.RequestResimFrame_External(8);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 7);
			Manager.RequestResimFrame_External(5);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 5);

			int32 FirstStep = INDEX_NONE;
			int32 LastStep = INDEX_NONE;
			EXPECT_TRUE(Manager.QueryResimRange_External(FirstStep, LastStep));
			EXPECT_EQ(FirstStep, 5);
			EXPECT_EQ(LastStep, NumForwardSteps - 1);
			Manager.ReleaseDriver(&Owner);
		}

		/** S-13: a driver that asks while no valid frame is pending gets no range, and the pending frame is cleared. */
		GTEST_TEST(AllTraits, RewindTest_ResimDriver_QueryClearsRequestWithoutValidFrame)
		{
			FScene Scene;
			Scene.AddSphere(FVec3(0, 0, 100));
			const int32 NumSteps = Scene.RewindData->Capacity() + 6;
			Scene.Step(NumSteps);
			const int32 EarliestFrame = Scene.RewindData->GetEarliestFrame_Internal();
			ASSERT_GT(EarliestFrame, 3);

			FPhysicsResimulationManager& Manager = Scene.Solver->GetResimulationManager();
			int32 Owner = 0;
			ASSERT_TRUE(Manager.AcquireDriver(&Owner));
			Manager.RequestResimFrame_External(EarliestFrame - 3);
			ASSERT_EQ(Scene.RewindData->GetResimFrame(), EarliestFrame - 3);

			int32 FirstStep = 0;
			int32 LastStep = 0;
			EXPECT_FALSE(Manager.QueryResimRange_External(FirstStep, LastStep));
			EXPECT_EQ(FirstStep, INDEX_NONE);
			EXPECT_EQ(LastStep, INDEX_NONE);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), INDEX_NONE);
			Manager.ReleaseDriver(&Owner);
		}

		/** S-13: after a driven resimulation and the release of the claim, the solver's own loop resimulates again on a request. */
		GTEST_TEST(AllTraits, RewindTest_ResimDriver_ReleaseHandsBackToSolverLoop)
		{
			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);
			const FBodyRecord AtHead = FBodyRecord::Of(Body);

			ASSERT_TRUE(DriveResimulationToHead(Scene, /*FromFrame=*/2, [](int32) {}));
			EXPECT_FALSE(Scene.Solver->GetResimulationManager().IsDriven());
			EXPECT_TRUE(Callback->ResimulatedExactly(0, 2, NumForwardSteps - 1)) << *Callback->DescribeResimSteps();
			EXPECT_EQ(Callback->NumResimsEnded, 1);
			EXPECT_EQ(Scene.Frame(), NumForwardSteps);
			ExpectVectorNear(FBodyRecord::Of(Body).X, AtHead.X, "X at the head after the driven resimulation");
			const int32 NumDrivenResimSteps = Callback->NumResimSteps();

			Scene.RequestResimulation(6);
			Scene.Step();
			EXPECT_TRUE(Callback->ResimulatedExactly(NumDrivenResimSteps, 6, NumForwardSteps - 1)) << *Callback->DescribeResimSteps();
			EXPECT_EQ(Callback->NumResimsEnded, 2);
			EXPECT_EQ(Scene.Frame(), NumForwardSteps + 1);
		}

		FRigidTransform3 KinematicTargetFor(int32 Step)
		{
			return FRigidTransform3(FVec3(500 + 10 * Step, 0, 100), FRotation3::Identity);
		}

		/** S-13: in a driven resimulation a body the driver did not declare, moved by the replay and first tracked during it, is not marked out of sync. */
		GTEST_TEST(AllTraits, RewindTest_ResimDriver_DesyncOfUndeclaredBodySuppressed)
		{
			FScopedConsoleVariables CVars;
			/** The sync log is the only place that shows the suppression itself. */
			CVars.Set(TEXT("p.Resim.Debug.LogLevel"), TEXT("1"));

			FScene Scene;
			Scene.AddSphere(FVec3(0, 0, 100));
			FSingleParticlePhysicsProxy* Kinematic = Scene.AddSphere(FVec3(500, 0, 100));
			Kinematic->GetGameThreadAPI().SetObjectState(EObjectStateType::Kinematic);

			/** Long enough for the idle kinematic body to leave the rewind data. */
			const int32 NumSteps = Scene.RewindData->Capacity() + 6;
			Scene.Step(NumSteps);
			ASSERT_EQ(Scene.RewindData->GetNumDirtyParticles(), 1);

			const TSharedRef<TArray<ESyncState>> SyncStates = MakeShared<TArray<ESyncState>>();
			FLogLineCounter SuppressedLines(TEXT("desync SUPPRESSED"));
			FLogLineCounter DesyncedLines(TEXT("DESYNCED by"));
			constexpr int32 NumResimSteps = 4;
			const bool bResimulated = DriveResimulationToHead(Scene, NumSteps - NumResimSteps, [Kinematic, SyncStates](int32 Step)
			{
				SyncStates->Add(Kinematic->GetHandle_LowLevel()->SyncState());
				Kinematic->GetGameThreadAPI().SetKinematicTarget(KinematicTargetFor(Step));
			});
			ASSERT_TRUE(bResimulated);

			ASSERT_EQ(SyncStates->Num(), NumResimSteps);
			for (int32 Idx = 0; Idx < NumResimSteps; ++Idx)
			{
				EXPECT_EQ(static_cast<int32>((*SyncStates)[Idx]), static_cast<int32>(ESyncState::InSync)) << "before resimulated step " << Idx;
			}
			EXPECT_EQ(static_cast<int32>(Kinematic->GetHandle_LowLevel()->SyncState()), static_cast<int32>(ESyncState::InSync));
			EXPECT_GT(SuppressedLines.Num(), 0);
			EXPECT_EQ(DesyncedLines.Num(), 0);

			/** The replay moved the body, so there was something to be out of sync about. */
			ExpectVectorNear(FBodyRecord::Of(Kinematic).X, KinematicTargetFor(NumSteps - 1).GetTranslation(), "X of the kinematic body", 1e-3);
		}
	}
}
