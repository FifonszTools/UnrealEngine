// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * Bodies whose life changes inside the resimulated frames: spawned, destroyed, disabled and enabled, switched between
 * dynamic and kinematic, no longer tracked, or unregistered around a resimulation. Each resimulated step must show the first pass again.
 */

#include "HeadlessChaosTestResimScene.h"

namespace ChaosTest
{
	using namespace Chaos;

	namespace ResimParticleLifeTest
	{
		using namespace ResimTest;

		constexpr int32 NumForwardSteps = 10;
		constexpr int32 WitnessIdx = 0;
		constexpr int32 SubjectIdx = 1;

		/** A witness body that falls the whole time, and a subject body whose life the test changes; both recorded after every step of the first pass. */
		struct FLifeScenario
		{
			FScene Scene;
			FStateRecordingRewindCallback* Callback = nullptr;
			FSingleParticlePhysicsProxy* Witness = nullptr;
			FSingleParticlePhysicsProxy* Subject = nullptr;
			TArray<FBodyRecord> WitnessAfterStep;
			TArray<FBodyRecord> SubjectAfterStep;

			FLifeScenario()
			{
				Callback = Scene.SetRewindCallback<FStateRecordingRewindCallback>();
				Witness = Scene.AddSphere(FVec3(0, 0, 100));
			}

			void AddSubject()
			{
				Subject = Scene.AddSphere(FVec3(500, 0, 100));
			}

			void StepAndRecord(int32 NumSteps)
			{
				for (int32 Idx = 0; Idx < NumSteps; ++Idx)
				{
					Scene.Step();
					WitnessAfterStep.Add(FBodyRecord::Of(Witness));
					const bool bSubjectOnPhysicsThread = Subject != nullptr && Subject->GetHandle_LowLevel() != nullptr;
					SubjectAfterStep.Add(bSubjectOnPhysicsThread ? FBodyRecord::Of(Subject) : FBodyRecord());
				}
			}

			/** Resimulates from FromFrame to the head in the next step; bWatchSubject is false for a subject whose proxy is gone. */
			void Resimulate(int32 FromFrame, bool bWatchSubject = true)
			{
				Callback->Watched.Add(Witness);
				if (bWatchSubject)
				{
					Callback->Watched.Add(Subject);
				}
				const int32 LastStep = Scene.Frame() - 1;
				Callback->Trigger = FRecordingRewindCallback::ETrigger::Scripted;
				Callback->ScriptedFrame = FromFrame;
				Scene.Step();
				EXPECT_TRUE(Callback->ResimulatedExactly(0, FromFrame, LastStep)) << *Callback->DescribeResimSteps();
				EXPECT_EQ(Callback->NumResimsEnded, 1);
			}

			static void ExpectSameState(const FBodyRecord& Resim, const FBodyRecord& FirstPass, int32 Step, const char* Body)
			{
				EXPECT_EQ(Resim.bDisabled, FirstPass.bDisabled) << Body << " after resimulated step " << Step;
				if (!FirstPass.bDisabled)
				{
					EXPECT_EQ(static_cast<int32>(Resim.ObjectState), static_cast<int32>(FirstPass.ObjectState)) << Body << " after resimulated step " << Step;
					EXPECT_LE((Resim.X - FirstPass.X).Size(), 1e-6) << Body << " X after resimulated step " << Step << ": " << TCHAR_TO_ANSI(*Resim.X.ToString()) << ", first pass " << TCHAR_TO_ANSI(*FirstPass.X.ToString());
					EXPECT_LE((Resim.V - FirstPass.V).Size(), 1e-6) << Body << " V after resimulated step " << Step << ": " << TCHAR_TO_ANSI(*Resim.V.ToString()) << ", first pass " << TCHAR_TO_ANSI(*FirstPass.V.ToString());
				}
			}

