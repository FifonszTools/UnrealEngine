// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosTestHarness.h"
#include "ResimTestUtils.h"

#include "Chaos/ParticleHandle.h"
#include "Chaos/PBDRigidsEvolutionGBF.h"
#include "Chaos/SimCallbackObject.h"
#include "Chaos/Sphere.h"
#include "ChaosSolversModule.h"
#include "PBDRigidsSolver.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "PhysicsReplicationInterface.h"
#include "RewindData.h"

/** A predictive interpolation body is steered on forward steps only (FPhysicsReplicationAsync::OnPreSimulate_Internal returns early in a
  * resim), so a resim moves it on a different path. On the final resim step the replication puts the body back to its pre-resim state.
  * With p.Resim.KeepForwardHistoryOfRevertedParticles the replication marks the body with FRewindData::MarkRevertedAfterResim and the
  * resim keeps its forward history, so a later resim that starts inside those frames starts from the forward state. Without it the resim
  * rewrites the history and the later resim starts from the path of the earlier resim. */
namespace ChaosResimGhostHistoryTests
{
	using namespace Chaos;
	using namespace ChaosResimTestUtils;

namespace
{
	constexpr FReal FixedDt = 1;
	constexpr int32 ResimDepth = 9;

	/** Body state at the start of one step, before the steering. Pass 0 is the forward simulation, pass N the Nth resim. */
	struct FStepStart
	{
		int32 Pass = 0;
		int32 Frame = 0;
		FVec3 X;
		/** Length of the step, more than FixedDt on a coalesced step. */
		FReal Dt = 0;
	};

	/** Like FPhysicsReplicationAsync::ApplyTargetStatesAsync on forward steps: rebuilds the marks, and while the body is in predictive
	  * interpolation adds a sideways velocity and marks the body. Logs the start state of every step. */
	class FForwardSteeringCallback final : public TSimCallbackObject<FSimCallbackNoInput, FSimCallbackNoOutput, ESimCallbackOptions::Presimulate>
	{
	public:
		FSingleParticlePhysicsProxy* Proxy = nullptr;
		bool bPredictiveInterpolation = true;
		TArray<FStepStart> Log;

	private:
		int32 Pass = 0;
		int32 PreviousFrame = INDEX_NONE;
		bool bPreviousResim = false;

		virtual void OnPreSimulate_Internal() override
		{
			FPBDRigidsSolver* RigidsSolver = static_cast<FPBDRigidsSolver*>(GetSolver());
			FRewindData* RewindData = RigidsSolver->GetRewindData();
			const bool bResim = RewindData != nullptr && RewindData->IsResim();
			const int32 Frame = RewindData != nullptr ? RewindData->CurrentFrame() : RigidsSolver->GetCurrentFrame();
			if (bResim && (!bPreviousResim || Frame <= PreviousFrame))
			{
				++Pass;
			}
			bPreviousResim = bResim;
			PreviousFrame = Frame;

			FPBDRigidParticleHandle* Rigid = Proxy->GetHandle_LowLevel()->CastToRigidParticle();
			Log.Add({ bResim ? Pass : 0, Frame, Rigid->GetX(), RigidsSolver->GetAsyncDeltaTime() });
			if (bResim)
			{
				return;
			}
			if (RewindData != nullptr)
			{
				RewindData->ClearRevertedAfterResim();
			}
			if (bPredictiveInterpolation)
			{
				Rigid->SetV(Rigid->GetV() + FVec3(0, 5, 0));
				if (RewindData != nullptr)
				{
					RewindData->MarkRevertedAfterResim(Rigid);
				}
			}
		}
	};

	/** Like FPhysicsReplicationAsync::AddResimulationRequest_Internal with p.Resim.RewindBeforeAdvance 1: it runs before the rewind check,
	  * after the marks of the last forward step, and its LOD can switch the body from predictive interpolation to resimulation. */
	struct FModeChangeRewindCallback final : public FRequestResimCallback
	{
		FPBDRigidsSolver* Solver = nullptr;
		FForwardSteeringCallback* Steering = nullptr;
		FRevertToPreResimStateCallback* Revert = nullptr;
		bool bSwitchToResimulation = false;
		bool bRebuildMarks = true;

