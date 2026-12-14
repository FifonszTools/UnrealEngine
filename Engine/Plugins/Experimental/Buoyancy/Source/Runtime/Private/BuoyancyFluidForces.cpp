// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BuoyancyFluidForces.h"
#include "BuoyancyStats.h"
#include "Chaos/Collision/PBDCollisionConstraint.h"
#include "Chaos/DebugDrawQueue.h"
#include "Chaos/Framework/PhysicsProxyBase.h"
#include "Chaos/MassProperties.h"
#include "Chaos/Particle/ParticleUtilities.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/PBDCollisionConstraints.h"
#include "Chaos/PBDRigidsEvolutionGBF.h"
#include "Chaos/PerParticleGravity.h"
#include "Chaos/Utilities.h"
#include "CoreGlobals.h"
#include "Engine/EngineTypes.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "PBDRigidsSolver.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"

DEFINE_LOG_CATEGORY_STATIC(LogBuoyancyFluidForces, Log, All);

// Read on the physics thread
namespace BuoyancyFluidForcesCVars
{
	static bool bEnabled = true;
	static FAutoConsoleVariableRef CVarEnabled(
		TEXT("p.Buoyancy.Fluid.Enabled"),
		bEnabled,
		TEXT("When true, results from fluid sources are applied to their bodies"));

	// Each fluid carries its own values (FBuoyancyFluidForceSettings, set on its Flip Fluid actor); these override them
	// for every fluid while set to zero or more
	static float MaxDeltaV = -1.f;
	static FAutoConsoleVariableRef CVarMaxDeltaV(
		TEXT("p.Buoyancy.Fluid.MaxDeltaV"),
		MaxDeltaV,
		TEXT("Overrides every fluid's largest velocity change (cm/s) per body and physics step of 1/30 s when 0 or more (0 for no limit); negative uses each fluid's own setting"));

	static float MaxDeltaW = -1.f;
	static FAutoConsoleVariableRef CVarMaxDeltaW(
		TEXT("p.Buoyancy.Fluid.MaxDeltaW"),
		MaxDeltaW,
		TEXT("Overrides every fluid's largest angular velocity change (rad/s) per body and physics step of 1/30 s when 0 or more (0 for no limit); negative uses each fluid's own setting"));

	static bool bLogForces = false;
	static FAutoConsoleVariableRef CVarLogForces(
		TEXT("p.Buoyancy.Fluid.LogForces"),
		bLogForces,
		TEXT("Log the fluid force and torque applied to each body, with the game frame they are applied in and the game frame of the pose the fluid saw, for every fluid; a fluid's own setting logs just that fluid"));

#if CHAOS_DEBUG_DRAW
	static bool bDebugDraw = false;
	static FAutoConsoleVariableRef CVarDebugDraw(
		TEXT("p.Buoyancy.Fluid.DebugDraw"),
		bDebugDraw,
		TEXT("Draw the fluid force (cyan) and torque (magenta) applied to each body, for every fluid; a fluid's own setting draws just that fluid"));

	static float DebugDrawScale = 0.f;
	static FAutoConsoleVariableRef CVarDebugDrawScale(
		TEXT("p.Buoyancy.Fluid.DebugDrawScale"),
		DebugDrawScale,
		TEXT("Overrides every fluid's debug arrow length in cm per kg cm/s^2 of force when above 0 (torque arrows use the same scale per kg cm^2/s^2 over 100); 0 uses each fluid's own setting"));
#endif
}

namespace BuoyancyFluidForcesLocal
{
	// Physics steps without a fluid result after which a body's state is forgotten
	constexpr uint64 StateMaxAgeSteps = 300;

	// Physics steps after a fluid's last result for a body during which another fluid's results for it are passed over,
	// while that result is still held
	constexpr uint64 SourceHoldSteps = 8;

	// For the log: the solve counts as converged with its last residual at or under the first of these (cm/s) and as not
	// converged with it at a gravity step, which is taken as at least the second
	constexpr Chaos::FReal ConvergedResidual = 2.0;
	constexpr Chaos::FReal MinGravityStep = 4.0;

	// Time constant of the filter on the forces added to the body that the solve is told about, s, and the largest
	// external acceleration it is told, in gravities
	constexpr Chaos::FReal ExternalForceFilterTime = 0.1;
	constexpr Chaos::FReal MaxExternalAccelerationGravities = 3.0;

	// The per-step limits (Max Delta Velocity, Max Delta Angular Velocity) are given for a physics step of this rate, 1/s
	constexpr Chaos::FReal LimitStepRate = 30.0;

	// The waterline is carried from the fluid frame to the apply over at most this many of the result's durations
	constexpr Chaos::FReal MaxWaterlineAgeDurations = 5.0;

	// Whether a body the fluid saw is still the solver's: the proxy registered under the body's index, with the body's
	// timestamp (a proxy at a reused address under a reused index is another body). The solver takes a proxy out of
	// that table on the physics thread before it destroys it there, so a proxy that passes is alive for this step, and
	// the test reads nothing the game thread writes.
	bool IsRegisteredBody(const Chaos::FPBDRigidsSolver& Solver, const Chaos::FSingleParticlePhysicsProxy* Proxy, Chaos::FUniqueIdx UniqueIdx, const TWeakPtr<FProxyTimestampBase, ESPMode::ThreadSafe>& WeakSyncTimestamp)
	{
		const TSharedPtr<FProxyTimestampBase, ESPMode::ThreadSafe> SyncTimestamp = WeakSyncTimestamp.Pin();
		return SyncTimestamp.IsValid() && Proxy != nullptr && Solver.GetParticleProxy_PT(UniqueIdx) == Proxy && Proxy->GetSyncTimestamp() == SyncTimestamp;
	}

	// Valid, dynamic particle of a body that may already be gone
	Chaos::FPBDRigidParticleHandle* GetDynamicParticle(const Chaos::FPBDRigidsSolver& Solver, Chaos::FSingleParticlePhysicsProxy* Proxy, Chaos::FUniqueIdx UniqueIdx, const TWeakPtr<FProxyTimestampBase, ESPMode::ThreadSafe>& WeakSyncTimestamp)
	{
		using namespace Chaos;

		if (!IsRegisteredBody(Solver, Proxy, UniqueIdx, WeakSyncTimestamp))
		{
			return nullptr;
		}

		FGeometryParticleHandle* Particle = Proxy->GetHandle_LowLevel();
		FPBDRigidParticleHandle* Rigid = Particle ? Particle->CastToRigidParticle() : nullptr;
		if (Rigid == nullptr || Rigid->ObjectState() == EObjectStateType::Kinematic || Rigid->ObjectState() == EObjectStateType::Static || Rigid->InvM() <= 0)
		{
			return nullptr;
		}
		return Rigid;
	}

	// A body at rest on the water is slow enough for Chaos to put to sleep, and each step's push wakes it again. When
	// the pushes stop it may be asleep where the fluid held it, in the air if the water is gone: woken, it falls, or goes
	// back to sleep on whatever else holds it.
	void WakeBodyFluidLetGo(Chaos::FPBDRigidsEvolution& Evolution, Chaos::FPBDRigidParticleHandle* Rigid)
	{
		if (Rigid != nullptr && Rigid->IsSleeping())
		{
			Evolution.SetParticleObjectState(Rigid, Chaos::EObjectStateType::Dynamic);
		}
	}
}

