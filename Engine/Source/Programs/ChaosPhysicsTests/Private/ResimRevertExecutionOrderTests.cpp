// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosTestHarness.h"
#include "ResimTestUtils.h"

#include "Chaos/ParticleHandle.h"
#include "Chaos/PBDRigidsEvolutionGBF.h"
#include "Chaos/SimCallbackObject.h"
#include "Chaos/Sphere.h"
#include "ChaosSolversModule.h"
#include "Misc/ScopeExit.h"
#include "PBDRigidsSolver.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "PhysicsReplicationInterface.h"
#include "RewindData.h"

/** The physics replication revert of replicated objects to their pre-resim state on the final resim step must run after the game PostSolve
  * callbacks, whatever the registration order, or a game callback that integrates the position in PostSolve moves the reverted state one
  * more step. The engine revert callback is private to the Engine module, so these tests use a copy of its logic at its execution order. */
namespace ChaosResimRevertExecutionOrderTests
{
	using namespace Chaos;
	using namespace ChaosResimTestUtils;

namespace
{
	constexpr FReal FixedDt = 1;

	/** PostSolve call log shared by the callbacks of one solver. */
	struct FPostSolveCall
	{
		int16 ExecutionOrder = 0;
		bool bFinalResim = false;
	};

	/** Single threaded FixedSync solver with rewind capture and NumBodies falling spheres far enough apart never to touch, not yet stepped. */
	FPBDRigidsSolver* CreateSolverWithBodies(const int32 NumBodies, TArray<FSingleParticlePhysicsProxy*>& OutProxies)
	{
		FPBDRigidsSolver* Solver = FChaosSolversModule::GetModule()->CreateSolver(nullptr, /*AsyncDt=*/-1);
		Solver->SetThreadingMode_External(EThreadingModeTemp::SingleThread);
		Solver->SetStepMode(EPhysicsSolverStepMode::FixedSync, FixedDt);
		Solver->SetMaxDeltaTime_External(4 * FixedDt);
		Solver->EnableRewindCapture(/*NumFrames=*/20, /*InUseCollisionResimCache=*/false);
		Solver->GetEvolution()->GetGravityForces().SetAcceleration(FVec3(0, 0, -1), 0);

		for (int32 Body = 0; Body < NumBodies; ++Body)
		{
			FSingleParticlePhysicsProxy* Proxy = FSingleParticlePhysicsProxy::Create(FPBDRigidParticle::CreateParticle());
			FRigidBodyHandle_External& Particle = Proxy->GetGameThreadAPI();
			Particle.SetGeometry(FImplicitObjectPtr(new Chaos::FSphere(FVec3(0), 10)));
			Particle.SetGravityEnabled(true);
			Particle.SetX(FVec3(1000 * Body, 0, 100));
			Particle.SetV(FVec3(10 * (Body + 1), 0, 0));
			Solver->RegisterObject(Proxy);
			OutProxies.Add(Proxy);
		}

		return Solver;
	}

	/** Resim settings that rewind after the advance, with the rewind check on the last step of a dispatch and no coalescing. */
	void SetRewindAfterAdvanceResimCVars(FScopedConsoleVariables& CVars)
	{
		CVars.Set(TEXT("p.Resim.RewindBeforeAdvance"), TEXT("0"));
		CVars.Set(TEXT("p.Resim.ResimulateOnSpecifiedStep"), TEXT("-1"));
		CVars.Set(TEXT("p.Resim.EnableAdaptiveCoalescing"), TEXT("0"));
	}

	/** Logs every PostSolve call with its execution order. */
	class FLogPostSolveCallback final : public TSimCallbackObject<FSimCallbackNoInput, FSimCallbackNoOutput, ESimCallbackOptions::PostSolve>
	{
	public:
		explicit FLogPostSolveCallback(const int16 InExecutionOrder)
		{
			ExecutionOrder = InExecutionOrder;
		}

		TArray<FPostSolveCall>* Log = nullptr;

	private:
		virtual void OnPreSimulate_Internal() override
		{
		}

		virtual void OnPostSolve_Internal() override
		{
			const FRewindData* RewindData = static_cast<FPBDRigidsSolver*>(GetSolver())->GetRewindData();
			Log->Add({ GetExecutionOrder(), RewindData != nullptr && RewindData->IsFinalResim() });
		}
	};

	/** Like a game integration that moves the position step from the integrate phase to PostSolve. Default execution order. */
	class FPostSolvePositionIntegrationCallback final : public TSimCallbackObject<FSimCallbackNoInput, FSimCallbackNoOutput, ESimCallbackOptions::PostIntegrate | ESimCallbackOptions::PostSolve>
	{
	public:
		TArray<FSingleParticlePhysicsProxy*> Proxies;

