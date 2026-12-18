// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * Characterization of what a rewind does with state outside position and velocity: joint settings, mass, geometry
 * and cluster union edits. These tests pin the behaviour of today; they do not say it is the intended one.
 */

#include "HeadlessChaosTestResimScene.h"
#include "Chaos/ClusterCreationParameters.h"
#include "Chaos/ClusterUnionManager.h"
#include "Chaos/PBDJointConstraintData.h"
#include "Chaos/PBDJointConstraints.h"
#include "PhysicsProxy/ClusterUnionPhysicsProxy.h"
#include "PhysicsProxy/JointConstraintProxy.h"

namespace ChaosTest
{
	using namespace Chaos;

	namespace ResimCharacterizationTest
	{
		using namespace ResimTest;

		constexpr int32 NumForwardSteps = 10;
		constexpr int32 RewindFrame = 3;
		constexpr int32 ChangeFrame = 6;

		/** Records mass, geometry and sync state of a body, and break force and sync state of a joint, before every resimulated step. */
		struct FProbeRewindCallback : public FRecordingRewindCallback
		{
			using FRecordingRewindCallback::FRecordingRewindCallback;

			FSingleParticlePhysicsProxy* Body = nullptr;
			FJointConstraint* Joint = nullptr;
			TArray<FReal> Mass;
			TArray<const FImplicitObject*> Geometry;
			TArray<ESyncState> BodySyncState;
			TArray<FReal> JointBreakForce;
			TArray<ESyncState> JointSyncState;

			virtual void PreResimStep_Internal(int32 PhysicsStep, bool bFirstStep) override
			{
				FRecordingRewindCallback::PreResimStep_Internal(PhysicsStep, bFirstStep);
				if (Body != nullptr)
				{
					const FPBDRigidParticleHandle* Rigid = Body->GetHandle_LowLevel()->CastToRigidParticle();
					Mass.Add(Rigid->M());
					Geometry.Add(Rigid->GetGeometry());
					BodySyncState.Add(Rigid->SyncState());
				}
				if (Joint != nullptr)
				{
					const FPBDJointConstraintHandle* Handle = Joint->GetProxy<FJointConstraintPhysicsProxy>()->GetHandle();
					JointBreakForce.Add(Handle->GetSettings().LinearBreakForce);
					JointSyncState.Add(Handle->SyncState());
				}
			}

			/** The index of the record made before Step was resimulated. */
			static int32 IdxOf(int32 Step)
			{
				return Step - RewindFrame;
			}
		};

		void Resimulate(FScene& Scene, FProbeRewindCallback* Callback)
		{
			Callback->Trigger = FRecordingRewindCallback::ETrigger::Scripted;
			Callback->ScriptedFrame = RewindFrame;
			Scene.Step();
			ASSERT_TRUE(Callback->ResimulatedExactly(0, RewindFrame, NumForwardSteps - 1)) << *Callback->DescribeResimSteps();
		}

		/** S-16 (characterization): a rewind does not put joint settings back. The joint has the settings of the head in the resimulated steps before the step that changed them. */
		GTEST_TEST(AllTraits, RewindTest_ResimCharacterization_JointSettingsNotRestored)
		{
			constexpr FReal OldBreakForce = 1.0e9;
			constexpr FReal NewBreakForce = 2.0e9;
			FScene Scene;
			FProbeRewindCallback* Callback = Scene.SetRewindCallback<FProbeRewindCallback>();
			FSingleParticlePhysicsProxy* BodyA = Scene.AddBox(FVec3(0, 0, 1000));
			FSingleParticlePhysicsProxy* BodyB = Scene.AddBox(FVec3(100, 0, 1000));

			FJointConstraint* Joint = new FJointConstraint();
			Joint->SetParticleProxies({ BodyA, BodyB });
			Joint->SetJointTransforms({ FRigidTransform3(FVec3(50, 0, 0), FRotation3::FromIdentity()), FRigidTransform3(FVec3(-50, 0, 0), FRotation3::FromIdentity()) });
			Joint->SetLinearBreakForce(OldBreakForce);
			Scene.Solver->RegisterObject(Joint);
			FPBDRigidsSolver* Solver = Scene.Solver;
			ON_SCOPE_EXIT
			{
				Solver->UnregisterObject(Joint);
			};

			Scene.Step(ChangeFrame);
			const FPBDJointConstraintHandle* JointHandle = Joint->GetProxy<FJointConstraintPhysicsProxy>()->GetHandle();
			ASSERT_NE(JointHandle, nullptr);
			ASSERT_EQ(JointHandle->GetSettings().LinearBreakForce, OldBreakForce);
			Joint->SetLinearBreakForce(NewBreakForce);
			Scene.Step(NumForwardSteps - ChangeFrame);
			ASSERT_EQ(JointHandle->GetSettings().LinearBreakForce, NewBreakForce);

			Callback->Body = BodyA;
			Callback->Joint = Joint;
			Resimulate(Scene, Callback);
			for (int32 Step = RewindFrame; Step < NumForwardSteps; ++Step)
			{
				EXPECT_EQ(Callback->JointBreakForce[FProbeRewindCallback::IdxOf(Step)], NewBreakForce) << "before resimulated step " << Step;
				EXPECT_EQ(static_cast<int32>(Callback->BodySyncState[FProbeRewindCallback::IdxOf(Step)]), static_cast<int32>(ESyncState::InSync)) << "before resimulated step " << Step;
			}
			EXPECT_EQ(JointHandle->GetSettings().LinearBreakForce, NewBreakForce);
			EXPECT_EQ(static_cast<int32>(JointHandle->SyncState()), static_cast<int32>(ESyncState::InSync));
		}