		virtual void AddResimulationRequest_Internal(const int32 PhysicsStep, const float DeltaSeconds) override
		{
			if (!bSwitchToResimulation)
			{
				return;
			}
			bSwitchToResimulation = false;
			Steering->bPredictiveInterpolation = false;
			Revert->Proxies.Reset();
			FRewindData* SolverRewindData = Solver->GetRewindData();
			if (bRebuildMarks && SolverRewindData != nullptr)
			{
				SolverRewindData->ClearRevertedAfterResim();
			}
		}
	};

	/** One steered body on a single threaded FixedSync solver with rewind capture and the revert at its engine execution order, stepped
	  * 12 frames. */
	struct FGhostScenario
	{
		FPBDRigidsSolver* Solver = nullptr;
		FForwardSteeringCallback* Steering = nullptr;
		FModeChangeRewindCallback* RewindCallback = nullptr;

		explicit FGhostScenario(const bool bUseCollisionResimCache = false)
		{
			Solver = FChaosSolversModule::GetModule()->CreateSolver(nullptr, /*AsyncDt=*/-1);
			Solver->SetThreadingMode_External(EThreadingModeTemp::SingleThread);
			Solver->SetStepMode(EPhysicsSolverStepMode::FixedSync, FixedDt);
			Solver->SetMaxDeltaTime_External(4 * FixedDt);
			Solver->EnableRewindCapture(/*NumFrames=*/30, bUseCollisionResimCache);
			Solver->GetEvolution()->GetGravityForces().SetAcceleration(FVec3(0, 0, 0), 0);

			FSingleParticlePhysicsProxy* Proxy = FSingleParticlePhysicsProxy::Create(FPBDRigidParticle::CreateParticle());
			FRigidBodyHandle_External& Particle = Proxy->GetGameThreadAPI();
			Particle.SetGeometry(FImplicitObjectPtr(new Chaos::FSphere(FVec3(0), 10)));
			Particle.SetGravityEnabled(false);
			Particle.SetX(FVec3(0, 0, 100));
			Particle.SetV(FVec3(10, 0, 0));
			Solver->RegisterObject(Proxy);

			FRevertToPreResimStateCallback* Revert = Solver->CreateAndRegisterSimCallbackObject_External<FRevertToPreResimStateCallback>(
				static_cast<int16>(EPhysicsReplicationCallbackOrder::PhysicsReplicationPreResimRevert));
			Revert->Proxies.Add(Proxy);
			Steering = Solver->CreateAndRegisterSimCallbackObject_External<FForwardSteeringCallback>();
			Steering->Proxy = Proxy;
			TUniquePtr<FModeChangeRewindCallback> OwnedCallback = MakeUnique<FModeChangeRewindCallback>();
			RewindCallback = OwnedCallback.Get();
			RewindCallback->Solver = Solver;
			RewindCallback->Steering = Steering;
			RewindCallback->Revert = Revert;
			Solver->SetRewindCallback(MoveTemp(OwnedCallback));

			for (int32 Step = 0; Step < 12; ++Step)
			{
				Dispatch(1);
			}
		}

		~FGhostScenario()
		{
			FChaosSolversModule::GetModule()->DestroySolver(Solver);
		}

		void Dispatch(const int32 NumSteps)
		{
			Solver->AdvanceAndDispatch_External(FixedDt * NumSteps);
			Solver->UpdateGameThreadStructures();
		}
	};

	/** Body start states at the frame where the second resim starts. */
	struct FOverlappingResims
	{
		int32 SecondResimFrame = INDEX_NONE;
		const FStepStart* Forward = nullptr;
		const FStepStart* FirstResim = nullptr;
		const FStepStart* SecondResim = nullptr;
	};

	const FStepStart* FindStepStart(const TArray<FStepStart>& Log, const int32 Pass, const int32 Frame)
	{
		return Log.FindByPredicate([Pass, Frame](const FStepStart& Entry) { return Entry.Pass == Pass && Entry.Frame == Frame; });
	}

