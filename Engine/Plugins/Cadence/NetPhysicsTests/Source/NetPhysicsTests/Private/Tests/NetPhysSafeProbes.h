// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Chaos/ContactModification.h"
#include "Chaos/KinematicTargets.h"
#include "Chaos/PBDRigidsEvolutionGBF.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/PhysicsObject.h"
#include "Chaos/PhysicsObjectInternalInterface.h"
#include "Chaos/SimCallbackInput.h"
#include "Chaos/SimCallbackObject.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "CoreTypes.h"
#include "CollisionQueryParams.h"
#include "Engine/EngineTypes.h"
#include "Engine/HitResult.h"
#include "Engine/World.h"
#include "HAL/CriticalSection.h"
#include "Math/Vector.h"
#include "Misc/ScopeLock.h"
#include "NetPhysTestFixture.h"
#include "PBDRigidsSolver.h"
#include "Physics/GenericPhysicsInterface.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Sim callbacks the Flow.ResimSafe cases register on the fixture's solvers: each logs the hooks it runs on and can act on a body the way game code does. */
namespace UE::NetPhysics::Tests
{

enum class ENetPhysSafeHook : uint8
{
	ProcessInputs,
	FirstResimStep,
	PreSimulate,
	ContactModification,
};

/** One hook of a probe as the physics thread ran it. */
struct FNetPhysSafeRow
{
	ENetPhysSafeHook Hook = ENetPhysSafeHook::PreSimulate;
	int32 LocalFrame = 0;
	int32 ServerFrame = 0;
	bool bIsResim = false;
	/** The value of the game thread input the hook was given, INDEX_NONE without one; for a contact modification row the number of contact pairs of the body. */
	int32 Value = INDEX_NONE;
	/** The state the probe's script simulated the step with: the timer of a thrust script, 1 for a ray that hit. */
	int32 State = 0;
	/** What the hook saw of the scene: the position of the script's body, or the point a ray script hit. */
	FVector Seen = FVector::ZeroVector;
};

/** The rows of one probe, written by the physics thread and read by the game thread between steps. */
struct FNetPhysSafeLog
{
	void Add(const FNetPhysSafeRow& Row)
	{
		FScopeLock ScopeLock(&Lock);
		Rows.Add(Row);
	}

	int32 Num() const
	{
		FScopeLock ScopeLock(&Lock);
		return Rows.Num();
	}

	/** Rows of one hook, forward or resimulated, whose local frame is in [FromLocalFrame, ToLocalFrame]. */
	int32 Count(ENetPhysSafeHook Hook, bool bIsResim, int32 FromLocalFrame = MIN_int32, int32 ToLocalFrame = MAX_int32) const
	{
		FScopeLock ScopeLock(&Lock);
		int32 NumRows = 0;
		for (int32 RowIndex = 0; RowIndex < Rows.Num(); ++RowIndex)
		{
			const FNetPhysSafeRow& Row = Rows[RowIndex];
			NumRows += (Row.Hook == Hook && Row.bIsResim == bIsResim && Row.LocalFrame >= FromLocalFrame && Row.LocalFrame <= ToLocalFrame) ? 1 : 0;
		}
		return NumRows;
	}