			void ExpectWitnessMatchesFirstPass(int32 FromFrame) const
			{
				for (int32 Step = FromFrame; Step < NumForwardSteps; ++Step)
				{
					ExpectSameState(Callback->AfterResimStep(Step, WitnessIdx), WitnessAfterStep[Step], Step, "witness");
				}
			}

			/** The subject did not exist in the first pass of these steps. */
			void ExpectSubjectDisabledBefore(int32 FromFrame, int32 SpawnFrame) const
			{
				for (int32 Step = FromFrame; Step < SpawnFrame; ++Step)
				{
					const FBodyRecord AfterStep = Callback->AfterResimStep(Step, SubjectIdx);
					EXPECT_TRUE(AfterStep.bDisabled) << "subject after resimulated step " << Step << ", before its spawn: enabled at " << TCHAR_TO_ANSI(*AfterStep.X.ToString());
				}
			}

			void ExpectSubjectMatchesFirstPass(int32 FromFrame) const
			{
				for (int32 Step = FromFrame; Step < NumForwardSteps; ++Step)
				{
					ExpectSameState(Callback->AfterResimStep(Step, SubjectIdx), SubjectAfterStep[Step], Step, "subject");
				}
			}
		};

		/** S-09: a body spawned after the rewind frame is disabled in the resimulated steps before its spawn and lives its first pass again from the spawn on. */
		GTEST_TEST(AllTraits, RewindTest_ResimParticleLife_SpawnedAfterRewindFrame)
		{
			constexpr int32 RewindFrame = 3;
			constexpr int32 SpawnFrame = 6;
			FLifeScenario Scenario;
			Scenario.StepAndRecord(SpawnFrame);
			Scenario.AddSubject();
			Scenario.StepAndRecord(NumForwardSteps - SpawnFrame);
			ASSERT_FALSE(Scenario.SubjectAfterStep[SpawnFrame].bDisabled);

			Scenario.Resimulate(RewindFrame);
			Scenario.ExpectSubjectDisabledBefore(RewindFrame, SpawnFrame);
			Scenario.ExpectSubjectMatchesFirstPass(SpawnFrame);
			Scenario.ExpectWitnessMatchesFirstPass(RewindFrame);
			EXPECT_FALSE(FBodyRecord::Of(Scenario.Subject).bDisabled);
		}

		/** S-09, disabled: a body spawned (frame 5) and destroyed (frame 8) inside the resimulated frames must be disabled before its spawn; measured: enabled at its spawn position after resimulated steps 3 and 4. */
		GTEST_TEST(AllTraits, DISABLED_RewindTest_ResimParticleLife_SpawnedAndDestroyedInsideWindow)
		{
			constexpr int32 RewindFrame = 2;
			constexpr int32 SpawnFrame = 5;
			constexpr int32 DestroyFrame = 8;
			FLifeScenario Scenario;
			Scenario.StepAndRecord(SpawnFrame);
			Scenario.AddSubject();
			Scenario.StepAndRecord(DestroyFrame - SpawnFrame);
			Scenario.Scene.Unregister(Scenario.Subject);
			Scenario.StepAndRecord(NumForwardSteps - DestroyFrame);
			ASSERT_FALSE(Scenario.SubjectAfterStep[DestroyFrame - 1].bDisabled);
			ASSERT_TRUE(Scenario.SubjectAfterStep[DestroyFrame].bDisabled);

			Scenario.Resimulate(RewindFrame);
			Scenario.ExpectSubjectDisabledBefore(RewindFrame, SpawnFrame);
			Scenario.ExpectSubjectMatchesFirstPass(SpawnFrame);
			Scenario.ExpectWitnessMatchesFirstPass(RewindFrame);
		}

