// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestFrames.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Chaos/SimCallbackObject.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Misc/ScopeLock.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "UObject/NameTypes.h"

namespace UE::NetPhysics::Tests
{

/** Records every physics step of one solver as it begins, resimulated steps included. */
class FNetPhysStepCallback : public Chaos::TSimCallbackObject<Chaos::FSimCallbackNoInput, Chaos::FSimCallbackNoOutput, Chaos::ESimCallbackOptions::Presimulate>
{
public:
	explicit FNetPhysStepCallback(const TSharedRef<FNetPhysFrameReader::FStepLog, ESPMode::ThreadSafe>& InStepLog)
		: StepLog(InStepLog)
	{
	}

	virtual FName GetFNameForStatId() const override
	{
		static const FLazyName StaticName("FNetPhysStepCallback");
		return StaticName;
	}

private:
	virtual void OnPreSimulate_Internal() override
	{
		Chaos::FPBDRigidsSolver* RigidsSolver = static_cast<Chaos::FPBDRigidsSolver*>(GetSolver());
		FNetPhysPhysicsThreadStep Step;
		Step.LocalFrame = RigidsSolver->GetCurrentFrame();
		Step.TickOffset = UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(RigidsSolver);
		Step.bIsResim = GetSolver()->IsResimming();
		Step.FrameRatio = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();

		FScopeLock ScopeLock(&StepLog->Lock);
		StepLog->Steps.Add(Step);
	}

