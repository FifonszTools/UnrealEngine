// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestRecorder.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Chaos/PBDRigidsEvolutionGBF.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/PhysicsObjectInternalInterface.h"
#include "Chaos/SimCallbackObject.h"
#include "Containers/Map.h"
#include "Engine/World.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeLock.h"
#include "NetPhysTestChecks.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "RewindData.h"
#include "UObject/NameTypes.h"

namespace UE::NetPhysics::Tests
{

namespace Private
{
	/** The local frame of a world that covers a server frame, rounded towards the earlier frame. */
	static int32 GetLocalFrameCovering(int32 ServerFrame, int32 TickOffset, int32 FrameRatio)
	{
		const int32 Numerator = ServerFrame - TickOffset;
		return (Numerator >= 0) ? (Numerator / FrameRatio) : -((-Numerator + FrameRatio - 1) / FrameRatio);
	}
}

/** Applies the scripted forces and records the tracked bodies at the start of every step of one solver, and every resimulation it runs. */
class FNetPhysRecorderCallback : public Chaos::TSimCallbackObject<Chaos::FSimCallbackNoInput, Chaos::FSimCallbackNoOutput, (Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::Rewind)>
{
public:
	explicit FNetPhysRecorderCallback(const TSharedRef<FNetPhysRecorder::FWorldLog, ESPMode::ThreadSafe>& InLog)
		: Log(InLog)
	{
		/** Last of the presimulate callbacks, so a row holds what the step starts from after physics replication had its say. */
		ExecutionOrder = MAX_int16;
	}

	virtual FName GetFNameForStatId() const override
	{
		static const FLazyName StaticName("FNetPhysRecorderCallback");
		return StaticName;
	}

	virtual void FirstPreResimStep_Internal(int32 PhysicsStep) override
	{
		FNetPhysResimRow Resim;
		Resim.StartLocalFrame = PhysicsStep;
		Resim.StartServerFrame = PhysicsStep * Log->FrameRatio.load() + UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(GetSolver());

		FScopeLock ScopeLock(&Log->Lock);
		Log->Resims.Add(Resim);
		Log->ResimStartSeconds = FPlatformTime::Seconds();
	}

private:
	virtual void OnPreSimulate_Internal() override
	{
		Chaos::FPBDRigidsSolver* RigidsSolver = static_cast<Chaos::FPBDRigidsSolver*>(GetSolver());
		const int32 LocalFrame = RigidsSolver->GetCurrentFrame();
		const int32 FrameRatio = Log->FrameRatio.load();
		const int32 ServerFrame = LocalFrame * FrameRatio + UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(RigidsSolver);
		const bool bIsResim = GetSolver()->IsResimming();

		FScopeLock ScopeLock(&Log->Lock);
		if (Log->Resims.Num() > 0)
		{
			FNetPhysResimRow& LastResim = Log->Resims.Last();
			LastResim.NumSteps += bIsResim ? 1 : 0;
			if (!bIsResim && Log->bLastStepWasResim)
			{
				LastResim.HeadLocalFrame = LocalFrame;
				LastResim.Seconds = FPlatformTime::Seconds() - Log->ResimStartSeconds;
			}
		}
		RecordResimHeads(RigidsSolver, bIsResim);
		Log->bLastStepWasResim = bIsResim;

		Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
		for (int32 ActionIndex = 0; ActionIndex < Log->Actions.Num();)
		{
			const FNetPhysScriptedAction Action = Log->Actions[ActionIndex];
			if (Action.ServerFrame < ServerFrame || Action.ServerFrame >= ServerFrame + FrameRatio || Action.bDuringResim != bIsResim)
			{
				++ActionIndex;
				continue;
			}
			Log->Actions.RemoveAt(ActionIndex);
			RunScriptedAction(Action, RigidsSolver, Interface, FrameRatio);
		}
		for (int32 ForceIndex = 0; ForceIndex < Log->Forces.Num(); ++ForceIndex)
		{
			const FNetPhysScriptedForce& Force = Log->Forces[ForceIndex];
			/** A step that covers several server frames carries the force for the share of them the force is on. */
			const int32 NumFramesWithForce = FMath::Min(ServerFrame + FrameRatio, Force.EndServerFrame) - FMath::Max(ServerFrame, Force.StartServerFrame);
			if (NumFramesWithForce <= 0 || !Log->Bodies.IsValidIndex(Force.BodyIndex))
			{
				continue;
			}
			if (Chaos::FPBDRigidParticleHandle* Particle = Interface.GetRigidParticle(Log->Bodies[Force.BodyIndex].PhysicsObject))
			{
				if (NumFramesWithForce == FrameRatio)
				{
					Particle->AddForce(Force.Acceleration * Particle->M());
				}
				else
				{
					Particle->AddForce(Force.Acceleration * Particle->M() * (static_cast<double>(NumFramesWithForce) / static_cast<double>(FrameRatio)));
				}
			}
		}

		const int32 Pass = bIsResim ? Log->Resims.Num() : 0;
		for (int32 BodyIndex = 0; BodyIndex < Log->Bodies.Num(); ++BodyIndex)
		{
			const Chaos::FPBDRigidParticleHandle* Particle = Interface.GetRigidParticle(Log->Bodies[BodyIndex].PhysicsObject);
			if (Particle == nullptr)
			{
				continue;
			}
			FNetPhysStateRow Row;
			Row.BodyIndex = BodyIndex;
			Row.LocalFrame = LocalFrame;
			Row.ServerFrame = ServerFrame;
			Row.Pass = Pass;
			Row.Position = Particle->GetX();
			Row.Rotation = Particle->GetR();
			Row.LinearVelocity = Particle->GetV();
			Row.AngularVelocity = Particle->GetW();
			Row.bSleeping = Particle->ObjectState() == Chaos::EObjectStateType::Sleeping;
			Row.bKinematic = Particle->ObjectState() == Chaos::EObjectStateType::Kinematic;
			Row.bNeverSleep = Particle->SleepType() == Chaos::ESleepType::NeverSleep;
			Row.bStatic = Particle->ObjectState() == Chaos::EObjectStateType::Static;
			Row.ResimType = static_cast<uint8>(Particle->ResimType());
			Row.StepSeconds = static_cast<float>(GetDeltaTime_Internal());
			Log->States.Add(Row);
		}
	}

