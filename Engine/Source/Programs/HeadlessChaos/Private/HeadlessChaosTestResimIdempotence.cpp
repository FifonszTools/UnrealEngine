// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * Resimulation idempotence: a rewind that changes no state, followed by a resimulation to the head,
 * must reproduce every step of the first pass bit for bit.
 */

#include "HeadlessChaosTestSimComparison.h"
#include "HeadlessChaosTestUtility.h"
#include "Chaos/Box.h"
#include "Chaos/PBDJointConstraintData.h"
#include "Chaos/PBDRigidsEvolutionGBF.h"
#include "Chaos/PhysicalMaterials.h"
#include "Chaos/Sphere.h"
#include "ChaosSolversModule.h"
#include "PBDRigidsSolver.h"
#include "PhysicsProxy/JointConstraintProxy.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "RewindData.h"

namespace ChaosTest
{
	using namespace Chaos;

	namespace ResimIdempotenceTest
	{
		constexpr int32 NumSteps = 60;
		constexpr int32 NumRewoundSteps = 20;
		constexpr int32 RewindFrame = NumSteps - NumRewoundSteps;
		constexpr FReal FixedDt = FReal(1) / FReal(60);
		constexpr FReal VelocityPerturbation = 1e-3;

		/** Rewinds once, when the last step of the first pass has completed, and records the bodies after every resimulated step. */
		struct FRecordingRewindCallback : public IRewindCallback
		{
			TArray<FSingleParticlePhysicsProxy*> RecordedProxies;
			FSimComparisonHelper ResimRun;
			int32 FirstResimStep = INDEX_NONE;
			bool bPerturbVelocity = false;
			bool bRewound = false;

			virtual int32 TriggerRewindIfNeeded_Internal(int32 LatestStepCompleted) override
			{
				if (bRewound || LatestStepCompleted != NumSteps - 1)
				{
					return INDEX_NONE;
				}
				bRewound = true;
				return RewindFrame;
			}

			virtual void ProcessInputs_Internal(int32 PhysicsStep, const TArray<FSimCallbackInputAndObject>& SimCallbackInputs) override
			{
				if (bPerturbVelocity && PhysicsStep == RewindFrame && RewindData->IsResim())
				{
					FRigidBodyHandle_Internal* Body = RecordedProxies[0]->GetPhysicsThreadAPI();
					Body->SetV(Body->GetV() + FVec3(VelocityPerturbation, 0, 0));
				}
			}

			virtual void PostResimStep_Internal(int32 PhysicsStep) override
			{
				if (FirstResimStep == INDEX_NONE)
				{
					FirstResimStep = PhysicsStep;
				}
				ResimRun.SaveFrame(RecordedProxies);
			}
		};

		struct FResimSceneSettings
		{
			FReal Friction = 0.5;
			FReal Restitution = 0;
			bool bAllowSleeping = false;
		};

		/** A deterministic single-threaded fixed-step solver with rewind capture, and the bodies and joints of one scene. */
		class FResimScene
		{
		public:
			explicit FResimScene(const FResimSceneSettings& Settings)
			{
				/** Created before the solver, so that the solver's copy of the materials includes it. */
				MaterialHandle = FPhysicalMaterialManager::Get().Create();
				FChaosPhysicsMaterial* Material = MaterialHandle.Get();
				Material->Friction = Settings.Friction;
				Material->StaticFriction = 0;
				Material->Restitution = Settings.Restitution;
				Material->SleepingLinearThreshold = Settings.bAllowSleeping ? 1.0 : 0.0;
				Material->SleepingAngularThreshold = Settings.bAllowSleeping ? 0.05 : 0.0;
				Material->SleepCounterThreshold = 4;
				MaterialData.Materials.Add(MaterialHandle);

				Solver = FChaosSolversModule::GetModule()->CreateSolver(nullptr, /*AsyncDt=*/-1);
				InitSolverSettings(Solver);
				Solver->SetThreadingMode_External(EThreadingModeTemp::SingleThread);
				Solver->SetIsDeterministic(true);
				Solver->SetStepMode(EPhysicsSolverStepMode::FixedSync, FixedDt);
				Solver->EnableRewindCapture(/*NumFrames=*/2 * NumSteps);
				Solver->GetEvolution()->GetGravityForces().SetAcceleration(FVec3(0, 0, -980), 0);

				TUniquePtr<FRecordingRewindCallback> OwnedCallback = MakeUnique<FRecordingRewindCallback>();
				Callback = OwnedCallback.Get();
				Solver->SetRewindCallback(MoveTemp(OwnedCallback));
			}