// The added mass and inertia of the submerged part of a body, which accelerates the fluid around it as it moves
void BuoyancyFluidForces::ComputeAddedMass(const FBuoyancyFluidBodyForce& BodyForce, FVector& OutAddedMass, FVector& OutAddedInertia)
{
	// A 2:1 prolate spheroid's coefficients on the displaced mass; only the submerged part of the body accelerates fluid
	const FVector AddedMassCoefficients(0.21, 0.70, 0.70);
	const FVector AddedInertiaCoefficients(0.0, 0.24, 0.24);
	const double SubmergedFraction = FMath::Clamp(BodyForce.SubmergedFraction, 0.f, 1.f);
	const double Rho = Chaos::GCm3ToKgCm3(BuoyancyFluidForces::FluidDensity);
	const double DisplacedMass = Rho * BodyForce.BodyVolume * SubmergedFraction;
	OutAddedMass = AddedMassCoefficients * DisplacedMass;
	OutAddedInertia = FVector::ZeroVector;
	if (BodyForce.BodyMass > 0)
	{
		OutAddedInertia = AddedInertiaCoefficients * BodyForce.BodyInertia * (DisplacedMass / BodyForce.BodyMass);
	}

	// Strip theory on the measured waterplane: sections across the body's long axis each carry a cylinder of water of
	// the local width b in heave (rho pi/4 b^2 per length), the same sections at lever arm x give the pitch inertia, and
	// a flat strip rolling about its own center carries rho pi/128 b^4 per length. With the waterplane's area A and
	// second moments the integrals collapse to rho pi/4 b A, rho pi/4 b sum(x^2) and 12/128 rho pi b sum(y^2), with b
	// the shorter of the two effective widths sqrt(12 I / A). The full cylinder is twice what a strip on the surface
	// carries, and the moments are about the center of mass, not the waterplane's centroid (the fluid sums no first
	// moments), so b reads wide for a body floating off-center: this only seeds the solve's relaxation and scales the
	// damping knobs.
	if (BodyForce.WaterplaneArea > 0)
	{
		// The moments are about the world axes; rotate them into the body's heading so that roll and pitch land on the
		// body's own axes
		const FVector BodyX = BodyForce.FluidFrameRotation.GetAxisX();
		const double Heading = FMath::Atan2(BodyX.Y, BodyX.X);
		const double Cos = FMath::Cos(Heading);
		const double Sin = FMath::Sin(Heading);
		const double SumXX = BodyForce.WaterplaneMoments.X;
		const double SumYY = BodyForce.WaterplaneMoments.Y;
		const double SumXY = BodyForce.WaterplaneMoments.Z;
		const double Area = BodyForce.WaterplaneArea;
		const double SumXBody = FMath::Max(Cos * Cos * SumXX + 2 * Sin * Cos * SumXY + Sin * Sin * SumYY, 0.0);
		const double SumYBody = FMath::Max(Sin * Sin * SumXX - 2 * Sin * Cos * SumXY + Cos * Cos * SumYY, 0.0);
		const double WidthX = FMath::Sqrt(12 * SumXBody / Area);
		const double WidthY = FMath::Sqrt(12 * SumYBody / Area);
		const double StripWidth = FMath::Min(WidthX, WidthY);
		OutAddedMass.Z = Rho * 0.25 * UE_DOUBLE_PI * StripWidth * Area;
		const double HeaveFactor = Rho * 0.25 * UE_DOUBLE_PI * StripWidth;
		const double RollFactor = Rho * (12.0 / 128.0) * UE_DOUBLE_PI * StripWidth;
		if (WidthY <= WidthX)
		{
			OutAddedInertia.X = RollFactor * SumYBody;
			OutAddedInertia.Y = HeaveFactor * SumXBody;
		}
		else
		{
			OutAddedInertia.X = HeaveFactor * SumYBody;
			OutAddedInertia.Y = RollFactor * SumXBody;
		}
	}
}

// Holds the queue the game thread fills; this callback takes its results once per physics step
FBuoyancyFluidForceSimCallback::FBuoyancyFluidForceSimCallback(const TSharedRef<FBuoyancyFluidForceQueue>& InQueue)
	: Queue(InQueue)
{
}

// Runs before each physics step: takes in this step's results, forgets stale states and applies the forces to the bodies
void FBuoyancyFluidForceSimCallback::OnPreSimulate_Internal()
{
	SCOPE_CYCLE_COUNTER(STAT_BuoyancyFluidForces_OnPreSimulate)

	using namespace Chaos;

	++StepCount;
	const FReal SimTime = GetSimTime_Internal();

	FPhysicsSolverBase* SolverBase = GetSolver();
	FPBDRigidsSolver* RigidsSolver = SolverBase != nullptr ? &SolverBase->CastChecked() : nullptr;
	FPBDRigidsEvolution* Evolution = RigidsSolver != nullptr ? RigidsSolver->GetEvolution() : nullptr;
	if (Evolution == nullptr)
	{
		// Nothing to apply to: the results that arrived are dropped
		FBuoyancyFluidForceResult Dropped;
		while (Queue->Dequeue(Dropped))
		{
		}
		return;
	}

	ForgetStaleStates(*RigidsSolver, SimTime);
	GatherFluidResults(*RigidsSolver, SimTime);

	// Once per solver step, over the whole step: with Chaos's own substeps on (off by default) the step's correction
	// goes in before the first of them
	CommitPendingResults(SimTime);
	ApplyFluidForces(*RigidsSolver, *Evolution, GetDeltaTime_Internal(), SimTime);
}

// Takes this step's results out of the queue, drops the ones that arrived out of order and adds the rest
void FBuoyancyFluidForceSimCallback::GatherFluidResults(const Chaos::FPBDRigidsSolver& RigidsSolver, Chaos::FReal SimTime)
{
	FBuoyancyFluidForceResult Result;
	while (Queue->Dequeue(Result))
	{
		// Readbacks can arrive out of order: a result from an earlier frame than the latest one seen of its fluid is
		// dropped whole, so that it neither replaces a later result nor undoes a later change of the fluid's settings
		FSourceFrame& SourceFrame = SourceFrames.FindOrAdd(Result.SourceId);
		SourceFrame.Step = StepCount;
		if (Result.FrameNumber < SourceFrame.FrameNumber)
		{
			continue;
		}
		SourceFrame.FrameNumber = Result.FrameNumber;

		if (!Result.Settings.bApplyForces)
		{
			// A fluid whose settings have the forces off may still send its results: nothing of them is applied, and
			// what its bodies still hold from before the setting changed is let go with the first of them
			ReleaseSource(Result.SourceId);
		}
		else if (BuoyancyFluidForcesCVars::bEnabled && Result.Duration > 0.f)
		{
			AddFluidResult(RigidsSolver, Result, SimTime);
		}
	}
}

// Lets go of one fluid's results and states, when its forces are switched off
void FBuoyancyFluidForceSimCallback::ReleaseSource(uint64 SourceId)
{
	PendingResults.RemoveAll([SourceId](const FBodyResult& Pending) { return Pending.SourceId == SourceId; });
	// The bodies this callback has a state for; the ones this fluid's released result held let go of it
	for (TPair<Chaos::FSingleParticlePhysicsProxy*, FBodyState>& StatePair : BodyStates)
	{
		if (StatePair.Value.SourceId == SourceId)
		{
			// the apply treats a state without a duration as expired, and wakes a body the fluid was pushing
			StatePair.Value.Duration = 0;
		}
	}
}

