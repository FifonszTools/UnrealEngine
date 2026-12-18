// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * Bubble resimulation: which bodies around the body that requested the resimulation are resimulated,
 * how the bodies outside are frozen and released, and what a request without a body does.
 */

#include "HeadlessChaosTestResimScene.h"

namespace ChaosTest
{
	using namespace Chaos;

	namespace ResimBubbleTest
	{
		using namespace ResimTest;

		constexpr int32 NumForwardSteps = 10;
		constexpr int32 RewindFrame = 6;

		/** Spheres of radius 10 on a line. The bubble of the corrected body, 10 thick, reaches the next body on each side, and each further body is reached only through the one before it. */
		enum EBody : int32
		{
			BehindKinematic,
			Kinematic,
			Corrected,
			FirstPass,
			SecondPass,
			ThirdPass,
			FourthPass,
			FarAway,
			NumBodies
		};

		constexpr FReal BodyPositionX[NumBodies] = { -50, -25, 0, 25, 50, 75, 100, 1000 };

		/** Also records whether a box around the whole scene overlaps a resimulation bubble on the first resimulated step. */
		struct FBubbleRewindCallback : public FStateRecordingRewindCallback
		{
			using FStateRecordingRewindCallback::FStateRecordingRewindCallback;

			bool bSceneOverlapsBubble = false;

			virtual void PreResimStep_Internal(int32 PhysicsStep, bool bFirstStep) override
			{
				FStateRecordingRewindCallback::PreResimStep_Internal(PhysicsStep, bFirstStep);
				if (bFirstStep)
				{
					bSceneOverlapsBubble = RewindData->OverlapsAnyResimBubble(FAABB3(FVec3(-100000), FVec3(100000)));
				}
			}
		};

		struct FBubbleScenario
		{
			FScopedConsoleVariables CVars;
			FScene Scene;
			FBubbleRewindCallback* Callback = nullptr;
			TArray<FSingleParticlePhysicsProxy*> Bodies;
			const FVec3 FarAwayVelocity = FVec3(0, 5, 0);

			FBubbleScenario()
				: Scene(Settings())
			{
				CVars.Set(TEXT("p.Chaos.BubbleResim.Enable"), TEXT("1"));
				Callback = Scene.SetRewindCallback<FBubbleRewindCallback>();
				Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
				for (int32 Body = 0; Body < NumBodies; ++Body)
				{
					FSingleParticlePhysicsProxy* Proxy = Scene.AddSphere(FVec3(BodyPositionX[Body], 0, 0));
					Proxy->GetGameThreadAPI().SetSleepType(ESleepType::NeverSleep);
					Bodies.Add(Proxy);
				}
				Bodies[Kinematic]->GetGameThreadAPI().SetObjectState(EObjectStateType::Kinematic);
				Bodies[FarAway]->GetGameThreadAPI().SetV(FarAwayVelocity);
				Callback->Watched = Bodies;
				Scene.Step(NumForwardSteps);
			}

			static FSceneSettings Settings()
			{
				FSceneSettings SceneSettings;
				SceneSettings.Gravity = FVec3(0);
				return SceneSettings;
			}

			/** The corrected body, or no body, requests a resimulation from RewindFrame, and the next step runs it. */
			void Resimulate(bool bRequestWithBody = true)
			{
				Scene.RequestResimulation(RewindFrame, bRequestWithBody ? Bodies[Corrected] : nullptr);
				Scene.Step();
				EXPECT_TRUE(Callback->ResimulatedExactly(0, RewindFrame, NumForwardSteps - 1)) << *Callback->DescribeResimSteps();
			}

			/** The state of a body in the middle of the resimulation. */
			FBodyRecord DuringResim(int32 Body) const
			{
				return Callback->BeforeResimStep(RewindFrame + 1, Body);
			}

			void ExpectResimulated(int32 Body, EObjectStateType ExpectedObjectState = EObjectStateType::Dynamic) const
			{
				EXPECT_EQ(static_cast<int32>(DuringResim(Body).ResimType), static_cast<int32>(EResimType::FullResim)) << "body " << Body;
				EXPECT_EQ(static_cast<int32>(DuringResim(Body).ObjectState), static_cast<int32>(ExpectedObjectState)) << "body " << Body;
			}