	/** Call with the log locked, before the step is noted as the last one: on the first resimulated step it reads where the rewind found each body, on the step after the resimulation where each body is now. */
	void RecordResimHeads(Chaos::FPBDRigidsSolver* RigidsSolver, bool bIsResim)
	{
		Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
		Chaos::FRewindData* RewindData = RigidsSolver->GetRewindData();
		if (bIsResim && !Log->bLastStepWasResim && RewindData != nullptr)
		{
			for (int32 BodyIndex = 0; BodyIndex < Log->Bodies.Num(); ++BodyIndex)
			{
				Chaos::FPBDRigidParticleHandle* Particle = Interface.GetRigidParticle(Log->Bodies[BodyIndex].PhysicsObject);
				Chaos::FParticleSimpleState* PreResimState = nullptr;
				if (Particle != nullptr)
				{
					RewindData->GetPreResimState(Particle, PreResimState);
				}
				if (PreResimState != nullptr)
				{
					FNetPhysResimHeadRow Head;
					Head.BodyIndex = BodyIndex;
					Head.ResimIndex = Log->Resims.Num() - 1;
					Head.PositionBefore = PreResimState->GetX();
					Head.LinearVelocityBefore = PreResimState->GetV();
					Log->PendingResimHeads.Add(Head);
				}
			}
		}
		else if (!bIsResim && Log->bLastStepWasResim)
		{
			for (int32 HeadIndex = 0; HeadIndex < Log->PendingResimHeads.Num(); ++HeadIndex)
			{
				FNetPhysResimHeadRow Head = Log->PendingResimHeads[HeadIndex];
				const Chaos::FPBDRigidParticleHandle* Particle = Log->Bodies.IsValidIndex(Head.BodyIndex) ? Interface.GetRigidParticle(Log->Bodies[Head.BodyIndex].PhysicsObject) : nullptr;
				if (Particle != nullptr)
				{
					Head.PositionAfter = Particle->GetX();
					Log->ResimHeads.Add(Head);
				}
			}
			Log->PendingResimHeads.Reset();
		}
	}

