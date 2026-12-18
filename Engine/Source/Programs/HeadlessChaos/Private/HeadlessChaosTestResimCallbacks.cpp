// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * What user code sees in a resimulation: which solver commands run again, and which sim callback hooks run
 * on a resimulated step, with which input, and what happens to their outputs.
 */

#include "HeadlessChaosTestResimScene.h"

namespace ChaosTest
{
	using namespace Chaos;

	namespace ResimCallbacksTest
	{
		using namespace ResimTest;

		constexpr int32 NumForwardSteps = 10;
		constexpr int32 RewindFrame = 4;

		struct FCommandRun
		{
			int32 Step = INDEX_NONE;
			bool bResim = false;
			FReal SolverTime = 0;
		};

		struct FCommandLog
		{
			TArray<FCommandRun> Runs;

			int32 NumRuns(bool bResim) const
			{
				int32 Num = 0;
				for (const FCommandRun& Run : Runs)
				{
					Num += (Run.bResim == bResim) ? 1 : 0;
				}
				return Num;
			}

			/** The solver time the first run of that kind saw, -1 when there is none. */
			FReal SolverTimeSeen(bool bResim) const
			{
				for (const FCommandRun& Run : Runs)
				{
					if (Run.bResim == bResim)
					{
						return Run.SolverTime;
					}
				}
				return -1;
			}

			/** The step of the only run of that kind, INDEX_NONE when there is none or more than one. */
			int32 OnlyRunStep(bool bResim) const
			{
				int32 Step = INDEX_NONE;
				for (const FCommandRun& Run : Runs)
				{
					if (Run.bResim == bResim)
					{
						if (Step != INDEX_NONE)
						{
							return INDEX_NONE;
						}
						Step = Run.Step;
					}
				}
				return Step;
			}
		};

		TSharedRef<FCommandLog> EnqueueScheduled(FScene& Scene, int32 ExecuteOnStep)
		{
			const TSharedRef<FCommandLog> Log = MakeShared<FCommandLog>();
			FPBDRigidsSolver* Solver = Scene.Solver;
			Scene.Solver->EnqueueCommandScheduled_External(ExecuteOnStep, [Solver, Log]()
			{
				Log->Runs.Add({ Solver->GetCurrentFrame(), Solver->GetEvolution()->IsResimming(), Solver->GetSolverTime() });
			});
			return Log;
		}

		TSharedRef<FCommandLog> EnqueueImmediate(FScene& Scene)
		{
			const TSharedRef<FCommandLog> Log = MakeShared<FCommandLog>();
			FPBDRigidsSolver* Solver = Scene.Solver;
			Scene.Solver->EnqueueCommandImmediate([Solver, Log]()
			{
				Log->Runs.Add({ Solver->GetCurrentFrame(), Solver->GetEvolution()->IsResimming(), Solver->GetSolverTime() });
			});
			return Log;
		}

		void Resimulate(FScene& Scene, FRecordingRewindCallback* Callback, int32 FromFrame)
		{
			const int32 NumResimStepsBefore = Callback->NumResimSteps();
			const int32 LastStep = Scene.Frame() - 1;
			Callback->Trigger = FRecordingRewindCallback::ETrigger::Scripted;
			Callback->ScriptedFrame = FromFrame;
			Scene.Step();
			EXPECT_TRUE(Callback->ResimulatedExactly(NumResimStepsBefore, FromFrame, LastStep)) << *Callback->DescribeResimSteps();
		}