			void ExpectFrozen(int32 Body, EObjectStateType ExpectedObjectState = EObjectStateType::Kinematic) const
			{
				EXPECT_EQ(static_cast<int32>(DuringResim(Body).ResimType), static_cast<int32>(EResimType::FrozenDuringResim)) << "body " << Body;
				EXPECT_EQ(static_cast<int32>(DuringResim(Body).ObjectState), static_cast<int32>(ExpectedObjectState)) << "body " << Body;
			}

			/** After the resimulation every body has the object state it had before. */
			void ExpectObjectStatesRestored() const
			{
				for (int32 Body = 0; Body < NumBodies; ++Body)
				{
					const EObjectStateType Expected = Body == Kinematic ? EObjectStateType::Kinematic : EObjectStateType::Dynamic;
					EXPECT_EQ(static_cast<int32>(FBodyRecord::Of(Bodies[Body]).ObjectState), static_cast<int32>(Expected)) << "body " << Body;
				}
			}
		};

		/** S-12: the bubble grows over the bodies it overlaps, for p.Chaos.BubbleResim.MaxNumTriesForResimBubbleGrowth passes (3 by default); the bodies it reached are resimulated, the others frozen. */
		GTEST_TEST(AllTraits, RewindTest_ResimBubble_GrowthAndPassLimit)
		{
			FBubbleScenario Scenario;
			Scenario.Resimulate();
			EXPECT_TRUE(Scenario.Callback->bSceneOverlapsBubble);
			Scenario.ExpectResimulated(Corrected);
			Scenario.ExpectResimulated(FirstPass);
			Scenario.ExpectResimulated(SecondPass);
			Scenario.ExpectResimulated(ThirdPass);
			Scenario.ExpectFrozen(FourthPass);
			Scenario.ExpectFrozen(FarAway);
			Scenario.ExpectObjectStatesRestored();
		}

		/** S-12: with one pass only the bodies that overlap the bubble of the corrected body itself are resimulated. */
		GTEST_TEST(AllTraits, RewindTest_ResimBubble_GrowthLimitedToOnePass)
		{
			FBubbleScenario Scenario;
			Scenario.CVars.Set(TEXT("p.Chaos.BubbleResim.MaxNumTriesForResimBubbleGrowth"), TEXT("1"));
			Scenario.Resimulate();
			Scenario.ExpectResimulated(Corrected);
			Scenario.ExpectResimulated(FirstPass);
			Scenario.ExpectFrozen(SecondPass);
			Scenario.ExpectFrozen(ThirdPass);
			Scenario.ExpectFrozen(FourthPass);
			Scenario.ExpectObjectStatesRestored();
		}

		/** S-12: the bubble is swept along the velocity of the corrected body over the resimulated time, so it takes in a body ahead of it and not one as far behind it. */
		GTEST_TEST(AllTraits, RewindTest_ResimBubble_SweptAlongVelocity)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Chaos.BubbleResim.Enable"), TEXT("1"));

			constexpr int32 MovingIdx = 0;
			constexpr int32 AheadIdx = 1;
			constexpr int32 BehindIdx = 2;
			FSceneSettings Settings;
			Settings.Gravity = FVec3(0);
			FScene Scene(Settings);
			FStateRecordingRewindCallback* Callback = Scene.SetRewindCallback<FStateRecordingRewindCallback>();
			Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;

			/** At the rewind frame the moving body is at X = 60 and has 4 frames of 10 units each to go; the two others are 75 units away from that point. */
			FSingleParticlePhysicsProxy* Moving = Scene.AddSphere(FVec3(0, 0, 0));
			Moving->GetGameThreadAPI().SetV(FVec3(10, 0, 0));
			FSingleParticlePhysicsProxy* Ahead = Scene.AddSphere(FVec3(135, 0, 0));
			FSingleParticlePhysicsProxy* Behind = Scene.AddSphere(FVec3(-15, 0, 0));
			for (FSingleParticlePhysicsProxy* Body : { Moving, Ahead, Behind })
			{
				Body->GetGameThreadAPI().SetSleepType(ESleepType::NeverSleep);
			}
			Callback->Watched = { Moving, Ahead, Behind };
			Scene.Step(NumForwardSteps);
			ASSERT_NEAR(FBodyRecord::Of(Moving).X.X, 100, UE_KINDA_SMALL_NUMBER);