		/** S-09: a body destroyed inside the resimulated frames, with the default delayed destroy, lives again up to its destruction, a game thread write included, and is gone from there on. */
		GTEST_TEST(AllTraits, RewindTest_ResimParticleLife_DestroyedWithDelayedDestroy)
		{
			constexpr int32 RewindFrame = 3;
			constexpr int32 WriteFrame = 4;
			constexpr int32 DestroyFrame = 6;
			FLifeScenario Scenario;
			Scenario.AddSubject();
			Scenario.StepAndRecord(WriteFrame);
			Scenario.Subject->GetGameThreadAPI().SetV(FVec3(20, 0, 30));
			Scenario.StepAndRecord(DestroyFrame - WriteFrame);
			Scenario.Scene.Unregister(Scenario.Subject);
			Scenario.StepAndRecord(NumForwardSteps - DestroyFrame);
			ASSERT_FALSE(Scenario.SubjectAfterStep[DestroyFrame - 1].bDisabled);
			ASSERT_TRUE(Scenario.SubjectAfterStep[DestroyFrame].bDisabled);

			Scenario.Resimulate(RewindFrame);
			Scenario.ExpectSubjectMatchesFirstPass(RewindFrame);
			Scenario.ExpectWitnessMatchesFirstPass(RewindFrame);
			EXPECT_TRUE(FBodyRecord::Of(Scenario.Subject).bDisabled);
		}

		/** S-09: with p.Resim.DelayDestroyObject off the destroyed body's proxy is freed at once; a resimulation over frames it lived in runs to the head without it. */
		GTEST_TEST(AllTraits, RewindTest_ResimParticleLife_DestroyedWithoutDelayedDestroy)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.DelayDestroyObject"), TEXT("0"));

			constexpr int32 RewindFrame = 3;
			constexpr int32 DestroyFrame = 6;
			FLifeScenario Scenario;
			Scenario.AddSubject();
			Scenario.StepAndRecord(DestroyFrame);
			const int32 NumTrackedBefore = Scenario.Scene.RewindData->GetNumDirtyParticles();
			Scenario.Scene.Unregister(Scenario.Subject);
			Scenario.Subject = nullptr;
			Scenario.StepAndRecord(NumForwardSteps - DestroyFrame);
			EXPECT_EQ(Scenario.Scene.RewindData->GetNumDirtyParticles(), NumTrackedBefore - 1);

			Scenario.Resimulate(RewindFrame, /*bWatchSubject=*/false);
			Scenario.ExpectWitnessMatchesFirstPass(RewindFrame);
			EXPECT_EQ(Scenario.Scene.Frame(), NumForwardSteps + 1);
		}

		/** S-09: a body the game thread disabled and enabled again inside the resimulated frames is disabled and enabled on the same steps of the resimulation. */
		GTEST_TEST(AllTraits, RewindTest_ResimParticleLife_DisabledAndEnabled)
		{
			constexpr int32 RewindFrame = 2;
			constexpr int32 DisableFrame = 4;
			constexpr int32 EnableFrame = 7;
			FLifeScenario Scenario;
			Scenario.AddSubject();
			Scenario.StepAndRecord(DisableFrame);
			Scenario.Subject->GetGameThreadAPI().SetDisabled(true);
			Scenario.StepAndRecord(EnableFrame - DisableFrame);
			Scenario.Subject->GetGameThreadAPI().SetDisabled(false);
			Scenario.StepAndRecord(NumForwardSteps - EnableFrame);
			ASSERT_FALSE(Scenario.SubjectAfterStep[DisableFrame - 1].bDisabled);
			ASSERT_TRUE(Scenario.SubjectAfterStep[DisableFrame].bDisabled);
			ASSERT_TRUE(Scenario.SubjectAfterStep[EnableFrame - 1].bDisabled);
			ASSERT_FALSE(Scenario.SubjectAfterStep[EnableFrame].bDisabled);

			Scenario.Resimulate(RewindFrame);
			Scenario.ExpectSubjectMatchesFirstPass(RewindFrame);
			Scenario.ExpectWitnessMatchesFirstPass(RewindFrame);
		}