	/** Call with the log locked. */
	void RunScriptedAction(const FNetPhysScriptedAction& Action, Chaos::FPBDRigidsSolver* RigidsSolver, Chaos::FWritePhysicsObjectInterface_Internal& Interface, int32 FrameRatio)
	{
		Chaos::FPBDRigidParticleHandle* Particle = Log->Bodies.IsValidIndex(Action.BodyIndex) ? Interface.GetRigidParticle(Log->Bodies[Action.BodyIndex].PhysicsObject) : nullptr;
		if (Particle != nullptr && !Action.Displacement.IsZero())
		{
			RigidsSolver->GetEvolution()->SetParticleTransform(Particle, Particle->GetX() + Action.Displacement, Particle->GetR(), /*bIsTeleport*/ true);
		}
		Chaos::FRewindData* RewindData = RigidsSolver->GetRewindData();
		if (Particle != nullptr && RewindData != nullptr && Action.RequestResimFromServerFrame != INDEX_NONE)
		{
			RewindData->RequestResimulation(Private::GetLocalFrameCovering(Action.RequestResimFromServerFrame, UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(RigidsSolver), FrameRatio), Particle);
		}
		if (Action.SleepSeconds > 0.0f)
		{
			FPlatformProcess::Sleep(Action.SleepSeconds);
		}
	}

	const TSharedRef<FNetPhysRecorder::FWorldLog, ESPMode::ThreadSafe> Log;
};

namespace Private
{
	static Chaos::FPhysicsSolver* GetRecorderSolver(const UWorld* World)
	{
		FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
		return PhysScene ? PhysScene->GetSolver() : nullptr;
	}

