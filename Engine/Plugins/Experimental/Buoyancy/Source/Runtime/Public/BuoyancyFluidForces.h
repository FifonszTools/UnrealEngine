// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "BuoyancyFluidForceSettings.h"
#include "Chaos/Core.h"
#include "Chaos/GeometryParticlesfwd.h"
#include "Chaos/PBDRigidsEvolutionFwd.h"
#include "Chaos/SimCallbackInput.h"
#include "Chaos/SimCallbackObject.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Containers/Map.h"
#include "Containers/Queue.h"
#include "HAL/CriticalSection.h"
#include "Misc/ScopeLock.h"
#include "Math/Quat.h"
#include "Math/Vector.h"
#include "PhysicsProxy/SingleParticlePhysicsProxyFwd.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#include <atomic>

struct FProxyTimestampBase;

//
// Fluid body forces
//
// Forces computed by an external fluid simulation (e.g. a GPU FLIP sim that reads its results back) and applied to
// Chaos rigid bodies. Producers hand results straight to the physics thread through FBuoyancyFluidForceQueue (see
// UBuoyancySubsystem::GetOrCreateFluidForceQueue), from any thread, so a result reaches the first physics step after it exists.
//

/**
 * One fin of a body as the force code sees it (UBuoyancyFinComponent): its force point and axes in the body's frame
 * about the center of mass, cm, and its coefficients. Toe and cant are already in the axes.
 */
struct FBuoyancyFinSpec
{
	FVector Position = FVector::ZeroVector;
	// Unit, body axes: along the chord toward the leading edge, and the lift normal (the fin's starboard side)
	FVector Chord = FVector::ForwardVector;
	FVector Normal = FVector::RightVector;
	// cm^2
	double Area = 0.0;
	// Lift coefficient per radian, the angle of attack (radians) where the foil stalls and where it stops lifting
	double LiftSlope = 0.0;
	double StallAngle = 0.0;
	double ZeroLiftAngle = 0.0;
	// Drag: profile coefficient, and the induced factor multiplying the lift coefficient squared
	double ProfileDrag = 0.0;
	double InducedDragFactor = 0.0;
	// Normal force coefficient of the fin as a flat plate square to the water, past the stall
	double PlateNormalForce = 0.0;
};

// Force and torque on one body from one fluid result. Chaos units: kg, cm, s.
struct FBuoyancyFluidBodyForce
{
	// The body, taken from its FBodyInstance on the game thread when the fluid saw it. The physics thread only uses the
	// proxy while the solver has it registered under this index, with this timestamp.
	Chaos::FSingleParticlePhysicsProxy* Proxy = nullptr;
	Chaos::FUniqueIdx UniqueIdx;
	TWeakPtr<FProxyTimestampBase, ESPMode::ThreadSafe> SyncTimestamp;

	// Scaled volume of the body's collision, cm^3. Added mass is a fraction of the fluid mass it displaces.
	double BodyVolume = 0.0;

	// Mass, kg, and inertia about the principal axes of the body's center of mass frame, kg cm^2, when the fluid saw it
	double BodyMass = 0.0;
	FVector BodyInertia = FVector::ZeroVector;

	// The body's fins, in its center of mass frame when the fluid saw it
	TArray<FBuoyancyFinSpec, TInlineAllocator<4>> Fins;

	// Logging only
	FName DebugName;

	// World space force averaged over the result's duration, kg cm / s^2
	FVector Force = FVector::ZeroVector;

	// World space torque about the body's center of mass averaged over the result's duration, kg cm^2 / s^2
	FVector Torque = FVector::ZeroVector;

	// Skin friction over the wetted surface, same units and averaging, kept apart from the pressure force for logging
	FVector FrictionForce = FVector::ZeroVector;
	FVector FrictionTorque = FVector::ZeroVector;

	// The body's pose when the fluid saw it: world center of mass and body rotation.
	bool bHasFluidFramePose = false;
	FVector FluidFrameCenterOfMass = FVector::ZeroVector;
	FQuat FluidFrameRotation = FQuat::Identity;

	// Hydrostatic stiffness at the fluid frame pose: fed back to the solve for its latency correction, and the scale of
	// the heave and tilt damping knobs. Only meaningful with bHasFluidFramePose.
	// HeaveStiffness: -dFz/dz, kg / s^2.
	// TiltStiffness: -dT/dTheta for rotations about the horizontal world axes through the center of mass, packed as
	// (XX, YY, XY), kg cm^2 / s^2 per radian.
	double HeaveStiffness = 0.0;
	FVector TiltStiffness = FVector::ZeroVector;