			Scene.RequestResimulation(RewindFrame, Moving);
			Scene.Step();
			ASSERT_TRUE(Callback->ResimulatedExactly(0, RewindFrame, NumForwardSteps - 1)) << *Callback->DescribeResimSteps();
			EXPECT_NEAR(Callback->BeforeResimStep(RewindFrame, MovingIdx).X.X, 60, UE_KINDA_SMALL_NUMBER);
			EXPECT_EQ(static_cast<int32>(Callback->BeforeResimStep(RewindFrame + 1, MovingIdx).ResimType), static_cast<int32>(EResimType::FullResim));
			EXPECT_EQ(static_cast<int32>(Callback->BeforeResimStep(RewindFrame + 1, AheadIdx).ResimType), static_cast<int32>(EResimType::FullResim));
			EXPECT_EQ(static_cast<int32>(Callback->BeforeResimStep(RewindFrame + 1, BehindIdx).ResimType), static_cast<int32>(EResimType::FrozenDuringResim));
		}

		/** S-12: with freeze mode 0 the bodies outside the bubble are static during the resimulation instead of kinematic, and dynamic again after it. */
		GTEST_TEST(AllTraits, RewindTest_ResimBubble_FreezeModeStatic)
		{
			FBubbleScenario Scenario;
			Scenario.CVars.Set(TEXT("p.Chaos.BubbleResim.FreezeMode"), TEXT("0"));
			Scenario.Resimulate();
			Scenario.ExpectResimulated(Corrected);
			Scenario.ExpectFrozen(FourthPass, EObjectStateType::Static);
			Scenario.ExpectFrozen(FarAway, EObjectStateType::Static);
			Scenario.ExpectObjectStatesRestored();
		}

		/** S-12: a kinematic body that overlaps the bubble takes part in the resimulation but does not grow the bubble. */
		GTEST_TEST(AllTraits, RewindTest_ResimBubble_KinematicInBubbleDoesNotGrowIt)
		{
			FBubbleScenario Scenario;
			Scenario.Resimulate();
			Scenario.ExpectResimulated(Kinematic, EObjectStateType::Kinematic);
			Scenario.ExpectFrozen(BehindKinematic);
			Scenario.ExpectObjectStatesRestored();
		}

		/** S-12: with p.Chaos.BubbleResim.IncludeKinematicParticlesInBubbleGrowth a kinematic body grows the bubble like a dynamic one. */
		GTEST_TEST(AllTraits, RewindTest_ResimBubble_KinematicGrowsBubbleWhenIncluded)
		{
			FBubbleScenario Scenario;
			Scenario.CVars.Set(TEXT("p.Chaos.BubbleResim.IncludeKinematicParticlesInBubbleGrowth"), TEXT("1"));
			Scenario.Resimulate();
			Scenario.ExpectResimulated(Kinematic, EObjectStateType::Kinematic);
			Scenario.ExpectResimulated(BehindKinematic);
			Scenario.ExpectObjectStatesRestored();
		}

		/** S-12: a body outside the bubble keeps its head position and velocity through every resimulated step and carries on from them after the resimulation. */
		GTEST_TEST(AllTraits, RewindTest_ResimBubble_FrozenBodiesUntouched)
		{
			FBubbleScenario Scenario;
			const FBodyRecord AtHead = FBodyRecord::Of(Scenario.Bodies[FarAway]);
			ASSERT_NEAR(AtHead.X.Y, NumForwardSteps * Scenario.FarAwayVelocity.Y * Scenario.Scene.FixedDt, UE_KINDA_SMALL_NUMBER);

			Scenario.Resimulate();
			for (int32 Step = RewindFrame; Step < NumForwardSteps; ++Step)
			{
				ExpectVectorNear(Scenario.Callback->BeforeResimStep(Step, FarAway).X, AtHead.X, "X before a resimulated step", 0);
				ExpectVectorNear(Scenario.Callback->AfterResimStep(Step, FarAway).X, AtHead.X, "X after a resimulated step", 0);
				ExpectVectorNear(Scenario.Callback->AfterResimStep(Step, FarAway).V, AtHead.V, "V after a resimulated step", 0);
			}

			/** The step that resimulated also simulated the frame after the head. */
			const FBodyRecord AfterStep = FBodyRecord::Of(Scenario.Bodies[FarAway]);
			ExpectVectorNear(AfterStep.X, AtHead.X + Scenario.FarAwayVelocity * Scenario.Scene.FixedDt, "X after the step");
			ExpectVectorNear(AfterStep.V, Scenario.FarAwayVelocity, "V after the step");
		}