	const TSharedRef<FNetPhysFrameReader::FStepLog, ESPMode::ThreadSafe> StepLog;
};

namespace Private
{
	static Chaos::FPhysicsSolver* GetSolver(const UWorld* World)
	{
		FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
		return PhysScene ? PhysScene->GetSolver() : nullptr;
	}
}

FNetPhysFrameReader::~FNetPhysFrameReader()
{
	Reset();
}

int32 FNetPhysFrameReader::AddWorld(UWorld* World)
{
	FWorldRows& Rows = Worlds.AddDefaulted_GetRef();
	Rows.World = World;
	if (Chaos::FPhysicsSolver* Solver = Private::GetSolver(World))
	{
		const TSharedRef<FStepLog, ESPMode::ThreadSafe> StepLog = MakeShared<FStepLog, ESPMode::ThreadSafe>();
		Rows.StepLog = StepLog;
		Rows.Callback = Solver->CreateAndRegisterSimCallbackObject_External<FNetPhysStepCallback>(StepLog);
	}
	return Worlds.Num() - 1;
}

void FNetPhysFrameReader::Reset()
{
	for (FWorldRows& Rows : Worlds)
	{
		/** A world that is gone took its solver and the callback with it. */
		Chaos::FPhysicsSolver* Solver = Private::GetSolver(Rows.World.Get());
		if (Solver != nullptr && Rows.Callback != nullptr)
		{
			Solver->UnregisterAndFreeSimCallbackObject_External(Rows.Callback);
		}
	}
	Worlds.Reset();
}

void FNetPhysFrameReader::SetWorldFrameRatio(int32 WorldIndex, int32 Ratio)
{
	if (Worlds.IsValidIndex(WorldIndex))
	{
		Worlds[WorldIndex].FrameRatio = Ratio;
	}
}

FNetPhysGameThreadFrame FNetPhysFrameReader::ReadGameThread(UWorld* World, int32 EngineFrame)
{
	FNetPhysGameThreadFrame Frame;
	Frame.EngineFrame = EngineFrame;
	if (Chaos::FPhysicsSolver* Solver = Private::GetSolver(World))
	{
		Frame.NextStep = Solver->GetMarshallingManager().GetInternalStep_External();
		Frame.SolverFrame = Solver->GetCurrentFrame();
	}
	if (const APlayerController* PlayerController = World ? World->GetFirstPlayerController() : nullptr)
	{
		if (PlayerController->IsLocalController())
		{
			Frame.TickOffset = PlayerController->GetNetworkPhysicsTickOffset();
			Frame.bTickOffsetAssigned = PlayerController->GetNetworkPhysicsTickOffsetAssigned();
		}
	}
	Frame.UpcomingServerFrame = UE::NetworkPhysicsUtils::GetUpcomingServerFrame_External(World);
	if (const FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr)
	{
		Frame.DeltaTimeScale = PhysScene->GetNetworkDeltaTimeScale();
	}
	return Frame;
}

void FNetPhysFrameReader::SampleGameThread(int32 EngineFrame)
{
	for (FWorldRows& Rows : Worlds)
	{
		UWorld* World = Rows.World.Get();
		if (World != nullptr && Rows.FrameRatio != 1)
		{
			/** Between two ticks the process-wide frame ratio is not this world's: the engine's answer for its next server frame is read under the world's own. */
			const int32 RatioBetweenTicks = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();
			UE::NetworkPhysicsUtils::SetNetworkPhysicsFrameRatio(Rows.FrameRatio);
			Rows.GameThreadFrames.Add(ReadGameThread(World, EngineFrame));
			UE::NetworkPhysicsUtils::SetNetworkPhysicsFrameRatio(RatioBetweenTicks);
		}
		else if (World != nullptr)
		{
			Rows.GameThreadFrames.Add(ReadGameThread(World, EngineFrame));
		}
	}
}

int32 FNetPhysFrameReader::NumGameThreadFrames(int32 WorldIndex) const
{
	return Worlds.IsValidIndex(WorldIndex) ? Worlds[WorldIndex].GameThreadFrames.Num() : 0;
}

FNetPhysGameThreadFrame FNetPhysFrameReader::GetGameThreadFrame(int32 WorldIndex, int32 RowIndex) const
{
	if (Worlds.IsValidIndex(WorldIndex) && Worlds[WorldIndex].GameThreadFrames.IsValidIndex(RowIndex))
	{
		return Worlds[WorldIndex].GameThreadFrames[RowIndex];
	}
	return FNetPhysGameThreadFrame();
}

int32 FNetPhysFrameReader::FindGameThreadRow(int32 WorldIndex, int32 EngineFrame) const
{
	if (!Worlds.IsValidIndex(WorldIndex) || Worlds[WorldIndex].GameThreadFrames.IsEmpty())
	{
		return INDEX_NONE;
	}
	/** One row per fixture tick from the tick the world was added on. */
	const TArray<FNetPhysGameThreadFrame>& Rows = Worlds[WorldIndex].GameThreadFrames;
	const int32 RowIndex = EngineFrame - Rows[0].EngineFrame;
	return Rows.IsValidIndex(RowIndex) ? RowIndex : INDEX_NONE;
}

int32 FNetPhysFrameReader::NumPhysicsThreadSteps(int32 WorldIndex) const
{
	if (!Worlds.IsValidIndex(WorldIndex) || !Worlds[WorldIndex].StepLog.IsValid())
	{
		return 0;
	}
	FStepLog& StepLog = *Worlds[WorldIndex].StepLog;
	FScopeLock ScopeLock(&StepLog.Lock);
	return StepLog.Steps.Num();
}

FNetPhysPhysicsThreadStep FNetPhysFrameReader::GetPhysicsThreadStep(int32 WorldIndex, int32 RowIndex) const
{
	if (Worlds.IsValidIndex(WorldIndex) && Worlds[WorldIndex].StepLog.IsValid())
	{
		FStepLog& StepLog = *Worlds[WorldIndex].StepLog;
		FScopeLock ScopeLock(&StepLog.Lock);
		if (StepLog.Steps.IsValidIndex(RowIndex))
		{
			return StepLog.Steps[RowIndex];
		}
	}
	return FNetPhysPhysicsThreadStep();
}

int32 FNetPhysFrameReader::CountPhysicsThreadMismatches(int32 WorldIndex, int32 FromGameThreadRow, int32& OutNumCompared) const
{
	OutNumCompared = 0;
	if (!Worlds.IsValidIndex(WorldIndex) || !Worlds[WorldIndex].StepLog.IsValid())
	{
		return 0;
	}
	const FWorldRows& Rows = Worlds[WorldIndex];
	FStepLog& StepLog = *Rows.StepLog;
	FScopeLock ScopeLock(&StepLog.Lock);

	int32 NumMismatches = 0;
	for (int32 RowIndex = FMath::Max(FromGameThreadRow, 0); RowIndex < Rows.GameThreadFrames.Num(); ++RowIndex)
	{
		/** The game thread named the server frame of its next step; the physics thread must reach the same number from its own offset when it runs that step. */
		const FNetPhysGameThreadFrame& Expected = Rows.GameThreadFrames[RowIndex];
		const FNetPhysPhysicsThreadStep* Step = StepLog.Steps.FindByPredicate([&Expected](const FNetPhysPhysicsThreadStep& Candidate)
		{
			return !Candidate.bIsResim && Candidate.LocalFrame == Expected.NextStep;
		});
		if (Step == nullptr)
		{
			continue;
		}
		++OutNumCompared;
		NumMismatches += (Step->LocalFrame * Rows.FrameRatio + Step->TickOffset != Expected.UpcomingServerFrame) ? 1 : 0;
	}
	return NumMismatches;
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