	/** The last row of one hook on one local frame, forward or resimulated; false without one. */
	bool Find(ENetPhysSafeHook Hook, bool bIsResim, int32 LocalFrame, FNetPhysSafeRow& OutRow) const
	{
		FScopeLock ScopeLock(&Lock);
		for (int32 RowIndex = Rows.Num() - 1; RowIndex >= 0; --RowIndex)
		{
			const FNetPhysSafeRow& Row = Rows[RowIndex];
			if (Row.Hook == Hook && Row.bIsResim == bIsResim && Row.LocalFrame == LocalFrame)
			{
				OutRow = Row;
				return true;
			}
		}
		return false;
	}

private:
	mutable FCriticalSection Lock;
	TArray<FNetPhysSafeRow> Rows;
};

using FNetPhysSafeLogRef = TSharedRef<FNetPhysSafeLog, ESPMode::ThreadSafe>;

inline FNetPhysSafeLogRef MakeNetPhysSafeLog()
{
	return MakeShared<FNetPhysSafeLog, ESPMode::ThreadSafe>();
}

/** What a probe does to its body at the start of a step. */
enum class ENetPhysSafeAct : uint8
{
	None,
	/** A force scaled by a timer that starts on the script's first frame and counts down; the timer is kept per frame and put back when a resimulation starts. */
	TimerThrustPerFrame,
	/** The same thrust with the timer kept in one variable that a resimulation does not put back. */
	TimerThrustNaive,
	/** A constant force over the script's frames that the probe leaves out on a resimulated step. */
	ForceSkippedInResim,
	/** Adds Vector to the body's velocity on each of the script's frames. */
	AddVelocity,
	/** Multiplies the body's velocity by Scale on each of the script's frames. */
	ScaleVelocity,
	/** Moves a kinematic body by a kinematic target: Vector per frame from where it was on the script's first frame. */
	MoveKinematic,
	/** Casts a ray from Vector straight down on every step and logs where it hit. */
	RayDown,
};

struct FNetPhysSafeScript
{
	ENetPhysSafeAct Act = ENetPhysSafeAct::None;
	/** The body in the world the probe is registered on; a probe with a body logs its position on every row. */
	Chaos::FConstPhysicsObjectHandle PhysicsObject = nullptr;
	/** The script acts on steps whose server frame is in [StartServerFrame, EndServerFrame). */
	int32 StartServerFrame = MAX_int32;
	int32 EndServerFrame = MAX_int32;
	/** An acceleration in cm/s^2 (per timer unit for a thrust) or a velocity in cm/s. */
	FVector Vector = FVector::ZeroVector;
	double Scale = 1.0;
	/** The steps a thrust lasts. */
	int32 TimerSteps = 0;
	int16 ExecutionOrder = 0;
	/** The world a ray script casts in. */
	const UWorld* World = nullptr;
};

/** The game thread's input to a probe: a number a case changes every frame. */
struct FNetPhysSafeInput : public Chaos::FSimCallbackInput
{
	int32 Value = INDEX_NONE;

	void Reset()
	{
		Value = INDEX_NONE;
	}
};

/** The state a script keeps between steps, outside the solver's rewind history. */
struct FNetPhysSafeScriptState
{
	int32 Timer = 0;
	/** The timer at the start of each step, by local frame. */
	TMap<int32, int32> TimerByLocalFrame;
	/** Where a kinematic script's body was before its first frame. */
	FVector KinematicStart = FVector::ZeroVector;
	bool bHasKinematicStart = false;
};

namespace SafeProbePrivate
{
	inline Chaos::FPhysicsSolver* GetSolver(const UWorld* World)
	{
		FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
		return PhysScene ? PhysScene->GetSolver() : nullptr;
	}

	/** Casts the ray of a ray script; false when it hit nothing. */
	inline bool CastRayDown(const FNetPhysSafeScript& Script, FVector& OutHitPoint)
	{
		TArray<FHitResult> Hits;
		const FVector End = Script.Vector - FVector(0.0, 0.0, 2000.0);
		/** A radius of zero makes the physics thread sphere cast a ray cast. */
		const bool bHit = Chaos::Private::FGenericPhysicsInterface_Internal::SpherecastMulti(Script.World, 0.0f, Hits, Script.Vector, End, ECC_Visibility, FCollisionQueryParams::DefaultQueryParam, FCollisionResponseParams::DefaultResponseParam);
		OutHitPoint = (bHit && Hits.Num() > 0) ? Hits.Last().ImpactPoint : FVector::ZeroVector;
		return bHit && Hits.Num() > 0;
	}