		/** S-12 (characterization): a request that names no body seeds no bubble, so every dynamic body is frozen for the whole resimulation. */
		GTEST_TEST(AllTraits, RewindTest_ResimBubble_RequestWithoutBodySeedsNoBubble)
		{
			FBubbleScenario Scenario;
			Scenario.Resimulate(/*bRequestWithBody=*/false);
			EXPECT_FALSE(Scenario.Callback->bSceneOverlapsBubble);
			for (int32 Body = 0; Body < NumBodies; ++Body)
			{
				if (Body != Kinematic)
				{
					Scenario.ExpectFrozen(Body);
				}
			}
			Scenario.ExpectObjectStatesRestored();
		}

		/** S-12 (characterization): after a bubble resimulation every tracked body is in sync, also the corrected one that left its recorded path. */
		GTEST_TEST(AllTraits, RewindTest_ResimBubble_EveryBodyInSyncAtEnd)
		{
			FBubbleScenario Scenario;
			const FVec3 CorrectedX(BodyPositionX[Corrected], 0, 3);
			Scenario.Scene.SetTarget(Scenario.Bodies[Corrected], RewindFrame, CorrectedX, FVec3(0));
			Scenario.Resimulate();

			ExpectVectorNear(Scenario.Callback->BeforeResimStep(RewindFrame, Corrected).X, CorrectedX, "X of the corrected body at the rewind frame", 0);
			EXPECT_NE(static_cast<int32>(Scenario.Callback->AfterResimStep(RewindFrame + 1, Corrected).SyncState), static_cast<int32>(ESyncState::InSync));
			for (int32 Body = 0; Body < NumBodies; ++Body)
			{
				EXPECT_EQ(static_cast<int32>(FBodyRecord::Of(Scenario.Bodies[Body]).SyncState), static_cast<int32>(ESyncState::InSync)) << "body " << Body;
			}
			ExpectVectorNear(FBodyRecord::Of(Scenario.Bodies[Corrected]).X, CorrectedX, "X of the corrected body after the resimulation");
		}

		/** S-13: an external driver cannot begin a resimulation while bubble resimulation is on; the solver stays at its head. */
		GTEST_TEST(AllTraits, RewindTest_ResimDriver_RefusedWithBubbleResim)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Chaos.BubbleResim.Enable"), TEXT("1"));

			FScene Scene;
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);
			const FBodyRecord AtHead = FBodyRecord::Of(Body);

			FPhysicsResimulationManager& Manager = Scene.Solver->GetResimulationManager();
			int32 Owner = 0;
			ASSERT_TRUE(Manager.AcquireDriver(&Owner));
			Manager.RequestResimFrame_External(RewindFrame);
			int32 FirstStep = INDEX_NONE;
			int32 LastStep = INDEX_NONE;
			ASSERT_TRUE(Manager.QueryResimRange_External(FirstStep, LastStep));
			EXPECT_EQ(FirstStep, RewindFrame);
			EXPECT_EQ(LastStep, NumForwardSteps - 1);

			/** The refusal is logged as a warning the first time it happens in a process. */
			FExpectedWarningScope ExpectedWarning(TEXT("p.Chaos.BubbleResim.Enable is not supported with an external resim driver"));
			int32 ResimStep = FirstStep;
			EXPECT_FALSE(Manager.BeginResimulation_External(ResimStep, LastStep));
			EXPECT_EQ(Scene.Frame(), NumForwardSteps);
			EXPECT_FALSE(Scene.RewindData->IsResim());
			EXPECT_FALSE(Scene.Solver->GetEvolution()->IsResimming());
			ExpectVectorNear(FBodyRecord::Of(Body).X, AtHead.X, "X at the head", 0);

			/** Nothing is open, so the claim can be released and the solver steps on. */
			Manager.ReleaseDriver(&Owner);
			EXPECT_FALSE(Manager.IsDriven());
			Scene.Step();
			EXPECT_EQ(Scene.Frame(), NumForwardSteps + 1);
		}
	}
}
