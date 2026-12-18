// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Chaos/PhysicsObject.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "HAL/CriticalSection.h"
#include "Math/Quat.h"
#include "Math/Vector.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include <atomic>

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

class UWorld;

namespace Chaos
{
	class ISimCallbackObject;
}

/**
 * One sim callback per world that records what each tracked body is at the start of every physics step and every
 * resimulation the solver runs, and applies the scripted forces of a case: functions of the server frame, the same in every world.
 */
namespace UE::NetPhysics::Tests
{

class FNetPhysRecorderHash;

/** A tracked body at the start of one physics step. */
struct FNetPhysStateRow
{
	int32 BodyIndex = INDEX_NONE;
	int32 LocalFrame = 0;
	int32 ServerFrame = 0;
	/** 0 for a forward step; the ordinal of the resimulation, from 1, for a resimulated step. */
	int32 Pass = 0;
	FVector Position = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
	FVector LinearVelocity = FVector::ZeroVector;
	/** In radians per second. */
	FVector AngularVelocity = FVector::ZeroVector;
	bool bSleeping = false;
	bool bKinematic = false;
	/** The particle's sleep type forbids sleeping. */
	bool bNeverSleep = false;
	/** The particle is static as the step begins: what a bubble resimulation in freeze mode 0 makes of a body outside the bubble. */
	bool bStatic = false;
	/** The particle's resimulation type as the step begins: 0 full resimulation, 1 follower, 2 frozen. */
	uint8 ResimType = 0;
	/** The step length the recorder's sim callback is given for the step, in seconds. */
	float StepSeconds = 0.0f;
};

/** One resimulation of a world's solver. */
struct FNetPhysResimRow
{
	/** The first resimulated step. */
	int32 StartLocalFrame = 0;
	int32 StartServerFrame = 0;
	int32 NumSteps = 0;
	/** The first step simulated forward again after the resimulation; INDEX_NONE while it has not run. */
	int32 HeadLocalFrame = INDEX_NONE;
	/** Real seconds from the first resimulated step to the first step simulated forward again, the rewind before it not included; 0 while that step has not run. Machine time: reported, never hashed. */
	double Seconds = 0.0;
};

/** A tracked body across one resimulation: where the world had it at its newest frame before the rewind, and where the resimulation left it there. */
struct FNetPhysResimHeadRow
{
	int32 BodyIndex = INDEX_NONE;
	/** The index of the resimulation among the world's resim rows. */
	int32 ResimIndex = INDEX_NONE;
	FVector PositionBefore = FVector::ZeroVector;
	FVector PositionAfter = FVector::ZeroVector;
	FVector LinearVelocityBefore = FVector::ZeroVector;
};

/** A force on one body that is a function of the server frame, so every world applies the same force to the same step, resimulated or not. */
struct FNetPhysScriptedForce
{
	int32 BodyIndex = INDEX_NONE;
	/** In cm/s^2, applied as a force of mass times this. */
	FVector Acceleration = FVector::ZeroVector;
	/** Applied on steps whose server frame is in [StartServerFrame, EndServerFrame). */
	int32 StartServerFrame = 0;
	int32 EndServerFrame = MAX_int32;
	/** INDEX_NONE: every world. Else only the world of that index. */
	int32 OnlyWorldIndex = INDEX_NONE;
};

/** A change to one body that one world alone makes: a divergence in pose or velocity no other world has. */
struct FNetPhysPerturbation
{
	FVector Position = FVector::ZeroVector;
	/** Applied in world space on top of the body's rotation. */
	FQuat Rotation = FQuat::Identity;
	/** In cm/s. */
	FVector LinearVelocity = FVector::ZeroVector;
	/** In degrees per second. */
	FVector AngularVelocity = FVector::ZeroVector;
};

/** Something one world's physics thread does at the start of the step of a server frame: move a body, ask for a resimulation, sleep, or any of them together. */
struct FNetPhysScriptedAction
{
	int32 WorldIndex = INDEX_NONE;
	int32 BodyIndex = INDEX_NONE;
	int32 ServerFrame = 0;
	/** False: on the forward step of the frame. True: on the first resimulated step of the frame. */
	bool bDuringResim = false;
	FVector Displacement = FVector::ZeroVector;
	/** INDEX_NONE: no request. Else the server frame a resimulation is asked for from, on behalf of the body. */
	int32 RequestResimFromServerFrame = INDEX_NONE;
	/** Seconds of real time the physics thread sleeps on the step: a slow step. */
	float SleepSeconds = 0.0f;
};

/** One run of a solver command a case scheduled on a step. */
struct FNetPhysCommandRun
{
	int32 CommandId = INDEX_NONE;
	/** The server frame of the step the solver was on when the command ran. */
	int32 ServerFrame = 0;
	bool bDuringResim = false;
	/** 0 for a run in a forward step; the ordinal of the resimulation, from 1, for a run in a resimulation. */
	int32 Pass = 0;
};

enum class ENetPhysPass : uint8
{
	/** What the world believed the first time it simulated the frame. */
	First,
	/** What the world believes now. */
	Last,
};

class FNetPhysRecorder
{
public:
	FNetPhysRecorder() = default;
	NETPHYSICSTESTKIT_API ~FNetPhysRecorder();