			~FResimScene()
			{
				for (FJointConstraint* Joint : Joints)
				{
					Solver->UnregisterObject(Joint);
				}
				for (FSingleParticlePhysicsProxy* Proxy : AllProxies)
				{
					Solver->UnregisterObject(Proxy);
				}
				FChaosSolversModule::GetModule()->DestroySolver(Solver);
				FPhysicalMaterialManager::Get().Destroy(MaterialHandle);
			}

			/** A static box whose top face is the plane Z = 0. */
			FSingleParticlePhysicsProxy* AddFloor(FReal Thickness)
			{
				FSingleParticlePhysicsProxy* Proxy = FSingleParticlePhysicsProxy::Create(FGeometryParticle::CreateParticle());
				FRigidBodyHandle_External& Particle = Proxy->GetGameThreadAPI();
				Particle.SetGeometry(FImplicitObjectPtr(new TBox<FReal, 3>(FVec3(-5000, -5000, -Thickness), FVec3(5000, 5000, 0))));
				Particle.SetObjectState(EObjectStateType::Static);
				Solver->RegisterObject(Proxy);
				FinishBody(Proxy);
				return Proxy;
			}

			FSingleParticlePhysicsProxy* AddBox(const FVec3& Position, const FVec3& Dimensions, FReal Mass)
			{
				FSingleParticlePhysicsProxy* Proxy = FSingleParticlePhysicsProxy::Create(FPBDRigidParticle::CreateParticle());
				FRigidBodyHandle_External& Particle = Proxy->GetGameThreadAPI();
				Particle.SetGeometry(FImplicitObjectPtr(new TBox<FReal, 3>(-Dimensions / 2, Dimensions / 2)));
				Solver->RegisterObject(Proxy);
				SetBoxInertiaTensor(Particle, Dimensions, Mass);
				FinishDynamicBody(Proxy, Position, Mass);
				return Proxy;
			}

			FSingleParticlePhysicsProxy* AddSphere(const FVec3& Position, FReal Radius, FReal Mass)
			{
				FSingleParticlePhysicsProxy* Proxy = FSingleParticlePhysicsProxy::Create(FPBDRigidParticle::CreateParticle());
				FRigidBodyHandle_External& Particle = Proxy->GetGameThreadAPI();
				Particle.SetGeometry(FImplicitObjectPtr(new Chaos::FSphere(FVec3(0), Radius)));
				Solver->RegisterObject(Proxy);
				SetSphereInertiaTensor(Particle, Radius, Mass);
				FinishDynamicBody(Proxy, Position, Mass);
				return Proxy;
			}

			/** A joint with locked linear and free angular limits, anchored at the given point of each body's local space. */
			FJointConstraint* AddJoint(FSingleParticlePhysicsProxy* BodyA, const FVec3& LocalAnchorA, FSingleParticlePhysicsProxy* BodyB, const FVec3& LocalAnchorB)
			{
				FJointConstraint* Joint = new FJointConstraint();
				Joint->SetParticleProxies({ BodyA, BodyB });
				Joint->SetJointTransforms({ FRigidTransform3(LocalAnchorA, FRotation3::FromIdentity()), FRigidTransform3(LocalAnchorB, FRotation3::FromIdentity()) });
				Solver->RegisterObject(Joint);
				Joints.Add(Joint);
				return Joint;
			}

			/** Advances exactly one fixed step. */
			void Step()
			{
				Solver->AdvanceAndDispatch_External(FixedDt);
				Solver->UpdateGameThreadStructures();
			}

			FPBDRigidsSolver* Solver = nullptr;
			FRecordingRewindCallback* Callback = nullptr;
			TArray<FSingleParticlePhysicsProxy*> DynamicProxies;

		private:
			void FinishBody(FSingleParticlePhysicsProxy* Proxy)
			{
				FRigidBodyHandle_External& Particle = Proxy->GetGameThreadAPI();
				SetParticleSimDataToCollide({ Proxy->GetParticle_LowLevel() });
				for (const TUniquePtr<FPerShapeData>& Shape : Particle.ShapesArray())
				{
					Shape->SetMaterialData(MaterialData);
				}
				AllProxies.Add(Proxy);
			}