	// The waterplane the stiffness came from: area, cm^2, and its second moments about the center of mass in world
	// axes, (sum x^2, sum y^2, sum x y), cm^4. Strip theory turns them into the body's added mass in heave, roll and
	// pitch, which for a flat body is many times the mass it displaces.
	double WaterplaneArea = 0.0;
	FVector WaterplaneMoments = FVector::ZeroVector;

	// Fraction of the body's boundary in contact with the fluid, 0 to 1. Scales added mass and drag.
	float SubmergedFraction = 1.f;

	// Mean height of the fluid's surface around the body, cm above the center of mass at the fluid frame pose, when the
	// fluid found one. A fin above it is out of the water whatever the hull is doing.
	bool bHasWaterline = false;
	double WaterlineHeight = 0.0;

	// The rate the fluid's surface around the body rises with, cm / s, zero when the fluid has not measured one. The
	// result is applied two or three frames after the fluid frame, and this carries the waterline to that step.
	double WaterlineVelocity = 0.0;

	// Mean fluid velocity next to the wetted part of the body, cm / s. Mostly the body's own motion.
	FVector FluidVelocity = FVector::ZeroVector;

	// Mean fluid velocity over the fluid cells a few cells outside the body's bounding box, cm / s, over FarFieldCells
	// cells; the velocity drag is relative to. Zero cells means the band held no fluid.
	int32 FarFieldCells = 0;
	FVector FarFieldVelocity = FVector::ZeroVector;

	// The implicit coupling's result: the change of the body's velocity over the result's duration (world space, cm/s
	// and rad/s, gravity included), solved inside the fluid's pressure solve, and the pressure force and torque that
	// solve accumulated, for logging. The Force and Torque above are the explicit sum over the same cells, kept for the
	// log and the stiffness; nothing is applied without bHasDeltaVelocity.
	bool bHasDeltaVelocity = false;
	FVector DeltaVelocity = FVector::ZeroVector;
	FVector DeltaAngularVelocity = FVector::ZeroVector;
	FVector ImplicitForce = FVector::ZeroVector;
	FVector ImplicitTorque = FVector::ZeroVector;

	// The velocities the solve started from (world, cm/s and rad/s), how its last pass ended (the residual of the
	// update, box axes and inertia axes), the relaxation step it used per axis (mass / step - mass is the added mass
	// the solve saw) and the faces that pushed on the body in that pass.
	FVector FluidFrameVelocity = FVector::ZeroVector;
	FVector FluidFrameAngularVelocity = FVector::ZeroVector;
	FVector ImplicitResidual = FVector::ZeroVector;
	FVector ImplicitAngularResidual = FVector::ZeroVector;
	FVector ImplicitStep = FVector::ZeroVector;
	FVector ImplicitAngularStep = FVector::ZeroVector;
	int32 ImplicitFaceCount = 0;

	// The solve's force on the body left the range of its sums in this result: a pressure spike, which the solve dropped
	// by treating the body as one no face pushed on
	bool bImplicitOutOfRange = false;

	// What this result's solve had been told of the body's gains from outside: the physics thread's sums (see
	// FBuoyancyFluidForceQueue::FBodyFeedback) as the game thread read them for this fluid frame, and the generation
	// they belong to. The apply carries what the body gained beyond them.
	bool bHasExternalBaseline = false;
	FVector ExternalVelocityBaseline = FVector::ZeroVector;
	FVector ExternalAngularVelocityBaseline = FVector::ZeroVector;
	uint32 ExternalBaselineGeneration = 0;
};

namespace BuoyancyFluidForces
{
	/**
	 * The added mass and inertia estimate the implicit solve starts its relaxation from, per body axis (kg, kg cm^2):
	 * prolate-spheroid coefficients on the displaced mass, with heave, roll and pitch replaced by the strip theory
	 * estimate from the measured waterplane when there is one.
	 */
	BUOYANCY_API void ComputeAddedMass(const FBuoyancyFluidBodyForce& BodyForce, FVector& OutAddedMass, FVector& OutAddedInertia);

	/** The fluid's density, g / cm^3: its pressure is kinematic with this density implied, so every force from it is too. */
	inline constexpr double FluidDensity = 1.0;
}