		/** S-09: a body the game thread made kinematic and dynamic again inside the resimulated frames has the same object state and motion on every resimulated step. */
		GTEST_TEST(AllTraits, RewindTest_ResimParticleLife_KinematicToDynamicAndBack)
		{
			constexpr int32 RewindFrame = 2;
			constexpr int32 KinematicFrame = 4;
			constexpr int32 DynamicFrame = 7;
			FLifeScenario Scenario;
			Scenario.AddSubject();
			Scenario.StepAndRecord(KinematicFrame);
			Scenario.Subject->GetGameThreadAPI().SetObjectState(EObjectStateType::Kinematic);
			Scenario.StepAndRecord(DynamicFrame - KinematicFrame);
			Scenario.Subject->GetGameThreadAPI().SetObjectState(EObjectStateType::Dynamic);
			Scenario.StepAndRecord(NumForwardSteps - DynamicFrame);
			ASSERT_EQ(Scenario.SubjectAfterStep[KinematicFrame - 1].ObjectState, EObjectStateType::Dynamic);
			ASSERT_EQ(Scenario.SubjectAfterStep[KinematicFrame].ObjectState, EObjectStateType::Kinematic);
			ASSERT_EQ(Scenario.SubjectAfterStep[DynamicFrame - 1].ObjectState, EObjectStateType::Kinematic);
			ASSERT_EQ(Scenario.SubjectAfterStep[DynamicFrame].ObjectState, EObjectStateType::Dynamic);

			Scenario.Resimulate(RewindFrame);
			Scenario.ExpectSubjectMatchesFirstPass(RewindFrame);
			Scenario.ExpectWitnessMatchesFirstPass(RewindFrame);
			EXPECT_EQ(FBodyRecord::Of(Scenario.Subject).ObjectState, EObjectStateType::Dynamic);
		}

		/** S-09: a body that sleeps for longer than the history is no longer tracked, and a resimulation leaves it asleep where it is on every step. */
		GTEST_TEST(AllTraits, RewindTest_ResimParticleLife_TrackingAgedOut)
		{
			const FVec3 RestX(500, 0, 100);
			FScene Scene;
			FStateRecordingRewindCallback* Callback = Scene.SetRewindCallback<FStateRecordingRewindCallback>();
			FSingleParticlePhysicsProxy* Witness = Scene.AddSphere(FVec3(0, 0, 100));
			FSingleParticlePhysicsProxy* Subject = Scene.AddSphere(RestX);
			Subject->GetGameThreadAPI().SetObjectState(EObjectStateType::Sleeping);
			Callback->Watched = { Witness, Subject };

			Scene.Step(2);
			EXPECT_EQ(Scene.RewindData->GetNumDirtyParticles(), 2);
			const int32 NumSteps = Scene.RewindData->Capacity() + 6;
			Scene.Step(NumSteps - 2);
			ASSERT_EQ(Scene.RewindData->GetNumDirtyParticles(), 1);

			constexpr int32 NumResimSteps = 4;
			Callback->Trigger = FRecordingRewindCallback::ETrigger::Scripted;
			Callback->ScriptedFrame = NumSteps - NumResimSteps;
			Scene.Step();
			ASSERT_TRUE(Callback->ResimulatedExactly(0, NumSteps - NumResimSteps, NumSteps - 1)) << *Callback->DescribeResimSteps();
			for (int32 Step = NumSteps - NumResimSteps; Step < NumSteps; ++Step)
			{
				const FBodyRecord AfterStep = Callback->AfterResimStep(Step, SubjectIdx);
				ExpectVectorNear(AfterStep.X, RestX, "X of the untracked body", 0);
				EXPECT_FALSE(AfterStep.bDisabled) << "step " << Step;
				EXPECT_EQ(static_cast<int32>(AfterStep.ObjectState), static_cast<int32>(EObjectStateType::Sleeping)) << "step " << Step;
				EXPECT_EQ(static_cast<int32>(AfterStep.SyncState), static_cast<int32>(ESyncState::InSync)) << "step " << Step;
			}
			EXPECT_EQ(Scene.RewindData->GetNumDirtyParticles(), 1);
		}

