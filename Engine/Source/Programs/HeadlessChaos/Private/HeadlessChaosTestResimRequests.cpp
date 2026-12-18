// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * Resimulation requests on the rewind data: how requests merge into one pending frame, when they are ignored,
 * when the pending frame is cleared, and when a rewind is refused.
 */

#include "HeadlessChaosTestResimScene.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"

namespace ChaosTest
{
	using namespace Chaos;

	namespace ResimRequestsTest
	{
		using namespace ResimTest;

		constexpr int32 NumForwardSteps = 10;

		void Request(FScene& Scene, int32 Frame, FSingleParticlePhysicsProxy* Proxy = nullptr)
		{
			Scene.RequestResimulation(Frame, Proxy);
		}

		/** S-04: without a decision that consumes it, the first request of a frame may move the pending frame forward and later ones of that frame only back. */
		GTEST_TEST(AllTraits, RewindTest_ResimRequests_MergeByFrame)
		{
			FScene Scene;
			Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);
			ASSERT_EQ(Scene.RewindData->CurrentFrame(), NumForwardSteps);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), INDEX_NONE);

			/** No pending frame: the request is stored. Further requests on the same frame keep the oldest. */
			Request(Scene, 6);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 6);
			Request(Scene, 8);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 6);
			Request(Scene, 4);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 4);

			/** No rewind callback is installed, so nothing consumes or clears the pending frame over a step. */
			Scene.Step();
			ASSERT_EQ(Scene.RewindData->GetResimFrame(), 4);

			/** The first request of the next frame takes the newer of the two, the following ones the older. */
			Request(Scene, 7);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 7);
			Request(Scene, 5);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 5);
			Request(Scene, 9);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 5);

			/** A first request older than the pending frame does not move it back; the second one does. */
			Scene.Step();
			Request(Scene, 3);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 5);
			Request(Scene, 3);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 3);
		}

		/** S-04: with p.Resim.AcceptRequestEachFrame off the pending frame only ever gets older. */
		GTEST_TEST(AllTraits, RewindTest_ResimRequests_MergeByFrameLegacy)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.AcceptRequestEachFrame"), TEXT("0"));

			FScene Scene;
			Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);

			Request(Scene, 6);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 6);
			Scene.Step();
			Request(Scene, 8);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 6);
			Request(Scene, 4);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 4);
		}

		/** S-04: a request that names a particle stores the merged pending frame on that particle's island node. */
		GTEST_TEST(AllTraits, RewindTest_ResimRequests_ParticleRequestMarksIsland)
		{
			FScene Scene;
			Scene.AddFloor();
			FSingleParticlePhysicsProxy* BodyA = Scene.AddSphere(FVec3(0, 0, 10));
			FSingleParticlePhysicsProxy* BodyB = Scene.AddSphere(FVec3(1000, 0, 10));
			Scene.EnableCollision(BodyA);
			Scene.EnableCollision(BodyB);
			Scene.Step(NumForwardSteps);

			/** Both rest on the floor, so both have a node in the constraint graph. */
			ASSERT_NE(Scene.Handle(BodyA)->GetConstraintGraphNode(), nullptr);
			ASSERT_NE(Scene.Handle(BodyB)->GetConstraintGraphNode(), nullptr);
			EXPECT_EQ(Scene.IslandResimFrame(BodyA), INDEX_NONE);
			EXPECT_EQ(Scene.IslandResimFrame(BodyB), INDEX_NONE);

			Request(Scene, 6, BodyA);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 6);
			EXPECT_EQ(Scene.IslandResimFrame(BodyA), 6);
			EXPECT_EQ(Scene.IslandResimFrame(BodyB), INDEX_NONE);

			/** The node gets the merged frame, not the frame of the request. */
			Request(Scene, 8, BodyB);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 6);
			EXPECT_EQ(Scene.IslandResimFrame(BodyB), 6);

			Request(Scene, 4, BodyB);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 4);
			EXPECT_EQ(Scene.IslandResimFrame(BodyB), 4);
		}

		struct FRequestAttempt
		{
			int32 Step = INDEX_NONE;
			int32 PendingBefore = INDEX_NONE;
			int32 PendingAfter = INDEX_NONE;
			bool bRewindDataIsResim = false;
			bool bSolverIsResimming = false;
		};

		/** Makes a request from the sim callback hook of every step that runs while the solver resimulates. */
		struct FRequestingSimCallback : public TSimCallbackObject<>
		{
			FPBDRigidsSolver* RigidsSolver = nullptr;
			int32 RequestedFrame = INDEX_NONE;
			TArray<FRequestAttempt> Attempts;

			virtual void OnPreSimulate_Internal() override
			{
				if (RigidsSolver->GetEvolution()->IsResimming())
				{
					FRewindData* RewindData = RigidsSolver->GetRewindData();
					FRequestAttempt& Attempt = Attempts.AddDefaulted_GetRef();
					Attempt.Step = RigidsSolver->GetCurrentFrame();
					Attempt.bRewindDataIsResim = RewindData->IsResim();
					Attempt.bSolverIsResimming = true;
					Attempt.PendingBefore = RewindData->GetResimFrame();
					RewindData->RequestResimulation(RequestedFrame);
					Attempt.PendingAfter = RewindData->GetResimFrame();
				}
			}
		};

		/** Makes a request from the hooks before and after every resimulated step. */
		struct FRequestingRewindCallback : public FRecordingRewindCallback
		{
			using FRecordingRewindCallback::FRecordingRewindCallback;

			int32 RequestedFrame = INDEX_NONE;
			TArray<FRequestAttempt> PreAttempts;
			TArray<FRequestAttempt> PostAttempts;

			void Attempt(TArray<FRequestAttempt>& Attempts, int32 PhysicsStep)
			{
				FRequestAttempt& Attempt = Attempts.AddDefaulted_GetRef();
				Attempt.Step = PhysicsStep;
				Attempt.bRewindDataIsResim = RewindData->IsResim();
				Attempt.bSolverIsResimming = Solver->GetEvolution()->IsResimming();
				Attempt.PendingBefore = RewindData->GetResimFrame();
				RewindData->RequestResimulation(RequestedFrame);
				Attempt.PendingAfter = RewindData->GetResimFrame();
			}

			virtual void PreResimStep_Internal(int32 PhysicsStep, bool bFirstStep) override
			{
				FRecordingRewindCallback::PreResimStep_Internal(PhysicsStep, bFirstStep);
				Attempt(PreAttempts, PhysicsStep);
			}

			virtual void PostResimStep_Internal(int32 PhysicsStep) override
			{
				FRecordingRewindCallback::PostResimStep_Internal(PhysicsStep);
				Attempt(PostAttempts, PhysicsStep);
			}
		};

		constexpr int32 IgnoredRewindFrame = 6;
		/** Newer than the rewind frame, so that a request that is accepted moves the pending frame whatever the merge rule. */
		constexpr int32 IgnoredRequestFrame = IgnoredRewindFrame + 2;

		struct FIgnoredRequestScenario
		{
			FScene Scene;
			FRequestingRewindCallback* Callback = nullptr;
			FRequestingSimCallback* SimCallback = nullptr;

			FIgnoredRequestScenario()
			{
				Callback = Scene.SetRewindCallback<FRequestingRewindCallback>();
				Callback->RequestedFrame = IgnoredRequestFrame;
				SimCallback = Scene.Solver->CreateAndRegisterSimCallbackObject_External<FRequestingSimCallback>();
				SimCallback->RigidsSolver = Scene.Solver;
				SimCallback->RequestedFrame = IgnoredRequestFrame;
				Scene.AddSphere(FVec3(0, 0, 100));
				Scene.Step(NumForwardSteps);

				Callback->Trigger = FRecordingRewindCallback::ETrigger::Scripted;
				Callback->ScriptedFrame = IgnoredRewindFrame;
				Scene.Step();
			}

			static int32 NumChanged(const TArray<FRequestAttempt>& Attempts, int32 NumToCheck)
			{
				int32 Num = 0;
				for (int32 Idx = 0; Idx < NumToCheck; ++Idx)
				{
					Num += (Attempts[Idx].PendingAfter != Attempts[Idx].PendingBefore) ? 1 : 0;
				}
				return Num;
			}
		};

		/** S-04: a request made before a resimulated step, inside it, or after any but the last one leaves the pending frame alone. */
		GTEST_TEST(AllTraits, RewindTest_ResimRequests_IgnoredDuringResim)
		{
			constexpr int32 NumResimSteps = NumForwardSteps - IgnoredRewindFrame;
			FIgnoredRequestScenario Scenario;
			ASSERT_TRUE(Scenario.Callback->ResimulatedExactly(0, IgnoredRewindFrame, NumForwardSteps - 1)) << *Scenario.Callback->DescribeResimSteps();
			ASSERT_EQ(Scenario.Callback->PreAttempts.Num(), NumResimSteps);
			ASSERT_EQ(Scenario.Callback->PostAttempts.Num(), NumResimSteps);
			ASSERT_EQ(Scenario.SimCallback->Attempts.Num(), NumResimSteps);

			EXPECT_EQ(FIgnoredRequestScenario::NumChanged(Scenario.Callback->PreAttempts, NumResimSteps), 0);
			EXPECT_EQ(FIgnoredRequestScenario::NumChanged(Scenario.SimCallback->Attempts, NumResimSteps), 0);
			EXPECT_EQ(FIgnoredRequestScenario::NumChanged(Scenario.Callback->PostAttempts, NumResimSteps - 1), 0);

			/** The pending frame the hooks saw was the frame the resimulation started from. */
			EXPECT_EQ(Scenario.Callback->PreAttempts[0].PendingBefore, IgnoredRewindFrame);
			EXPECT_EQ(Scenario.SimCallback->Attempts[NumResimSteps - 1].PendingAfter, IgnoredRewindFrame);
		}

		/** S-04, disabled: a request made in the hook after the last resimulated step, while the solver still reports a resimulation, must be ignored; measured: accepted (pending frame 6 becomes 8) and the next step resimulates 3 frames from it. */
		GTEST_TEST(AllTraits, DISABLED_RewindTest_ResimRequests_IgnoredAfterLastResimStep)
		{
			constexpr int32 NumResimSteps = NumForwardSteps - IgnoredRewindFrame;
			FIgnoredRequestScenario Scenario;
			ASSERT_EQ(Scenario.Callback->PostAttempts.Num(), NumResimSteps);

			const FRequestAttempt& Last = Scenario.Callback->PostAttempts[NumResimSteps - 1];
			EXPECT_TRUE(Last.bSolverIsResimming);
			EXPECT_EQ(Last.PendingBefore, IgnoredRewindFrame);
			EXPECT_EQ(Last.PendingAfter, Last.PendingBefore) << "rewind data IsResim=" << Last.bRewindDataIsResim;

			/** Nothing was requested outside the resimulation, so the following step does not resimulate again. */
			Scenario.Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
			Scenario.Scene.Step();
			EXPECT_EQ(Scenario.Callback->NumResimSteps(), NumResimSteps);
		}

		/** S-04: a valid pending frame is resimulated from by the solver's own loop, and the pending frame is gone on the step after. */
		GTEST_TEST(AllTraits, RewindTest_ResimRequests_ValidRequestIsConsumed)
		{
			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
			Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);

			Request(Scene, 6);
			Scene.Step();
			ASSERT_EQ(Callback->ValidFramesFound.Num(), 1);
			EXPECT_EQ(Callback->PendingFramesSeen[0], 6);
			EXPECT_EQ(Callback->ValidFramesFound[0], 6);
			EXPECT_TRUE(Callback->ResimulatedExactly(0, 6, NumForwardSteps - 1)) << *Callback->DescribeResimSteps();
			EXPECT_EQ(Callback->NumResimsEnded, 1);
			EXPECT_EQ(Scene.Frame(), NumForwardSteps + 1);

			Scene.Step();
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), INDEX_NONE);
			EXPECT_EQ(Callback->NumResimSteps(), NumForwardSteps - 6);
		}

		/** S-04: a pending frame for which no valid frame is found is cleared, on the rewind data and on the island nodes, and nothing is resimulated. */
		GTEST_TEST(AllTraits, RewindTest_ResimRequests_ClearedWhenNoValidFrame)
		{
			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
			Scene.AddFloor();
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 10));
			Scene.EnableCollision(Body);

			/** Past the capacity, so that the first frames have left the history. */
			const int32 NumSteps = Scene.RewindData->Capacity() + 6;
			Scene.Step(NumSteps);
			const int32 EarliestFrame = Scene.RewindData->GetEarliestFrame_Internal();
			ASSERT_GT(EarliestFrame, 3);
			ASSERT_NE(Scene.Handle(Body)->GetConstraintGraphNode(), nullptr);

			Request(Scene, EarliestFrame - 3, Body);
			ASSERT_EQ(Scene.RewindData->GetResimFrame(), EarliestFrame - 3);
			ASSERT_EQ(Scene.IslandResimFrame(Body), EarliestFrame - 3);

			Scene.Step();
			ASSERT_EQ(Callback->ValidFramesFound.Num(), 1);
			EXPECT_EQ(Callback->PendingFramesSeen[0], EarliestFrame - 3);
			EXPECT_EQ(Callback->ValidFramesFound[0], INDEX_NONE);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), INDEX_NONE);
			EXPECT_EQ(Scene.IslandResimFrame(Body), INDEX_NONE);
			EXPECT_EQ(Callback->NumResimSteps(), 0);
			EXPECT_EQ(Scene.Frame(), NumSteps + 1);
		}

		/** A scene that ran NumForwardSteps steps with one falling body, a pending request for PendingFrame and a callback that answers the next decision with DecisionFrame. */
		struct FRefusalScenario
		{
			FScene Scene;
			FRecordingRewindCallback* Callback = nullptr;

			explicit FRefusalScenario(int32 NumSteps = NumForwardSteps)
			{
				Callback = Scene.SetRewindCallback();
				Scene.AddSphere(FVec3(0, 0, 100));
				Scene.Step(NumSteps);
			}

			void Decide(int32 PendingFrame, int32 DecisionFrame)
			{
				Request(Scene, PendingFrame);
				Callback->Trigger = FRecordingRewindCallback::ETrigger::Scripted;
				Callback->ScriptedFrame = DecisionFrame;
				Scene.Step();
			}
		};

		/** S-06: with p.Resim.ForceSkipResim the rewind is refused and the pending frame cleared. */
		GTEST_TEST(AllTraits, RewindTest_ResimRefusals_ForceSkip)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.ForceSkipResim"), TEXT("1"));

			FRefusalScenario Scenario;
			Scenario.Decide(/*PendingFrame=*/6, /*DecisionFrame=*/6);
			EXPECT_EQ(Scenario.Callback->NumResimSteps(), 0);
			EXPECT_EQ(Scenario.Callback->NumResimsEnded, 0);
			EXPECT_EQ(Scenario.Scene.RewindData->GetResimFrame(), INDEX_NONE);
			EXPECT_EQ(Scenario.Scene.Frame(), NumForwardSteps + 1);
		}

		/** S-06: a rewind to a frame that is not simulated yet is refused and the pending frame cleared. */
		GTEST_TEST(AllTraits, RewindTest_ResimRefusals_FrameAfterLatest)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Chaos.EnableRewindLogs"), TEXT("1"));
			FLogLineCounter Reason(TEXT("Failed due to rewind frame being later than latest simulated frame"));

			FRefusalScenario Scenario;
			Scenario.Decide(/*PendingFrame=*/6, /*DecisionFrame=*/NumForwardSteps + 2);
			EXPECT_EQ(Reason.Num(), 1);
			EXPECT_EQ(Scenario.Callback->NumResimSteps(), 0);
			EXPECT_EQ(Scenario.Scene.RewindData->GetResimFrame(), INDEX_NONE);
			EXPECT_EQ(Scenario.Scene.Frame(), NumForwardSteps + 1);
		}

		/** S-06: a rewind to a frame that has left the history needs more frames than the push data history holds; it is refused for that reason and the pending frame cleared. */
		GTEST_TEST(AllTraits, RewindTest_ResimRefusals_FrameOlderThanHistory)
		{
			FScene ProbeScene;
			const int32 NumSteps = ProbeScene.RewindData->Capacity() + 6;

			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Chaos.EnableRewindLogs"), TEXT("1"));
			FLogLineCounter Reason(TEXT("Failed due to NumResimFrames is larger than the cached data in marshaling manager"));

			FRefusalScenario Scenario(NumSteps);
			const int32 EarliestFrame = Scenario.Scene.RewindData->GetEarliestFrame_Internal();
			ASSERT_GT(EarliestFrame, 1);
			Scenario.Decide(/*PendingFrame=*/EarliestFrame + 3, /*DecisionFrame=*/EarliestFrame - 1);
			EXPECT_EQ(Reason.Num(), 1);
			EXPECT_EQ(Scenario.Callback->NumResimSteps(), 0);
			EXPECT_EQ(Scenario.Scene.RewindData->GetResimFrame(), INDEX_NONE);
			EXPECT_EQ(Scenario.Scene.Frame(), NumSteps + 1);
		}

		/** S-06: with a full history and game thread writes since the last rewind, the earliest frame itself is refused and the frame after it is not. */
		GTEST_TEST(AllTraits, RewindTest_ResimRefusals_EarliestFrameOfFullHistory)
		{
			FScene ProbeScene;
			const int32 NumSteps = ProbeScene.RewindData->Capacity() + 6;

			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Chaos.EnableRewindLogs"), TEXT("1"));
			FLogLineCounter Reason(TEXT("Failed due to rewinding to last available frame and bNeedsSave is set to true"));

			FRefusalScenario Scenario(NumSteps);
			FRewindData* RewindData = Scenario.Scene.RewindData;
			ASSERT_EQ(RewindData->GetFramesSaved(), RewindData->Capacity());
			const int32 EarliestFrame = RewindData->GetEarliestFrame_Internal();

			Scenario.Decide(/*PendingFrame=*/EarliestFrame, /*DecisionFrame=*/EarliestFrame);
			EXPECT_EQ(Reason.Num(), 1);
			EXPECT_EQ(Scenario.Callback->NumResimSteps(), 0);
			EXPECT_EQ(RewindData->GetResimFrame(), INDEX_NONE);

			/** One step later the history starts one frame later; the frame after its earliest one can be rewound to. */
			const int32 NextEarliestFrame = RewindData->GetEarliestFrame_Internal();
			ASSERT_EQ(NextEarliestFrame, EarliestFrame + 1);
			Scenario.Decide(/*PendingFrame=*/NextEarliestFrame + 1, /*DecisionFrame=*/NextEarliestFrame + 1);
			EXPECT_TRUE(Scenario.Callback->ResimulatedExactly(0, NextEarliestFrame + 1, NumSteps)) << *Scenario.Callback->DescribeResimSteps();
		}

		/** Steps until the rewind data no longer reports a cooldown; returns how many steps it was still reported after. */
		int32 StepThroughCooldown(FScene& Scene)
		{
			int32 NumSteps = 0;
			while (Scene.RewindData->IsResimCooldown() && NumSteps < 100)
			{
				Scene.Step();
				++NumSteps;
			}
			return NumSteps;
		}

		/** S-06: during the cooldown after a resimulation the next rewind is refused and its request kept; it runs on the first decision after the cooldown. */
		GTEST_TEST(AllTraits, RewindTest_ResimRefusals_Cooldown)
		{
			constexpr int32 CooldownFrames = 3;
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.CooldownFrames"), TEXT("3"));

			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
			Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);

			/** The first resimulation, decided at frame NumForwardSteps, starts the cooldown. */
			Request(Scene, 6);
			Scene.Step();
			ASSERT_TRUE(Callback->ResimulatedExactly(0, 6, NumForwardSteps - 1)) << *Callback->DescribeResimSteps();
			const int32 NumFirstResimSteps = Callback->NumResimSteps();
			EXPECT_TRUE(Scene.RewindData->IsResimCooldown());

			/** Refused on the decisions at the first and second frame after it; the request stays. */
			Request(Scene, 8);
			ASSERT_EQ(Scene.RewindData->GetResimFrame(), 8);
			for (int32 Decision = 1; Decision < CooldownFrames; ++Decision)
			{
				Scene.Step();
				EXPECT_EQ(Callback->NumResimSteps(), NumFirstResimSteps) << "decision " << Decision;
				EXPECT_EQ(Scene.RewindData->GetResimFrame(), 8) << "decision " << Decision;
			}

			/** The decision CooldownFrames frames after the first resimulation rewinds. */
			EXPECT_FALSE(Scene.RewindData->IsResimCooldown());
			Scene.Step();
			EXPECT_TRUE(Callback->ResimulatedExactly(NumFirstResimSteps, 8, NumForwardSteps + CooldownFrames - 1)) << *Callback->DescribeResimSteps();
		}

		/** Runs one resimulation of Depth frames and returns for how many frames after its decision frame a rewind is refused. */
		int32 MeasureCooldownAfterResim(int32 Depth, int32& OutHistoryFrames)
		{
			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);
			OutHistoryFrames = Scene.RewindData->GetLatestFrame() - Scene.RewindData->GetEarliestFrame_Internal();

			Callback->Trigger = FRecordingRewindCallback::ETrigger::Scripted;
			Callback->ScriptedFrame = NumForwardSteps - Depth;
			Scene.Step();
			EXPECT_EQ(Callback->NumResimSteps(), Depth);

			/** The step that resimulated also simulated the decision frame, so one frame of the cooldown has passed already. */
			return StepThroughCooldown(Scene) + 1;
		}

		/** S-06: the cooldown lasts the larger of p.Resim.CooldownFrames and the depth-scaled part, which has an upper limit and never outlasts the history. */
		GTEST_TEST(AllTraits, RewindTest_ResimRefusals_CooldownLength)
		{
			constexpr int32 Depth = 4;
			int32 HistoryFrames = 0;
			{
				FScopedConsoleVariables CVars;
				CVars.Set(TEXT("p.Resim.CooldownDepthScale"), TEXT("0.6"));
				/** ceil(4 * 0.6) = 3 frames. */
				EXPECT_EQ(MeasureCooldownAfterResim(Depth, HistoryFrames), 3);
			}
			{
				FScopedConsoleVariables CVars;
				CVars.Set(TEXT("p.Resim.CooldownDepthScale"), TEXT("0.6"));
				CVars.Set(TEXT("p.Resim.CooldownFrames"), TEXT("5"));
				EXPECT_EQ(MeasureCooldownAfterResim(Depth, HistoryFrames), 5);
			}
			{
				FScopedConsoleVariables CVars;
				CVars.Set(TEXT("p.Resim.CooldownDepthScale"), TEXT("1.5"));
				CVars.Set(TEXT("p.Resim.CooldownDepthMaxFrames"), TEXT("2"));
				/** ceil(4 * 1.5) = 6 frames, limited to 2. */
				EXPECT_EQ(MeasureCooldownAfterResim(Depth, HistoryFrames), 2);
			}
			{
				FScopedConsoleVariables CVars;
				CVars.Set(TEXT("p.Resim.CooldownDepthScale"), TEXT("10"));
				/** 40 frames, limited to the history length less one frame less the depth. */
				const int32 Measured = MeasureCooldownAfterResim(Depth, HistoryFrames);
				ASSERT_EQ(HistoryFrames, NumForwardSteps);
				EXPECT_EQ(Measured, HistoryFrames - 1 - Depth);
			}
		}

		/** Sleeps in the first step of a resimulation, so that the resimulation takes longer than one fixed step of real time. */
		struct FSlowResimCallback : public TSimCallbackObject<>
		{
			FPBDRigidsSolver* RigidsSolver = nullptr;
			float SleepSeconds = 0;
			int32 NumSleeps = 0;

			virtual void OnPreSimulate_Internal() override
			{
				if (SleepSeconds > 0 && RigidsSolver->GetEvolution()->IsResimming() && RigidsSolver->GetEvolution()->IsResetting())
				{
					FPlatformProcess::Sleep(SleepSeconds);
					++NumSleeps;
				}
			}
		};

		struct FSlowResimScenario
		{
			static constexpr float SlowStepSeconds = 0.3f;

			FScene Scene;
			FRecordingRewindCallback* Callback = nullptr;
			FSlowResimCallback* SlowCallback = nullptr;
			double SlowResimSeconds = 0;
			int32 NumFirstResimSteps = 0;

			static FSceneSettings Settings()
			{
				FSceneSettings SceneSettings;
				SceneSettings.FixedDt = 0.01;
				return SceneSettings;
			}

			FSlowResimScenario()
				: Scene(Settings())
			{
				Callback = Scene.SetRewindCallback();
				Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
				SlowCallback = Scene.Solver->CreateAndRegisterSimCallbackObject_External<FSlowResimCallback>();
				SlowCallback->RigidsSolver = Scene.Solver;
				Scene.AddSphere(FVec3(0, 0, 100));
				Scene.Step(NumForwardSteps);

				/** A resimulation that takes about 30 fixed steps of real time. */
				SlowCallback->SleepSeconds = SlowStepSeconds;
				Request(Scene, 6);
				const double StartSeconds = FPlatformTime::Seconds();
				Scene.Step();
				SlowResimSeconds = FPlatformTime::Seconds() - StartSeconds;
				SlowCallback->SleepSeconds = 0;
				NumFirstResimSteps = Callback->NumResimSteps();
			}
		};

		/** S-06: after a resimulation that took longer than one fixed step, the next rewind is refused and its request kept until that excess of real time has passed. */
		GTEST_TEST(AllTraits, RewindTest_ResimRefusals_PerformanceGuard)
		{
			FSlowResimScenario Scenario;
			FScene& Scene = Scenario.Scene;
			ASSERT_EQ(Scenario.SlowCallback->NumSleeps, 1);
			ASSERT_TRUE(Scenario.Callback->ResimulatedExactly(0, 6, NumForwardSteps - 1)) << *Scenario.Callback->DescribeResimSteps();

			/** Right after: refused, request kept, also over a second decision. */
			Request(Scene, 8);
			Scene.Step();
			EXPECT_EQ(Scenario.Callback->NumResimSteps(), Scenario.NumFirstResimSteps);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 8);
			Scene.Step();
			EXPECT_EQ(Scenario.Callback->NumResimSteps(), Scenario.NumFirstResimSteps);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), 8);

			/** The whole slow step is longer than the excess the guard waits for. */
			FPlatformProcess::Sleep(static_cast<float>(Scenario.SlowResimSeconds));
			Scene.Step();
			EXPECT_TRUE(Scenario.Callback->ResimulatedExactly(Scenario.NumFirstResimSteps, 8, NumForwardSteps + 2)) << *Scenario.Callback->DescribeResimSteps();
		}

		/** S-06: with p.Resim.GuardFromPerformanceCollapse off a slow resimulation does not hold back the next one. */
		GTEST_TEST(AllTraits, RewindTest_ResimRefusals_PerformanceGuardOff)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.GuardFromPerformanceCollapse"), TEXT("0"));

			FSlowResimScenario Scenario;
			FScene& Scene = Scenario.Scene;
			ASSERT_EQ(Scenario.SlowCallback->NumSleeps, 1);

			Request(Scene, 8);
			Scene.Step();
			EXPECT_TRUE(Scenario.Callback->ResimulatedExactly(Scenario.NumFirstResimSteps, 8, NumForwardSteps)) << *Scenario.Callback->DescribeResimSteps();
		}
	}
}