// The forces one fluid computed over one or more of its steps.
struct FBuoyancyFluidForceResult
{
	// Identifies the fluid. Of the results from one source that reach the same physics step the latest is the one
	// applied; a body inside two fluids follows one of them.
	uint64 SourceId = 0;

	// Game frame of the body poses the fluid saw. Orders the results of one source: one from an earlier frame does not
	// replace one from a later frame, whatever order they arrive in.
	uint64 FrameNumber = 0;

	// Game time of that frame, s: the apply counts the age of the result's water surface from it
	double GameTimeSeconds = 0.0;

	// Fluid time the forces are averaged over, s
	float Duration = 0.f;

	FBuoyancyFluidForceSettings Settings;

	TArray<FBuoyancyFluidBodyForce> Bodies;
};

// Hands fluid results to the physics thread, which applies the latest one for each body every step until the next arrives.
class FBuoyancyFluidForceQueue
{
public:
	// Any thread
	void Enqueue(FBuoyancyFluidForceResult&& Result)
	{
		Results.Enqueue(MoveTemp(Result));
	}

	// Physics thread
	bool Dequeue(FBuoyancyFluidForceResult& OutResult)
	{
		return Results.Dequeue(OutResult);
	}

	// Game thread, before each frame's physics starts: the game frame its physics steps belong to, and its game time
	void SetGameFrame(uint64 InGameFrame, double InGameTimeSeconds)
	{
		GameFrame.store(InGameFrame, std::memory_order_relaxed);
		GameTimeSeconds.store(InGameTimeSeconds, std::memory_order_relaxed);
	}

	// Physics thread: the game frame to count a result's age from. GFrameCounter is the game thread's to read.
	uint64 GetGameFrame() const
	{
		return GameFrame.load(std::memory_order_relaxed);
	}

	// Physics thread: the game time to count a result's age from
	double GetGameTimeSeconds() const
	{
		return GameTimeSeconds.load(std::memory_order_relaxed);
	}

	// Physics thread -> game thread, what the next fluid frame's solve is to know of a body. ExternalAcceleration is what
	// accelerates it beside the fluid and gravity: the forces added to it (thrust), filtered over a tenth of a second,
	// and the reaction of the contacts that hold it. The cumulative sums are its unfiltered gains from outside (the
	// generation changes when they restart): with the fluid frame of the result being applied they let the solve start
	// each step from the velocity the body is about to have. The carried sum leaves out what a contact itself did; its
	// value comes back with the fluid frame's result and the apply carries what the body gained beyond it. A body held
	// by a contact (bInContact) starts each step from the velocity it was captured with instead.
	struct FBodyFeedback
	{
		// The body the entry is about: a new body at the address of one that is gone does not read it
		TWeakPtr<FProxyTimestampBase, ESPMode::ThreadSafe> SyncTimestamp;
		FVector ExternalAcceleration = FVector::ZeroVector;
		FVector CumulativeExternalVelocity = FVector::ZeroVector;
		FVector CumulativeExternalAngularVelocity = FVector::ZeroVector;
		FVector CumulativeCarriedVelocity = FVector::ZeroVector;
		bool bInContact = false;
		uint32 ExternalGeneration = 0;
		uint64 AppliedFluidFrame = 0;
		// FPlatformTime::Seconds() when the physics thread wrote the entry. An entry is written in every step a result
		// is applied in and stays as it is once the result has expired, since its sums remain the last word on what the
		// body gained: a reader takes the acceleration, the contact and the applied frame only from a recent entry.
		double Seconds = 0.0;
	};

	// Physics thread
	void SetBodyFeedback(const Chaos::FSingleParticlePhysicsProxy* Proxy, const FBodyFeedback& Feedback)
	{
		FScopeLock Lock(&FeedbackLock);
		BodyFeedback.FindOrAdd(Proxy) = Feedback;
	}

	// Physics thread: a body the physics thread no longer keeps a result for
	void RemoveBodyFeedback(const Chaos::FSingleParticlePhysicsProxy* Proxy)
	{
		FScopeLock Lock(&FeedbackLock);
		BodyFeedback.Remove(Proxy);
	}

	// Game thread: the entry of the body with this proxy and timestamp, however old it is (see FBodyFeedback::Seconds)
	bool GetBodyFeedback(const Chaos::FSingleParticlePhysicsProxy* Proxy, const TWeakPtr<FProxyTimestampBase, ESPMode::ThreadSafe>& SyncTimestamp, FBodyFeedback& OutFeedback) const
	{
		FScopeLock Lock(&FeedbackLock);
		const FBodyFeedback* Feedback = BodyFeedback.Find(Proxy);
		if (Feedback != nullptr && Feedback->SyncTimestamp == SyncTimestamp)
		{
			OutFeedback = *Feedback;
			return true;
		}
		return false;
	}