	/** The index of the row of a body and server frame that a pass selects; INDEX_NONE without one. Call with the log locked. */
	static int32 FindStateIndex(const TArray<FNetPhysStateRow>& States, int32 BodyIndex, int32 ServerFrame, ENetPhysPass Pass)
	{
		if (Pass == ENetPhysPass::First)
		{
			return States.IndexOfByPredicate([BodyIndex, ServerFrame](const FNetPhysStateRow& Row) { return Row.BodyIndex == BodyIndex && Row.ServerFrame == ServerFrame; });
		}
		return States.FindLastByPredicate([BodyIndex, ServerFrame](const FNetPhysStateRow& Row) { return Row.BodyIndex == BodyIndex && Row.ServerFrame == ServerFrame; });
	}
}

FNetPhysRecorder::~FNetPhysRecorder()
{
	Reset();
}

int32 FNetPhysRecorder::AddWorld(UWorld* World)
{
	FRecordedWorld& Recorded = Worlds.AddDefaulted_GetRef();
	Recorded.World = World;
	if (Chaos::FPhysicsSolver* Solver = Private::GetRecorderSolver(World))
	{
		const TSharedRef<FWorldLog, ESPMode::ThreadSafe> Log = MakeShared<FWorldLog, ESPMode::ThreadSafe>();
		Log->WorldIndex = Worlds.Num() - 1;
		Recorded.Log = Log;
		Recorded.Callback = Solver->CreateAndRegisterSimCallbackObject_External<FNetPhysRecorderCallback>(Log);
	}
	return Worlds.Num() - 1;
}

void FNetPhysRecorder::Reset()
{
	for (FRecordedWorld& Recorded : Worlds)
	{
		/** A world that is gone took its solver and the callback with it. */
		Chaos::FPhysicsSolver* Solver = Private::GetRecorderSolver(Recorded.World.Get());
		if (Solver != nullptr && Recorded.Callback != nullptr)
		{
			Solver->UnregisterAndFreeSimCallbackObject_External(Recorded.Callback);
		}
	}
	Worlds.Reset();
}

FNetPhysRecorder::FWorldLog* FNetPhysRecorder::GetLog(int32 WorldIndex) const
{
	return Worlds.IsValidIndex(WorldIndex) ? Worlds[WorldIndex].Log.Get() : nullptr;
}

void FNetPhysRecorder::SetWorldFrameRatio(int32 WorldIndex, int32 Ratio)
{
	if (FWorldLog* Log = GetLog(WorldIndex))
	{
		Log->FrameRatio.store(FMath::Max(Ratio, 1));
	}
}

void FNetPhysRecorder::SetBody(int32 WorldIndex, int32 BodyIndex, Chaos::FConstPhysicsObjectHandle PhysicsObject)
{
	FWorldLog* Log = GetLog(WorldIndex);
	if (Log == nullptr || BodyIndex < 0)
	{
		return;
	}
	FScopeLock ScopeLock(&Log->Lock);
	if (!Log->Bodies.IsValidIndex(BodyIndex))
	{
		Log->Bodies.SetNum(BodyIndex + 1);
	}
	Log->Bodies[BodyIndex].PhysicsObject = PhysicsObject;
}

void FNetPhysRecorder::AddScriptedForce(const FNetPhysScriptedForce& Force)
{
	for (int32 WorldIndex = 0; WorldIndex < Worlds.Num(); ++WorldIndex)
	{
		FWorldLog* Log = GetLog(WorldIndex);
		if (Log != nullptr && (Force.OnlyWorldIndex == INDEX_NONE || Force.OnlyWorldIndex == WorldIndex))
		{
			FScopeLock ScopeLock(&Log->Lock);
			Log->Forces.Add(Force);
		}
	}
}

void FNetPhysRecorder::DisplaceBody(int32 WorldIndex, int32 BodyIndex, const FVector& Delta)
{
	FWorldLog* Log = GetLog(WorldIndex);
	Chaos::FPhysicsSolver* Solver = Worlds.IsValidIndex(WorldIndex) ? Private::GetRecorderSolver(Worlds[WorldIndex].World.Get()) : nullptr;
	if (Log == nullptr || Solver == nullptr)
	{
		return;
	}
	Chaos::FConstPhysicsObjectHandle PhysicsObject = nullptr;
	{
		FScopeLock ScopeLock(&Log->Lock);
		PhysicsObject = Log->Bodies.IsValidIndex(BodyIndex) ? Log->Bodies[BodyIndex].PhysicsObject : nullptr;
	}
	Solver->EnqueueCommandImmediate([Solver, PhysicsObject, Delta]()
	{
		Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
		if (Chaos::FPBDRigidParticleHandle* Particle = Interface.GetRigidParticle(PhysicsObject))
		{
			Solver->GetEvolution()->SetParticleTransform(Particle, Particle->GetX() + Delta, Particle->GetR(), /*bIsTeleport*/ true);
		}
	});
}

void FNetPhysRecorder::PerturbBody(int32 WorldIndex, int32 BodyIndex, const FNetPhysPerturbation& Perturbation)
{
	FWorldLog* Log = GetLog(WorldIndex);
	Chaos::FPhysicsSolver* Solver = Worlds.IsValidIndex(WorldIndex) ? Private::GetRecorderSolver(Worlds[WorldIndex].World.Get()) : nullptr;
	if (Log == nullptr || Solver == nullptr)
	{
		return;
	}
	Chaos::FConstPhysicsObjectHandle PhysicsObject = nullptr;
	{
		FScopeLock ScopeLock(&Log->Lock);
		PhysicsObject = Log->Bodies.IsValidIndex(BodyIndex) ? Log->Bodies[BodyIndex].PhysicsObject : nullptr;
	}
	Solver->EnqueueCommandImmediate([Solver, PhysicsObject, Perturbation]()
	{
		Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
		if (Chaos::FPBDRigidParticleHandle* Particle = Interface.GetRigidParticle(PhysicsObject))
		{
			if (!Perturbation.Position.IsZero() || !Perturbation.Rotation.IsIdentity())
			{
				Solver->GetEvolution()->SetParticleTransform(Particle, Particle->GetX() + Perturbation.Position, Chaos::FRotation3(Perturbation.Rotation * Particle->GetR()), /*bIsTeleport*/ true);
			}
			Particle->SetV(Particle->GetV() + Perturbation.LinearVelocity);
			Particle->SetW(Particle->GetW() + FMath::DegreesToRadians(Perturbation.AngularVelocity));
		}
	});
}

void FNetPhysRecorder::RequestPastState(int32 WorldIndex, int32 BodyIndex, int32 ServerFrame)
{
	FWorldLog* Log = GetLog(WorldIndex);
	Chaos::FPhysicsSolver* Solver = Worlds.IsValidIndex(WorldIndex) ? Private::GetRecorderSolver(Worlds[WorldIndex].World.Get()) : nullptr;
	if (Log == nullptr || Solver == nullptr)
	{
		return;
	}
	Chaos::FConstPhysicsObjectHandle PhysicsObject = nullptr;
	{
		FScopeLock ScopeLock(&Log->Lock);
		PhysicsObject = Log->Bodies.IsValidIndex(BodyIndex) ? Log->Bodies[BodyIndex].PhysicsObject : nullptr;
	}
	const TSharedPtr<FWorldLog, ESPMode::ThreadSafe> SharedLog = Worlds[WorldIndex].Log;
	Solver->EnqueueCommandImmediate([Solver, SharedLog, PhysicsObject, BodyIndex, ServerFrame]()
	{
		const Chaos::FRewindData* RewindData = Solver->GetRewindData();
		Chaos::FReadPhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetRead();
		const Chaos::FGeometryParticleHandle* Particle = Interface.GetParticle(PhysicsObject);
		const int32 LocalFrame = Private::GetLocalFrameCovering(ServerFrame, UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(Solver), SharedLog->FrameRatio.load());
		if (RewindData == nullptr || Particle == nullptr || !RewindData->IsFrameWithinRewindHistory(LocalFrame))
		{
			return;
		}
		const Chaos::FGeometryParticleState PastState = RewindData->GetPastStateAtFrame(*Particle, LocalFrame, Chaos::FFrameAndPhase::EParticleHistoryPhase::PrePushData);
		FNetPhysStateRow Row;
		Row.BodyIndex = BodyIndex;
		Row.LocalFrame = LocalFrame;
		Row.ServerFrame = ServerFrame;
		Row.Position = PastState.GetX();
		Row.Rotation = PastState.GetR();
		Row.LinearVelocity = PastState.GetV();
		Row.AngularVelocity = PastState.GetW();
		Row.bSleeping = PastState.ObjectState() == Chaos::EObjectStateType::Sleeping;
		Row.bKinematic = PastState.ObjectState() == Chaos::EObjectStateType::Kinematic;
		FScopeLock ScopeLock(&SharedLog->Lock);
		SharedLog->PastStates.Add(Row);
	});
}

bool FNetPhysRecorder::FindPastState(int32 WorldIndex, int32 BodyIndex, int32 ServerFrame, FNetPhysStateRow& OutRow) const
{
	FWorldLog* Log = GetLog(WorldIndex);
	if (Log == nullptr)
	{
		return false;
	}
	FScopeLock ScopeLock(&Log->Lock);
	const int32 RowIndex = Log->PastStates.FindLastByPredicate([BodyIndex, ServerFrame](const FNetPhysStateRow& Row) { return Row.BodyIndex == BodyIndex && Row.ServerFrame == ServerFrame; });
	if (RowIndex == INDEX_NONE)
	{
		return false;
	}
	OutRow = Log->PastStates[RowIndex];
	return true;
}

void FNetPhysRecorder::AddScriptedAction(const FNetPhysScriptedAction& Action)
{
	if (FWorldLog* Log = GetLog(Action.WorldIndex))
	{
		FScopeLock ScopeLock(&Log->Lock);
		Log->Actions.Add(Action);
	}
}

void FNetPhysRecorder::RequestResim(int32 WorldIndex, int32 BodyIndex, int32 ServerFrame)
{
	FWorldLog* Log = GetLog(WorldIndex);
	Chaos::FPhysicsSolver* Solver = Worlds.IsValidIndex(WorldIndex) ? Private::GetRecorderSolver(Worlds[WorldIndex].World.Get()) : nullptr;
	if (Log == nullptr || Solver == nullptr)
	{
		return;
	}
	Chaos::FConstPhysicsObjectHandle PhysicsObject = nullptr;
	{
		FScopeLock ScopeLock(&Log->Lock);
		PhysicsObject = Log->Bodies.IsValidIndex(BodyIndex) ? Log->Bodies[BodyIndex].PhysicsObject : nullptr;
	}
	const int32 FrameRatio = Log->FrameRatio.load();
	Solver->EnqueueCommandImmediate([Solver, PhysicsObject, ServerFrame, FrameRatio]()
	{
		Chaos::FRewindData* RewindData = Solver->GetRewindData();
		Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
		Chaos::FPBDRigidParticleHandle* Particle = Interface.GetRigidParticle(PhysicsObject);
		if (RewindData != nullptr && Particle != nullptr)
		{
			RewindData->RequestResimulation(Private::GetLocalFrameCovering(ServerFrame, UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(Solver), FrameRatio), Particle);
		}
	});
}

int32 FNetPhysRecorder::AddScheduledCommand(int32 WorldIndex, int32 ServerFrame)
{
	FWorldLog* Log = GetLog(WorldIndex);
	const UWorld* World = Worlds.IsValidIndex(WorldIndex) ? Worlds[WorldIndex].World.Get() : nullptr;
	Chaos::FPhysicsSolver* Solver = Private::GetRecorderSolver(World);
	if (Log == nullptr || Solver == nullptr)
	{
		return INDEX_NONE;
	}
	int32 CommandId = INDEX_NONE;
	{
		FScopeLock ScopeLock(&Log->Lock);
		CommandId = Log->NumScheduledCommands++;
	}
	const TSharedPtr<FWorldLog, ESPMode::ThreadSafe> SharedLog = Worlds[WorldIndex].Log;
	const int32 LocalFrame = Private::GetLocalFrameCovering(ServerFrame, UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_External(World), Log->FrameRatio.load());
	Solver->EnqueueCommandScheduled_External(LocalFrame, [Solver, SharedLog, CommandId]()
	{
		FNetPhysCommandRun Run;
		Run.CommandId = CommandId;
		Run.ServerFrame = Solver->GetCurrentFrame() * SharedLog->FrameRatio.load() + UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(Solver);
		Run.bDuringResim = static_cast<const Chaos::FPhysicsSolverBase*>(Solver)->IsResimming();
		FScopeLock ScopeLock(&SharedLog->Lock);
		Run.Pass = Run.bDuringResim ? SharedLog->Resims.Num() : 0;
		SharedLog->CommandRuns.Add(Run);
	});
	return CommandId;
}

TArray<FNetPhysCommandRun> FNetPhysRecorder::GetCommandRuns(int32 WorldIndex, int32 CommandId) const
{
	TArray<FNetPhysCommandRun> Runs;
	if (FWorldLog* Log = GetLog(WorldIndex))
	{
		FScopeLock ScopeLock(&Log->Lock);
		for (int32 RunIndex = 0; RunIndex < Log->CommandRuns.Num(); ++RunIndex)
		{
			if (Log->CommandRuns[RunIndex].CommandId == CommandId)
			{
				Runs.Add(Log->CommandRuns[RunIndex]);
			}
		}
	}
	return Runs;
}

bool FNetPhysRecorder::FindState(int32 WorldIndex, int32 BodyIndex, int32 ServerFrame, ENetPhysPass Pass, FNetPhysStateRow& OutRow) const
{
	FWorldLog* Log = GetLog(WorldIndex);
	if (Log == nullptr)
	{
		return false;
	}
	FScopeLock ScopeLock(&Log->Lock);
	const int32 RowIndex = Private::FindStateIndex(Log->States, BodyIndex, ServerFrame, Pass);
	if (RowIndex == INDEX_NONE)
	{
		return false;
	}
	OutRow = Log->States[RowIndex];
	return true;
}

bool FNetPhysRecorder::FindStateInPass(int32 WorldIndex, int32 BodyIndex, int32 ServerFrame, int32 Pass, FNetPhysStateRow& OutRow) const
{
	FWorldLog* Log = GetLog(WorldIndex);
	if (Log == nullptr)
	{
		return false;
	}
	FScopeLock ScopeLock(&Log->Lock);
	const int32 RowIndex = Log->States.IndexOfByPredicate([BodyIndex, ServerFrame, Pass](const FNetPhysStateRow& Row) { return Row.BodyIndex == BodyIndex && Row.ServerFrame == ServerFrame && Row.Pass == Pass; });
	if (RowIndex == INDEX_NONE)
	{
		return false;
	}
	OutRow = Log->States[RowIndex];
	return true;
}

int32 FNetPhysRecorder::GetLatestServerFrame(int32 WorldIndex, int32 BodyIndex) const
{
	FWorldLog* Log = GetLog(WorldIndex);
	if (Log == nullptr)
	{
		return INDEX_NONE;
	}
	FScopeLock ScopeLock(&Log->Lock);
	int32 LatestServerFrame = INDEX_NONE;
	for (int32 RowIndex = 0; RowIndex < Log->States.Num(); ++RowIndex)
	{
		const FNetPhysStateRow& Row = Log->States[RowIndex];
		LatestServerFrame = (Row.BodyIndex == BodyIndex) ? FMath::Max(LatestServerFrame, Row.ServerFrame) : LatestServerFrame;
	}
	return LatestServerFrame;
}

double FNetPhysRecorder::MeasureMaxPositionError(int32 WorldIndexA, int32 WorldIndexB, int32 BodyIndex, int32 FromServerFrame, int32 ToServerFrame, ENetPhysPass PassA, int32& OutNumFramesCompared) const
{
	OutNumFramesCompared = 0;
	double MaxError = 0.0;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow RowA;
		FNetPhysStateRow RowB;
		if (FindState(WorldIndexA, BodyIndex, ServerFrame, PassA, RowA) && FindState(WorldIndexB, BodyIndex, ServerFrame, ENetPhysPass::Last, RowB))
		{
			++OutNumFramesCompared;
			MaxError = FMath::Max(MaxError, FVector::Dist(RowA.Position, RowB.Position));
		}
	}
	return MaxError;
}