		/** S-16 (characterization): a mass the game thread changed inside the resimulated frames is put back by the rewind and changed again on the step of the change. */
		GTEST_TEST(AllTraits, RewindTest_ResimCharacterization_MassChangedOnGameThread)
		{
			constexpr FReal OldMass = 1;
			constexpr FReal NewMass = 5;
			FScene Scene;
			FProbeRewindCallback* Callback = Scene.SetRewindCallback<FProbeRewindCallback>();
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(ChangeFrame);
			ASSERT_EQ(Scene.Rigid(Body)->M(), OldMass);
			Body->GetGameThreadAPI().SetM(NewMass);
			Body->GetGameThreadAPI().SetInvM(1 / NewMass);
			Scene.Step(NumForwardSteps - ChangeFrame);
			ASSERT_EQ(Scene.Rigid(Body)->M(), NewMass);

			Callback->Body = Body;
			Resimulate(Scene, Callback);
			for (int32 Step = RewindFrame; Step < NumForwardSteps; ++Step)
			{
				/** The recorded game thread write is applied inside step ChangeFrame, after this record is made. */
				const FReal ExpectedMass = Step <= ChangeFrame ? OldMass : NewMass;
				EXPECT_EQ(Callback->Mass[FProbeRewindCallback::IdxOf(Step)], ExpectedMass) << "before resimulated step " << Step;
			}
			EXPECT_EQ(Scene.Rigid(Body)->M(), NewMass);
		}

		/** Sets the mass of a body on the physics thread in one step, in the first pass and in every resimulation of that step. */
		struct FMassChangingCallback : public TSimCallbackObject<>
		{
			FPBDRigidsSolver* RigidsSolver = nullptr;
			FSingleParticlePhysicsProxy* Body = nullptr;
			int32 ChangeOnStep = INDEX_NONE;
			FReal NewMass = 0;

			virtual void OnPreSimulate_Internal() override
			{
				if (RigidsSolver->GetCurrentFrame() == ChangeOnStep)
				{
					FPBDRigidParticleHandle* Rigid = Body->GetHandle_LowLevel()->CastToRigidParticle();
					Rigid->SetM(NewMass);
					Rigid->SetInvM(1 / NewMass);
				}
			}
		};

		/** S-16 (characterization): a mass a sim callback changed on the physics thread inside the resimulated frames is put back by the rewind too. */
		GTEST_TEST(AllTraits, RewindTest_ResimCharacterization_MassChangedOnPhysicsThread)
		{
			constexpr FReal OldMass = 1;
			constexpr FReal NewMass = 5;
			FScene Scene;
			FProbeRewindCallback* Callback = Scene.SetRewindCallback<FProbeRewindCallback>();
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
			FMassChangingCallback* MassCallback = Scene.Solver->CreateAndRegisterSimCallbackObject_External<FMassChangingCallback>();
			MassCallback->RigidsSolver = Scene.Solver;
			MassCallback->Body = Body;
			MassCallback->ChangeOnStep = ChangeFrame;
			MassCallback->NewMass = NewMass;
			Scene.Step(NumForwardSteps);
			ASSERT_EQ(Scene.Rigid(Body)->M(), NewMass);

			Callback->Body = Body;
			Resimulate(Scene, Callback);
			for (int32 Step = RewindFrame; Step < NumForwardSteps; ++Step)
			{
				const FReal ExpectedMass = Step <= ChangeFrame ? OldMass : NewMass;
				EXPECT_EQ(Callback->Mass[FProbeRewindCallback::IdxOf(Step)], ExpectedMass) << "before resimulated step " << Step;
			}
			EXPECT_EQ(Scene.Rigid(Body)->M(), NewMass);
		}