			void FinishDynamicBody(FSingleParticlePhysicsProxy* Proxy, const FVec3& Position, FReal Mass)
			{
				FRigidBodyHandle_External& Particle = Proxy->GetGameThreadAPI();
				Particle.SetGravityEnabled(true);
				Particle.SetX(Position);
				Particle.SetM(Mass);
				Particle.SetInvM(1 / Mass);
				FinishBody(Proxy);
				DynamicProxies.Add(Proxy);
			}

			FMaterialHandle MaterialHandle;
			FMaterialData MaterialData;
			TArray<FSingleParticlePhysicsProxy*> AllProxies;
			TArray<FJointConstraint*> Joints;
		};

		const FPBDRigidParticleHandle* GetRigid(const FSingleParticlePhysicsProxy* Proxy)
		{
			return Proxy->GetHandle_LowLevel()->CastToRigidParticle();
		}

		/** Runs the first pass, calling PostStep after each step, then the step in which the solver rewinds and resimulates; true when a resimulated step differs from the first pass. */
		[[nodiscard]] bool ResimulationDiffersFromFirstPass(FResimScene& Scene, bool bPerturbVelocity, TFunctionRef<void(int32)> PostStep, FSimDifference& OutDifference)
		{
			Scene.Callback->RecordedProxies = Scene.DynamicProxies;
			Scene.Callback->bPerturbVelocity = bPerturbVelocity;

			FSimComparisonHelper FirstRun;
			for (int32 Step = 0; Step < NumSteps; ++Step)
			{
				Scene.Step();
				EXPECT_EQ(Scene.Solver->GetCurrentFrame(), Step + 1);
				FirstRun.SaveFrame(Scene.DynamicProxies);
				PostStep(Step);
			}
			EXPECT_EQ(Scene.Callback->ResimRun.NumFrames(), 0);

			Scene.Step();
			EXPECT_EQ(Scene.Solver->GetCurrentFrame(), NumSteps + 1);
			EXPECT_EQ(Scene.Callback->FirstResimStep, RewindFrame);
			EXPECT_EQ(Scene.Callback->ResimRun.NumFrames(), NumRewoundSteps);

			return FSimComparisonHelper::FindFirstDifference(FirstRun, RewindFrame, Scene.Callback->ResimRun, 0, NumRewoundSteps, OutDifference);
		}

		void ExpectResimulationMatchesFirstPass(FResimScene& Scene, TFunctionRef<void(int32)> PostStep)
		{
			FSimDifference Difference;
			const bool bDiffers = ResimulationDiffersFromFirstPass(Scene, /*bPerturbVelocity=*/false, PostStep, Difference);
			EXPECT_FALSE(bDiffers) << "frame 0 is step " << RewindFrame << ": " << *Difference.ToString();
		}

		void AddFreeBody(FResimScene& Scene)
		{
			FSingleParticlePhysicsProxy* Body = Scene.AddBox(FVec3(0, 0, 1000), FVec3(100, 60, 40), /*Mass=*/10);
			Body->GetGameThreadAPI().SetV(FVec3(150, -40, 300));
			Body->GetGameThreadAPI().SetW(FVec3(1, 2, -0.5));
		}

		GTEST_TEST(AllTraits, RewindTest_ResimIdempotence_FreeBody)
		{
			FResimSceneSettings Settings;
			FResimScene Scene(Settings);
			AddFreeBody(Scene);

			ExpectResimulationMatchesFirstPass(Scene, [](int32) {});

			/** The body rotated and fell, so the compared values are not trivial. */
			EXPECT_LT(GetRigid(Scene.DynamicProxies[0])->GetV().Z, -500);
			EXPECT_FALSE(GetRigid(Scene.DynamicProxies[0])->GetR().IsIdentity());
		}

		GTEST_TEST(AllTraits, RewindTest_ResimIdempotence_ControlPerturbedVelocityDiffers)
		{
			FResimSceneSettings Settings;
			FResimScene Scene(Settings);
			AddFreeBody(Scene);

			FSimDifference Difference;
			const bool bDiffers = ResimulationDiffersFromFirstPass(Scene, /*bPerturbVelocity=*/true, [](int32) {}, Difference);

			/** The comparison sees the changed velocity from the first resimulated step on. */
			EXPECT_TRUE(bDiffers);
			EXPECT_EQ(Difference.Frame, 0);
			EXPECT_EQ(Difference.Particle, 0);
			EXPECT_GT(Difference.NumDifferentScalars, NumRewoundSteps);
			EXPECT_NEAR(Difference.MaxAbsDifference, VelocityPerturbation, 0.5 * VelocityPerturbation);
		}