int32 FNetPhysRecorder::CountStatesInPass(int32 WorldIndex, int32 Pass, int32 ResimType) const
{
	FWorldLog* Log = GetLog(WorldIndex);
	if (Log == nullptr)
	{
		return 0;
	}
	FScopeLock ScopeLock(&Log->Lock);
	int32 NumRows = 0;
	for (int32 RowIndex = 0; RowIndex < Log->States.Num(); ++RowIndex)
	{
		const FNetPhysStateRow& Row = Log->States[RowIndex];
		NumRows += (Row.Pass == Pass && (ResimType == INDEX_NONE || static_cast<int32>(Row.ResimType) == ResimType)) ? 1 : 0;
	}
	return NumRows;
}

int32 FNetPhysRecorder::NumResims(int32 WorldIndex) const
{
	FWorldLog* Log = GetLog(WorldIndex);
	if (Log == nullptr)
	{
		return 0;
	}
	FScopeLock ScopeLock(&Log->Lock);
	return Log->Resims.Num();
}

FNetPhysResimRow FNetPhysRecorder::GetResim(int32 WorldIndex, int32 ResimIndex) const
{
	FWorldLog* Log = GetLog(WorldIndex);
	if (Log != nullptr)
	{
		FScopeLock ScopeLock(&Log->Lock);
		if (Log->Resims.IsValidIndex(ResimIndex))
		{
			return Log->Resims[ResimIndex];
		}
	}
	return FNetPhysResimRow();
}

