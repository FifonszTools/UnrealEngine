// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * A change of the physics tick rate on a solver whose rewind history is sized by a time length:
 * the history is resized, and no resimulation may go back to or before the frame of the resize.
 */

#include "HeadlessChaosTestResimScene.h"

namespace ChaosTest
{
	using namespace Chaos;

	namespace ResimHistoryResizeTest
	{
		using namespace ResimTest;

		constexpr FReal SlowDt = FReal(1) / FReal(30);
		constexpr FReal FastDt = FReal(1) / FReal(60);
		constexpr int32 NumStepsBeforeChange = 12;

		/** Gives the solvers a rewind history of half a second while it exists, as the project settings do in a game. */
		struct FScopedHistoryTimeLength : public IChaosSettingsProvider
		{
			FScopedHistoryTimeLength()
			{
				FChaosSolversModule::GetModule()->SetSettingsProvider(this);
			}

			virtual ~FScopedHistoryTimeLength() override
			{
				FChaosSolversModule::GetModule()->SetSettingsProvider(nullptr);
			}

			virtual float GetPhysicsHistoryTimeLength() const override
			{
				return 500.0f;
			}
		};

		struct FResizeLog
		{
			int32 NumResizes = 0;
			int32 LastCapacity = INDEX_NONE;
		};

		struct FResizeScenario
		{
			FScopedHistoryTimeLength HistoryTimeLength;
			FScene Scene;
			FRecordingRewindCallback* Callback = nullptr;
			const TSharedRef<FResizeLog> Log = MakeShared<FResizeLog>();
			FDelegateHandle ResizeHandle;

			/** bSizedByTime is false for a history of a fixed number of frames. */
			explicit FResizeScenario(FReal FixedDt, bool bSizedByTime = true)
				: Scene(Settings(FixedDt))
			{
				if (bSizedByTime)
				{
					Scene.Solver->EnableRewindCapture();
				}
				else
				{
					Scene.Solver->EnableRewindCapture(/*NumFrames=*/20);
				}
				Scene.RewindData = Scene.Solver->GetRewindData();
				Callback = Scene.SetRewindCallback();
				Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
				Scene.AddSphere(FVec3(0, 0, 10000));

				const TSharedRef<FResizeLog> LogRef = Log;
				ResizeHandle = Scene.RewindData->RewindDataResize.AddLambda([LogRef](const int32 Capacity)
				{
					++LogRef->NumResizes;
					LogRef->LastCapacity = Capacity;
				});
			}

			~FResizeScenario()
			{
				Scene.RewindData->RewindDataResize.Remove(ResizeHandle);
			}

			static FSceneSettings Settings(FReal FixedDt)
			{
				FSceneSettings SceneSettings;
				SceneSettings.FixedDt = FixedDt;
				SceneSettings.bRewindCapture = false;
				return SceneSettings;
			}

			void ChangeTickRate(FReal NewFixedDt)
			{
				Scene.Solver->SetStepMode(EPhysicsSolverStepMode::FixedSync, NewFixedDt);
				Scene.FixedDt = NewFixedDt;
			}
		};