		/** S-16 (characterization): a geometry the game thread changed inside the resimulated frames is put back by the rewind and changed again on the step of the change. */
		GTEST_TEST(AllTraits, RewindTest_ResimCharacterization_GeometryChangedOnGameThread)
		{
			FScene Scene;
			FProbeRewindCallback* Callback = Scene.SetRewindCallback<FProbeRewindCallback>();
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 100));
			Scene.Step(ChangeFrame);
			const FImplicitObject* OldGeometry = Scene.Rigid(Body)->GetGeometry();
			const FImplicitObjectPtr NewGeometryPtr(new TBox<FReal, 3>(FVec3(-10), FVec3(10)));
			const FImplicitObject* NewGeometry = NewGeometryPtr.GetReference();
			Body->GetGameThreadAPI().SetGeometry(NewGeometryPtr);
			Scene.Step(NumForwardSteps - ChangeFrame);
			ASSERT_EQ(Scene.Rigid(Body)->GetGeometry(), NewGeometry);
			ASSERT_NE(OldGeometry, NewGeometry);

			Callback->Body = Body;
			Resimulate(Scene, Callback);
			for (int32 Step = RewindFrame; Step < NumForwardSteps; ++Step)
			{
				const FImplicitObject* ExpectedGeometry = Step <= ChangeFrame ? OldGeometry : NewGeometry;
				EXPECT_EQ(Callback->Geometry[FProbeRewindCallback::IdxOf(Step)], ExpectedGeometry) << "before resimulated step " << Step;
				EXPECT_EQ(static_cast<int32>(Callback->BodySyncState[FProbeRewindCallback::IdxOf(Step)]), static_cast<int32>(ESyncState::InSync)) << "before resimulated step " << Step;
			}
			EXPECT_EQ(Scene.Rigid(Body)->GetGeometry(), NewGeometry);
		}

		void ExpectClusterUnionEditBlocksResim(bool bPromoteBodiesToClusters)
		{
			FScopedConsoleVariables CVars;
			if (bPromoteBodiesToClusters)
			{
				/** Only bodies created as clustered particles are taken into a cluster union. */
				CVars.Set(TEXT("p.Chaos.EnableOverrideSingleParticleTypeToCluster"), TEXT("1"));
			}

			FSceneSettings Settings;
			Settings.Gravity = FVec3(0);
			FScene Scene(Settings);
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
			FSingleParticlePhysicsProxy* BodyA = Scene.AddBox(FVec3(0, 0, 100));
			FSingleParticlePhysicsProxy* BodyB = Scene.AddBox(FVec3(100, 0, 100));

			FClusterUnionInitData InitData;
			InitData.UserData = nullptr;
			InitData.InitialTransform = FTransform::Identity;
			FClusterUnionPhysicsProxy* Union = new FClusterUnionPhysicsProxy(nullptr, FClusterCreationParameters(), InitData);
			Union->Initialize_External();
			Scene.Solver->RegisterObject(Union);
			FPBDRigidsSolver* Solver = Scene.Solver;
			ON_SCOPE_EXIT
			{
				Solver->UnregisterObject(Union);
			};

			Scene.Step(ChangeFrame);
			ASSERT_EQ(Scene.RewindData->GetBlockedResimFrame(), INDEX_NONE);

			/** The edit reaches the physics thread in step ChangeFrame. */
			Union->AddPhysicsObjects_External({ BodyA->GetPhysicsObject(), BodyB->GetPhysicsObject() });
			Scene.Step();
			EXPECT_EQ(Scene.RewindData->GetBlockedResimFrame(), ChangeFrame);
			Scene.Step(NumForwardSteps - ChangeFrame - 1);

			/** A frame before the edit and the frame of the edit are not resimulated from; a frame after it is. */
			Scene.RequestResimulation(ChangeFrame - 2);
			Scene.Step();
			EXPECT_EQ(Callback->NumResimSteps(), 0);
			EXPECT_EQ(Scene.RewindData->GetResimFrame(), INDEX_NONE);
			Scene.RequestResimulation(ChangeFrame);
			Scene.Step();
			EXPECT_EQ(Callback->NumResimSteps(), 0);

			const int32 Head = Scene.Frame();
			Scene.RequestResimulation(ChangeFrame + 2);
			Scene.Step();
			EXPECT_TRUE(Callback->ResimulatedExactly(0, ChangeFrame + 2, Head - 1)) << *Callback->DescribeResimSteps();
		}

		/** S-16 (characterization): adding bodies to a cluster union blocks every resimulation from the frame of the edit or before it. */
		GTEST_TEST(AllTraits, RewindTest_ResimCharacterization_ClusterUnionEditBlocksResim)
		{
			ExpectClusterUnionEditBlocksResim(/*bPromoteBodiesToClusters=*/true);
		}

		/** S-16 (characterization): the same edit request with bodies the union does not take, which is the default for single bodies, blocks too. */
		GTEST_TEST(AllTraits, RewindTest_ResimCharacterization_ClusterUnionEditRequestBlocksResim)
		{
			ExpectClusterUnionEditBlocksResim(/*bPromoteBodiesToClusters=*/false);
		}

		/** Disabled: a resimulation asked for from a frame before a cluster union lost a child must start after the removal, so the child that left is not put back into the union; measured: no step is resimulated. */
		GTEST_TEST(AllTraits, DISABLED_RewindTest_ResimCharacterization_ResimRequestedBeforeChildRemovalKeepsChildOut)
		{
			constexpr int32 AddFrame = 2;
			FScopedConsoleVariables CVars;
			/** Only bodies created as clustered particles are taken into a cluster union. */
			CVars.Set(TEXT("p.Chaos.EnableOverrideSingleParticleTypeToCluster"), TEXT("1"));

			FSceneSettings Settings;
			Settings.Gravity = FVec3(0);
			FScene Scene(Settings);
			FRecordingRewindCallback* Callback = Scene.SetRewindCallback();
			Callback->Trigger = FRecordingRewindCallback::ETrigger::PendingRequest;
			FSingleParticlePhysicsProxy* BodyA = Scene.AddBox(FVec3(0, 0, 100));
			FSingleParticlePhysicsProxy* BodyB = Scene.AddBox(FVec3(100, 0, 100));

			FClusterUnionInitData InitData;
			InitData.UserData = nullptr;
			InitData.InitialTransform = FTransform::Identity;
			FClusterUnionPhysicsProxy* Union = new FClusterUnionPhysicsProxy(nullptr, FClusterCreationParameters(), InitData);
			Union->Initialize_External();
			Scene.Solver->RegisterObject(Union);
			FPBDRigidsSolver* Solver = Scene.Solver;
			ON_SCOPE_EXIT
			{
				Solver->UnregisterObject(Union);
			};
			auto NumUnionChildren = [Solver, Union]()
			{
				const FClusterUnion* ClusterUnion = Solver->GetEvolution()->GetRigidClustering().GetClusterUnionManager().FindClusterUnionFromParticle(Union->GetParticle_Internal());
				return ClusterUnion != nullptr ? ClusterUnion->ChildParticles.Num() : INDEX_NONE;
			};

			Scene.Step(AddFrame);
			Union->AddPhysicsObjects_External({ BodyA->GetPhysicsObject(), BodyB->GetPhysicsObject() });
			Scene.Step(ChangeFrame - AddFrame);
			ASSERT_EQ(NumUnionChildren(), 2);
			ASSERT_TRUE(Scene.Rigid(BodyA)->Disabled());
			ASSERT_TRUE(Scene.Rigid(BodyB)->Disabled());

			/** The removal reaches the physics thread in step ChangeFrame. */
			Union->RemovePhysicsObjects_External({ BodyB->GetPhysicsObject() });
			Scene.Step();
			ASSERT_EQ(Scene.RewindData->GetBlockedResimFrame(), ChangeFrame);
			ASSERT_EQ(NumUnionChildren(), 1);
			ASSERT_FALSE(Scene.Rigid(BodyB)->Disabled());
			Scene.Step(NumForwardSteps - ChangeFrame - 1);

			/** In the history of the frames before the removal the body is a disabled child of the union. */
			const int32 Head = Scene.Frame();
			Scene.RequestResimulation(AddFrame + 1);
			Scene.Step();
			EXPECT_TRUE(Callback->ResimulatedExactly(0, ChangeFrame + 1, Head - 1)) << *Callback->DescribeResimSteps();
			EXPECT_EQ(NumUnionChildren(), 1);
			EXPECT_TRUE(Scene.Rigid(BodyA)->Disabled());
			EXPECT_FALSE(Scene.Rigid(BodyB)->Disabled());
		}
	}
}