	// Physics thread, every step: the accelerations of the solver's gravity groups, which only that thread knows
	void SetGravityAccelerations(TConstArrayView<FVector> InGravityAccelerations)
	{
		FScopeLock Lock(&FeedbackLock);
		GravityAccelerations.Reset();
		GravityAccelerations.Append(InGravityAccelerations.GetData(), InGravityAccelerations.Num());
	}

	// Game thread: a gravity group's acceleration as of the last physics step, zero for a body in no group as in the
	// apply. False, with OutAcceleration left as it is, until the first step.
	bool GetGravityAcceleration(int32 GroupIndex, FVector& OutAcceleration) const
	{
		FScopeLock Lock(&FeedbackLock);
		if (GravityAccelerations.IsEmpty())
		{
			return false;
		}
		OutAcceleration = GravityAccelerations.IsValidIndex(GroupIndex) ? GravityAccelerations[GroupIndex] : FVector::ZeroVector;
		return true;
	}

private:
	TQueue<FBuoyancyFluidForceResult, EQueueMode::Mpsc> Results;
	std::atomic<uint64> GameFrame = 0;
	std::atomic<double> GameTimeSeconds = 0.0;
	mutable FCriticalSection FeedbackLock;
	TArray<FVector, TInlineAllocator<8>> GravityAccelerations;
	// Keyed by the proxy's address; an entry names its body by the timestamp
	TMap<const Chaos::FSingleParticlePhysicsProxy*, FBodyFeedback> BodyFeedback;
};

//
// Physics thread side
//