		/** S-15: the first step at a new tick rate resizes the history to the new number of frames and announces it; no frame up to that step can be resimulated from, the frames after it can. */
		GTEST_TEST(AllTraits, RewindTest_ResimHistoryResize_TickRateChangeResizesAndBlocks)
		{
			FResizeScenario Scenario(SlowDt);
			FScene& Scene = Scenario.Scene;
			const int32 CapacityBefore = Scene.RewindData->Capacity();
			Scene.Step(NumStepsBeforeChange);
			EXPECT_EQ(Scenario.Log->NumResizes, 0);
			EXPECT_EQ(Scene.RewindData->GetBlockedResimFrame(), INDEX_NONE);

			Scenario.ChangeTickRate(FastDt);
			Scene.Step();
			EXPECT_EQ(Scenario.Log->NumResizes, 1);
			EXPECT_GT(Scene.RewindData->Capacity(), CapacityBefore);
			EXPECT_EQ(Scenario.Log->LastCapacity, Scene.RewindData->Capacity());
			EXPECT_EQ(Scene.RewindData->GetBlockedResimFrame(), NumStepsBeforeChange);
			EXPECT_LE(Scene.RewindData->GetFramesSaved(), Scene.RewindData->Capacity());

			/** A frame before the resize, and the frame of the resize: not valid, nothing resimulated, request dropped. */
			Scene.RequestResimulation(NumStepsBeforeChange - 4);
			Scene.Step();
			EXPECT_EQ(Scenario.Callback->NumResimSteps(), 0);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), INDEX_NONE);
			Scene.RequestResimulation(NumStepsBeforeChange);
			Scene.Step();
			EXPECT_EQ(Scenario.Callback->NumResimSteps(), 0);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), INDEX_NONE);

			/** A frame after the resize: resimulated to the head. */
			Scene.Step(2);
			const int32 Head = Scene.Frame();
			Scene.RequestResimulation(NumStepsBeforeChange + 2);
			Scene.Step();
			EXPECT_TRUE(Scenario.Callback->ResimulatedExactly(0, NumStepsBeforeChange + 2, Head - 1)) << *Scenario.Callback->DescribeResimSteps();
			EXPECT_EQ(Scene.Frame(), Head + 1);
			EXPECT_EQ(Scenario.Log->NumResizes, 1);
		}

		/** S-15: a change to a lower tick rate shrinks the history; the saved frames are cut to the new capacity and a resimulation after the resize runs to the head. */
		GTEST_TEST(AllTraits, RewindTest_ResimHistoryResize_ShrinkClampsSavedFrames)
		{
			FResizeScenario Scenario(FastDt);
			FScene& Scene = Scenario.Scene;
			const int32 CapacityBefore = Scene.RewindData->Capacity();
			const int32 NumSteps = CapacityBefore + 6;
			Scene.Step(NumSteps);
			ASSERT_EQ(Scene.RewindData->GetFramesSaved(), CapacityBefore);

			Scenario.ChangeTickRate(SlowDt);
			Scene.Step();
			EXPECT_EQ(Scenario.Log->NumResizes, 1);
			EXPECT_LT(Scene.RewindData->Capacity(), CapacityBefore);
			EXPECT_EQ(Scene.RewindData->GetFramesSaved(), Scene.RewindData->Capacity());
			EXPECT_EQ(Scene.RewindData->GetBlockedResimFrame(), NumSteps);

			Scene.Step(3);
			const int32 Head = Scene.Frame();
			Scene.RequestResimulation(NumSteps + 2);
			Scene.Step();
			EXPECT_TRUE(Scenario.Callback->ResimulatedExactly(0, NumSteps + 2, Head - 1)) << *Scenario.Callback->DescribeResimSteps();
			EXPECT_EQ(Scene.Frame(), Head + 1);
		}

		/** S-15: with p.Resim.ResizeHistoryFromTickRate off a tick rate change leaves the history alone. */
		GTEST_TEST(AllTraits, RewindTest_ResimHistoryResize_OffLeavesHistoryAlone)
		{
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.ResizeHistoryFromTickRate"), TEXT("0"));

			FResizeScenario Scenario(SlowDt);
			FScene& Scene = Scenario.Scene;
			const int32 CapacityBefore = Scene.RewindData->Capacity();
			Scene.Step(NumStepsBeforeChange);
			Scenario.ChangeTickRate(FastDt);
			Scene.Step();
			EXPECT_EQ(Scenario.Log->NumResizes, 0);
			EXPECT_EQ(Scene.RewindData->Capacity(), CapacityBefore);
			EXPECT_EQ(Scene.RewindData->GetBlockedResimFrame(), INDEX_NONE);
		}

		/** S-15: a history of a fixed number of frames is not resized by a tick rate change. */
		GTEST_TEST(AllTraits, RewindTest_ResimHistoryResize_FixedSizeHistoryNotResized)
		{
			FResizeScenario Scenario(SlowDt, /*bSizedByTime=*/false);
			FScene& Scene = Scenario.Scene;
			const int32 CapacityBefore = Scene.RewindData->Capacity();
			Scene.Step(NumStepsBeforeChange);
			Scenario.ChangeTickRate(FastDt);
			Scene.Step();
			EXPECT_EQ(Scenario.Log->NumResizes, 0);
			EXPECT_EQ(Scene.RewindData->Capacity(), CapacityBefore);
			EXPECT_EQ(Scene.RewindData->GetBlockedResimFrame(), INDEX_NONE);
		}
	}
}