	/** Runs two resims of ResimDepth frames, each requested before a dispatch of StepsPerDispatch steps. The second resim starts inside the
	  * frames of the first one. */
	FOverlappingResims RunOverlappingResims(FGhostScenario& Scenario, const int32 StepsPerDispatch)
	{
		const int32 FirstResimFrame = Scenario.Solver->GetCurrentFrame() + StepsPerDispatch - ResimDepth;
		Scenario.RewindCallback->RequestedFrame = FirstResimFrame;
		Scenario.Dispatch(StepsPerDispatch);
		REQUIRE((Scenario.RewindCallback->NumResims) == (1));

		FOverlappingResims Result;
		Result.SecondResimFrame = Scenario.Solver->GetCurrentFrame() + StepsPerDispatch - ResimDepth;
		REQUIRE((Result.SecondResimFrame) > (FirstResimFrame));
		Scenario.RewindCallback->RequestedFrame = Result.SecondResimFrame;
		Scenario.Dispatch(StepsPerDispatch);
		REQUIRE((Scenario.RewindCallback->NumResims) == (2));

		Result.Forward = FindStepStart(Scenario.Steering->Log, 0, Result.SecondResimFrame);
		Result.FirstResim = FindStepStart(Scenario.Steering->Log, 1, Result.SecondResimFrame);
		Result.SecondResim = FindStepStart(Scenario.Steering->Log, 2, Result.SecondResimFrame);
		REQUIRE((Result.Forward) != (nullptr));
		REQUIRE((Result.SecondResim) != (nullptr));
		INFO("Frame " << Result.SecondResimFrame << " forward X " << Result.Forward->X.ToString() << " second resim start X "
			<< Result.SecondResim->X.ToString());
		/** The first resim is not steered, so the second resim cannot start from the forward state by chance. */
		REQUIRE((Result.FirstResim == nullptr || FVec3::Dist(Result.Forward->X, Result.FirstResim->X) > 1.0));
		return Result;
	}

	void CheckSecondResimStart(const FOverlappingResims& Resims, const bool bExpectForwardState)
	{
		REQUIRE((Resims.FirstResim) != (nullptr));
		INFO("Frame " << Resims.SecondResimFrame << " forward X " << Resims.Forward->X.ToString() << " first resim X "
			<< Resims.FirstResim->X.ToString() << " second resim start X " << Resims.SecondResim->X.ToString());
		const FStepStart* Expected = bExpectForwardState ? Resims.Forward : Resims.FirstResim;
		CHECK((FVec3::Dist(Resims.SecondResim->X, Expected->X)) < (1.e-4));
	}
}

	/** Rewind after the advance, rewind check on the last step of a dispatch of 3 steps, no coalescing. */
	TEST_CASE("Resim - GhostHistory_OverlappingResimStartsFromForwardState", "[Chaos][Resim][unit]")
	{
		for (const bool bKeepForwardHistory : { true, false })
		{
			INFO("p.Resim.KeepForwardHistoryOfRevertedParticles " << bKeepForwardHistory);
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.KeepForwardHistoryOfRevertedParticles"), bKeepForwardHistory ? TEXT("1") : TEXT("0"));
			CVars.Set(TEXT("p.Resim.RewindBeforeAdvance"), TEXT("0"));
			CVars.Set(TEXT("p.Resim.ResimulateOnSpecifiedStep"), TEXT("-1"));
			CVars.Set(TEXT("p.Resim.EnableAdaptiveCoalescing"), TEXT("0"));

			FGhostScenario Scenario;
			CheckSecondResimStart(RunOverlappingResims(Scenario, /*StepsPerDispatch=*/3), bKeepForwardHistory);
		}
	}

	/** The engine default: rewind before the advance. */
	TEST_CASE("Resim - GhostHistory_RewindBeforeAdvanceStartsFromForwardState", "[Chaos][Resim][unit]")
	{
		for (const bool bKeepForwardHistory : { true, false })
		{
			INFO("p.Resim.KeepForwardHistoryOfRevertedParticles " << bKeepForwardHistory);
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.KeepForwardHistoryOfRevertedParticles"), bKeepForwardHistory ? TEXT("1") : TEXT("0"));
			CVars.Set(TEXT("p.Resim.RewindBeforeAdvance"), TEXT("1"));
			CVars.Set(TEXT("p.Resim.EnableAdaptiveCoalescing"), TEXT("0"));

			FGhostScenario Scenario;
			CheckSecondResimStart(RunOverlappingResims(Scenario, /*StepsPerDispatch=*/1), bKeepForwardHistory);
		}
	}