// Adds one fluid's result to the pending list for each body that is still in the solver and that the fluid may drive
void FBuoyancyFluidForceSimCallback::AddFluidResult(const Chaos::FPBDRigidsSolver& RigidsSolver, const FBuoyancyFluidForceResult& Result, Chaos::FReal SimTime)
{
	using namespace Chaos;

	const FBuoyancyFluidForceSettings& Settings = Result.Settings;

	for (const FBuoyancyFluidBodyForce& BodyForce : Result.Bodies)
	{
		// a result in flight for a body that has been destroyed since the fluid saw it goes nowhere
		if (!BuoyancyFluidForcesLocal::IsRegisteredBody(RigidsSolver, BodyForce.Proxy, BodyForce.UniqueIdx, BodyForce.SyncTimestamp))
		{
			continue;
		}

		// A result is the velocity its solve ended with, a target and not an impulse, so results do not add up: of the
		// results that reach one physics step, the latest of a fluid replaces the earlier ones. A body inside two fluids
		// follows one of them, since two targets cannot both be met: the fluid it has been following, unless no face of
		// that fluid pushed on it and a face of the other one did. The fluid it has been following is the one whose
		// result it still holds: once that has expired nothing of it is applied, and the other fluid's result is taken.
		FBodyResult* Pending = PendingResults.FindByPredicate([&BodyForce](const FBodyResult& Other) { return Other.Proxy == BodyForce.Proxy; });
		const FBodyResultData* Followed = Pending;
		if (Followed == nullptr)
		{
			const FBodyState* State = BodyStates.Find(BodyForce.Proxy);
			if (State != nullptr && State->Duration > 0 && State->SyncTimestamp == BodyForce.SyncTimestamp)
			{
				const bool bResultHeld = SimTime - State->ResultTime <= State->Apply.ResultMaxAgeDurations * State->Duration;
				if (bResultHeld && StepCount - State->ResultStep <= BuoyancyFluidForcesLocal::SourceHoldSteps)
				{
					Followed = State;
				}
			}
		}
		if (Followed != nullptr && Followed->SourceId != Result.SourceId && !(BodyForce.ImplicitFaceCount > 0 && Followed->ImplicitFaceCount == 0))
		{
			continue;
		}

		if (Pending == nullptr)
		{
			Pending = &PendingResults.AddDefaulted_GetRef();
		}

		*Pending = FBodyResult();
		Pending->Proxy = BodyForce.Proxy;
		Pending->UniqueIdx = BodyForce.UniqueIdx;
		Pending->SyncTimestamp = BodyForce.SyncTimestamp;
		Pending->DebugName = BodyForce.DebugName;
		Pending->SourceId = Result.SourceId;
		Pending->FrameNumber = Result.FrameNumber;
		Pending->GameTimeSeconds = Result.GameTimeSeconds;
		Pending->Duration = Result.Duration;

		FApplySettings& Apply = Pending->Apply;
		Apply.MaxDeltaVelocity = Settings.MaxDeltaVelocity;
		Apply.MaxDeltaAngularVelocity = Settings.MaxDeltaAngularVelocity;
		Apply.ResultMaxAgeDurations = Settings.ResultMaxAgeDurations;
		Apply.bLogForces = Settings.bLogForces;
		Apply.bDebugDraw = Settings.bDebugDraw;
		Apply.DebugDrawScale = Settings.DebugDrawScale;
		Apply.FinLiftScale = Settings.FinLiftScale;
		Pending->Fins = BodyForce.Fins;

		Pending->Force = FVec3(BodyForce.Force);
		Pending->Torque = FVec3(BodyForce.Torque);
		Pending->FrictionForce = FVec3(BodyForce.FrictionForce);
		Pending->FrictionTorque = FVec3(BodyForce.FrictionTorque);
		if (BodyForce.bHasFluidFramePose)
		{
			Pending->HeaveStiffness = BodyForce.HeaveStiffness;
			Pending->TiltStiffness = FVec3(BodyForce.TiltStiffness);
		}

		Pending->bHasDeltaVelocity = BodyForce.bHasDeltaVelocity;
		Pending->DeltaVelocity = FVec3(BodyForce.DeltaVelocity);
		Pending->DeltaAngularVelocity = FVec3(BodyForce.DeltaAngularVelocity);
		Pending->ImplicitForce = FVec3(BodyForce.ImplicitForce);
		Pending->ImplicitTorque = FVec3(BodyForce.ImplicitTorque);
		Pending->FluidFrameVelocity = FVec3(BodyForce.FluidFrameVelocity);
		Pending->FluidFrameAngularVelocity = FVec3(BodyForce.FluidFrameAngularVelocity);
		Pending->ImplicitResidual = FVec3(BodyForce.ImplicitResidual);
		Pending->ImplicitStep = FVec3(BodyForce.ImplicitStep);
		Pending->ImplicitFaceCount = BodyForce.ImplicitFaceCount;
		Pending->bImplicitOutOfRange = BodyForce.bImplicitOutOfRange;
		Pending->bHasExternalBaseline = BodyForce.bHasExternalBaseline;
		Pending->ExternalVelocityBaseline = FVec3(BodyForce.ExternalVelocityBaseline);
		Pending->ExternalAngularVelocityBaseline = FVec3(BodyForce.ExternalAngularVelocityBaseline);
		Pending->ExternalBaselineGeneration = BodyForce.ExternalBaselineGeneration;

		const float SubmergedFraction = FMath::Clamp(BodyForce.SubmergedFraction, 0.f, 1.f);
		Pending->SubmergedFraction = SubmergedFraction;
		Pending->LinearDampingRate = Settings.LinearDamping * SubmergedFraction;
		Pending->AngularDampingRate = Settings.AngularDamping * SubmergedFraction;
		Pending->FluidVelocity = FVec3(BodyForce.FluidVelocity);
		Pending->FarFieldCells = BodyForce.FarFieldCells;
		Pending->FarFieldVelocity = FVec3(BodyForce.FarFieldVelocity);
		Pending->bHasWaterline = BodyForce.bHasWaterline;
		Pending->WaterlineHeight = BodyForce.WaterlineHeight;
		Pending->WaterlineVelocity = BodyForce.WaterlineVelocity;
		Pending->bHasFluidFramePose = BodyForce.bHasFluidFramePose;
		Pending->FluidFrameCenterOfMass = FVec3(BodyForce.FluidFrameCenterOfMass);
	}
}

// Moves the pending results into each body's state for this step; a body whose proxy or timestamp changed starts a new state
void FBuoyancyFluidForceSimCallback::CommitPendingResults(Chaos::FReal SimTime)
{
	using namespace Chaos;

	for (const FBodyResult& Body : PendingResults)
	{
		if (Body.Duration <= 0)
		{
			continue;
		}

		FBodyState& State = BodyStates.FindOrAdd(Body.Proxy);
		if (!(State.SyncTimestamp == Body.SyncTimestamp))
		{
			// A body with no state yet, or a proxy at the address of one that is gone, which is another body: none of
			// the old body's target, gains, filter or log carries over, and the game thread is told to restart its
			// difference of the cumulative gains. The generation is one no state of this callback has had, so a result
			// from before a state was forgotten cannot name the generation of the state that replaced it.
			State = FBodyState();
			State.ExternalGeneration = ++LastExternalGeneration;
			Queue->RemoveBodyFeedback(Body.Proxy);
		}

		static_cast<FBodyResultData&>(State) = Body;
		State.ResultTime = SimTime;
		State.ResultStep = StepCount;
		State.bLogOnApply = BuoyancyFluidForcesCVars::bLogForces || Body.Apply.bLogForces;

		if (Body.bImplicitOutOfRange)
		{
			// The solve dropped the force and the body is left to gravity for this result. Said at most once a second
			// per body, with the results since the last time.
			++State.OutOfRangeResults;
			if (SimTime >= State.NextOutOfRangeWarningTime)
			{
				UE_LOGF(LogBuoyancyFluidForces, Warning, "%ls: the fluid's force on the body left the range of the solve's sums in %d result(s), a pressure spike; the force was dropped and the body left to gravity for them",
					*State.DebugName.ToString(), State.OutOfRangeResults);
				State.OutOfRangeResults = 0;
				State.NextOutOfRangeWarningTime = SimTime + 1.0;
			}
		}
	}

	PendingResults.Reset();
}

// Drops the states of bodies that are gone or have had no result for too long, and the source frames not seen lately
void FBuoyancyFluidForceSimCallback::ForgetStaleStates(const Chaos::FPBDRigidsSolver& RigidsSolver, Chaos::FReal SimTime)
{
	for (TMap<Chaos::FSingleParticlePhysicsProxy*, FBodyState>::TIterator It = BodyStates.CreateIterator(); It; ++It)
	{
		const FBodyState& State = It.Value();
		// A state is kept while its result is held, however long Result Max Age Durations makes that, and until the
		// apply has let go of the body: it wakes the body when the result expires, and needs the state for it
		const bool bResultHeld = State.Duration > 0 && SimTime - State.ResultTime <= State.Apply.ResultMaxAgeDurations * State.Duration;
		const bool bStale = !bResultHeld && !State.bFluidPushed && StepCount - State.ResultStep > BuoyancyFluidForcesLocal::StateMaxAgeSteps;
		if (bStale || !BuoyancyFluidForcesLocal::IsRegisteredBody(RigidsSolver, It.Key(), State.UniqueIdx, State.SyncTimestamp))
		{
			Queue->RemoveBodyFeedback(It.Key());
			It.RemoveCurrent();
		}
	}

	for (TMap<uint64, FSourceFrame>::TIterator It = SourceFrames.CreateIterator(); It; ++It)
	{
		if (StepCount - It.Value().Step > BuoyancyFluidForcesLocal::StateMaxAgeSteps)
		{
			It.RemoveCurrent();
		}
	}
}