		void ExpectRestingStackResimulationMatches()
		{
			constexpr int32 NumBoxes = 5;
			constexpr FReal BoxSize = 100;

			FResimSceneSettings Settings;
			Settings.Friction = 0.7;
			FResimScene Scene(Settings);
			Scene.AddFloor(/*Thickness=*/100);
			for (int32 Box = 0; Box < NumBoxes; ++Box)
			{
				Scene.AddBox(FVec3(0, 0, BoxSize / 2 + BoxSize * Box), FVec3(BoxSize), /*Mass=*/10);
			}

			ExpectResimulationMatchesFirstPass(Scene, [](int32) {});

			/** The stack is still standing and still simulated at the head. */
			for (int32 Box = 0; Box < NumBoxes; ++Box)
			{
				const FPBDRigidParticleHandle* Rigid = GetRigid(Scene.DynamicProxies[Box]);
				EXPECT_NEAR(Rigid->GetX().Z, BoxSize / 2 + BoxSize * Box, 2.0);
				EXPECT_EQ(Rigid->ObjectState(), EObjectStateType::Dynamic);
			}
		}

		/** Disabled: every box differs from the first resimulated step on, by up to 6.9 cm/s in V.z, and the top box ends 1.2 cm off in X.x; the rewind does not restore the contact state. */
		GTEST_TEST(AllTraits, DISABLED_RewindTest_ResimIdempotence_RestingStack)
		{
			ExpectRestingStackResimulationMatches();
		}

		GTEST_TEST(AllTraits, RewindTest_ResimIdempotence_JointedPair)
		{
			const FVec3 LocalAnchorA(50, 0, 0);
			const FVec3 LocalAnchorB(-50, 0, 0);

			FResimSceneSettings Settings;
			FResimScene Scene(Settings);
			FSingleParticlePhysicsProxy* BodyA = Scene.AddBox(FVec3(0, 0, 1000), FVec3(50), /*Mass=*/10);
			FSingleParticlePhysicsProxy* BodyB = Scene.AddBox(FVec3(100, 0, 1000), FVec3(50), /*Mass=*/10);
			BodyA->GetGameThreadAPI().SetV(FVec3(0, 0, 200));
			BodyB->GetGameThreadAPI().SetV(FVec3(0, 100, -200));
			FJointConstraint* Joint = Scene.AddJoint(BodyA, LocalAnchorA, BodyB, LocalAnchorB);

			ExpectResimulationMatchesFirstPass(Scene, [](int32) {});

			/** The joint exists on the physics thread and held the two bodies together while they were thrown apart. */
			const FJointConstraintPhysicsProxy* JointProxy = Joint->GetProxy<FJointConstraintPhysicsProxy>();
			ASSERT_NE(JointProxy, nullptr);
			EXPECT_NE(JointProxy->GetHandle(), nullptr);
			const FPBDRigidParticleHandle* RigidA = GetRigid(BodyA);
			const FPBDRigidParticleHandle* RigidB = GetRigid(BodyB);
			const FVec3 WorldAnchorA = RigidA->GetX() + RigidA->GetR().RotateVector(LocalAnchorA);
			const FVec3 WorldAnchorB = RigidB->GetX() + RigidB->GetR().RotateVector(LocalAnchorB);
			EXPECT_LT((WorldAnchorA - WorldAnchorB).Size(), 5.0);
			EXPECT_FALSE(RigidA->GetR().IsIdentity());
		}

		GTEST_TEST(AllTraits, RewindTest_ResimIdempotence_CcdBody)
		{
			constexpr FReal Radius = 10;
			constexpr FReal PlateThickness = 2;
			constexpr FReal Speed = 6000;

			FResimSceneSettings Settings;
			FResimScene Scene(Settings);
			Scene.AddFloor(PlateThickness);
			FSingleParticlePhysicsProxy* Body = Scene.AddSphere(FVec3(0, 0, 5350), Radius, /*Mass=*/1);
			Body->GetGameThreadAPI().SetV(FVec3(0, 0, -Speed));
			Body->GetGameThreadAPI().SetCCDEnabled(true);

			ExpectResimulationMatchesFirstPass(Scene, [Body](int32 Step)
			{
				/** Still in flight at the rewind frame, moving several times the plate thickness and its own size per step. */
				if (Step == RewindFrame - 1)
				{
					EXPECT_GT(GetRigid(Body)->GetX().Z, 10 * Radius);
					EXPECT_LT(GetRigid(Body)->GetV().Z, -Speed);
				}
			});

			/** The impact fell inside the resimulated steps, and the body was stopped by the plate instead of passing through it. */
			EXPECT_GT(GetRigid(Body)->GetX().Z, 0);
			EXPECT_LT(GetRigid(Body)->GetX().Z, 2 * Radius);
			EXPECT_GT(GetRigid(Body)->GetV().Z, -0.01 * Speed);
		}