	/** Runs one step of a script and returns the state it simulated the step with. */
	inline int32 RunScript(const FNetPhysSafeScript& Script, FNetPhysSafeScriptState& State, Chaos::FPBDRigidsSolver* RigidsSolver, int32 LocalFrame, int32 ServerFrame, bool bIsResim)
	{
		Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
		Chaos::FPBDRigidParticleHandle* Particle = Script.PhysicsObject ? Interface.GetRigidParticle(Script.PhysicsObject) : nullptr;
		const bool bInWindow = ServerFrame >= Script.StartServerFrame && ServerFrame < Script.EndServerFrame;
		if (Particle == nullptr)
		{
			return 0;
		}
		switch (Script.Act)
		{
		case ENetPhysSafeAct::TimerThrustPerFrame:
		case ENetPhysSafeAct::TimerThrustNaive:
		{
			if (Script.Act == ENetPhysSafeAct::TimerThrustPerFrame)
			{
				State.TimerByLocalFrame.Add(LocalFrame, State.Timer);
			}
			if (ServerFrame == Script.StartServerFrame)
			{
				State.Timer = Script.TimerSteps;
			}
			const int32 TimerOfStep = State.Timer;
			if (State.Timer > 0)
			{
				Particle->AddForce(Script.Vector * static_cast<double>(State.Timer) * Particle->M());
				--State.Timer;
			}
			return TimerOfStep;
		}
		case ENetPhysSafeAct::ForceSkippedInResim:
			if (bInWindow && !bIsResim)
			{
				Particle->AddForce(Script.Vector * Particle->M());
			}
			return 0;
		case ENetPhysSafeAct::AddVelocity:
			if (bInWindow)
			{
				Particle->SetV(Particle->GetV() + Script.Vector);
			}
			return 0;
		case ENetPhysSafeAct::ScaleVelocity:
			if (bInWindow)
			{
				Particle->SetV(Particle->GetV() * Script.Scale);
			}
			return 0;
		case ENetPhysSafeAct::MoveKinematic:
			if (!State.bHasKinematicStart && ServerFrame >= Script.StartServerFrame)
			{
				State.KinematicStart = Particle->GetX();
				State.bHasKinematicStart = true;
			}
			if (bInWindow && State.bHasKinematicStart)
			{
				const FVector Target = State.KinematicStart + Script.Vector * static_cast<double>(ServerFrame - Script.StartServerFrame + 1);
				RigidsSolver->GetEvolution()->SetParticleKinematicTarget(Particle, Chaos::FKinematicTarget::MakePositionTarget(Chaos::FRigidTransform3(Target, Particle->GetR())));
			}
			return 0;
		default:
			return 0;
		}
	}

	inline FVector ReadPosition(Chaos::FConstPhysicsObjectHandle PhysicsObject)
	{
		Chaos::FReadPhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetRead();
		const Chaos::FGeometryParticleHandle* Particle = PhysicsObject ? Interface.GetParticle(PhysicsObject) : nullptr;
		return Particle ? FVector(Particle->GetX()) : FVector::ZeroVector;
	}
}

/** A sim callback with the options a case names: logs every hook the solver runs it on and runs its script at the start of every step. */
template<Chaos::ESimCallbackOptions TOptions>
class TNetPhysSafeProbe : public Chaos::TSimCallbackObject<FNetPhysSafeInput, Chaos::FSimCallbackNoOutput, TOptions>
{
public:
	TNetPhysSafeProbe(const FNetPhysSafeLogRef& InLog, const FNetPhysSafeScript& InScript)
		: Log(InLog)
		, Script(InScript)
	{
		this->ExecutionOrder = InScript.ExecutionOrder;
	}

	virtual FName GetFNameForStatId() const override
	{
		static const FLazyName StaticName("TNetPhysSafeProbe");
		return StaticName;
	}

	virtual void ProcessInputs_Internal(int32 PhysicsStep) override
	{
		AddRow(ENetPhysSafeHook::ProcessInputs, PhysicsStep, 0);
	}

	virtual void FirstPreResimStep_Internal(int32 PhysicsStep) override
	{
		if (Script.Act == ENetPhysSafeAct::TimerThrustPerFrame)
		{
			if (const int32* SavedTimer = State.TimerByLocalFrame.Find(PhysicsStep))
			{
				State.Timer = *SavedTimer;
			}
		}
		AddRow(ENetPhysSafeHook::FirstResimStep, PhysicsStep, State.Timer);
	}

private:
	virtual void OnPreSimulate_Internal() override
	{
		Chaos::FPBDRigidsSolver* RigidsSolver = static_cast<Chaos::FPBDRigidsSolver*>(this->GetSolver());
		const int32 LocalFrame = RigidsSolver->GetCurrentFrame();
		const int32 ServerFrame = LocalFrame + UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(RigidsSolver);
		if (Script.Act == ENetPhysSafeAct::RayDown)
		{
			FVector HitPoint = FVector::ZeroVector;
			const bool bHit = SafeProbePrivate::CastRayDown(Script, HitPoint);
			AddRow(ENetPhysSafeHook::PreSimulate, LocalFrame, bHit ? 1 : 0, INDEX_NONE, &HitPoint);
			return;
		}
		const int32 StateOfStep = SafeProbePrivate::RunScript(Script, State, RigidsSolver, LocalFrame, ServerFrame, this->GetSolver()->IsResimming());
		AddRow(ENetPhysSafeHook::PreSimulate, LocalFrame, StateOfStep);
	}