		/** S-07: a command scheduled for a step runs on that step, and again when a resimulation passes that step. */
		GTEST_TEST(AllTraits, RewindTest_ResimCommands_ScheduledCommandRerunsOnItsStep)
		{
			constexpr int32 CommandStep = 6;
			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(2);
			const TSharedRef<FCommandLog> Log = EnqueueScheduled(Scene, CommandStep);
			Scene.Step(NumForwardSteps - 2);
			ASSERT_EQ(Log->Runs.Num(), 1);
			EXPECT_EQ(Log->OnlyRunStep(/*bResim=*/false), CommandStep);

			Resimulate(Scene, Callback, RewindFrame);
			EXPECT_EQ(Log->NumRuns(/*bResim=*/false), 1);
			EXPECT_EQ(Log->OnlyRunStep(/*bResim=*/true), CommandStep);

			/** A resimulation that starts after the step does not run it. */
			Resimulate(Scene, Callback, CommandStep + 1);
			EXPECT_EQ(Log->Runs.Num(), 2);
		}

		/** S-07: a command scheduled for a step after the head is not run by a resimulation of the frames it was enqueued in; it runs once, on its step. */
		GTEST_TEST(AllTraits, RewindTest_ResimCommands_CommandForLaterStepRunsOnceOnItsStep)
		{
			constexpr int32 EnqueueStep = 6;
			constexpr int32 CommandStep = NumForwardSteps + 2;
			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(EnqueueStep);
			const TSharedRef<FCommandLog> Log = EnqueueScheduled(Scene, CommandStep);
			Scene.Step(NumForwardSteps - EnqueueStep);
			ASSERT_EQ(Log->Runs.Num(), 0);

			Resimulate(Scene, Callback, RewindFrame);
			EXPECT_EQ(Log->Runs.Num(), 0);
			Scene.Step(2);
			ASSERT_EQ(Log->Runs.Num(), 1);
			EXPECT_EQ(Log->OnlyRunStep(/*bResim=*/false), CommandStep);
		}

		/** S-07: an immediate command runs once and is not run again by a resimulation over its step. */
		GTEST_TEST(AllTraits, RewindTest_ResimCommands_ImmediateCommandDoesNotRerun)
		{
			constexpr int32 CommandStep = 6;
			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(CommandStep);
			const TSharedRef<FCommandLog> Log = EnqueueImmediate(Scene);
			Scene.Step(NumForwardSteps - CommandStep);
			ASSERT_EQ(Log->Runs.Num(), 1);
			EXPECT_EQ(Log->OnlyRunStep(/*bResim=*/false), CommandStep);

			Resimulate(Scene, Callback, RewindFrame);
			EXPECT_EQ(Log->Runs.Num(), 1);
		}

		/** S-07: a command that arrives after the step it was scheduled for runs once on arrival and is not run again by a resimulation. */
		GTEST_TEST(AllTraits, RewindTest_ResimCommands_LateCommandDoesNotRerun)
		{
			constexpr int32 ScheduledStep = 5;
			constexpr int32 ArrivalStep = 8;
			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(ArrivalStep);
			const TSharedRef<FCommandLog> Log = EnqueueScheduled(Scene, ScheduledStep);
			Scene.Step(NumForwardSteps - ArrivalStep);
			ASSERT_EQ(Log->Runs.Num(), 1);
			EXPECT_EQ(Log->OnlyRunStep(/*bResim=*/false), ArrivalStep);

			Resimulate(Scene, Callback, RewindFrame);
			EXPECT_EQ(Log->Runs.Num(), 1);
		}

		/** S-07: with coalescing, a command scheduled for a frame the resimulation skips runs once in the resimulation, as does one on the frame that is solved. */
		GTEST_TEST(AllTraits, RewindTest_ResimCommands_CommandOnCoalescedSkippedFrameRunsOnce)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.EnableAdaptiveCoalescing"), TEXT("1"));
			CVars.Set(TEXT("p.Resim.CoalescingAccurateHeadFrames"), TEXT("1"));
			CVars.Set(TEXT("p.Resim.MaxCoalesceMultiplier"), TEXT("3"));
			/** A budget of a microsecond is always exceeded, so every group after the first step has the largest size. */
			CVars.Set(TEXT("p.Resim.CoalescingBudgetMultiplier"), TEXT("0.000001"));

			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Scene.AddSphere(FVec3(0, 0, 100));
			const TSharedRef<FCommandLog> LogOnFirstSkipped = EnqueueScheduled(Scene, 3);
			const TSharedRef<FCommandLog> LogOnSecondSkipped = EnqueueScheduled(Scene, 4);
			const TSharedRef<FCommandLog> LogOnSolved = EnqueueScheduled(Scene, 5);
			Scene.Step(8);