// Applies the latest fluid result to each body every physics step, as a velocity target held until the next result
// replaces it: the velocity the implicit solve ended the body with, plus what the body gained from outside since the
// fluid frame. The fluid's force reaches the body through that target and no other way. Holding it covers frames
// without a readback and keeps the apply in step with Chaos's own gravity integration whatever the two time steps are.
// Skin friction, the fins and the damping knobs act on the current velocity beside it.
// The per-body state is not part of Chaos's rewind history: a resimulation goes on from the latest state.
class FBuoyancyFluidForceSimCallback : public Chaos::TSimCallbackObject<
	Chaos::FSimCallbackNoInput,
	Chaos::FSimCallbackNoOutput,
	Chaos::ESimCallbackOptions::Presimulate>
{
public:
	explicit FBuoyancyFluidForceSimCallback(const TSharedRef<FBuoyancyFluidForceQueue>& InQueue);

private:
	virtual void OnPreSimulate_Internal() override;

	// What the physics thread applies per step from the settings of the fluid a body follows
	struct FApplySettings
	{
		Chaos::FReal MaxDeltaVelocity = 0;
		Chaos::FReal MaxDeltaAngularVelocity = 0;
		Chaos::FReal ResultMaxAgeDurations = 0;
		bool bLogForces = false;
		bool bDebugDraw = false;
		float DebugDrawScale = 0.f;
		// the fluid's scale on every fin
		Chaos::FReal FinLiftScale = 0;
	};

	// One fluid result for one body as the physics thread keeps it. World space, see FBuoyancyFluidBodyForce.
	struct FBodyResultData
	{
		Chaos::FUniqueIdx UniqueIdx;
		TWeakPtr<FProxyTimestampBase, ESPMode::ThreadSafe> SyncTimestamp;
		FName DebugName;
		// The fluid the result came from, and the game frame and game time of the body pose that fluid saw
		uint64 SourceId = 0;
		uint64 FrameNumber = 0;
		double GameTimeSeconds = 0.0;
		FApplySettings Apply;
		// The body's fins in its frame about the center of mass; the apply puts their lift where they are each step
		TArray<FBuoyancyFinSpec, TInlineAllocator<4>> Fins;

		// Fluid time the result covers, s
		Chaos::FReal Duration = 0;

		// The explicit pressure sum, logged and drawn only (kg cm / s^2, kg cm^2 / s^2 about the center of mass), and the
		// skin friction, which the apply adds beside the target
		Chaos::FVec3 Force = Chaos::FVec3(0);
		Chaos::FVec3 Torque = Chaos::FVec3(0);
		Chaos::FVec3 FrictionForce = Chaos::FVec3(0);
		Chaos::FVec3 FrictionTorque = Chaos::FVec3(0);

		// Hydrostatic stiffness at the fluid frame pose, logged only
		Chaos::FReal HeaveStiffness = 0;
		Chaos::FVec3 TiltStiffness = Chaos::FVec3(0);

		// The implicit coupling's velocity change over Duration from the fluid frame velocities, the force and torque
		// its last pass ended with, and how that pass ended
		bool bHasDeltaVelocity = false;
		Chaos::FVec3 DeltaVelocity = Chaos::FVec3(0);
		Chaos::FVec3 DeltaAngularVelocity = Chaos::FVec3(0);
		Chaos::FVec3 ImplicitForce = Chaos::FVec3(0);
		Chaos::FVec3 ImplicitTorque = Chaos::FVec3(0);
		Chaos::FVec3 FluidFrameVelocity = Chaos::FVec3(0);
		Chaos::FVec3 FluidFrameAngularVelocity = Chaos::FVec3(0);
		Chaos::FVec3 ImplicitResidual = Chaos::FVec3(0);
		Chaos::FVec3 ImplicitStep = Chaos::FVec3(0);
		int32 ImplicitFaceCount = 0;
		bool bImplicitOutOfRange = false;

		// The gains from outside this result's solve had been told of, see FBuoyancyFluidBodyForce
		bool bHasExternalBaseline = false;
		Chaos::FVec3 ExternalVelocityBaseline = Chaos::FVec3(0);
		Chaos::FVec3 ExternalAngularVelocityBaseline = Chaos::FVec3(0);
		uint32 ExternalBaselineGeneration = 0;

		// Stabilization damping rates (settings times the submerged fraction, 1/s) and the fluid velocity the linear one
		// pulls the body toward, cm / s: the far-field velocity when the band held fluid, else the wetted-cell velocity
		Chaos::FReal LinearDampingRate = 0;
		Chaos::FReal AngularDampingRate = 0;
		Chaos::FVec3 FluidVelocity = Chaos::FVec3(0);
		int32 FarFieldCells = 0;
		Chaos::FVec3 FarFieldVelocity = Chaos::FVec3(0);
		float SubmergedFraction = 0.f;

		// The fluid's surface around the body, cm above the center of mass, when the fluid found one
		bool bHasWaterline = false;
		Chaos::FReal WaterlineHeight = 0;

		// The rate that surface rises with, cm / s, and the body's center of mass at the fluid frame: with them the
		// waterline is a world height at the step the result is applied in
		Chaos::FReal WaterlineVelocity = 0;
		bool bHasFluidFramePose = false;
		Chaos::FVec3 FluidFrameCenterOfMass = Chaos::FVec3(0);
	};

	// The result a body takes from the ones that reached this physics step
	struct FBodyResult : public FBodyResultData
	{
		Chaos::FSingleParticlePhysicsProxy* Proxy = nullptr;
	};

	// The latest fluid result for a body, applied every step until replaced or expired
	struct FBodyState : public FBodyResultData
	{
		// When the result arrived (the hold expires a few of its durations after that), and the last step it was applied in
		Chaos::FReal ResultTime = 0;
		uint64 ResultStep = 0;
		uint64 LastApplyStep = 0;
		bool bLogOnApply = false;

		// The fluid pushed on the body in the last step a result was applied in (see WakeBodyFluidLetGo)
		bool bFluidPushed = false;

		// Results whose solve force left the range of its sums (FBuoyancyFluidBodyForce::bImplicitOutOfRange) since the
		// last warning, and when the next warning may be logged
		int32 OutOfRangeResults = 0;
		Chaos::FReal NextOutOfRangeWarningTime = 0;

		// What the body gained between the apply's steps beyond the velocity the apply set, measured against the reference
		// the last step left: contacts, thrust and other forces, and what the apply itself added beside the target (skin
		// friction, fins, the damping knobs). The filtered external acceleration is told to the solve. The unfiltered
		// gains are summed for the solve's trial start, and summed again without what a contact itself did to the body
		// for the target to carry until the solve has been told of them.
		bool bHasTarget = false;
		Chaos::FVec3 TargetVelocity = Chaos::FVec3(0);
		Chaos::FVec3 TargetAngularVelocity = Chaos::FVec3(0);
		// unit normals of the contacts that held the body in the last step, pointing away from what holds it. A body held
		// along more normals keeps the first four, and its gains along the others are carried as free ones.
		static constexpr int32 MaxContactNormals = 4;
		TArray<Chaos::FVec3, TInlineAllocator<MaxContactNormals>> ContactNormals;
		bool bInContact = false;
		// told to the solve: the reaction of the contacts that hold the body (the component of its loads into them),
		// plus the filtered acceleration from forces added to the body
		Chaos::FVec3 ExternalAcceleration = Chaos::FVec3(0);
		Chaos::FVec3 ContactSupport = Chaos::FVec3(0);
		Chaos::FVec3 ExternalForceAcceleration = Chaos::FVec3(0);
		// the sums
		Chaos::FVec3 CumulativeExternalVelocity = Chaos::FVec3(0);
		Chaos::FVec3 CumulativeExternalAngularVelocity = Chaos::FVec3(0);
		Chaos::FVec3 CumulativeCarriedVelocity = Chaos::FVec3(0);
		// The sums are never zeroed. When the apply was interrupted the generation changes and these keep the sums'
		// values at that moment: a result from before it, or one with no baseline, is carried from here.
		uint32 ExternalGeneration = 0;
		Chaos::FVec3 GenerationCarriedVelocity = Chaos::FVec3(0);
		Chaos::FVec3 GenerationAngularVelocity = Chaos::FVec3(0);

		// Sums for the once-a-second force log; the per-step line is Verbose
		struct FLogWindow
		{
			Chaos::FReal StartTime = 0;
			int32 Steps = 0;
			Chaos::FReal SumHeight = 0;
			Chaos::FReal SumHeightSquared = 0;
			Chaos::FVec3 SumForce = Chaos::FVec3(0);
			Chaos::FReal SumForceZSquared = 0;
			Chaos::FReal SumDeltaVelocityZSquared = 0;
			Chaos::FReal SumResidual = 0;
			Chaos::FReal SumStep = 0;
			Chaos::FReal SumConverged = 0;
			int32 SumFaceCount = 0;
			int32 MinLag = 0;
			int32 MaxLag = 0;
		};
		FLogWindow LogWindow;
	};

	void GatherFluidResults(const Chaos::FPBDRigidsSolver& RigidsSolver, Chaos::FReal SimTime);
	void AddFluidResult(const Chaos::FPBDRigidsSolver& RigidsSolver, const FBuoyancyFluidForceResult& Result, Chaos::FReal SimTime);

	// Lets go of every result of one fluid, the ones that reached this step and the ones its bodies hold
	void ReleaseSource(uint64 SourceId);
	void CommitPendingResults(Chaos::FReal SimTime);
	void ForgetStaleStates(const Chaos::FPBDRigidsSolver& RigidsSolver, Chaos::FReal SimTime);
	void ApplyFluidForces(const Chaos::FPBDRigidsSolver& RigidsSolver, Chaos::FPBDRigidsEvolution& Evolution, Chaos::FReal DeltaSeconds, Chaos::FReal SimTime);

	// Drops the target and the measured gains of a body whose apply was interrupted, so that the next apply does not
	// book everything that happened to the body in between as one gain from outside
	void ResetTarget(FBodyState& State);

	TSharedRef<FBuoyancyFluidForceQueue> Queue;

	// The result each body takes this step, reused across steps
	TArray<FBodyResult> PendingResults;

	// With the force log on: folds this step into the body's window and prints the window once a second of physics time
	static void LogForceWindow(FBodyState& State, uint64 GameFrame, const Chaos::FVec3& CenterOfMass, Chaos::FReal Mass, Chaos::FReal GravityMagnitude, Chaos::FReal ImplicitConverged, Chaos::FReal SimTime);

	TMap<Chaos::FSingleParticlePhysicsProxy*, FBodyState> BodyStates;
	uint64 StepCount = 0;

	// The last generation handed to a state (FBodyState::ExternalGeneration): each new state and each reset takes the next
	uint32 LastExternalGeneration = 0;

	// The latest result seen of a fluid, by FBuoyancyFluidForceResult::SourceId
	struct FSourceFrame
	{
		// FBuoyancyFluidForceResult::FrameNumber of that result
		uint64 FrameNumber = 0;

		// Physics step it arrived in: an entry is dropped once its fluid has sent nothing for a while
		uint64 Step = 0;
	};
	TMap<uint64, FSourceFrame> SourceFrames;
};
