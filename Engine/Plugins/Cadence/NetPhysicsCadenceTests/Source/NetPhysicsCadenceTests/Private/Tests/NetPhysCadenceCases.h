// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Components/SceneComponent.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Logging/LogVerbosity.h"
#include "Misc/AutomationTest.h"
#include "NetPhysCadenceDriver.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestSpec.h"
#include "UObject/NameTypes.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** What the Cadence coupling cases share: the drivers they run under, the set-up of a pawn the owner controls, and readings of Cadence in a world. */
namespace UE::NetPhysics::Tests::CadenceCases
{

inline constexpr int32 OwnerClient = 0;
inline constexpr int32 ObserverClient = 1;
inline constexpr int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
inline constexpr int32 OwnerWorld = 1;
inline constexpr int32 ObserverWorld = 2;

/** The two Cadence modes. */
inline TArray<FName> GetCadenceDrivers()
{
	return { GetCadenceFixedDriverName(), GetCadenceVariableDriverName() };
}

/** The kit's own driver beside the two Cadence modes, for a row that states what holds under every driver. */
inline TArray<FName> GetEveryDriver()
{
	return { GetStockDriverName(), GetCadenceFixedDriverName(), GetCadenceVariableDriverName() };
}

inline TArray<FName> GetFixedDriver()
{
	return { GetCadenceFixedDriverName() };
}

inline bool IsCadenceDriver(FName Driver)
{
	return Driver == GetCadenceFixedDriverName() || Driver == GetCadenceVariableDriverName();
}

/** Ticks until Cadence runs in every world of the fixture; false after MaxEngineFrames. */
inline bool TickUntilEngaged(FNetPhysFixture& Fixture, int32 MaxEngineFrames = 300)
{
	auto IsEngagedEverywhere = [&Fixture]()
	{
		bool bEngaged = Fixture.NumWorlds() > 0;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			bEngaged &= UCadenceSubsystem::IsRunning(Fixture.GetWorld(WorldIndex));
		}
		return bEngaged;
	};
	return IsEngagedEverywhere() || Fixture.TickUntil(IsEngagedEverywhere, MaxEngineFrames);
}

/** Sets the fixture up with a floor and a pawn the owner controls, with Cadence engaged in every world under a Cadence driver; an invalid id when a set-up check failed. */
inline FNetPhysBodyId SetUpPawn(FNetPhysSpecBase& Spec, const FNetPhysFixtureOptions& Options, const FNetPhysPawnParams& PawnParams)
{
	FNetPhysFixture& Fixture = Spec.Fixture;
	if (!Fixture.SetUp(Spec, Options))
	{
		return FNetPhysBodyId();
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams Params = PawnParams;
	Params.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
	if (!Spec.Check(TEXT("Setup.Spawn"), Pawn.IsValid(), TEXT("the host spawned the pawn")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return FNetPhysBodyId();
	}
	if (IsCadenceDriver(Options.Driver) && !Spec.Check(TEXT("Setup.Engaged"), TickUntilEngaged(Fixture), TEXT("Cadence runs in the server world and in every client world within 300 engine frames")))
	{
		return FNetPhysBodyId();
	}
	const bool bControlled = Host.IsPawnControlledByOwner(Pawn) || Fixture.TickUntil([&Fixture, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Spec.Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
	{
		return FNetPhysBodyId();
	}
	return Fixture.TickPhysicsFrames(30) ? Pawn : FNetPhysBodyId();
}

/** Declares what a client says when a case turns cadence.Enable off: one console variable serves every world of the process, so a client can read it off a frame before its server has stopped. */
inline void ExpectEnableMismatch(FNetPhysSpecBase& Spec)
{
	Spec.AddExpectedMessagePlain(TEXT("but this client has cadence.Enable 0"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, -1);
}

/** Ticks NumFrames engine frames, giving the pawn another move input on every frame: pairs of opposite moves whose size changes, so the pawn stays where it is and no two frames carry one value. */
inline void TickWithChangingInput(FNetPhysFixture& Fixture, FNetPhysBodyId Pawn, int32 NumFrames)
{
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		const int32 Frame = Fixture.GetEngineFrame();
		const float Size = 0.25f + 0.125f * static_cast<float>((Frame / 2) % 5);
		Fixture.GetHost().SetPawnMoveInput(Pawn, FVector2D((Frame % 2) == 0 ? Size : -Size, 0.0));
		Fixture.TickFrames(1);
	}
}

/** A local actor with a scene root in one client world, tracked by the world's Cadence state cache as a game-thread object the server corrects; null when it could not be tracked. */
inline AActor* SpawnTrackedActor(UWorld* World, const FVector& Location)
{
	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
	if (World == nullptr || StateCache == nullptr)
	{
		return nullptr;
	}
	FNetPhysScopedGWorld WorldScope(World);
	AActor* Actor = World->SpawnActor<AActor>();
	if (Actor == nullptr)
	{
		return nullptr;
	}
	USceneComponent* Root = NewObject<USceneComponent>(Actor, TEXT("Root"));
	Actor->SetRootComponent(Root);
	Root->RegisterComponent();
	Actor->SetActorLocation(Location);
	return StateCache->RegisterActorSource(Actor) != INDEX_NONE ? Actor : nullptr;
}

/** A frame a client simulated FramesBack frames ago: the local capture the state cache holds for it, the stamp a server state for it carries, and the server frame the kit knows it by; false without one. */
inline bool FindStampedFrame(const UWorld* ClientWorld, int32 FramesBack, uint64& OutLocalFrame, int32& OutStamp, int32& OutServerFrame)
{
	const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
	if (StateCache == nullptr)
	{
		return false;
	}
	/** Fixed Tick maps server frames to local frames through the tick offset; no capture carries a stamp. */
	if (!UCadenceSubsystem::IsVariableFrame(ClientWorld))
	{
		const uint64 CurrentServerFrame = UCadenceSubsystem::GetCadenceServerFrameNumber(ClientWorld);
		if (CurrentServerFrame <= static_cast<uint64>(FramesBack))
		{
			return false;
		}
		OutServerFrame = static_cast<int32>(CurrentServerFrame - static_cast<uint64>(FramesBack));
		OutStamp = OutServerFrame;
		return StateCache->MapServerFrameToLocal(OutStamp, OutLocalFrame);
	}
	const uint64 CurrentFrame = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld);
	const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
	for (int32 Back = FramesBack; Back < FramesBack + 8 && static_cast<uint64>(Back) < CurrentFrame; ++Back)
	{
		const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(CurrentFrame - static_cast<uint64>(Back));
		if (Meta == nullptr || Meta->ServerStamp == INDEX_NONE || StepSeconds <= 0.0)
		{
			continue;
		}
		OutServerFrame = static_cast<int32>(Meta->ServerStamp);
		OutStamp = static_cast<int32>(UCadenceSubsystem::EncodeStamp(Meta->ServerStamp, Meta->CarrySeconds / StepSeconds));
		if (StateCache->MapServerFrameToLocal(OutStamp, OutLocalFrame))
		{
			return true;
		}
	}
	return false;
}

} // namespace UE::NetPhysics::Tests::CadenceCases

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
