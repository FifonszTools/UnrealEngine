// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "MoverSimulationTypes.h"
#include "NetPhysConsumerEngineStand.h"
#include "NetPhysConsumerMoverActors.h"
#include "NetPhysTestConsumerTypes.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestSpec.h"
#include "Templates/FunctionFwd.h"
#include "UObject/NameTypes.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** What the Chaos Mover character cases share: the pawn of a body in a world, its status, and the scene every case starts from. */
namespace UE::NetPhysics::Tests::MoverStand
{

/** Where the centre of the capsule is when the character stands on a surface at height 0: the walking mode holds it its half height above the floor. */
inline constexpr double StandZ = 88.0;
/** Where a case spawns the character over a surface at height 0: it falls two centimetres and lands. */
inline constexpr double SpawnZ = 90.0;
/** How often the walking mode logs each of its two warnings about a missing input while the server and the observer wait for the owner's first input, in a case that spawns one character for the owner; INDEX_NONE: the case declares none. */
inline constexpr int32 NumWaitWarnings = 26;

inline ANetPhysConsumerMoverPawn* FindPawn(FNetPhysFixture& Fixture, FNetPhysBodyId Body, int32 WorldIndex)
{
	return ConsumerEngine::FindActor<ANetPhysConsumerMoverPawn>(Fixture, Body, WorldIndex);
}

/** What the pawn is in one world; bExists false while it is not there. */
inline FNetPhysConsumerMoverStatus GetStatus(FNetPhysFixture& Fixture, FNetPhysBodyId Body, int32 WorldIndex)
{
	const ANetPhysConsumerMoverPawn* Pawn = FindPawn(Fixture, Body, WorldIndex);
	if (Pawn == nullptr)
	{
		return FNetPhysConsumerMoverStatus();
	}
	FNetPhysScopedGWorld WorldScope(Fixture.GetWorld(WorldIndex));
	return Pawn->GetStatus();
}

/** Sets the direction the owner's machine puts into the inputs it produces. */
inline void SetMoveInput(FNetPhysFixture& Fixture, FNetPhysBodyId Body, const FVector2D& MoveInput)
{
	if (ANetPhysConsumerMoverPawn* Pawn = FindPawn(Fixture, Body, ConsumerEngine::OwnerWorld))
	{
		Pawn->MoveInput = MoveInput;
	}
}

/** 1 walking, 2 falling, 3 flying, 0 anything else: a movement mode as a number a case can log. */
inline int32 GetModeNumber(FName MovementMode)
{
	if (MovementMode == DefaultModeNames::Walking)
	{
		return 1;
	}
	if (MovementMode == DefaultModeNames::Falling)
	{
		return 2;
	}
	return MovementMode == DefaultModeNames::Flying ? 3 : 0;
}

/** Spawns the character of the owner at Location on the server; an invalid id when the host could not. */
inline FNetPhysBodyId SpawnMover(IHost& Host, const FVector& Location, int32 InOwnerClient = ConsumerEngine::OwnerClient)
{
	FNetPhysActorBodyParams Params;
	Params.ActorClass = ANetPhysConsumerMoverPawn::StaticClass();
	Params.Location = Location;
	Params.OwnerClient = InOwnerClient;
	return Host.SpawnBodyOfClass(Params);
}

/** Sets the fixture up with a floor and a character of the owner, and ticks until the owner controls it and every world has it walking; false when a set-up check failed. BeforeMover spawns what else the scene has. */
inline bool SetUpMover(FNetPhysSpecBase& Spec, const FNetPhysFixtureOptions& Options, const FVector& Location, TFunctionRef<void(IHost&)> BeforeMover, FNetPhysBodyId& OutMover, int32 NumExpectedWaitWarnings = NumWaitWarnings)
{
	FNetPhysFixture& Fixture = Spec.Fixture;
	if (NumExpectedWaitWarnings != INDEX_NONE)
	{
		/** The walking mode warns on every step a world simulates the character without an input of its owner; a case of its own judges that. */
		Spec.AddExpectedMessagePlain(TEXT("ChaosCharacterWalkingSource requires FChaosMoverSimulationDefaultInputs"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, NumExpectedWaitWarnings);
		Spec.AddExpectedMessagePlain(TEXT("UChaosCharacterWalkingExecutor (WalkingExecutor): Requires FChaosMoverSimulationDefaultInputs"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, NumExpectedWaitWarnings);
	}
	if (!Fixture.SetUp(Spec, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	BeforeMover(Host);
	OutMover = SpawnMover(Host, Location);
	if (!Spec.Check(TEXT("Setup.Mover"), OutMover.IsValid(), TEXT("the host spawned the mover pawn")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	const FNetPhysBodyId Mover = OutMover;
	const bool bControlled = Fixture.TickUntil([&Fixture, Mover]()
	{
		return GetStatus(Fixture, Mover, ConsumerEngine::OwnerWorld).bPawnLocallyControlled && GetStatus(Fixture, Mover, ConsumerEngine::ObserverWorld).bExists;
	}, 120);
	if (!Spec.Check(TEXT("Setup.Controlled"), bControlled, TEXT("the owner controls its mover pawn locally and the observer has it within 120 engine frames")))
	{
		return false;
	}
	const bool bWalking = Fixture.TickUntil([&Fixture, Mover]()
	{
		for (int32 WorldIndex = 0; WorldIndex < ConsumerEngine::NumWorlds; ++WorldIndex)
		{
			if (GetStatus(Fixture, Mover, WorldIndex).MovementMode != DefaultModeNames::Walking)
			{
				return false;
			}
		}
		return true;
	}, 120);
	const FNetPhysConsumerMoverStatus ServerStatus = GetStatus(Fixture, Mover, ConsumerEngine::ServerWorld);
	if (!Spec.Check(TEXT("Setup.Walking"), bWalking, FString::Printf(TEXT("the mover is in the walking mode in every world within 120 engine frames of the owner controlling it (the server has it in '%s' at height %.1f)"), *ServerStatus.MovementMode.ToString(), ServerStatus.Location.Z)))
	{
		return false;
	}
	return Fixture.TickPhysicsFrames(30);
}

} // namespace UE::NetPhysics::Tests::MoverStand

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