	FNetPhysRecorder(const FNetPhysRecorder&) = delete;
	FNetPhysRecorder& operator=(const FNetPhysRecorder&) = delete;

	/** Starts recording World. Returns the index the world is read by, in the order worlds were added. */
	NETPHYSICSTESTKIT_API int32 AddWorld(UWorld* World);

	/** Stops recording and forgets every world, body, force and row. */
	NETPHYSICSTESTKIT_API void Reset();

	/** Tells the recorder the client physics frame ratio one world steps at: a step of it covers that many server frames, and its rows carry the first of them. */
	NETPHYSICSTESTKIT_API void SetWorldFrameRatio(int32 WorldIndex, int32 Ratio);

	/** Tells the world which physics object a body index is; a null handle stops tracking it there. */
	NETPHYSICSTESTKIT_API void SetBody(int32 WorldIndex, int32 BodyIndex, Chaos::FConstPhysicsObjectHandle PhysicsObject);

	/** Adds Force to every world it applies to. */
	NETPHYSICSTESTKIT_API void AddScriptedForce(const FNetPhysScriptedForce& Force);

	/** Moves a body by Delta in one world only, on the physics thread before its next step: a divergence no other world has. */
	NETPHYSICSTESTKIT_API void DisplaceBody(int32 WorldIndex, int32 BodyIndex, const FVector& Delta);

	/** Asks one world's rewind data to resimulate from a server frame, on behalf of the body's particle. */
	NETPHYSICSTESTKIT_API void RequestResim(int32 WorldIndex, int32 BodyIndex, int32 ServerFrame);

	/** Changes a body's pose and velocities in one world only, on the physics thread before its next step. */
	NETPHYSICSTESTKIT_API void PerturbBody(int32 WorldIndex, int32 BodyIndex, const FNetPhysPerturbation& Perturbation);

	/** Has the physics thread of the action's world run it once, on the step of its server frame. */
	NETPHYSICSTESTKIT_API void AddScriptedAction(const FNetPhysScriptedAction& Action);

	/** Has the physics thread of one world read the body's state of a past server frame from its rewind data before its next step; FindPastState has it after that step. */
	NETPHYSICSTESTKIT_API void RequestPastState(int32 WorldIndex, int32 BodyIndex, int32 ServerFrame);

	/** False while the world's rewind data was not asked for the body's state of that server frame, or had none. */
	NETPHYSICSTESTKIT_API bool FindPastState(int32 WorldIndex, int32 BodyIndex, int32 ServerFrame, FNetPhysStateRow& OutRow) const;

	/** Schedules a solver command on the step of a server frame in one world, the way game code schedules one; returns the id its runs are logged with, INDEX_NONE when it could not. */
	NETPHYSICSTESTKIT_API int32 AddScheduledCommand(int32 WorldIndex, int32 ServerFrame);

	/** The runs of one scheduled command in one world, oldest first. */
	NETPHYSICSTESTKIT_API TArray<FNetPhysCommandRun> GetCommandRuns(int32 WorldIndex, int32 CommandId) const;