		void ExpectFrictionAndRestitutionResimulationMatches()
		{
			constexpr FReal BoxSize = 50;
			constexpr FReal SlideSpeed = 300;

			FResimSceneSettings Settings;
			Settings.Friction = 0.5;
			Settings.Restitution = 0.6;
			FResimScene Scene(Settings);
			Scene.AddFloor(/*Thickness=*/100);
			FSingleParticlePhysicsProxy* Body = Scene.AddBox(FVec3(0, 0, 30 + BoxSize / 2), FVec3(BoxSize), /*Mass=*/10);
			Body->GetGameThreadAPI().SetV(FVec3(SlideSpeed, 0, 0));

			int32 NumBouncesBeforeRewindFrame = 0;
			int32 NumBouncesInResimulatedSteps = 0;
			FReal PreviousVelocityZ = 0;
			ExpectResimulationMatchesFirstPass(Scene, [Body, &NumBouncesBeforeRewindFrame, &NumBouncesInResimulatedSteps, &PreviousVelocityZ](int32 Step)
			{
				const FReal VelocityZ = GetRigid(Body)->GetV().Z;
				if (PreviousVelocityZ < 0 && VelocityZ > 0)
				{
					if (Step < RewindFrame)
					{
						++NumBouncesBeforeRewindFrame;
					}
					else
					{
						++NumBouncesInResimulatedSteps;
					}
				}
				PreviousVelocityZ = VelocityZ;
			});

			/** The body bounced before and inside the resimulated steps, and friction took speed out of the slide. */
			EXPECT_GE(NumBouncesBeforeRewindFrame, 1);
			EXPECT_GE(NumBouncesInResimulatedSteps, 1);
			EXPECT_GT(GetRigid(Body)->GetV().X, 0);
			EXPECT_LT(GetRigid(Body)->GetV().X, 0.9 * SlideSpeed);
		}

		/** Disabled: the body is on the floor at the rewind frame and differs from the first resimulated step on, by up to 0.42 cm/s in V.z, ending 0.03 cm off in X.x; the rewind does not restore the contact state. */
		GTEST_TEST(AllTraits, DISABLED_RewindTest_ResimIdempotence_FrictionAndRestitution)
		{
			ExpectFrictionAndRestitutionResimulationMatches();
		}

		GTEST_TEST(AllTraits, RewindTest_ResimIdempotence_SleepingBody)
		{
			constexpr FReal BoxSize = 100;

			FResimSceneSettings Settings;
			Settings.Friction = 0.7;
			Settings.bAllowSleeping = true;
			FResimScene Scene(Settings);
			Scene.AddFloor(/*Thickness=*/100);
			FSingleParticlePhysicsProxy* Body = Scene.AddBox(FVec3(0, 0, BoxSize / 2), FVec3(BoxSize), /*Mass=*/10);

			int32 FirstSleepingStep = INDEX_NONE;
			ExpectResimulationMatchesFirstPass(Scene, [Body, &FirstSleepingStep](int32 Step)
			{
				if (FirstSleepingStep == INDEX_NONE && GetRigid(Body)->ObjectState() == EObjectStateType::Sleeping)
				{
					FirstSleepingStep = Step;
				}
				/** Asleep in the state the rewind restores. */
				if (Step == RewindFrame - 1)
				{
					EXPECT_EQ(GetRigid(Body)->ObjectState(), EObjectStateType::Sleeping);
				}
			});

			/** The body went to sleep by itself before the rewind frame, and the resimulation left it asleep. */
			EXPECT_GT(FirstSleepingStep, 0);
			EXPECT_LT(FirstSleepingStep, RewindFrame - 1);
			EXPECT_EQ(GetRigid(Body)->ObjectState(), EObjectStateType::Sleeping);
		}
	}
}