	private:
		virtual void OnPreSimulate_Internal() override
		{
		}

		virtual void OnPostIntegrate_Internal() override
		{
			for (FSingleParticlePhysicsProxy* Proxy : Proxies)
			{
				FPBDRigidParticleHandle* Rigid = Proxy->GetHandle_LowLevel()->CastToRigidParticle();
				Rigid->SetP(Rigid->GetX());
				Rigid->SetQ(Rigid->GetR());
			}
		}

		virtual void OnPostSolve_Internal() override
		{
			const FReal Dt = GetSolver()->GetAsyncDeltaTime();
			for (FSingleParticlePhysicsProxy* Proxy : Proxies)
			{
				FPBDRigidParticleHandle* Rigid = Proxy->GetHandle_LowLevel()->CastToRigidParticle();
				Rigid->SetP(Rigid->GetP() + Rigid->GetV() * Dt);
				Rigid->SetQ(FRotation3::IntegrateRotationWithAngularVelocity(Rigid->GetQ(), Rigid->GetW(), Dt));
			}
		}
	};

	/** A solver with the revert registered first, as FPhysicsReplication does, then the game integration, stepped NumForwardSteps frames. */
	struct FRevertScenario
	{
		FPBDRigidsSolver* Solver = nullptr;
		FRequestResimCallback* RewindCallback = nullptr;
		TArray<FSingleParticlePhysicsProxy*> Proxies;

		FRevertScenario(const int16 RevertExecutionOrder, const int32 NumForwardSteps)
		{
			Solver = CreateSolverWithBodies(3, Proxies);
			Solver->CreateAndRegisterSimCallbackObject_External<FRevertToPreResimStateCallback>(RevertExecutionOrder)->Proxies = Proxies;
			Solver->CreateAndRegisterSimCallbackObject_External<FPostSolvePositionIntegrationCallback>()->Proxies = Proxies;
			TUniquePtr<FRequestResimCallback> OwnedCallback = MakeUnique<FRequestResimCallback>();
			RewindCallback = OwnedCallback.Get();
			Solver->SetRewindCallback(MoveTemp(OwnedCallback));
			for (int32 Step = 0; Step < NumForwardSteps; ++Step)
			{
				Solver->AdvanceAndDispatch_External(FixedDt);
				Solver->UpdateGameThreadStructures();
			}
		}

		~FRevertScenario()
		{
			FChaosSolversModule::GetModule()->DestroySolver(Solver);
		}
	};

	constexpr int16 GameExecutionOrder = static_cast<int16>(EPhysicsReplicationCallbackOrder::Default);
	constexpr int16 RevertExecutionOrder = static_cast<int16>(EPhysicsReplicationCallbackOrder::PhysicsReplicationPreResimRevert);
	constexpr int16 QuantizationExecutionOrder = static_cast<int16>(EPhysicsReplicationCallbackOrder::PhysicsReplicationQuantization);
	constexpr int16 CacheExecutionOrder = static_cast<int16>(EPhysicsReplicationCallbackOrder::PhysicsReplicationCache);
}

	/** The revert order sits after the game callbacks and before the replication quantization and cache. */
	TEST_CASE("Resim - RevertExecutionOrder_SitsBetweenGameAndReplicationCallbacks", "[Chaos][Resim][unit]")
	{
		CHECK((GameExecutionOrder) < (RevertExecutionOrder));
		CHECK((RevertExecutionOrder) < (QuantizationExecutionOrder));
		CHECK((QuantizationExecutionOrder) < (CacheExecutionOrder));
	}