	/** False when the world has no row of the body for that server frame. */
	NETPHYSICSTESTKIT_API bool FindState(int32 WorldIndex, int32 BodyIndex, int32 ServerFrame, ENetPhysPass Pass, FNetPhysStateRow& OutRow) const;

	/** False when the world has no row of the body for that server frame in that pass: 0 the forward step, N the Nth resimulation of the world. */
	NETPHYSICSTESTKIT_API bool FindStateInPass(int32 WorldIndex, int32 BodyIndex, int32 ServerFrame, int32 Pass, FNetPhysStateRow& OutRow) const;

	/** The newest server frame the world has a row of the body for; INDEX_NONE without one. */
	NETPHYSICSTESTKIT_API int32 GetLatestServerFrame(int32 WorldIndex, int32 BodyIndex) const;

	/** The largest distance in cm between two worlds' positions of a body over the server frames [FromServerFrame, ToServerFrame] both recorded. */
	NETPHYSICSTESTKIT_API double MeasureMaxPositionError(int32 WorldIndexA, int32 WorldIndexB, int32 BodyIndex, int32 FromServerFrame, int32 ToServerFrame, ENetPhysPass PassA, int32& OutNumFramesCompared) const;

	NETPHYSICSTESTKIT_API int32 NumResims(int32 WorldIndex) const;

	/** How many rows the world has of one pass (0 the forward steps, N the Nth resimulation) whose body has the resimulation type ResimType as the step begins; INDEX_NONE counts every type. */
	NETPHYSICSTESTKIT_API int32 CountStatesInPass(int32 WorldIndex, int32 Pass, int32 ResimType = INDEX_NONE) const;
	NETPHYSICSTESTKIT_API FNetPhysResimRow GetResim(int32 WorldIndex, int32 ResimIndex) const;

	/** The head rows of a world in the order its resimulations ran: one per tracked body the rewind restored, there once the step after the resimulation began. */
	NETPHYSICSTESTKIT_API int32 NumResimHeads(int32 WorldIndex) const;
	NETPHYSICSTESTKIT_API FNetPhysResimHeadRow GetResimHead(int32 WorldIndex, int32 HeadIndex) const;

	/** Feeds every row of every world, with frames relative to BaseServerFrame, into Hash; the client rows of the bodies in ClientBodiesToSkip are left out. */
	NETPHYSICSTESTKIT_API void AddRowsToHash(FNetPhysRecorderHash& Hash, int32 BaseServerFrame, TConstArrayView<int32> ClientBodiesToSkip = TConstArrayView<int32>()) const;

private:
	struct FTrackedBody
	{
		Chaos::FConstPhysicsObjectHandle PhysicsObject = nullptr;
	};

	/** Written by the physics thread during a step and by the game thread between steps. */
	struct FWorldLog
	{
		FCriticalSection Lock;
		int32 WorldIndex = INDEX_NONE;
		/** Server frames per step of this world's solver. */
		std::atomic<int32> FrameRatio{ 1 };
		TArray<FTrackedBody> Bodies;
		TArray<FNetPhysScriptedForce> Forces;
		TArray<FNetPhysScriptedAction> Actions;
		/** What the rewind data held of a body on a past frame, as RequestPastState read it. */
		TArray<FNetPhysStateRow> PastStates;
		TArray<FNetPhysStateRow> States;
		/** The head rows of the resimulation that is running: their position after it is not known yet. */
		TArray<FNetPhysResimHeadRow> PendingResimHeads;
		TArray<FNetPhysResimHeadRow> ResimHeads;
		TArray<FNetPhysResimRow> Resims;
		TArray<FNetPhysCommandRun> CommandRuns;
		int32 NumScheduledCommands = 0;
		bool bLastStepWasResim = false;
		/** The real time the resimulation that is running reached its first step at. */
		double ResimStartSeconds = 0.0;
	};

	struct FRecordedWorld
	{
		TWeakObjectPtr<UWorld> World;
		Chaos::ISimCallbackObject* Callback = nullptr;
		TSharedPtr<FWorldLog, ESPMode::ThreadSafe> Log;
	};

	FWorldLog* GetLog(int32 WorldIndex) const;

	TArray<FRecordedWorld> Worlds;

	friend class FNetPhysRecorderCallback;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
