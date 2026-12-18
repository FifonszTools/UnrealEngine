// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "HAL/CriticalSection.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

class UWorld;

namespace Chaos
{
	class ISimCallbackObject;
}

/**
 * Reads the physics frame and the network physics tick offset of a world on the game thread and on the physics thread,
 * each through its own engine getter, so a case can hold one against the other.
 */
namespace UE::NetPhysics::Tests
{

/** What the game thread reads from a world between two fixture ticks, with no physics step in flight. */
struct FNetPhysGameThreadFrame
{
	/** The fixture tick after which this was read. */
	int32 EngineFrame = 0;
	/** The local step the game thread dispatches next. */
	int32 NextStep = 0;
	/** The local step the solver simulates next; equal to NextStep once every dispatched step ran. */
	int32 SolverFrame = 0;
	/** The local player controller's offset; 0 and unassigned on a world without one. */
	int32 TickOffset = 0;
	bool bTickOffsetAssigned = false;
	/** The engine's own answer for the server frame of NextStep. */
	int32 UpcomingServerFrame = 0;
	/** What the scene multiplies the frame time by before it reaches the step accumulator. */
	float DeltaTimeScale = 1.0f;
};

/** One physics step as the physics thread saw it when the step began. */
struct FNetPhysPhysicsThreadStep
{
	int32 LocalFrame = 0;
	/** The tick offset the physics thread holds. */
	int32 TickOffset = 0;
	bool bIsResim = false;
	/** The process-wide client physics frame ratio the physics thread read as the step began. */
	int32 FrameRatio = 1;
};

class FNetPhysFrameReader
{
public:
	FNetPhysFrameReader() = default;
	NETPHYSICSTESTKIT_API ~FNetPhysFrameReader();

	FNetPhysFrameReader(const FNetPhysFrameReader&) = delete;
	FNetPhysFrameReader& operator=(const FNetPhysFrameReader&) = delete;

	/** Starts recording World's physics steps. Returns the index the world is read by, in the order worlds were added. */
	NETPHYSICSTESTKIT_API int32 AddWorld(UWorld* World);

	/** Stops recording and forgets every world and row. */
	NETPHYSICSTESTKIT_API void Reset();

	/** Tells the reader the client physics frame ratio one world steps at: its local frames cover that many server frames each. */
	NETPHYSICSTESTKIT_API void SetWorldFrameRatio(int32 WorldIndex, int32 Ratio);

	/** Reads World now. */
	NETPHYSICSTESTKIT_API static FNetPhysGameThreadFrame ReadGameThread(UWorld* World, int32 EngineFrame);

	/** Appends one game-thread row per world. Call with the physics joined. */
	NETPHYSICSTESTKIT_API void SampleGameThread(int32 EngineFrame);

	NETPHYSICSTESTKIT_API int32 NumGameThreadFrames(int32 WorldIndex) const;
	NETPHYSICSTESTKIT_API FNetPhysGameThreadFrame GetGameThreadFrame(int32 WorldIndex, int32 RowIndex) const;

	/** The row the world was sampled with after that fixture tick; INDEX_NONE for a tick before the world was added. */
	NETPHYSICSTESTKIT_API int32 FindGameThreadRow(int32 WorldIndex, int32 EngineFrame) const;

	NETPHYSICSTESTKIT_API int32 NumPhysicsThreadSteps(int32 WorldIndex) const;
	NETPHYSICSTESTKIT_API FNetPhysPhysicsThreadStep GetPhysicsThreadStep(int32 WorldIndex, int32 RowIndex) const;

	/** Forward steps recorded for the world since row FromRow that do not satisfy LocalFrame * frame ratio + TickOffset == server frame the game thread gave that local step. */
	NETPHYSICSTESTKIT_API int32 CountPhysicsThreadMismatches(int32 WorldIndex, int32 FromGameThreadRow, int32& OutNumCompared) const;

private:
	/** Written by the physics thread, read by the game thread. */
	struct FStepLog
	{
		FCriticalSection Lock;
		TArray<FNetPhysPhysicsThreadStep> Steps;
	};

	struct FWorldRows
	{
		TWeakObjectPtr<UWorld> World;
		Chaos::ISimCallbackObject* Callback = nullptr;
		TSharedPtr<FStepLog, ESPMode::ThreadSafe> StepLog;
		TArray<FNetPhysGameThreadFrame> GameThreadFrames;
		int32 FrameRatio = 1;
	};

	TArray<FWorldRows> Worlds;

	friend class FNetPhysStepCallback;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