// Clears a body's target and contacts and starts a new gain generation, so the game thread restarts its gain difference
void FBuoyancyFluidForceSimCallback::ResetTarget(FBodyState& State)
{
	State.bHasTarget = false;
	State.bInContact = false;
	State.ContactNormals.Reset();
	// The game thread restarts its difference of the cumulative gains when the generation changes, and the target
	// carries only what the body gains from here on
	State.ExternalGeneration = ++LastExternalGeneration;
	State.GenerationCarriedVelocity = State.CumulativeCarriedVelocity;
	State.GenerationAngularVelocity = State.CumulativeExternalAngularVelocity;
}

// Adds one step's force, torque and convergence to a body's log window, printed about once a second
void FBuoyancyFluidForceSimCallback::LogForceWindow(FBodyState& State, uint64 GameFrame, const Chaos::FVec3& CenterOfMass, Chaos::FReal Mass, Chaos::FReal GravityMagnitude, Chaos::FReal ImplicitConverged, Chaos::FReal SimTime)
{
	using namespace Chaos;

	FBodyState::FLogWindow& Window = State.LogWindow;
	const int32 Lag = int32(GameFrame - State.FrameNumber);
	if (Window.Steps == 0)
	{
		Window.StartTime = SimTime;
		Window.MinLag = Lag;
		Window.MaxLag = Lag;
	}
	++Window.Steps;
	Window.SumHeight += CenterOfMass.Z;
	Window.SumHeightSquared += CenterOfMass.Z * CenterOfMass.Z;
	Window.SumForce += State.Force;
	Window.SumForceZSquared += State.Force.Z * State.Force.Z;
	Window.SumDeltaVelocityZSquared += State.DeltaVelocity.Z * State.DeltaVelocity.Z;
	Window.SumResidual += State.ImplicitResidual.Size();
	Window.SumStep += State.ImplicitStep.Z;
	Window.SumConverged += ImplicitConverged;
	Window.SumFaceCount += State.ImplicitFaceCount;
	Window.MinLag = FMath::Min(Window.MinLag, Lag);
	Window.MaxLag = FMath::Max(Window.MaxLag, Lag);

	const FReal Elapsed = SimTime - Window.StartTime;
	if (Elapsed < 1.0)
	{
		return;
	}

	const FReal Count = FReal(Window.Steps);
	const FReal Weight = FMath::Max(Mass * GravityMagnitude, FReal(UE_SMALL_NUMBER));
	const FReal MeanHeight = Window.SumHeight / Count;
	const FReal HeightDeviation = FMath::Sqrt(FMath::Max(Window.SumHeightSquared / Count - MeanHeight * MeanHeight, FReal(0)));
	const FVec3 MeanForce = Window.SumForce / (Count * Weight);
	const FReal ForceZDeviation = FMath::Sqrt(FMath::Max(Window.SumForceZSquared / Count - FMath::Square(Window.SumForce.Z / Count), FReal(0))) / Weight;
	if (State.bHasDeltaVelocity)
	{
		UE_LOGF(LogBuoyancyFluidForces, Log, "%ls over %.1f s (%d steps, lag %d-%d frames): z %.1f cm std %.2f, F/mg (%.2f, %.2f, %.2f) z std %.2f, implicit dVz rms %.1f cm/s, residual %.1f cm/s, step %.2f, converged %.2f, faces %d",
			*State.DebugName.ToString(), Elapsed, Window.Steps, Window.MinLag, Window.MaxLag, MeanHeight, HeightDeviation, MeanForce.X, MeanForce.Y, MeanForce.Z, ForceZDeviation,
			FMath::Sqrt(Window.SumDeltaVelocityZSquared / Count), Window.SumResidual / Count, Window.SumStep / Count, Window.SumConverged / Count, int32(FMath::RoundToInt(Window.SumFaceCount / Count)));
	}
	else
	{
		UE_LOGF(LogBuoyancyFluidForces, Log, "%ls over %.1f s (%d steps, lag %d-%d frames): z %.1f cm std %.2f, F/mg (%.2f, %.2f, %.2f) z std %.2f, no solve result",
			*State.DebugName.ToString(), Elapsed, Window.Steps, Window.MinLag, Window.MaxLag, MeanHeight, HeightDeviation, MeanForce.X, MeanForce.Y, MeanForce.Z, ForceZDeviation);
	}
	Window = FBodyState::FLogWindow();
}