			/** Frame 2 alone, then frames 3 to 5 as one step and frames 6 and 7 as one step. */
			Callback->Trigger = FRecordingRewindCallback::ETrigger::Scripted;
			Callback->ScriptedFrame = 2;
			Scene.Step();
			ASSERT_EQ(Callback->NumResimSteps(), 3) << *Callback->DescribeResimSteps();
			ASSERT_EQ(Callback->ResimStepAt(0), 2);
			ASSERT_EQ(Callback->ResimStepAt(1), 5);
			ASSERT_EQ(Callback->ResimStepAt(2), 7);

			EXPECT_EQ(LogOnFirstSkipped->OnlyRunStep(/*bResim=*/false), 3);
			EXPECT_EQ(LogOnFirstSkipped->OnlyRunStep(/*bResim=*/true), 3);
			EXPECT_EQ(LogOnSecondSkipped->OnlyRunStep(/*bResim=*/false), 4);
			EXPECT_EQ(LogOnSecondSkipped->OnlyRunStep(/*bResim=*/true), 4);
			EXPECT_EQ(LogOnSolved->OnlyRunStep(/*bResim=*/false), 5);
			EXPECT_EQ(LogOnSolved->OnlyRunStep(/*bResim=*/true), 5);
		}

		/** S-07, disabled: a command that runs again in a coalesced resimulation must see the solver time of its frame; measured: on skipped frames 3 and 4 it sees times 4 and 5, on the solved frame 5 it sees time 3 (fixed step 1). */
		GTEST_TEST(AllTraits, DISABLED_RewindTest_ResimCommands_CommandOnCoalescedFrameSeesTimeOfItsFrame)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.EnableAdaptiveCoalescing"), TEXT("1"));
			CVars.Set(TEXT("p.Resim.CoalescingAccurateHeadFrames"), TEXT("1"));
			CVars.Set(TEXT("p.Resim.MaxCoalesceMultiplier"), TEXT("3"));
			CVars.Set(TEXT("p.Resim.CoalescingBudgetMultiplier"), TEXT("0.000001"));

			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Scene.AddSphere(FVec3(0, 0, 100));
			const TSharedRef<FCommandLog> LogOnAccurate = EnqueueScheduled(Scene, 2);
			const TSharedRef<FCommandLog> LogOnFirstSkipped = EnqueueScheduled(Scene, 3);
			const TSharedRef<FCommandLog> LogOnSecondSkipped = EnqueueScheduled(Scene, 4);
			const TSharedRef<FCommandLog> LogOnSolved = EnqueueScheduled(Scene, 5);
			Scene.Step(8);

			Callback->Trigger = FRecordingRewindCallback::ETrigger::Scripted;
			Callback->ScriptedFrame = 2;
			Scene.Step();
			ASSERT_EQ(Callback->NumResimSteps(), 3) << *Callback->DescribeResimSteps();
			ASSERT_EQ(Callback->ResimStepAt(1), 5);