	/** With rewind before the advance, the body switches to resimulation after the marks of the last forward step and before the first
	  * rewind, so the replication does not revert it and it stays on the path of the first resim. With the marks rebuilt at the switch, that
	  * resim rewrites the history and the second resim starts from the first resim path. With the stale mark the history keeps the forward
	  * path, which the body has left. */
	TEST_CASE("Resim - GhostHistory_SwitchToResimulationBeforeRewindRewritesHistory", "[Chaos][Resim][unit]")
	{
		for (const bool bRebuildMarks : { true, false })
		{
			INFO("Marks rebuilt at the switch " << bRebuildMarks);
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.KeepForwardHistoryOfRevertedParticles"), TEXT("1"));
			CVars.Set(TEXT("p.Resim.RewindBeforeAdvance"), TEXT("1"));
			CVars.Set(TEXT("p.Resim.EnableAdaptiveCoalescing"), TEXT("0"));

			FGhostScenario Scenario;
			Scenario.RewindCallback->bSwitchToResimulation = true;
			Scenario.RewindCallback->bRebuildMarks = bRebuildMarks;
			CheckSecondResimStart(RunOverlappingResims(Scenario, /*StepsPerDispatch=*/1), /*bExpectForwardState=*/!bRebuildMarks);
		}
	}

	/** Rewind after the advance with adaptive coalescing at the largest merge from the first step after the accurate head. The second resim starts
	  * on a frame that the first resim merged. A marked body is never desynced, so the coalesced steps write no history for it and the
	  * second resim starts from the forward state. */
	TEST_CASE("Resim - GhostHistory_AdaptiveCoalescingKeepsForwardHistory", "[Chaos][Resim][unit]")
	{
		for (const bool bKeepForwardHistory : { true, false })
		{
			INFO("p.Resim.KeepForwardHistoryOfRevertedParticles " << bKeepForwardHistory);
			FScopedConsoleVariables CVars;
			CVars.Set(TEXT("p.Resim.KeepForwardHistoryOfRevertedParticles"), bKeepForwardHistory ? TEXT("1") : TEXT("0"));
			CVars.Set(TEXT("p.Resim.RewindBeforeAdvance"), TEXT("0"));
			CVars.Set(TEXT("p.Resim.ResimulateOnSpecifiedStep"), TEXT("-1"));
			CVars.Set(TEXT("p.Resim.EnableAdaptiveCoalescing"), TEXT("1"));
			CVars.Set(TEXT("p.Resim.CoalescingBudgetMultiplier"), TEXT("0.000001"));
			CVars.Set(TEXT("p.Resim.MaxCoalesceMultiplier"), TEXT("3"));
			CVars.Set(TEXT("p.Resim.CoalescingAccurateHeadFrames"), TEXT("3"));

			FGhostScenario Scenario;
			const FOverlappingResims Resims = RunOverlappingResims(Scenario, /*StepsPerDispatch=*/3);
			const int32 NumCoalescedSteps = Scenario.Steering->Log.FilterByPredicate([](const FStepStart& Entry) { return Entry.Pass == 1 && Entry.Dt > 1.5 * FixedDt; }).Num();
			INFO("Frame " << Resims.SecondResimFrame << " forward X " << Resims.Forward->X.ToString() << " second resim start X "
				<< Resims.SecondResim->X.ToString() << ", coalesced steps in the first resim " << NumCoalescedSteps);
			REQUIRE((NumCoalescedSteps) > (0));
			const FReal DistanceToForward = FVec3::Dist(Resims.SecondResim->X, Resims.Forward->X);
			if (bKeepForwardHistory)
			{
				CHECK((DistanceToForward) < (1.e-4));
			}
			else
			{
				CHECK((DistanceToForward) > (1.0));
			}
		}
	}

	/** With the collision resim cache the resim broadphase only tests desynced particles, so the mark has no effect: the resim desyncs the
	  * body and rewrites its history, and the second resim starts from the first resim path. */
	TEST_CASE("Resim - GhostHistory_CollisionResimCacheRewritesHistory", "[Chaos][Resim][unit]")
	{
		FScopedConsoleVariables CVars;
		CVars.Set(TEXT("p.Resim.KeepForwardHistoryOfRevertedParticles"), TEXT("1"));
		CVars.Set(TEXT("p.Resim.RewindBeforeAdvance"), TEXT("0"));
		CVars.Set(TEXT("p.Resim.ResimulateOnSpecifiedStep"), TEXT("-1"));
		CVars.Set(TEXT("p.Resim.EnableAdaptiveCoalescing"), TEXT("0"));

		FGhostScenario Scenario(/*bUseCollisionResimCache=*/true);
		CheckSecondResimStart(RunOverlappingResims(Scenario, /*StepsPerDispatch=*/3), /*bExpectForwardState=*/false);
	}
}