	/** PostSolve callbacks run in ascending execution order whatever the registration order, on forward steps and on every resim step,
	  * including the final one where the revert happens. The replication callbacks register before the game callbacks, as in the engine. */
	TEST_CASE("Resim - RevertExecutionOrder_PostSolveRunsInExecutionOrderOnResimSteps", "[Chaos][Resim][unit]")
	{
		constexpr int32 StepsPerDispatch = 3;
		constexpr int32 ResimDepth = 9;
		FScopedConsoleVariables CVars;
		SetRewindAfterAdvanceResimCVars(CVars);

		TArray<FPostSolveCall> Log;
		TArray<FSingleParticlePhysicsProxy*> Proxies;
		FPBDRigidsSolver* Solver = CreateSolverWithBodies(1, Proxies);
		ON_SCOPE_EXIT
		{
			FChaosSolversModule::GetModule()->DestroySolver(Solver);
		};
		for (const int16 Order : { CacheExecutionOrder, RevertExecutionOrder, QuantizationExecutionOrder, GameExecutionOrder })
		{
			Solver->CreateAndRegisterSimCallbackObject_External<FLogPostSolveCallback>(Order)->Log = &Log;
		}
		TUniquePtr<FRequestResimCallback> OwnedCallback = MakeUnique<FRequestResimCallback>();
		FRequestResimCallback* RewindCallback = OwnedCallback.Get();
		Solver->SetRewindCallback(MoveTemp(OwnedCallback));
		for (int32 Step = 0; Step < 12; ++Step)
		{
			Solver->AdvanceAndDispatch_External(FixedDt);
			Solver->UpdateGameThreadStructures();
		}

		const int32 FirstCall = Log.Num();
		RewindCallback->RequestedFrame = Solver->GetCurrentFrame() + StepsPerDispatch - ResimDepth;
		Solver->AdvanceAndDispatch_External(FixedDt * StepsPerDispatch);
		Solver->UpdateGameThreadStructures();
		REQUIRE((RewindCallback->ResimSteps.Num()) == (ResimDepth));

		const int16 ExpectedOrders[] = { GameExecutionOrder, RevertExecutionOrder, QuantizationExecutionOrder, CacheExecutionOrder };
		REQUIRE((Log.Num() - FirstCall) == ((StepsPerDispatch + ResimDepth) * 4));
		int32 NumFinalResimSteps = 0;
		for (int32 Index = FirstCall; Index < Log.Num(); ++Index)
		{
			const int32 CallInStep = (Index - FirstCall) % 4;
			INFO("PostSolve call " << Index - FirstCall);
			CHECK((Log[Index].ExecutionOrder) == (ExpectedOrders[CallInStep]));
			CHECK((Log[Index].bFinalResim) == (Log[Index - CallInStep].bFinalResim));
			NumFinalResimSteps += Log[Index].bFinalResim ? 1 : 0;
		}
		CHECK((NumFinalResimSteps) == (4));
	}

	/** With the revert at the engine revert order, registered before the game integration at the default order, the resim ends exactly on
	  * the trajectory of a run without the resim. With the revert at the default order (the old engine behaviour), the integration moves the
	  * reverted state one more step: X = head X + V * dt with V unchanged. Rewind after the advance, 3 steps per dispatch. */
	TEST_CASE("Resim - RevertExecutionOrder_RevertAfterGameIntegrationKeepsTrajectory", "[Chaos][Resim][unit]")
	{
		constexpr int32 StepsPerDispatch = 3;
		constexpr int32 ResimDepth = 9;
		constexpr int32 NumDispatchesAfterResim = 3;
		for (const int16 Order : { RevertExecutionOrder, GameExecutionOrder })
		{
			const bool bRevertAfterGame = Order == RevertExecutionOrder;
			INFO("Revert execution order " << Order);
			FScopedConsoleVariables CVars;
			SetRewindAfterAdvanceResimCVars(CVars);

			FRevertScenario Resim(Order, 12);
			FRevertScenario Reference(Order, 12);
			Resim.RewindCallback->RequestedFrame = Resim.Solver->GetCurrentFrame() + StepsPerDispatch - ResimDepth;

			for (int32 Dispatch = 0; Dispatch <= NumDispatchesAfterResim; ++Dispatch)
			{
				for (FRevertScenario* Scenario : { &Resim, &Reference })
				{
					Scenario->Solver->AdvanceAndDispatch_External(FixedDt * StepsPerDispatch);
					Scenario->Solver->UpdateGameThreadStructures();
				}
				REQUIRE((Resim.RewindCallback->ResimSteps.Num()) == (ResimDepth));
				REQUIRE((Reference.RewindCallback->ResimSteps.Num()) == (0));

				INFO("Dispatch " << Dispatch << " after the resim request, solver frame " << Resim.Solver->GetCurrentFrame());
				for (int32 Index = 0; Index < Resim.Proxies.Num(); ++Index)
				{
					const FPBDRigidParticleHandle* ResimBody = Resim.Proxies[Index]->GetHandle_LowLevel()->CastToRigidParticle();
					const FPBDRigidParticleHandle* ReferenceBody = Reference.Proxies[Index]->GetHandle_LowLevel()->CastToRigidParticle();
					INFO("Body " << Index << " X " << ResimBody->GetX().ToString() << " reference X " << ReferenceBody->GetX().ToString()
						<< " V " << ResimBody->GetV().ToString() << " reference V " << ReferenceBody->GetV().ToString());
					CHECK((FVec3::Dist(ResimBody->GetV(), ReferenceBody->GetV())) < (1.e-4));
					const FReal Shift = FVec3::Dist(ResimBody->GetX(), ReferenceBody->GetX());
					if (bRevertAfterGame)
					{
						CHECK((Shift) < (1.e-4));
					}
					else
					{
						/** The shift is one step at the head velocity, which is not zero for any body. */
						CHECK((Shift) > (1.0));
					}
				}
			}
		}
	}
}