			EXPECT_NEAR(LogOnAccurate->SolverTimeSeen(/*bResim=*/false), 2 * Scene.FixedDt, UE_KINDA_SMALL_NUMBER);
			EXPECT_NEAR(LogOnAccurate->SolverTimeSeen(/*bResim=*/true), 2 * Scene.FixedDt, UE_KINDA_SMALL_NUMBER);
			EXPECT_NEAR(LogOnFirstSkipped->SolverTimeSeen(/*bResim=*/false), 3 * Scene.FixedDt, UE_KINDA_SMALL_NUMBER);
			EXPECT_NEAR(LogOnFirstSkipped->SolverTimeSeen(/*bResim=*/true), 3 * Scene.FixedDt, UE_KINDA_SMALL_NUMBER);
			EXPECT_NEAR(LogOnSecondSkipped->SolverTimeSeen(/*bResim=*/false), 4 * Scene.FixedDt, UE_KINDA_SMALL_NUMBER);
			EXPECT_NEAR(LogOnSecondSkipped->SolverTimeSeen(/*bResim=*/true), 4 * Scene.FixedDt, UE_KINDA_SMALL_NUMBER);
			EXPECT_NEAR(LogOnSolved->SolverTimeSeen(/*bResim=*/false), 5 * Scene.FixedDt, UE_KINDA_SMALL_NUMBER);
			EXPECT_NEAR(LogOnSolved->SolverTimeSeen(/*bResim=*/true), 5 * Scene.FixedDt, UE_KINDA_SMALL_NUMBER);
		}

		struct FHookInput : public FSimCallbackInput
		{
			void Reset()
			{
				Value = INDEX_NONE;
			}

			int32 Value = INDEX_NONE;
		};

		struct FHookOutput : public FSimCallbackOutput
		{
			void Reset()
			{
				Step = INDEX_NONE;
				bResim = false;
			}

			int32 Step = INDEX_NONE;
			bool bResim = false;
		};

		enum class EHook : uint8
		{
			ProcessInputs,
			PreSimulate,
			PreIntegrate,
			PostIntegrate,
			ContactModification,
			PreSolve,
			PostSolve,
			Num
		};

		struct FHookCall
		{
			EHook Hook = EHook::Num;
			int32 Step = INDEX_NONE;
			bool bResim = false;
			int32 InputValue = INDEX_NONE;
			FReal DeltaTime = 0;
		};

		constexpr ESimCallbackOptions AllHookOptions = ESimCallbackOptions::Presimulate | ESimCallbackOptions::PreIntegrate | ESimCallbackOptions::PostIntegrate
			| ESimCallbackOptions::ContactModification | ESimCallbackOptions::PreSolve | ESimCallbackOptions::PostSolve | ESimCallbackOptions::ProcessInputsInternal
			| ESimCallbackOptions::Rewind;

		/** Records every hook call with the step, the input of that step and whether the solver was resimulating, and writes one output per step. */
		struct FHookRecordingCallback : public TSimCallbackObject<FHookInput, FHookOutput, AllHookOptions>
		{
			FPBDRigidsSolver* RigidsSolver = nullptr;
			TArray<FHookCall> Calls;

			void Record(EHook Hook)
			{
				FHookCall& Call = Calls.AddDefaulted_GetRef();
				Call.Hook = Hook;
				Call.Step = RigidsSolver->GetCurrentFrame();
				Call.bResim = RigidsSolver->GetEvolution()->IsResimming();
				Call.InputValue = GetConsumerInput_Internal() ? GetConsumerInput_Internal()->Value : INDEX_NONE;
				Call.DeltaTime = GetDeltaTime_Internal();
			}

			int32 NumCalls(EHook Hook, int32 Step, bool bResim) const
			{
				int32 Num = 0;
				for (const FHookCall& Call : Calls)
				{
					Num += (Call.Hook == Hook && Call.Step == Step && Call.bResim == bResim) ? 1 : 0;
				}
				return Num;
			}

			/** The input value the only call of that kind saw; -2 when there is no such call or more than one. */
			int32 InputSeen(EHook Hook, int32 Step, bool bResim) const
			{
				constexpr int32 NotOneCall = -2;
				int32 Value = NotOneCall;
				int32 Num = 0;
				for (const FHookCall& Call : Calls)
				{
					if (Call.Hook == Hook && Call.Step == Step && Call.bResim == bResim)
					{
						Value = Call.InputValue;
						++Num;
					}
				}
				return Num == 1 ? Value : NotOneCall;
			}

			virtual void OnProcessInputs_Internal(int32 PhysicsStep) override
			{
				Record(EHook::ProcessInputs);
			}

			virtual void OnPreSimulate_Internal() override
			{
				Record(EHook::PreSimulate);
				FHookOutput& Output = GetProducerOutputData_Internal();
				Output.Step = RigidsSolver->GetCurrentFrame();
				Output.bResim = RigidsSolver->GetEvolution()->IsResimming();
			}

			virtual void OnPreIntegrate_Internal() override
			{
				Record(EHook::PreIntegrate);
			}

			virtual void OnPostIntegrate_Internal() override
			{
				Record(EHook::PostIntegrate);
			}

			virtual void OnContactModification_Internal(FCollisionContactModifier& Modifier) override
			{
				Record(EHook::ContactModification);
			}

			virtual void OnPreSolve_Internal() override
			{
				Record(EHook::PreSolve);
			}

			virtual void OnPostSolve_Internal() override
			{
				Record(EHook::PostSolve);
			}
		};

		constexpr int32 InputValueOffset = 100;

		struct FHookScenario
		{
			FScene Scene;
			FRecordingRewindCallback* Callback = nullptr;
			FHookRecordingCallback* SimCallback = nullptr;

			FHookScenario()
			{
				Callback = Scene.SetRewindCallback();
				SimCallback = Scene.Solver->CreateAndRegisterSimCallbackObject_External<FHookRecordingCallback>();
				SimCallback->RigidsSolver = Scene.Solver;

				/** A body that rests on the floor, so that every step has a contact to modify. */
				Scene.AddFloor();
				FSingleParticlePhysicsProxy* Body = Scene.AddBox(FVec3(0, 0, 10));
				Body->GetGameThreadAPI().SetSleepType(ESleepType::NeverSleep);
				Scene.EnableCollision(Body);

				StepWithInput(NumForwardSteps);
				Callback->Trigger = FRecordingRewindCallback::ETrigger::Scripted;
				Callback->ScriptedFrame = RewindFrame;
				StepWithInput(1);
				EXPECT_TRUE(Callback->ResimulatedExactly(0, RewindFrame, NumForwardSteps - 1)) << *Callback->DescribeResimSteps();
			}

			/** The game thread writes an input that names the frame it is for before each step. */
			void StepWithInput(int32 NumSteps)
			{
				for (int32 Idx = 0; Idx < NumSteps; ++Idx)
				{
					SimCallback->GetProducerInputData_External()->Value = InputValueOffset + Scene.Frame();
					Scene.Step();
				}
			}
		};

		/** S-08: on every resimulated step the sim callback gets the input that was recorded for that step. */
		GTEST_TEST(AllTraits, RewindTest_ResimSimCallback_RecordedInputPerStep)
		{
			FHookScenario Scenario;
			for (int32 Step = RewindFrame; Step < NumForwardSteps; ++Step)
			{
				EXPECT_EQ(Scenario.SimCallback->InputSeen(EHook::PreSimulate, Step, /*bResim=*/true), InputValueOffset + Step) << "step " << Step;
				EXPECT_EQ(Scenario.SimCallback->InputSeen(EHook::PostSolve, Step, /*bResim=*/true), InputValueOffset + Step) << "step " << Step;
			}

			/** The input written for the frame after the resimulation is still the one that frame gets. */
			EXPECT_EQ(Scenario.SimCallback->InputSeen(EHook::PreSimulate, NumForwardSteps, /*bResim=*/false), InputValueOffset + NumForwardSteps);
		}

		/** S-08: every sim callback hook that runs once on a forward step runs once on each resimulated step. */
		GTEST_TEST(AllTraits, RewindTest_ResimSimCallback_EveryHookRunsOncePerResimStep)
		{
			FHookScenario Scenario;
			for (int32 Hook = 0; Hook < static_cast<int32>(EHook::Num); ++Hook)
			{
				for (int32 Step = RewindFrame; Step < NumForwardSteps; ++Step)
				{
					EXPECT_EQ(Scenario.SimCallback->NumCalls(static_cast<EHook>(Hook), Step, /*bResim=*/false), 1) << "hook " << Hook << " forward step " << Step;
					EXPECT_EQ(Scenario.SimCallback->NumCalls(static_cast<EHook>(Hook), Step, /*bResim=*/true), 1) << "hook " << Hook << " resimulated step " << Step;
				}
				EXPECT_EQ(Scenario.SimCallback->NumCalls(static_cast<EHook>(Hook), RewindFrame - 1, /*bResim=*/true), 0) << "hook " << Hook;
				EXPECT_EQ(Scenario.SimCallback->NumCalls(static_cast<EHook>(Hook), NumForwardSteps, /*bResim=*/true), 0) << "hook " << Hook;
			}
		}

		/** S-08: the outputs a sim callback writes on resimulated steps reach the game thread like those of forward steps, in the order they were written. */
		GTEST_TEST(AllTraits, RewindTest_ResimSimCallback_OutputsOfResimStepsAreEnqueued)
		{
			FHookScenario Scenario;
			TArray<int32> Steps;
			TArray<bool> ResimFlags;
			TArray<FReal> Times;
			while (TSimCallbackOutputHandle<FHookOutput> Output = Scenario.SimCallback->PopFutureOutputData_External())
			{
				Steps.Add(Output->Step);
				ResimFlags.Add(Output->bResim);
				Times.Add(Output->InternalTime);
			}

			const int32 NumResimSteps = NumForwardSteps - RewindFrame;
			ASSERT_EQ(Steps.Num(), NumForwardSteps + NumResimSteps + 1);
			for (int32 Idx = 0; Idx < Steps.Num(); ++Idx)
			{
				const bool bExpectResim = Idx >= NumForwardSteps && Idx < NumForwardSteps + NumResimSteps;
				const int32 ExpectedStep = Idx < NumForwardSteps ? Idx : Idx - NumResimSteps;
				EXPECT_EQ(Steps[Idx], ExpectedStep) << "output " << Idx;
				EXPECT_EQ(ResimFlags[Idx], bExpectResim) << "output " << Idx;
				EXPECT_NEAR(Times[Idx], ExpectedStep * Scenario.Scene.FixedDt, UE_KINDA_SMALL_NUMBER) << "output " << Idx;
			}
		}

		constexpr ESimCallbackOptions FrozenGameThreadOptions = ESimCallbackOptions::Presimulate | ESimCallbackOptions::RunOnFrozenGameThread;

		struct FFrozenGameThreadCallback : public TSimCallbackObject<FSimCallbackNoInput, FSimCallbackNoOutput, FrozenGameThreadOptions>
		{
			FPBDRigidsSolver* RigidsSolver = nullptr;
			TArray<FCommandRun> Runs;

			virtual void OnPreSimulate_Internal() override
			{
				Runs.Add({ RigidsSolver->GetCurrentFrame(), RigidsSolver->GetEvolution()->IsResimming() });
			}

			int32 NumRuns(int32 Step, bool bResim) const
			{
				int32 Num = 0;
				for (const FCommandRun& Run : Runs)
				{
					Num += (Run.Step == Step && Run.bResim == bResim) ? 1 : 0;
				}
				return Num;
			}
		};

		/** S-08 (characterization): a sim callback that runs on the frozen game thread gets its hook on forward steps and not on resimulated ones. */
		GTEST_TEST(AllTraits, RewindTest_ResimSimCallback_FrozenGameThreadCallbackSkippedInResim)
		{
			FScene Scene;
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			FFrozenGameThreadCallback* SimCallback = Scene.Solver->CreateAndRegisterSimCallbackObject_External<FFrozenGameThreadCallback>();
			SimCallback->RigidsSolver = Scene.Solver;
			Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);
			Resimulate(Scene, Callback, RewindFrame);

			for (int32 Step = RewindFrame; Step <= NumForwardSteps; ++Step)
			{
				EXPECT_EQ(SimCallback->NumRuns(Step, /*bResim=*/false), 1) << "step " << Step;
				EXPECT_EQ(SimCallback->NumRuns(Step, /*bResim=*/true), 0) << "step " << Step;
			}
		}

		/** Records which sim callbacks the solver hands to the rewind callback. */
		struct FRegistrationRecordingRewindCallback : public FRecordingRewindCallback
		{
			using FRecordingRewindCallback::FRecordingRewindCallback;

			TArray<ISimCallbackObject*> Registered;

			virtual void RegisterRewindableSimCallback_Internal(ISimCallbackObject* SimCallback) override
			{
				Registered.Add(SimCallback);
			}

			virtual void UnregisterRewindableSimCallback_Internal(ISimCallbackObject* SimCallback) override
			{
				Registered.Remove(SimCallback);
			}
		};

		struct FPlainSimCallback : public TSimCallbackObject<>
		{
			virtual void OnPreSimulate_Internal() override
			{
			}
		};

		/** S-08: the solver hands a sim callback with the Rewind option to the rewind callback, and flags exactly the first step of a resimulation as first. */
		GTEST_TEST(AllTraits, RewindTest_ResimSimCallback_RewindOptionRegistersAndFirstStepFlaggedOnce)
		{
			FScene Scene;
			FRegistrationRecordingRewindCallback* Callback = Scene.SetRewindCallback<FRegistrationRecordingRewindCallback>();
			FHookRecordingCallback* RewindableCallback = Scene.Solver->CreateAndRegisterSimCallbackObject_External<FHookRecordingCallback>();
			RewindableCallback->RigidsSolver = Scene.Solver;
			Scene.Solver->CreateAndRegisterSimCallbackObject_External<FPlainSimCallback>();
			Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(NumForwardSteps);

			ASSERT_EQ(Callback->Registered.Num(), 1);
			EXPECT_EQ(Callback->Registered[0], static_cast<ISimCallbackObject*>(RewindableCallback));

			Resimulate(Scene, Callback, RewindFrame);
			int32 NumFirst = 0;
			for (int32 Idx = 0; Idx < Callback->NumResimSteps(); ++Idx)
			{
				NumFirst += Callback->PreResimHooks[Idx].bFirst ? 1 : 0;
			}
			EXPECT_EQ(NumFirst, 1);
			EXPECT_TRUE(Callback->PreResimHooks[0].bFirst);
			EXPECT_TRUE(Callback->PreResimHooks[0].bEvolutionIsResetting);
			EXPECT_FALSE(Callback->PreResimHooks[1].bEvolutionIsResetting);

			/** Every resimulated step sees a resimulation on the solver and the rewind data; only the last one is flagged as the final one. */
			const int32 NumResimSteps = Callback->NumResimSteps();
			for (int32 Idx = 0; Idx < NumResimSteps; ++Idx)
			{
				EXPECT_TRUE(Callback->PreResimHooks[Idx].bSolverIsResimming) << "resimulated step " << Idx;
				EXPECT_TRUE(Callback->PreResimHooks[Idx].bRewindDataIsResim) << "resimulated step " << Idx;
				EXPECT_EQ(Callback->PreResimHooks[Idx].bRewindDataIsFinalResim, Idx == NumResimSteps - 1) << "resimulated step " << Idx;
			}
			EXPECT_FALSE(Scene.Solver->GetEvolution()->IsResimming());
			EXPECT_FALSE(Scene.RewindData->IsResim());

			Scene.Solver->UnregisterAndFreeSimCallbackObject_External(RewindableCallback);
			Scene.Step();
			EXPECT_EQ(Callback->Registered.Num(), 0);
		}
	}
}