int32 FNetPhysRecorder::NumResimHeads(int32 WorldIndex) const
{
	FWorldLog* Log = GetLog(WorldIndex);
	if (Log == nullptr)
	{
		return 0;
	}
	FScopeLock ScopeLock(&Log->Lock);
	return Log->ResimHeads.Num();
}

FNetPhysResimHeadRow FNetPhysRecorder::GetResimHead(int32 WorldIndex, int32 HeadIndex) const
{
	FWorldLog* Log = GetLog(WorldIndex);
	if (Log != nullptr)
	{
		FScopeLock ScopeLock(&Log->Lock);
		if (Log->ResimHeads.IsValidIndex(HeadIndex))
		{
			return Log->ResimHeads[HeadIndex];
		}
	}
	return FNetPhysResimHeadRow();
}

void FNetPhysRecorder::AddRowsToHash(FNetPhysRecorderHash& Hash, int32 BaseServerFrame, TConstArrayView<int32> ClientBodiesToSkip) const
{
	for (int32 WorldIndex = 0; WorldIndex < Worlds.Num(); ++WorldIndex)
	{
		FWorldLog* Log = GetLog(WorldIndex);
		if (Log == nullptr)
		{
			continue;
		}
		FScopeLock ScopeLock(&Log->Lock);
		for (int32 RowIndex = 0; RowIndex < Log->States.Num(); ++RowIndex)
		{
			const FNetPhysStateRow& Row = Log->States[RowIndex];
			if (WorldIndex > 0 && ClientBodiesToSkip.Contains(Row.BodyIndex))
			{
				continue;
			}
			Hash.Add(WorldIndex);
			Hash.Add(Row.BodyIndex);
			Hash.Add(Row.ServerFrame - BaseServerFrame);
			Hash.Add(Row.Pass);
			Hash.Add(Row.Position.X);
			Hash.Add(Row.Position.Y);
			Hash.Add(Row.Position.Z);
			Hash.Add(Row.LinearVelocity.X);
			Hash.Add(Row.LinearVelocity.Y);
			Hash.Add(Row.LinearVelocity.Z);
		}
		for (int32 ResimIndex = 0; ResimIndex < Log->Resims.Num(); ++ResimIndex)
		{
			const FNetPhysResimRow& Resim = Log->Resims[ResimIndex];
			Hash.Add(WorldIndex);
			Hash.Add(Resim.StartServerFrame - BaseServerFrame);
			Hash.Add(Resim.NumSteps);
		}
	}
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