// Turns each body's result into this step's velocity change (target, contacts, friction, fins, damping) and writes it to the body
void FBuoyancyFluidForceSimCallback::ApplyFluidForces(const Chaos::FPBDRigidsSolver& RigidsSolver, Chaos::FPBDRigidsEvolution& Evolution, Chaos::FReal DeltaSeconds, Chaos::FReal SimTime)
{
	using namespace Chaos;

	const FPerParticleGravity& Gravity = Evolution.GetGravityForces();
	const uint64 GameFrame = Queue->GetGameFrame();
	const double GameTimeSeconds = Queue->GetGameTimeSeconds();

	// The solve is told the gravity each body gets here: the game thread cannot read a group's acceleration
	FVector GroupGravityAccelerations[FPerParticleGravity::MaxGravityGroups];
	for (int32 GroupIndex = 0; GroupIndex < int32(FPerParticleGravity::MaxGravityGroups); ++GroupIndex)
	{
		GroupGravityAccelerations[GroupIndex] = FVector(Gravity.GetAcceleration(GroupIndex));
	}
	Queue->SetGravityAccelerations(GroupGravityAccelerations);

	// Every body with a state: the console variable is checked per body, then this step's apply runs on it
	for (TPair<FSingleParticlePhysicsProxy*, FBodyState>& StatePair : BodyStates)
	{
		FBodyState& State = StatePair.Value;
		if (!BuoyancyFluidForcesCVars::bEnabled)
		{
			// Off: a held result is let go for good, so that turning the console variable back on starts from the next
			// result and does not take up one from before
			State.Duration = 0;
		}
		if (State.Duration <= 0 || SimTime - State.ResultTime > State.Apply.ResultMaxAgeDurations * State.Duration)
		{
			if (State.bFluidPushed)
			{
				State.bFluidPushed = false;
				BuoyancyFluidForcesLocal::WakeBodyFluidLetGo(Evolution, BuoyancyFluidForcesLocal::GetDynamicParticle(RigidsSolver, StatePair.Key, State.UniqueIdx, State.SyncTimestamp));
			}
			continue;
		}

		FPBDRigidParticleHandle* Rigid = BuoyancyFluidForcesLocal::GetDynamicParticle(RigidsSolver, StatePair.Key, State.UniqueIdx, State.SyncTimestamp);
		if (Rigid == nullptr)
		{
			continue;
		}
		if (!State.bHasDeltaVelocity)
		{
			// a result the solve did not cover (more bodies than records): nothing to apply, and no target to measure
			// the next gains against
			if (State.bFluidPushed)
			{
				State.bFluidPushed = false;
				BuoyancyFluidForcesLocal::WakeBodyFluidLetGo(Evolution, Rigid);
			}
			ResetTarget(State);
			continue;
		}
		if (State.bHasTarget && State.LastApplyStep + 1 != StepCount)
		{
			// the apply missed steps (the result expired, the body left the fluid's box or was not dynamic): the last
			// target is not the velocity the body left the last step with, and the difference is not a gain
			ResetTarget(State);
		}
		State.LastApplyStep = StepCount;

		// The limits are given for a step of 1 / LimitStepRate s and scaled to this one: a velocity limit per step is
		// twice the acceleration at twice the frame rate
		const FReal LimitScale = DeltaSeconds * BuoyancyFluidForcesLocal::LimitStepRate;
		const FReal MaxDeltaV = LimitScale * (BuoyancyFluidForcesCVars::MaxDeltaV >= 0.f ? FReal(BuoyancyFluidForcesCVars::MaxDeltaV) : State.Apply.MaxDeltaVelocity);
		const FReal MaxDeltaW = LimitScale * (BuoyancyFluidForcesCVars::MaxDeltaW >= 0.f ? FReal(BuoyancyFluidForcesCVars::MaxDeltaW) : State.Apply.MaxDeltaAngularVelocity);

		const FConstGenericParticleHandle RigidGeneric(Rigid);
		const FRotation3 RotationCoM = RigidGeneric->RCom();
		const FReal Mass = Rigid->M();
		const FReal InvMass = Rigid->InvM();
		const FVec3 Inertia = FVec3(Rigid->I()).ComponentMax(FVec3(UE_SMALL_NUMBER));

		const int32 GravityGroupIndex = Rigid->GravityGroupIndex();
		const FVec3 GravityAccel = Rigid->GravityEnabled() && GravityGroupIndex != INDEX_NONE ? FVec3(Gravity.GetAcceleration(GravityGroupIndex)) : FVec3(0);

		// The solve ended with the body's velocity for this step, gravity included. It is a target: the body is taken
		// there from its current velocity, whatever the physics did to it since the fluid frame. Applying the solve's
		// increment as it is would let the readback latency feed back through the start velocity, as an oscillation of
		// twice the lag. The target is followed whether or not the solve's last pass converged: the solve bounds its
		// update against the trial its fluid saw, so a pressure spike moves the body by that bound and no further, and
		// the fluid's force is integrated nowhere else. A body no face pushed on is left to Chaos, spin included.
		//
		// What the body gained since the reference the last step left, beyond gravity: contacts, thrust, other forces,
		// and what this apply added beside the target. A target that ignored it would set the body back every step, so
		// no control and no contact could move a coupled body. Every gain goes to the solve's trial start through the
		// cumulative sums, and the target carries what the solve of the result being applied had not been told yet: the
		// sum now less its value when the game thread read it for that solve, which comes back with the result.
		// The first apply after a reset has no reference: what the body gained between that result's fluid frame and
		// this step (an impact in those frames) is not known and is lost to the target.
		if (State.bHasTarget)
		{
			const FVec3 Gained = Rigid->GetV() - State.TargetVelocity;
			const FVec3 GainedAngular = Rigid->GetW() - State.TargetAngularVelocity;
			State.CumulativeExternalVelocity += Gained;
			State.CumulativeExternalAngularVelocity += GainedAngular;
			// A contact's own doing is not carried in the target, its support is in the solve below; what the body
			// gained along the contact is. Known limit: a gain along a held contact's normal is dropped whichever way
			// it points, so an impulse straight off the contact is lost with it.
			FVec3 CarriedGain = Gained;
			for (const FVec3& ContactNormal : State.ContactNormals)
			{
				CarriedGain -= FVec3::DotProduct(CarriedGain, ContactNormal) * ContactNormal;
			}
			State.CumulativeCarriedVelocity += CarriedGain;
		}
		const bool bHasBaseline = State.bHasExternalBaseline && State.ExternalBaselineGeneration == State.ExternalGeneration;
		const FVec3 ExternalVelocity = State.CumulativeCarriedVelocity - (bHasBaseline ? State.ExternalVelocityBaseline : State.GenerationCarriedVelocity);
		const FVec3 ExternalAngularVelocity = State.CumulativeExternalAngularVelocity - (bHasBaseline ? State.ExternalAngularVelocityBaseline : State.GenerationAngularVelocity);

		// How the solve's last pass ended, for the log: 1 with its residual at or under ConvergedResidual, 0 at a gravity step
		const FReal GravityStep = FMath::Max(GravityAccel.Size() * State.Duration, BuoyancyFluidForcesLocal::MinGravityStep);
		const FReal Residual = State.ImplicitResidual.Size();
		const FReal ImplicitConverged = FMath::Clamp(1.0 - (Residual - BuoyancyFluidForcesLocal::ConvergedResidual) / (GravityStep - BuoyancyFluidForcesLocal::ConvergedResidual), 0.0, 1.0);

		// The body goes to the target over the fluid time the result covers: a shorter physics step takes its share of
		// the time the result has left, so the steps of one result end on the target, and a longer one (a fixed physics
		// tick under a faster fluid) goes to the target and no further.
		const FReal TargetTime = FMath::Max(State.Duration - (SimTime - State.ResultTime), DeltaSeconds);

		const FVec3 ImplicitAccel = (State.DeltaVelocity + ExternalVelocity + (State.FluidFrameVelocity - Rigid->GetV())) / TargetTime;
		const FVec3 ImplicitAngularAccel = (State.DeltaAngularVelocity + ExternalAngularVelocity + (State.FluidFrameAngularVelocity - Rigid->GetW())) / TargetTime;
		const bool bFluidPushes = State.ImplicitFaceCount > 0;

		// Known limit: a result is taken whether or not its solve settled. Under a hull that lies within a cell of a floor
		// a solve can end several weights off, down in one result and up in the next, and the pair can throw a heavy body
		// off the floor. Leaving such results out for a body a contact holds stops that, but holds a buoyant body down:
		// on the floor its solves do not settle either.
		const FVec3 TotalAccel = bFluidPushes ? ImplicitAccel : GravityAccel;

		// Gravity is in the target already and comes out again below, where Chaos adds its own. A body out of the water
		// keeps its spin as it keeps its fall.
		const FVec3 WorldTorque = bFluidPushes ? FVec3(Utilities::ComputeWorldSpaceInertia(RotationCoM, Inertia) * ImplicitAngularAccel) : FVec3(0);

		// Not ConditionedInvI: conditioning only stiffens contact solves
		const FMatrix33 WorldInvI = Utilities::ComputeWorldSpaceInertia(RotationCoM, RigidGeneric->InvI());

		// The step toward the target, over this physics step: Chaos integrates gravity over the same DeltaSeconds. The
		// forces added to the body are not taken out as gravity is: the solve was told of them and Chaos integrates them
		// again, so the body runs one step of them ahead of the target (a constant lead, counted in the reference below).
		FVec3 DeltaV = (TotalAccel - GravityAccel) * DeltaSeconds;
		FVec3 DeltaW = (WorldInvI * WorldTorque) * DeltaSeconds;

		if (MaxDeltaV > 0)
		{
			DeltaV = DeltaV.GetClampedToMaxSize(MaxDeltaV);
		}
		if (MaxDeltaW > 0)
		{
			DeltaW = DeltaW.GetClampedToMaxSize(MaxDeltaW);
		}

		// The forces that act on the body beside the solve: the skin friction the fluid read back, and the fins below.
		// The target knows nothing of them, so the velocity they add is kept out of the reference the next step measures
		// its gains against: the next step finds it as gained from outside, like a thrust, and it stays in the target.
		// Left inside the reference, the next target removes it and a steady force only ever holds a velocity offset.
		//
		// They come from a wet state two or three steps old, which a body leaving the water is clear of by now. The
		// result's water surface height, carried to this step with the rate the surface rises with, is a world height: a
		// body whose lowest point is above it has left the water, and the friction, the fins and the damping do nothing.
		// That height is no finer than the fluid's cells, so a body with a draft under a cell would read as out of the
		// water at rest: the body must also have risen against the surface since the fluid frame, by a quarter of its
		// height. The result's age is the game time since the frame the fluid saw the body in, bounded.
		const FVec3 CenterOfMass = RigidGeneric->XCom();
		const bool bHasWaterlineNow = State.bHasWaterline && State.bHasFluidFramePose;
		FReal WaterlineNow = 0;
		bool bHullInWater = true;
		if (bHasWaterlineNow)
		{
			const FReal ResultAge = FMath::Clamp(FReal(GameTimeSeconds - State.GameTimeSeconds), FReal(0), BuoyancyFluidForcesLocal::MaxWaterlineAgeDurations * State.Duration);
			WaterlineNow = State.FluidFrameCenterOfMass.Z + State.WaterlineHeight + State.WaterlineVelocity * ResultAge;
			if (Rigid->HasBounds())
			{
				// the lowest corner of the body's bounding box as it stands now
				const FAABB3& LocalBounds = Rigid->LocalBounds();
				const FRotation3 ParticleRotation = Rigid->GetR();
				const FVec3 BoundsCenter = Rigid->GetX() + ParticleRotation.RotateVector(LocalBounds.Center());
				const FVec3 BoundsExtent = LocalBounds.Extents() * 0.5;
				const FReal Reach = FMath::Abs(ParticleRotation.GetAxisX().Z) * BoundsExtent.X + FMath::Abs(ParticleRotation.GetAxisY().Z) * BoundsExtent.Y + FMath::Abs(ParticleRotation.GetAxisZ().Z) * BoundsExtent.Z;
				const FReal Rise = CenterOfMass.Z - State.FluidFrameCenterOfMass.Z - State.WaterlineVelocity * ResultAge;
				bHullInWater = BoundsCenter.Z - Reach <= WaterlineNow || Rise <= 0.5 * Reach;
			}
		}

		FVec3 BodySideDeltaV = bHullInWater ? FVec3(State.FrictionForce * (InvMass * DeltaSeconds)) : FVec3(0);
		FVec3 BodySideDeltaW = bHullInWater ? FVec3((WorldInvI * State.FrictionTorque) * DeltaSeconds) : FVec3(0);

		// Fins (UBuoyancyFinComponent): sub-grid foils, one closed-form force each, from the body's velocity at the fin
		// against the far field the fluid measured (the wetted cells' velocity when the band held no fluid). Thin foil to
		// the stall, then a flat plate (normal force C sin a: lift C sin a cos a, drag C sin^2 a, so water from behind
		// pushes forward; C is 2 for an endless plate and about 1.2 for a fin's outline). Lift is perpendicular to the
		// water in the plane of the fin's normal, drag along the water. Both scale with the body's wet fraction and with
		// how far the fin's force point is under the surface around the body, since a capsized board's fin is in the air.
		// The lift impulse is capped at what takes the fin's slip to its zero-lift slip this step (the implicit answer
		// for a force linear in the slip), so a stiff fin at speed cannot overshoot; each fin sees the velocity the fins
		// before it left, so several fins on that cap do not each take the whole slip.
		FVec3 FinForceLog(0);
		FReal FinSlipLog = 0;
		if (!State.Fins.IsEmpty() && State.Apply.FinLiftScale > 0 && State.SubmergedFraction > 0.f && bHullInWater)
		{
			const FRotation3 BodyRotation = Rigid->GetR();
			// DeltaV leaves gravity for Chaos to add, so it goes in here: without it a floating body seems to rise at
			// g dt, which a canted fin, or any fin on a heeled board, reads as an angle of attack.
			FVec3 Velocity = Rigid->GetV() + DeltaV + BodySideDeltaV + GravityAccel * DeltaSeconds;
			FVec3 AngularVelocity = Rigid->GetW() + DeltaW + BodySideDeltaW;
			const FVec3 WaterVelocity = State.FarFieldCells > 0 ? State.FarFieldVelocity : State.FluidVelocity;
			const FReal Wetness = FMath::Clamp(FReal(State.SubmergedFraction) / 0.1, 0.0, 1.0);
			// g / cm^3 to kg / cm^3, so the force comes out in kg cm / s^2
			const FReal DynamicPressureScale = 0.5 * BuoyancyFluidForces::FluidDensity * 1.0e-3 * Wetness * State.Apply.FinLiftScale;
			const FReal Handoff = FMath::DegreesToRadians(8.0);
			for (const FBuoyancyFinSpec& Fin : State.Fins)
			{
				const FVec3 Arm = BodyRotation.RotateVector(FVec3(Fin.Position));
				// fully in the water with the force point half the fin's size under the surface, out half a size above it
				const FReal FinWetness = bHasWaterlineNow ? FMath::Clamp(0.5 + (WaterlineNow - (CenterOfMass.Z + Arm.Z)) / FMath::Max(FMath::Sqrt(Fin.Area), 1.0), 0.0, 1.0) : 1.0;
				if (FinWetness <= 0)
				{
					continue;
				}
				const FVec3 Chord = BodyRotation.RotateVector(FVec3(Fin.Chord));
				const FVec3 Normal = BodyRotation.RotateVector(FVec3(Fin.Normal));
				// the fin through the water; the part running along the span does nothing
				const FVec3 Relative = Velocity + AngularVelocity.Cross(Arm) - WaterVelocity;
				const FReal Along = Relative.Dot(Chord);
				const FReal Across = Relative.Dot(Normal);
				const FReal PlaneSpeedSquared = Along * Along + Across * Across;
				if (PlaneSpeedSquared < 1.0)
				{
					continue;
				}
				const FVec3 Flow = (Chord * Along + Normal * Across) / FMath::Sqrt(PlaneSpeedSquared);
				// angle of attack, positive with the chord turned toward the normal's side of the travel
				const FReal Alpha = FMath::Atan2(-Across, Along);
				const FReal AlphaFoil = Alpha - Fin.ZeroLiftAngle;
				const FReal StallLift = Fin.LiftSlope * Fin.StallAngle;
				const FReal FoilLift = FMath::Clamp(Fin.LiftSlope * AlphaFoil, -StallLift, StallLift);
				// sin a |cos a|, with the sign of cos a dropped: the lift direction below turns over where the water comes
				// from behind (past 90 degrees), and sin a cos a alone would turn the plate's push round with it
				const FReal PlateLift = Fin.PlateNormalForce * FMath::Sin(Alpha) * FMath::Abs(FMath::Cos(Alpha));
				const FReal PlateDrag = Fin.PlateNormalForce * FMath::Square(FMath::Sin(Alpha));
				const FReal Over = (FMath::Abs(AlphaFoil) - Fin.StallAngle) / Handoff;
				const FReal PlateWeight = Over <= 0 ? 0.0 : Over >= 1 ? 1.0 : Over * Over * (3.0 - 2.0 * Over);
				const FReal LiftCoefficient = (1.0 - PlateWeight) * FoilLift + PlateWeight * PlateLift;
				const FReal DragCoefficient = (1.0 - PlateWeight) * (Fin.ProfileDrag + Fin.InducedDragFactor * FoilLift * FoilLift) + PlateWeight * (Fin.ProfileDrag + PlateDrag);
				const FReal DynamicForce = DynamicPressureScale * FinWetness * PlaneSpeedSquared * Fin.Area;
				// lift perpendicular to the water, toward the normal's side for a positive coefficient
				const FVec3 LiftDirection = (Normal - Flow * Normal.Dot(Flow)).GetSafeNormal();
				// what a unit impulse at the fin does to the fin point's velocity along a direction
				auto InverseMassAt = [InvMass, &WorldInvI, &Arm](const FVec3& Direction) -> FReal
				{
					return InvMass + Direction.Dot((WorldInvI * Arm.Cross(Direction)).Cross(Arm));
				};
				const FReal LiftInverseMass = InverseMassAt(LiftDirection);
				// the slip the lift works against: a foil's lift is zero at its zero-lift angle, not at zero slip, so a
				// flat-faced fin running straight still lifts; the plate's is zero at zero slip
				const FReal LiftSlip = Across + (1.0 - PlateWeight) * Along * FMath::Tan(Fin.ZeroLiftAngle);
				const FReal MaxLiftImpulse = LiftInverseMass > UE_SMALL_NUMBER ? FMath::Abs(LiftSlip) / LiftInverseMass : 0.0;
				const FReal LiftImpulse = FMath::Min(FMath::Abs(DynamicForce * LiftCoefficient) * DeltaSeconds, MaxLiftImpulse);
				const FReal DragInverseMass = InverseMassAt(Flow);
				const FReal MaxDragImpulse = DragInverseMass > UE_SMALL_NUMBER ? FMath::Sqrt(PlaneSpeedSquared) / DragInverseMass : 0.0;
				const FReal DragImpulse = FMath::Min(DynamicForce * DragCoefficient * DeltaSeconds, MaxDragImpulse);
				const FVec3 Impulse = LiftDirection * (FMath::Sign(LiftCoefficient) * LiftImpulse) - Flow * DragImpulse;
				const FVec3 FinDeltaV = Impulse * InvMass;
				const FVec3 FinDeltaW = WorldInvI * Arm.Cross(Impulse);
				BodySideDeltaV += FinDeltaV;
				BodySideDeltaW += FinDeltaW;
				Velocity += FinDeltaV;
				AngularVelocity += FinDeltaW;
				FinForceLog += Impulse / DeltaSeconds;
				FinSlipLog = FMath::RadiansToDegrees(Alpha);
			}
		}

		// Stabilization damping, the ether drag of BuoyancyAlgorithms::ComputeBuoyantForce relative to the fluid a few
		// cells away from the body (the wetted cells move with it), taken at the center of mass. From the velocity the
		// body has now, so that it damps the body's motion and not this step's target, and kept out of the next step's
		// reference like the friction and the fins: the target would otherwise put it back. A sleeping body is not damped
		// and so not woken by it.
		if (bHullInWater && !Rigid->IsSleeping())
		{
			if (State.LinearDampingRate > 0)
			{
				const FVec3 DragVelocity = State.FarFieldCells > 0 ? State.FarFieldVelocity : State.FluidVelocity;
				const FReal DragFactor = FMath::Max<FReal>(0, 1 - State.LinearDampingRate * DeltaSeconds);
				BodySideDeltaV += (DragFactor - 1) * (Rigid->GetV() - DragVelocity);
			}
			if (State.AngularDampingRate > 0)
			{
				const FReal DragFactor = FMath::Max<FReal>(0, 1 - State.AngularDampingRate * DeltaSeconds);
				BodySideDeltaW += (DragFactor - 1) * Rigid->GetW();
			}
		}

		// The contact pass below sees the whole velocity the body would be set to, the damping's pull toward the water's
		// velocity included. The limits above bound the target's step alone: a fin bounds itself by its slip, and the
		// friction and the damping are not bounded.
		DeltaV += BodySideDeltaV;
		DeltaW += BodySideDeltaW;

		// Forces added to the body (thrust) reach the solve through a short filter
		{
			const FReal Alpha = FMath::Clamp<FReal>(DeltaSeconds / BuoyancyFluidForcesLocal::ExternalForceFilterTime, 0, 1);
			State.ExternalForceAcceleration = State.ExternalForceAcceleration + Alpha * (FVec3(Rigid->Acceleration()) - State.ExternalForceAcceleration);
		}

		// Contacts with something that cannot give way (static or kinematic), from Chaos's own collision list, with the
		// separations measured again at the poses the bodies have now. A contact with a body Chaos can move is left to
		// Chaos: what it does comes back as a gain, like any impact. Probes and disabled contacts hold nothing.
		// Known limit: the pass works on the velocity of the center of mass. Where the body's spin, or the spin this
		// step adds, moves a contact point into the other body, Chaos's own contact solve is what stops it.
		//
		// The apply does not push the body into a contact: what it adds may close the gap that is left after gravity and
		// no more. The speed the body already came with stays, so Chaos sees the impact and its restitution.
		//
		// The solve is told what holds the body. A contact holds it when the body's velocity and loads (gravity, added
		// forces, the applied result's fluid force) would close the gap this step; it then carries the loads' component
		// into it, once per normal. That reaction goes to the solve as an acceleration, so a grounded body solves to rest
		// and a body a wave holds against a wall does not solve into the wall. A held body also starts each fluid step
		// from the velocity it was captured with (the game thread, on bInContact), which Chaos has made respect the
		// contact: an error in the reaction then lasts one step instead of adding up.
		//
		// While its loads press a body into a contact the apply does not take it off the contact either: the target's
		// motion away is then the difference between two results' forces, noise the contact lets through upward and
		// stops downward, and a grounded body would climb on it. A body the fluid lifts with more than its loads leaves.
		{
			const FVec3 Load = GravityAccel + State.ExternalForceAcceleration + (bFluidPushes ? FVec3(State.ImplicitForce * InvMass) : FVec3(0));
			const FVec3 BodyVelocity = Rigid->GetV();
			FVec3 ContactSupport(0);
			State.ContactNormals.Reset();
			FVec3 NewVelocity = BodyVelocity + DeltaV;
			Rigid->ParticleCollisions().VisitConstCollisions([&State, &NewVelocity, &ContactSupport, &GravityAccel, &Load, &BodyVelocity, DeltaSeconds, Rigid](const FPBDCollisionConstraint& Constraint) -> ECollisionVisitorResult
			{
				if (Constraint.GetDisabled() || Constraint.GetIsProbe())
				{
					return ECollisionVisitorResult::Continue;
				}
				const bool bFirst = Constraint.GetParticle0() == Rigid;
				const FGeometryParticleHandle* OtherParticle = bFirst ? Constraint.GetParticle1() : Constraint.GetParticle0();
				if (OtherParticle == nullptr || (!bFirst && Constraint.GetParticle1() != Rigid))
				{
					return ECollisionVisitorResult::Continue;
				}
				const FConstGenericParticleHandle Other(OtherParticle);
				if (Other->IsDynamic())
				{
					return ECollisionVisitorResult::Continue;
				}

				// The manifold is the last step's, taken before that step's solve: the separations are measured again at
				// the poses the bodies have now. Points exist for shapes within the cull distance that do not touch.
				const FRigidTransform3 ShapeTransform0 = Constraint.GetShapeRelativeTransform0() * FParticleUtilitiesXR::GetActorWorldTransform(FConstGenericParticleHandle(Constraint.GetParticle0()));
				const FRigidTransform3 ShapeTransform1 = Constraint.GetShapeRelativeTransform1() * FParticleUtilitiesXR::GetActorWorldTransform(FConstGenericParticleHandle(Constraint.GetParticle1()));
				for (int32 PointIndex = 0; PointIndex < Constraint.NumManifoldPoints(); ++PointIndex)
				{
					if (!Constraint.IsManifoldPointActive(PointIndex))
					{
						continue;
					}
					const FManifoldPoint& ManifoldPoint = Constraint.GetManifoldPoint(PointIndex);
					const FVec3 Contact0 = ShapeTransform0.TransformPositionNoScale(FVec3(ManifoldPoint.ContactPoint.ShapeContactPoints[0]));
					const FVec3 Contact1 = ShapeTransform1.TransformPositionNoScale(FVec3(ManifoldPoint.ContactPoint.ShapeContactPoints[1]));
					// the manifold's normal points away from the second particle; make it point away from the other body
					const FVec3 ManifoldNormal = ShapeTransform1.TransformVectorNoScale(FVec3(ManifoldPoint.ContactPoint.ShapeContactNormal));
					const FReal Separation = FVec3::DotProduct(Contact0 - Contact1, ManifoldNormal);
					const FVec3 Normal = bFirst ? ManifoldNormal : -ManifoldNormal;
					const FVec3 OtherVelocity = Other->GetV() + FVec3::CrossProduct(Other->GetW(), 0.5 * (Contact0 + Contact1) - Other->XCom());
					const FReal ClosingSpeed = -FMath::Max<FReal>(Separation, 0) / DeltaSeconds;

					// What the body would do once Chaos adds gravity to the velocity set here. It is taken back to the
					// gap's closing speed, but not past the speed the body came with: that approach is Chaos's to
					// resolve, restitution included
					const FReal Into = FVec3::DotProduct(NewVelocity + GravityAccel * DeltaSeconds - OtherVelocity, Normal);
					const FReal MostInto = FMath::Min(ClosingSpeed, FVec3::DotProduct(BodyVelocity - OtherVelocity, Normal));
					if (Into < MostInto)
					{
						NewVelocity -= (Into - MostInto) * Normal;
					}

					const FReal Pressing = FVec3::DotProduct(BodyVelocity + (Load + ContactSupport) * DeltaSeconds - OtherVelocity, Normal);
					if (Pressing < ClosingSpeed)
					{
						const FReal LoadInto = FVec3::DotProduct(Load + ContactSupport, Normal);
						if (LoadInto < 0)
						{
							ContactSupport -= LoadInto * Normal;
						}
						if (FVec3::DotProduct(Load, Normal) < 0)
						{
							const FReal Away = FVec3::DotProduct(NewVelocity + GravityAccel * DeltaSeconds - OtherVelocity, Normal);
							if (Away > 0)
							{
								NewVelocity -= Away * Normal;
							}
						}
						const bool bKnownNormal = State.ContactNormals.ContainsByPredicate([&Normal](const FVec3& Known) { return FVec3::DotProduct(Known, Normal) > 0.99; });
						if (!bKnownNormal && State.ContactNormals.Num() < FBodyState::MaxContactNormals)
						{
							State.ContactNormals.Add(Normal);
						}
					}
				}
				return ECollisionVisitorResult::Continue;
			});
			State.bInContact = !State.ContactNormals.IsEmpty();

			// What the contacts took out of the step is taken out of the friction's, the fins' and the damping's share
			// of it first, as far as that share pointed the same way: the reference below subtracts what they added to
			// the body, and what a contact stopped they did not add.
			const FVec3 RemovedByContacts = BodyVelocity + DeltaV - NewVelocity;
			const FReal RemovedSize = RemovedByContacts.Size();
			if (RemovedSize > UE_SMALL_NUMBER)
			{
				const FVec3 RemovedDirection = RemovedByContacts / RemovedSize;
				BodySideDeltaV -= FMath::Clamp<FReal>(FVec3::DotProduct(BodySideDeltaV, RemovedDirection), 0, RemovedSize) * RemovedDirection;
			}
			DeltaV = NewVelocity - BodyVelocity;

			const FReal MaxAcceleration = BuoyancyFluidForcesLocal::MaxExternalAccelerationGravities * FMath::Max<FReal>(GravityAccel.Size(), 980);
			State.ContactSupport = ContactSupport.GetClampedToMaxSize(MaxAcceleration);
			State.ExternalAcceleration = (State.ContactSupport + State.ExternalForceAcceleration).GetClampedToMaxSize(MaxAcceleration);
			FBuoyancyFluidForceQueue::FBodyFeedback Feedback;
			Feedback.SyncTimestamp = State.SyncTimestamp;
			Feedback.ExternalAcceleration = FVector(State.ExternalAcceleration);
			Feedback.CumulativeExternalVelocity = FVector(State.CumulativeExternalVelocity);
			Feedback.CumulativeExternalAngularVelocity = FVector(State.CumulativeExternalAngularVelocity);
			Feedback.CumulativeCarriedVelocity = FVector(State.CumulativeCarriedVelocity);
			Feedback.bInContact = State.bInContact;
			Feedback.ExternalGeneration = State.ExternalGeneration;
			Feedback.AppliedFluidFrame = State.FrameNumber;
			Feedback.Seconds = FPlatformTime::Seconds();
			Queue->SetBodyFeedback(StatePair.Key, Feedback);
		}

		// A sleeping body is left asleep by a result that changes nothing, except by the first one in which the fluid no
		// longer pushes (see WakeBodyFluidLetGo).
		const bool bFluidLetGo = State.bFluidPushed && !bFluidPushes;
		State.bFluidPushed = bFluidPushes;
		if (Rigid->IsSleeping())
		{
			if (!bFluidLetGo && DeltaV.IsNearlyZero() && DeltaW.IsNearlyZero())
			{
				continue;
			}
			Evolution.SetParticleObjectState(Rigid, EObjectStateType::Dynamic);
		}

		Rigid->SetV(Rigid->GetV() + DeltaV);
		Rigid->SetW(Rigid->GetW() + DeltaW);

		// What the body ends this step with once Chaos adds gravity and the forces the solve knows, less what the
		// friction, the fins and the damping added; the next step measures what it gained beyond that. The forces the
		// solve knows are what it is told less the contacts' support: what it is told is bounded, so a thrust beyond the
		// bound is a gain here and kept in full, and the support is no force Chaos integrates.
		State.TargetVelocity = Rigid->GetV() - BodySideDeltaV + (GravityAccel + State.ExternalAcceleration - State.ContactSupport) * DeltaSeconds;
		State.TargetAngularVelocity = Rigid->GetW() - BodySideDeltaW;
		State.bHasTarget = true;

		if (State.bLogOnApply)
		{
			State.bLogOnApply = false;
			UE_LOGF(LogBuoyancyFluidForces, Verbose, "Fluid force frame %llu fluid frame %llu %ls: dt %.4f CoM (%.1f, %.1f, %.1f) Force (%.1f, %.1f, %.1f) Torque (%.1f, %.1f, %.1f) Submerged %.2f HeaveK %.0f TiltK (%.0f, %.0f, %.0f) FluidVel (%.1f, %.1f, %.1f) FarVel (%.1f, %.1f, %.1f) FarCells %d Friction (%.1f, %.1f, %.1f) FrictionTorque (%.1f, %.1f, %.1f) Implicit %d dV (%.2f, %.2f, %.2f) dW (%.3f, %.3f, %.3f) ImplicitForce (%.1f, %.1f, %.1f) ImplicitTorque (%.1f, %.1f, %.1f) Residual (%.2f, %.2f, %.2f) Step (%.3f, %.3f, %.3f) Faces %d Converged %.2f ExtAccel (%.0f, %.0f, %.0f) Contact %d PhysDt %.4f Fin (%.1f, %.1f, %.1f) Slip %.1f",
				GameFrame, State.FrameNumber, *State.DebugName.ToString(), State.Duration, CenterOfMass.X, CenterOfMass.Y, CenterOfMass.Z, State.Force.X, State.Force.Y, State.Force.Z, State.Torque.X, State.Torque.Y, State.Torque.Z,
				State.SubmergedFraction, State.HeaveStiffness, State.TiltStiffness.X, State.TiltStiffness.Y, State.TiltStiffness.Z,
				State.FluidVelocity.X, State.FluidVelocity.Y, State.FluidVelocity.Z, State.FarFieldVelocity.X, State.FarFieldVelocity.Y, State.FarFieldVelocity.Z, State.FarFieldCells,
				State.FrictionForce.X, State.FrictionForce.Y, State.FrictionForce.Z, State.FrictionTorque.X, State.FrictionTorque.Y, State.FrictionTorque.Z,
				State.bHasDeltaVelocity ? 1 : 0, State.DeltaVelocity.X, State.DeltaVelocity.Y, State.DeltaVelocity.Z, State.DeltaAngularVelocity.X, State.DeltaAngularVelocity.Y, State.DeltaAngularVelocity.Z,
				State.ImplicitForce.X, State.ImplicitForce.Y, State.ImplicitForce.Z, State.ImplicitTorque.X, State.ImplicitTorque.Y, State.ImplicitTorque.Z,
				State.ImplicitResidual.X, State.ImplicitResidual.Y, State.ImplicitResidual.Z, State.ImplicitStep.X, State.ImplicitStep.Y, State.ImplicitStep.Z, State.ImplicitFaceCount, ImplicitConverged, State.ExternalAcceleration.X, State.ExternalAcceleration.Y, State.ExternalAcceleration.Z, State.bInContact ? 1 : 0, DeltaSeconds, FinForceLog.X, FinForceLog.Y, FinForceLog.Z, FinSlipLog);
			LogForceWindow(State, GameFrame, CenterOfMass, Mass, GravityAccel.Size(), ImplicitConverged, SimTime);
		}

#if CHAOS_DEBUG_DRAW
		if (BuoyancyFluidForcesCVars::bDebugDraw || State.Apply.bDebugDraw)
		{
			const FReal Scale = BuoyancyFluidForcesCVars::DebugDrawScale > 0.f ? FReal(BuoyancyFluidForcesCVars::DebugDrawScale) : FReal(State.Apply.DebugDrawScale);
			FDebugDrawQueue::GetInstance().DrawDebugDirectionalArrow(CenterOfMass, CenterOfMass + State.Force * Scale, 10.f, FColor::Cyan, false, -1.f, SDPG_Foreground, 2.f);
			FDebugDrawQueue::GetInstance().DrawDebugDirectionalArrow(CenterOfMass, CenterOfMass + State.Torque * (Scale * 0.01), 10.f, FColor::Magenta, false, -1.f, SDPG_Foreground, 2.f);
		}
#endif
	}
}