	virtual void OnContactModification_Internal(Chaos::FCollisionContactModifier& Modifier) override
	{
		Chaos::FPBDRigidsSolver* RigidsSolver = static_cast<Chaos::FPBDRigidsSolver*>(this->GetSolver());
		Chaos::FReadPhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetRead();
		const Chaos::FGeometryParticleHandle* Body = Script.PhysicsObject ? Interface.GetParticle(Script.PhysicsObject) : nullptr;
		int32 NumPairsOfBody = 0;
		for (Chaos::FContactPairModifier& PairModifier : Modifier)
		{
			const Chaos::TVec2<Chaos::FGeometryParticleHandle*> Particles = PairModifier.GetParticlePair();
			NumPairsOfBody += (Body != nullptr && (Particles[0] == Body || Particles[1] == Body)) ? 1 : 0;
		}
		AddRow(ENetPhysSafeHook::ContactModification, RigidsSolver->GetCurrentFrame(), 0, NumPairsOfBody);
	}

	void AddRow(ENetPhysSafeHook Hook, int32 LocalFrame, int32 StateOfStep, int32 ValueOverride = INDEX_NONE, const FVector* SeenOverride = nullptr)
	{
		Chaos::FPBDRigidsSolver* RigidsSolver = static_cast<Chaos::FPBDRigidsSolver*>(this->GetSolver());
		const FNetPhysSafeInput* Input = this->GetConsumerInput_Internal();
		FNetPhysSafeRow Row;
		Row.Hook = Hook;
		Row.LocalFrame = LocalFrame;
		Row.ServerFrame = LocalFrame + UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(RigidsSolver);
		Row.bIsResim = this->GetSolver()->IsResimming();
		Row.Value = ValueOverride != INDEX_NONE ? ValueOverride : (Input ? Input->Value : INDEX_NONE);
		Row.State = StateOfStep;
		Row.Seen = SeenOverride ? *SeenOverride : SafeProbePrivate::ReadPosition(Script.PhysicsObject);
		Log->Add(Row);
	}

	const FNetPhysSafeLogRef Log;
	const FNetPhysSafeScript Script;
	FNetPhysSafeScriptState State;
};

/** The probes a case registered; unregisters them when it goes out of scope, which is before the fixture is torn down. */
class FNetPhysSafeProbes
{
public:
	explicit FNetPhysSafeProbes(FNetPhysFixture& InFixture)
		: Fixture(InFixture)
	{
	}

	~FNetPhysSafeProbes()
	{
		for (int32 EntryIndex = 0; EntryIndex < Entries.Num(); ++EntryIndex)
		{
			/** A world that is gone took its solver and the callback with it. */
			Chaos::FPhysicsSolver* Solver = SafeProbePrivate::GetSolver(Entries[EntryIndex].World.Get());
			if (Solver != nullptr)
			{
				Solver->UnregisterAndFreeSimCallbackObject_External(Entries[EntryIndex].Callback);
			}
		}
	}

	FNetPhysSafeProbes(const FNetPhysSafeProbes&) = delete;
	FNetPhysSafeProbes& operator=(const FNetPhysSafeProbes&) = delete;

	/** Registers a probe on the solver of one world (0 the server, then the clients); null when the world has no solver. */
	template<Chaos::ESimCallbackOptions TOptions>
	TNetPhysSafeProbe<TOptions>* Add(int32 WorldIndex, const FNetPhysSafeLogRef& Log, const FNetPhysSafeScript& Script = FNetPhysSafeScript())
	{
		UWorld* World = Fixture.GetWorld(WorldIndex);
		Chaos::FPhysicsSolver* Solver = SafeProbePrivate::GetSolver(World);
		if (Solver == nullptr)
		{
			return nullptr;
		}
		TNetPhysSafeProbe<TOptions>* Probe = Solver->CreateAndRegisterSimCallbackObject_External<TNetPhysSafeProbe<TOptions>>(Log, Script);
		Entries.Add({ World, Probe });
		return Probe;
	}

private:
	struct FEntry
	{
		TWeakObjectPtr<UWorld> World;
		Chaos::ISimCallbackObject* Callback = nullptr;
	};

	FNetPhysFixture& Fixture;
	TArray<FEntry> Entries;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