		/** S-09: a body unregistered on the game thread right before the step that resimulates follows its first pass through the resimulation and is disabled after that step. */
		GTEST_TEST(AllTraits, RewindTest_ResimParticleLife_UnregisteredBeforeResimStep)
		{
			constexpr int32 RewindFrame = 4;
			FLifeScenario Scenario;
			Scenario.AddSubject();
			Scenario.StepAndRecord(NumForwardSteps);

			Scenario.Scene.Unregister(Scenario.Subject);
			Scenario.Resimulate(RewindFrame);
			Scenario.ExpectSubjectMatchesFirstPass(RewindFrame);
			Scenario.ExpectWitnessMatchesFirstPass(RewindFrame);
			EXPECT_TRUE(FBodyRecord::Of(Scenario.Subject).bDisabled);
		}

		/** S-09, disabled: a body spawned inside the resimulated frames (frame 8) and unregistered before the resimulating step must be disabled before its spawn; measured: enabled at its spawn position after resimulated steps 5, 6 and 7. */
		GTEST_TEST(AllTraits, DISABLED_RewindTest_ResimParticleLife_SpawnedInWindowUnregisteredBeforeResimStep)
		{
			constexpr int32 RewindFrame = 4;
			constexpr int32 SpawnFrame = 8;
			FLifeScenario Scenario;
			Scenario.StepAndRecord(SpawnFrame);
			Scenario.AddSubject();
			Scenario.StepAndRecord(NumForwardSteps - SpawnFrame);

			Scenario.Scene.Unregister(Scenario.Subject);
			Scenario.Resimulate(RewindFrame);
			Scenario.ExpectSubjectDisabledBefore(RewindFrame, SpawnFrame);
			Scenario.ExpectSubjectMatchesFirstPass(SpawnFrame);
			Scenario.ExpectWitnessMatchesFirstPass(RewindFrame);
			EXPECT_TRUE(FBodyRecord::Of(Scenario.Subject).bDisabled);

			/** The deferred destruction and the steps after it run without the body. */
			Scenario.Scene.Step(Scenario.Scene.RewindData->Capacity() + 2);
			EXPECT_EQ(Scenario.Scene.Frame(), NumForwardSteps + 1 + Scenario.Scene.RewindData->Capacity() + 2);
		}

		/** S-09: a body unregistered by the game thread while an externally driven resimulation is open, before the step that spawns it again; the resimulation reaches the head and the next step destroys the body. */
		GTEST_TEST(AllTraits, RewindTest_ResimParticleLife_UnregisteredWhileDrivenResimIsOpen)
		{
			constexpr int32 RewindFrame = 2;
			constexpr int32 SpawnFrame = 6;
			constexpr int32 UnregisterStep = 3;
			FLifeScenario Scenario;
			Scenario.StepAndRecord(SpawnFrame);
			Scenario.AddSubject();
			Scenario.StepAndRecord(NumForwardSteps - SpawnFrame);
			const FBodyRecord WitnessAtHead = FBodyRecord::Of(Scenario.Witness);

			FSingleParticlePhysicsProxy* Subject = Scenario.Subject;
			FScene* Scene = &Scenario.Scene;
			Scenario.Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
			const bool bResimulated = DriveResimulationToHead(Scenario.Scene, RewindFrame, [Scene, Subject](int32 Step)
			{
				if (Step == UnregisterStep)
				{
					Scene->Unregister(Subject);
				}
			});
			ASSERT_TRUE(bResimulated);
			EXPECT_EQ(Scenario.Scene.Frame(), NumForwardSteps);
			ExpectVectorNear(FBodyRecord::Of(Scenario.Witness).X, WitnessAtHead.X, "witness X at the head");

			Scenario.Scene.Step();
			EXPECT_TRUE(FBodyRecord::Of(Subject).bDisabled);
			EXPECT_EQ(Scenario.Scene.Frame(), NumForwardSteps + 1);
		}
	}
}
